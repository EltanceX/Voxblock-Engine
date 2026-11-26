#include "voxel/world.h"
#include "assets/block_registry.h"
#include "core/log.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>

namespace voxel {

namespace {

constexpr int32_t PRIORITY_BASE_URGENT = 2'000'000;
constexpr int32_t PRIORITY_BASE_MESH   = 1'000'000;
constexpr int32_t PRIORITY_BASE_GEN    =   500'000;

constexpr int MAX_GEN_DISPATCH_PER_FRAME  = 64;
constexpr int MAX_MESH_DISPATCH_PER_FRAME = 32;

inline int horizontalDistSq(const ChunkCoord& a, const ChunkCoord& b) noexcept {
    const int dx = a.x - b.x;
    const int dz = a.z - b.z;
    return dx * dx + dz * dz;
}

} // namespace

World::~World() {
    shutdown();
}

void World::init(const BlockRegistry* registry, const TerrainParams& params) {
    m_registry   = registry;
    m_generator  = std::make_shared<TerrainGenerator>(params);
    m_threadPool.init(0);
    m_worldEpoch = 1;
    m_demoMode   = false;
    log::info("Streaming World initialized (chunkY=%d..%d => y=%d..%d, workers=%u)",
              params.minChunkY, params.maxChunkY,
              params.minChunkY * CHUNK_SIZE, (params.maxChunkY + 1) * CHUNK_SIZE - 1,
              m_threadPool.workerCount());
}

void World::shutdown() {
    m_worldEpoch++;
    m_threadPool.shutdown();
    clearWorldState();
}

void World::setStreamingCallbacks(MeshUploadCallback  onUpload,
                                  ChunkUnloadCallback onUnload,
                                  ClearGpuCallback    onClearGpu) {
    m_onUpload   = std::move(onUpload);
    m_onUnload   = std::move(onUnload);
    m_onClearGpu = std::move(onClearGpu);
}

void World::setPersistenceCallbacks(ChunkDiskLoadCallback onDiskLoad,
                                    ChunkDiskSaveCallback onDiskSave) {
    m_onDiskLoad = std::move(onDiskLoad);
    m_onDiskSave = std::move(onDiskSave);
}

uint32_t World::flushDirtyChunksToDisk() {
    if (!m_onDiskSave || m_demoMode) {
        return 0;
    }

    uint32_t flushed = 0;
    for (auto& [coord, slot] : m_slots) {
        if (slot.dirtyOnDisk && slot.voxels) {
            m_onDiskSave(coord, slot.voxels);
            slot.dirtyOnDisk = false;
            flushed++;
        }
    }
    return flushed;
}

void World::waitForWorkersIdle() {
    m_worldEpoch++;
    m_threadPool.clearPending();
    m_threadPool.waitIdle();
}

std::vector<std::pair<ChunkCoord, std::shared_ptr<const ChunkVoxelData>>> World::snapshotLoadedChunks() const {
    std::vector<std::pair<ChunkCoord, std::shared_ptr<const ChunkVoxelData>>> out;
    out.reserve(m_slots.size());
    for (const auto& [coord, slot] : m_slots) {
        if (slot.voxels && slot.voxels->nonAirCount > 0) {
            out.emplace_back(coord, slot.voxels);
        }
    }
    return out;
}

void World::setEditedChunks(std::vector<ChunkCoord> coords) {
    m_editedChunks.clear();
    for (const auto& c : coords) {
        m_editedChunks.insert(c);
    }
}

void World::clearWorldState() {
    m_worldEpoch++;
    m_threadPool.clearPending();

    {
        std::lock_guard<std::mutex> lock(m_genDoneMutex);
        m_genDoneQueue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_meshDoneMutex);
        m_meshDoneQueue.clear();
    }
    m_pendingUploads.clear();
    m_slots.clear();

    if (m_onClearGpu) {
        m_onClearGpu();
    }
    refreshStats(0, 0);
}

void World::resetTerrain(const TerrainParams& params) {
    m_demoMode  = false;
    m_generator = std::make_shared<TerrainGenerator>(params);
    clearWorldState();
    log::info("Streaming world reset (seed=%d, seaLevel=%d, y=%d..%d, caves=%s, trees=%s)",
              params.seed, params.seaLevel,
              params.minChunkY * CHUNK_SIZE, (params.maxChunkY + 1) * CHUNK_SIZE - 1,
              params.enableCaves ? "ON" : "OFF",
              params.enableTrees ? "ON" : "OFF");
}

void World::rebuildAllMeshes() {
    if (m_demoMode) {
        loadDemoChunk();
        return;
    }

    m_pendingUploads.clear();
    for (auto& [coord, slot] : m_slots) {
        if (slot.voxels && slot.voxels->nonAirCount > 0) {
            slot.state = ChunkState::Dirty;
        }
    }
}

void World::loadDemoChunk() {
    clearWorldState();
    m_demoMode = true;

    const ChunkCoord origin{ 0, 0, 0 };
    auto voxels = std::make_shared<ChunkVoxelData>();
    populateDemoChunk(*voxels);

    ChunkSlot slot{};
    slot.voxels = voxels;
    slot.state  = ChunkState::Ready;

    if (m_registry && m_onUpload) {
        const ChunkMeshData mesh = buildChunkMesh(*voxels, *m_registry, nullptr, m_meshingMode);
        if (!mesh.empty() && m_onUpload(origin, mesh)) {
            slot.hasGpuMesh = true;
        }
    }
    m_slots.emplace(origin, std::move(slot));
    refreshStats(1, 0);
}

BlockId World::getBlock(const glm::ivec3& worldPos) const {
    const ChunkCoord coord = worldToChunkCoord(worldPos);
    auto it = m_slots.find(coord);
    if (it == m_slots.end() || !it->second.voxels) {
        return Block::Air;
    }
    const glm::ivec3 local = worldToLocalCoord(worldPos);
    return it->second.voxels->get(local.x, local.y, local.z);
}

ChunkNeighborPointers World::gatherNeighborPointers(const ChunkCoord& coord) const {
    ChunkNeighborPointers nb{};
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                auto it = m_slots.find(coord + ChunkCoord{ dx, dy, dz });
                if (it != m_slots.end() && it->second.voxels) {
                    nb.set(dx, dy, dz, it->second.voxels.get());
                }
            }
        }
    }
    return nb;
}

void World::remeshChunkImmediate(const ChunkCoord& coord, ChunkSlot& slot) {
    if (!m_registry || !slot.voxels) return;

    if (slot.voxels->nonAirCount == 0) {
        slot.state       = ChunkState::Ready;
        slot.isEmptyMesh = true;
        if (slot.hasGpuMesh && m_onUnload) {
            m_onUnload(coord);
            slot.hasGpuMesh = false;
        }
        return;
    }

    const ChunkNeighborPointers nb = gatherNeighborPointers(coord);
    ChunkMeshData mesh = buildChunkMesh(*slot.voxels, *m_registry, &nb, m_meshingMode);
    if (mesh.empty()) {
        slot.state       = ChunkState::Ready;
        slot.isEmptyMesh = true;
        if (slot.hasGpuMesh && m_onUnload) {
            m_onUnload(coord);
            slot.hasGpuMesh = false;
        }
    } else if (m_onUpload && m_onUpload(coord, mesh)) {
        slot.state       = ChunkState::Ready;
        slot.hasGpuMesh  = true;
        slot.isEmptyMesh = false;
    } else {
        // Staging full this frame: queue at front so it uploads immediately next frame
        slot.state       = ChunkState::PendingUpload;
        slot.isEmptyMesh = false;
        m_pendingUploads.push_front(CompletedMeshJob{ m_worldEpoch, m_meshingMode, coord, std::move(mesh) });
    }
}

bool World::setBlock(const glm::ivec3& worldPos, BlockId newId) {
    if (!m_demoMode) {
        const int minY = m_generator->params().minChunkY * CHUNK_SIZE;
        const int maxY = (m_generator->params().maxChunkY + 1) * CHUNK_SIZE - 1;
        if (worldPos.y < minY || worldPos.y > maxY) {
            return false;
        }
    }

    const ChunkCoord coord = worldToChunkCoord(worldPos);
    auto it = m_slots.find(coord);
    if (it == m_slots.end() || !it->second.voxels) {
        return false;
    }

    const glm::ivec3 local = worldToLocalCoord(worldPos);
    const BlockId    oldId = it->second.voxels->get(local.x, local.y, local.z);
    if (oldId == newId) {
        return false;
    }

    // Copy-on-Write 64KB clone so worker threads holding previous shared_ptr snapshots remain 100% lock-free
    auto nextVoxels = std::make_shared<ChunkVoxelData>(*it->second.voxels);
    nextVoxels->set(local.x, local.y, local.z, newId);
    it->second.voxels      = std::move(nextVoxels);
    it->second.dirtyOnDisk = true;
    m_editedChunks.insert(coord);

    // 0-frame-latency immediate remesh of the edited chunk
    remeshChunkImmediate(coord, it->second);

    // Remesh boundary neighbors (face neighbors immediately to prevent 1-frame cracks, edge/corner AO neighbors urgently)
    const int bx = (local.x == 0) ? -1 : (local.x == CHUNK_SIZE - 1 ? 1 : 0);
    const int by = (local.y == 0) ? -1 : (local.y == CHUNK_SIZE - 1 ? 1 : 0);
    const int bz = (local.z == 0) ? -1 : (local.z == CHUNK_SIZE - 1 ? 1 : 0);

    for (int dy = (by == -1 ? -1 : 0); dy <= (by == 1 ? 1 : 0); ++dy) {
        for (int dz = (bz == -1 ? -1 : 0); dz <= (bz == 1 ? 1 : 0); ++dz) {
            for (int dx = (bx == -1 ? -1 : 0); dx <= (bx == 1 ? 1 : 0); ++dx) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                const ChunkCoord nbCoord = coord + ChunkCoord{ dx, dy, dz };
                auto nbIt = m_slots.find(nbCoord);
                if (nbIt == m_slots.end() || !nbIt->second.voxels || nbIt->second.voxels->nonAirCount == 0) {
                    continue;
                }
                const int manhattan = std::abs(dx) + std::abs(dy) + std::abs(dz);
                if (manhattan == 1) {
                    remeshChunkImmediate(nbCoord, nbIt->second);
                } else {
                    nbIt->second.state = ChunkState::QueuedMesh;
                    submitMeshJob(nbCoord, nbIt->second, 0, m_meshingMode, true);
                }
            }
        }
    }

    return true;
}

bool World::hasAllNeighborsGenerated(const ChunkCoord& coord) const {
    const int minY = m_generator->params().minChunkY;
    const int maxY = m_generator->params().maxChunkY;

    for (int dy = -1; dy <= 1; ++dy) {
        const int ny = coord.y + dy;
        if (ny < minY || ny > maxY) continue;

        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                auto it = m_slots.find(coord + ChunkCoord{ dx, dy, dz });
                if (it == m_slots.end() || !it->second.voxels) {
                    return false;
                }
            }
        }
    }
    return true;
}

void World::submitTerrainJob(const ChunkCoord& coord, int distSq) {
    const uint64_t epoch              = m_worldEpoch;
    auto           gen                = m_generator;
    auto           diskLoad           = m_onDiskLoad;
    const bool     proceduralFallback = m_allowProceduralFallback;

    m_threadPool.enqueue(PRIORITY_BASE_GEN - distSq, [this, epoch, coord, gen, diskLoad, proceduralFallback]() {
        auto voxels = std::make_shared<ChunkVoxelData>();
        bool loaded = false;
        if (diskLoad) {
            loaded = diskLoad(coord, *voxels);
        }
        if (!loaded && proceduralFallback && gen) {
            gen->generateChunk(coord, *voxels);
        }

        std::lock_guard<std::mutex> lock(m_genDoneMutex);
        m_genDoneQueue.push_back(CompletedGenJob{ epoch, coord, std::move(voxels) });
    });
}

void World::submitMeshJob(const ChunkCoord& coord, const ChunkSlot& slot, int distSq, MeshingMode mode, bool urgent) {
    if (!m_registry || !slot.voxels) return;

    std::array<std::shared_ptr<const ChunkVoxelData>, 27> snapshot{};
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const size_t idx = static_cast<size_t>((dx + 1) + (dz + 1) * 3 + (dy + 1) * 9);
                if (dx == 0 && dy == 0 && dz == 0) {
                    snapshot[idx] = slot.voxels;
                } else {
                    auto it = m_slots.find(coord + ChunkCoord{ dx, dy, dz });
                    if (it != m_slots.end()) {
                        snapshot[idx] = it->second.voxels;
                    }
                }
            }
        }
    }

    const uint64_t       epoch    = m_worldEpoch;
    const BlockRegistry* registry = m_registry;
    const int32_t        priority = (urgent ? PRIORITY_BASE_URGENT : PRIORITY_BASE_MESH) - distSq;

    m_threadPool.enqueue(priority, [this, epoch, coord, registry, mode, snap = std::move(snapshot)]() {
        const ChunkVoxelData* center = snap[13].get();
        if (!center) return;

        ChunkNeighborPointers nbPtrs{};
        for (size_t i = 0; i < 27; ++i) {
            nbPtrs.chunks[i] = snap[i].get();
        }

        ChunkMeshData mesh = buildChunkMesh(*center, *registry, &nbPtrs, mode);

        std::lock_guard<std::mutex> lock(m_meshDoneMutex);
        m_meshDoneQueue.push_back(CompletedMeshJob{ epoch, mode, coord, std::move(mesh) });
    });
}

void World::drainCompletedGenJobs() {
    std::vector<CompletedGenJob> local;
    {
        std::lock_guard<std::mutex> lock(m_genDoneMutex);
        local.swap(m_genDoneQueue);
    }

    for (auto& job : local) {
        if (job.epoch != m_worldEpoch) continue;

        auto it = m_slots.find(job.coord);
        if (it == m_slots.end()) continue;

        it->second.voxels = std::move(job.voxels);
        if (it->second.voxels->nonAirCount == 0) {
            it->second.state       = ChunkState::Ready;
            it->second.isEmptyMesh = true;
            it->second.hasGpuMesh  = false;
        } else {
            it->second.state       = ChunkState::Generated;
            it->second.isEmptyMesh = false;
        }
    }
}

void World::drainCompletedMeshJobs() {
    std::vector<CompletedMeshJob> local;
    {
        std::lock_guard<std::mutex> lock(m_meshDoneMutex);
        local.swap(m_meshDoneQueue);
    }

    for (auto& job : local) {
        if (job.epoch != m_worldEpoch || job.mode != m_meshingMode) continue;

        auto it = m_slots.find(job.coord);
        if (it == m_slots.end()) continue;

        if (job.mesh.empty()) {
            it->second.state       = ChunkState::Ready;
            it->second.isEmptyMesh = true;
            if (it->second.hasGpuMesh && m_onUnload) {
                m_onUnload(job.coord);
                it->second.hasGpuMesh = false;
            }
        } else {
            it->second.state       = ChunkState::PendingUpload;
            it->second.isEmptyMesh = false;
            m_pendingUploads.push_back(std::move(job));
        }
    }
}

void World::processBudgetedUploads(const StreamingSettings& settings) {
    using Clock = std::chrono::steady_clock;
    const auto tStart = Clock::now();

    uint32_t  uploaded   = 0;
    const int maxUploads = std::max(1, settings.maxUploadsPerFrame);

    while (!m_pendingUploads.empty() && static_cast<int>(uploaded) < maxUploads) {
        auto& job = m_pendingUploads.front();
        if (job.epoch != m_worldEpoch || job.mode != m_meshingMode) {
            m_pendingUploads.pop_front();
            continue;
        }

        auto it = m_slots.find(job.coord);
        if (it == m_slots.end()) {
            m_pendingUploads.pop_front();
            continue;
        }

        if (m_onUpload) {
            if (!m_onUpload(job.coord, job.mesh)) {
                break;
            }
            it->second.hasGpuMesh = true;
        }
        it->second.state = ChunkState::Ready;
        m_pendingUploads.pop_front();
        uploaded++;

        const float elapsedMs = std::chrono::duration<float, std::milli>(Clock::now() - tStart).count();
        if (elapsedMs >= settings.uploadBudgetMs) {
            break;
        }
    }

    m_stats.uploadedLastFrame = uploaded;
}

void World::streamAroundCamera(const glm::vec3& cameraPos, const StreamingSettings& settings) {
    const int renderDist   = std::clamp(settings.renderDistance, 2, 24);
    const int genRadius    = renderDist + 1;
    const int unloadDist   = genRadius + std::max(1, settings.unloadMargin);

    const int renderDistSq = renderDist * renderDist;
    const int genRadiusSq  = genRadius * genRadius;
    const int unloadDistSq = unloadDist * unloadDist;

    const ChunkCoord camChunk{
        static_cast<int>(std::floor(cameraPos.x / CHUNK_SIZE)),
        static_cast<int>(std::floor(cameraPos.y / CHUNK_SIZE)),
        static_cast<int>(std::floor(cameraPos.z / CHUNK_SIZE))
    };

    const int minY = m_generator->params().minChunkY;
    const int maxY = m_generator->params().maxChunkY;

    uint32_t unloaded = 0;
    for (auto it = m_slots.begin(); it != m_slots.end();) {
        if (horizontalDistSq(it->first, camChunk) > unloadDistSq) {
            if (it->second.dirtyOnDisk && it->second.voxels && m_onDiskSave) {
                m_onDiskSave(it->first, it->second.voxels);
                it->second.dirtyOnDisk = false;
            }
            if (it->second.hasGpuMesh && m_onUnload) {
                m_onUnload(it->first);
            }
            it = m_slots.erase(it);
            unloaded++;
        } else {
            ++it;
        }
    }
    m_stats.unloadedLastFrame = unloaded;

    struct Candidate {
        ChunkCoord coord;
        int        distSq;
        int        dyAbs;
    };

    const size_t poolBacklog = m_threadPool.pendingCount();
    if (poolBacklog < 384) {
        std::vector<Candidate> genCandidates;
        for (int dz = -genRadius; dz <= genRadius; ++dz) {
            for (int dx = -genRadius; dx <= genRadius; ++dx) {
                const int d2 = dx * dx + dz * dz;
                if (d2 > genRadiusSq) continue;

                const int cx = camChunk.x + dx;
                const int cz = camChunk.z + dz;
                for (int cy = minY; cy <= maxY; ++cy) {
                    const ChunkCoord coord{ cx, cy, cz };
                    if (m_slots.find(coord) == m_slots.end()) {
                        // Prioritize surface-level chunks near camera Y first
                        genCandidates.push_back(Candidate{ coord, d2, std::abs(cy - camChunk.y) });
                    }
                }
            }
        }

        if (!genCandidates.empty()) {
            const size_t count = std::min<size_t>(genCandidates.size(), MAX_GEN_DISPATCH_PER_FRAME);
            std::partial_sort(genCandidates.begin(),
                              genCandidates.begin() + static_cast<ptrdiff_t>(count),
                              genCandidates.end(),
                              [](const Candidate& a, const Candidate& b) {
                                  if (a.distSq != b.distSq) return a.distSq < b.distSq;
                                  return a.dyAbs < b.dyAbs;
                              });

            for (size_t i = 0; i < count; ++i) {
                const ChunkCoord coord = genCandidates[i].coord;
                ChunkSlot slot{};
                slot.state = ChunkState::QueuedGen;
                m_slots.emplace(coord, std::move(slot));
                submitTerrainJob(coord, genCandidates[i].distSq * 4 + genCandidates[i].dyAbs);
            }
        }
    }

    std::vector<Candidate> meshCandidates;
    for (const auto& [coord, slot] : m_slots) {
        if (slot.state != ChunkState::Generated && slot.state != ChunkState::Dirty) {
            continue;
        }
        const int d2 = horizontalDistSq(coord, camChunk);
        if (d2 > renderDistSq) continue;
        if (!hasAllNeighborsGenerated(coord)) continue;

        meshCandidates.push_back(Candidate{ coord, d2, std::abs(coord.y - camChunk.y) });
    }

    if (!meshCandidates.empty()) {
        const size_t count = std::min<size_t>(meshCandidates.size(), MAX_MESH_DISPATCH_PER_FRAME);
        std::partial_sort(meshCandidates.begin(),
                          meshCandidates.begin() + static_cast<ptrdiff_t>(count),
                          meshCandidates.end(),
                          [](const Candidate& a, const Candidate& b) {
                              if (a.distSq != b.distSq) return a.distSq < b.distSq;
                              return a.dyAbs < b.dyAbs;
                          });

        for (size_t i = 0; i < count; ++i) {
            auto it = m_slots.find(meshCandidates[i].coord);
            if (it == m_slots.end()) continue;
            it->second.state = ChunkState::QueuedMesh;
            submitMeshJob(it->first, it->second, meshCandidates[i].distSq * 4 + meshCandidates[i].dyAbs, m_meshingMode);
        }
    }
}

void World::refreshStats(uint32_t uploadedThisFrame, uint32_t unloadedThisFrame) {
    WorldStats s{};
    s.totalSlots        = static_cast<uint32_t>(m_slots.size());
    s.uploadedLastFrame = uploadedThisFrame;
    s.unloadedLastFrame = unloadedThisFrame;
    s.workerCount       = m_threadPool.workerCount();
    s.poolQueuedJobs    = static_cast<uint32_t>(m_threadPool.pendingCount());
    s.poolActiveWorkers = m_threadPool.activeCount();

    for (const auto& [coord, slot] : m_slots) {
        if (slot.dirtyOnDisk) s.dirtyOnDiskCount++;
        switch (slot.state) {
            case ChunkState::QueuedGen:     s.generatingCount++;  break;
            case ChunkState::Generated:
            case ChunkState::Dirty:         s.waitingNeighbors++; break;
            case ChunkState::QueuedMesh:    s.meshingCount++;     break;
            case ChunkState::PendingUpload: s.pendingUpload++;    break;
            case ChunkState::Ready:
                if (slot.hasGpuMesh) {
                    s.readyGpuChunks++;
                } else if (slot.isEmptyMesh) {
                    s.emptySkipped++;
                }
                break;
        }
    }
    m_stats = s;
}

void World::update(const glm::vec3& cameraPos, const StreamingSettings& settings) {
    const MeshingMode requestedMode = settings.useGreedyMeshing ? MeshingMode::Greedy : MeshingMode::Naive;
    if (requestedMode != m_meshingMode) {
        m_meshingMode = requestedMode;
        log::info("Meshing mode switched to: %s (rebuilding loaded meshes)",
                  m_meshingMode == MeshingMode::Greedy ? "Greedy" : "Naive");
        rebuildAllMeshes();
    }

    if (m_demoMode) {
        refreshStats(0, 0);
        return;
    }

    drainCompletedGenJobs();
    drainCompletedMeshJobs();
    processBudgetedUploads(settings);

    const uint32_t uploaded = m_stats.uploadedLastFrame;
    uint32_t       unloaded = 0;
    if (!settings.freezeStreaming) {
        streamAroundCamera(cameraPos, settings);
        unloaded = m_stats.unloadedLastFrame;
    }

    refreshStats(uploaded, unloaded);
}

glm::vec3 World::recommendedSpawnPosition() const {
    if (m_demoMode) {
        return { -10.0f, 26.0f, -10.0f };
    }
    const ColumnSample center = m_generator->sampleColumn(16, 16);
    const float spawnY = static_cast<float>(std::max(center.surfaceY, m_generator->params().seaLevel)) + 16.0f;
    return { 16.0f, spawnY, 16.0f };
}

} // namespace voxel
