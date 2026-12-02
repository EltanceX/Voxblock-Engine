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

std::unordered_map<ChunkCoord, std::shared_ptr<const ChunkVoxelData>, ChunkCoordHash>
World::snapshotChunksInBounds(const ChunkCoord& minChunk, const ChunkCoord& maxChunk) const {
    std::unordered_map<ChunkCoord, std::shared_ptr<const ChunkVoxelData>, ChunkCoordHash> out;
    for (const auto& [coord, slot] : m_slots) {
        if (!slot.voxels) continue;
        if (coord.x >= minChunk.x && coord.x <= maxChunk.x &&
            coord.y >= minChunk.y && coord.y <= maxChunk.y &&
            coord.z >= minChunk.z && coord.z <= maxChunk.z) {
            out.emplace(coord, slot.voxels);
        }
    }
    return out;
}

void World::enqueueBackgroundTask(int32_t priority, std::function<void()> task) {
    if (!task) return;
    if (m_threadPool.workerCount() > 0) {
        m_threadPool.enqueue(priority, std::move(task));
    } else {
        task();
    }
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
    m_megaPoolConstrained = false;
    m_poolEvictCooldown   = 0;
    m_maxPoolRadiusSq     = std::numeric_limits<int>::max();
    m_evictedTotal        = 0;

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
        if (!mesh.empty() && m_onUpload(origin, mesh) == MeshUploadStatus::Ok) {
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
    } else if (m_onUpload && m_onUpload(coord, mesh) == MeshUploadStatus::Ok) {
        slot.state       = ChunkState::Ready;
        slot.hasGpuMesh  = true;
        slot.isEmptyMesh = false;
    } else {
        // Staging or pool full this frame: queue urgent so it uploads immediately next frame
        slot.state       = ChunkState::PendingUpload;
        slot.isEmptyMesh = false;
        m_pendingUploads.push_back(CompletedMeshJob{ m_worldEpoch, m_meshingMode, true, coord, std::move(mesh) });
    }
}

bool World::setBlock(const glm::ivec3& worldPos, BlockId newId, BlockId* outOldId) {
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
    if (outOldId) {
        *outOldId = oldId;
    }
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

uint32_t World::applyBlockEditsBatch(std::span<const VoxelBlockEdit>   edits,
                                     std::vector<VoxelBlockUndoEntry>* outUndoEntries) {
    if (edits.empty()) {
        return 0;
    }

    const int minY = m_demoMode ? 0 : (m_generator->params().minChunkY * CHUNK_SIZE);
    const int maxY = m_demoMode ? (CHUNK_SIZE - 1) : ((m_generator->params().maxChunkY + 1) * CHUNK_SIZE - 1);

    // 1. Group edits by ChunkCoord so each chunk undergoes at most ONE 64KB CoW clone
    std::unordered_map<ChunkCoord, std::vector<size_t>, ChunkCoordHash> grouped;
    grouped.reserve(std::min<size_t>(edits.size(), 64));
    for (size_t i = 0; i < edits.size(); ++i) {
        const glm::ivec3& wp = edits[i].pos;
        if (wp.y < minY || wp.y > maxY) {
            continue;
        }
        const ChunkCoord coord = worldToChunkCoord(wp);
        grouped[coord].push_back(i);
    }

    std::unordered_set<ChunkCoord, ChunkCoordHash> immediateRemesh;
    std::unordered_set<ChunkCoord, ChunkCoordHash> asyncRemesh;
    immediateRemesh.reserve(grouped.size() * 2u);

    uint32_t changedCount = 0;

    // 2. Apply all voxel changes per chunk with single CoW clone & single dirty/edited mark
    for (const auto& [coord, indices] : grouped) {
        auto it = m_slots.find(coord);
        if (it == m_slots.end() || !it->second.voxels) {
            continue;
        }

        std::shared_ptr<ChunkVoxelData> nextVoxels;
        bool chunkChanged = false;

        for (size_t idx : indices) {
            const VoxelBlockEdit& e     = edits[idx];
            const glm::ivec3      local = worldToLocalCoord(e.pos);
            const BlockId         curId = nextVoxels
                ? nextVoxels->get(local.x, local.y, local.z)
                : it->second.voxels->get(local.x, local.y, local.z);
            if (curId == e.newId) {
                continue;
            }

            if (!nextVoxels) {
                nextVoxels = std::make_shared<ChunkVoxelData>(*it->second.voxels);
            }
            nextVoxels->set(local.x, local.y, local.z, e.newId);
            chunkChanged = true;
            ++changedCount;

            if (outUndoEntries) {
                outUndoEntries->push_back(VoxelBlockUndoEntry{ e.pos, curId, e.newId });
            }

            // Record boundary neighbors for deduplicated remesh
            const int bx = (local.x == 0) ? -1 : (local.x == CHUNK_SIZE - 1 ? 1 : 0);
            const int by = (local.y == 0) ? -1 : (local.y == CHUNK_SIZE - 1 ? 1 : 0);
            const int bz = (local.z == 0) ? -1 : (local.z == CHUNK_SIZE - 1 ? 1 : 0);
            if (bx != 0 || by != 0 || bz != 0) {
                for (int dy = (by == -1 ? -1 : 0); dy <= (by == 1 ? 1 : 0); ++dy) {
                    for (int dz = (bz == -1 ? -1 : 0); dz <= (bz == 1 ? 1 : 0); ++dz) {
                        for (int dx = (bx == -1 ? -1 : 0); dx <= (bx == 1 ? 1 : 0); ++dx) {
                            if (dx == 0 && dy == 0 && dz == 0) continue;
                            const ChunkCoord nbCoord = coord + ChunkCoord{ dx, dy, dz };
                            const int manhattan = std::abs(dx) + std::abs(dy) + std::abs(dz);
                            if (manhattan == 1) {
                                immediateRemesh.insert(nbCoord);
                            } else {
                                asyncRemesh.insert(nbCoord);
                            }
                        }
                    }
                }
            }
        }

        if (chunkChanged && nextVoxels) {
            it->second.voxels      = std::move(nextVoxels);
            it->second.dirtyOnDisk = true;
            m_editedChunks.insert(coord);
            immediateRemesh.insert(coord);
        }
    }

    if (changedCount == 0) {
        return 0;
    }

    // 3. Deduplicated remesh pass: at most 1 remesh per unique chunk.
    //    Cap synchronous main-thread remeshes to 16 per batch so giant undos never stall the frame.
    constexpr uint32_t MAX_SYNC_REMESH_PER_BATCH = 16u;
    uint32_t syncCount = 0;

    for (const ChunkCoord& c : immediateRemesh) {
        auto it = m_slots.find(c);
        if (it == m_slots.end() || !it->second.voxels) continue;
        if (it->second.voxels->nonAirCount == 0 && !it->second.hasGpuMesh) continue;

        if (syncCount < MAX_SYNC_REMESH_PER_BATCH) {
            remeshChunkImmediate(c, it->second);
            ++syncCount;
        } else {
            it->second.state = ChunkState::QueuedMesh;
            submitMeshJob(c, it->second, 0, m_meshingMode, true);
        }
    }

    for (const ChunkCoord& c : asyncRemesh) {
        if (immediateRemesh.find(c) != immediateRemesh.end()) continue;
        auto it = m_slots.find(c);
        if (it == m_slots.end() || !it->second.voxels || it->second.voxels->nonAirCount == 0) continue;
        it->second.state = ChunkState::QueuedMesh;
        submitMeshJob(c, it->second, 0, m_meshingMode, true);
    }

    return changedCount;
}

std::optional<int> World::findSurfaceY(int  wx,
                                       int  wz,
                                       int  hintY,
                                       int  maxScanDist,
                                       bool ignoreFluids) const {
    if (!m_registry) {
        return std::nullopt;
    }

    const int minY = m_demoMode ? 0 : (m_generator->params().minChunkY * CHUNK_SIZE);
    const int maxY = m_demoMode ? (CHUNK_SIZE - 1) : ((m_generator->params().maxChunkY + 1) * CHUNK_SIZE - 1);
    const int startY = std::clamp(hintY, minY, maxY);

    auto isSurfaceBlock = [&](int y) -> bool {
        const BlockId id = getBlock({ wx, y, wz });
        if (id == Block::Air) return false;
        if (m_registry->get(id).isSolid) return true;
        if (!ignoreFluids && (id == Block::Water || id == Block::Lava)) return true;
        return false;
    };

    const int scanCap = std::max(1, maxScanDist);
    if (isSurfaceBlock(startY)) {
        int y = startY;
        const int upperLim = std::min(maxY, startY + scanCap);
        while (y < upperLim && isSurfaceBlock(y + 1)) {
            ++y;
        }
        return y;
    }

    const int lowerLim = std::max(minY, startY - scanCap);
    for (int y = startY - 1; y >= lowerLim; --y) {
        if (isSurfaceBlock(y)) {
            return y;
        }
    }
    return std::nullopt;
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

    m_threadPool.enqueue(priority, [this, epoch, coord, registry, mode, urgent, snap = std::move(snapshot)]() {
        const ChunkVoxelData* center = snap[13].get();
        if (!center) return;

        ChunkNeighborPointers nbPtrs{};
        for (size_t i = 0; i < 27; ++i) {
            nbPtrs.chunks[i] = snap[i].get();
        }

        ChunkMeshData mesh = buildChunkMesh(*center, *registry, &nbPtrs, mode);

        std::lock_guard<std::mutex> lock(m_meshDoneMutex);
        m_meshDoneQueue.push_back(CompletedMeshJob{ epoch, mode, urgent, coord, std::move(mesh) });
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

uint32_t World::evictFarthestGpuChunks(const ChunkCoord& camChunk,
                                       int               incomingDistSq,
                                       bool              urgent,
                                       uint32_t          maxEvict) {
    if (!m_onUnload || maxEvict == 0) {
        return 0;
    }

    struct EvictCand {
        ChunkCoord coord;
        int        distSq;
        int        dyAbs;
    };

    // Hysteresis margin (+4 on distSq) prevents ping-pong eviction at the exact same radius
    const int minEvictDistSq = urgent ? (incomingDistSq + 1) : (incomingDistSq + 4);
    std::vector<EvictCand> cands;
    for (const auto& [coord, slot] : m_slots) {
        if (!slot.hasGpuMesh) continue;
        const int d2 = horizontalDistSq(coord, camChunk);
        if (d2 >= minEvictDistSq) {
            cands.push_back(EvictCand{ coord, d2, std::abs(coord.y - camChunk.y) });
        }
    }
    if (cands.empty()) {
        return 0;
    }

    const size_t count = std::min<size_t>(cands.size(), maxEvict);
    std::partial_sort(cands.begin(),
                      cands.begin() + static_cast<ptrdiff_t>(count),
                      cands.end(),
                      [](const EvictCand& a, const EvictCand& b) {
                          if (a.distSq != b.distSq) return a.distSq > b.distSq;
                          return a.dyAbs > b.dyAbs;
                      });

    uint32_t evicted = 0;
    for (size_t i = 0; i < count; ++i) {
        auto it = m_slots.find(cands[i].coord);
        if (it == m_slots.end() || !it->second.hasGpuMesh) continue;
        m_onUnload(it->first);
        it->second.hasGpuMesh = false;
        it->second.state      = ChunkState::Generated; // Keep CPU voxels; only release GPU slice
        evicted++;
    }
    m_evictedTotal += evicted;
    return evicted;
}

void World::processBudgetedUploads(const glm::vec3& cameraPos, const StreamingSettings& settings) {
    using Clock = std::chrono::steady_clock;
    const auto tStart = Clock::now();

    if (m_poolEvictCooldown > 0) {
        --m_poolEvictCooldown;
    }

    const int renderDist   = std::clamp(settings.renderDistance, 2, 24);
    const int renderDistSq = renderDist * renderDist;
    const ChunkCoord camChunk{
        static_cast<int>(std::floor(cameraPos.x / CHUNK_SIZE)),
        static_cast<int>(std::floor(cameraPos.y / CHUNK_SIZE)),
        static_cast<int>(std::floor(cameraPos.z / CHUNK_SIZE))
    };

    // 1. Prune stale, missing, or out-of-range pending uploads immediately
    if (!m_pendingUploads.empty()) {
        size_t writeIdx = 0;
        for (size_t i = 0; i < m_pendingUploads.size(); ++i) {
            auto& job = m_pendingUploads[i];
            if (job.epoch != m_worldEpoch || job.mode != m_meshingMode) {
                continue;
            }
            auto it = m_slots.find(job.coord);
            if (it == m_slots.end()) {
                continue;
            }
            if (!job.urgent && horizontalDistSq(job.coord, camChunk) > renderDistSq) {
                if (it->second.state == ChunkState::PendingUpload) {
                    it->second.state = ChunkState::Generated;
                }
                continue;
            }
            if (writeIdx != i) {
                m_pendingUploads[writeIdx] = std::move(job);
            }
            writeIdx++;
        }
        m_pendingUploads.resize(writeIdx);
    }

    if (m_pendingUploads.empty()) {
        m_stats.uploadedLastFrame = 0;
        return;
    }

    // 2. Sort so urgent block edits and chunks closest to camera always upload first (no FIFO head-of-line lag!)
    std::sort(m_pendingUploads.begin(), m_pendingUploads.end(),
              [&](const CompletedMeshJob& a, const CompletedMeshJob& b) {
                  if (a.urgent != b.urgent) return a.urgent > b.urgent;
                  const int da = horizontalDistSq(a.coord, camChunk);
                  const int db = horizontalDistSq(b.coord, camChunk);
                  if (da != db) return da < db;
                  return std::abs(a.coord.y - camChunk.y) < std::abs(b.coord.y - camChunk.y);
              });

    uint32_t  uploaded   = 0;
    const int maxUploads = std::max(1, settings.maxUploadsPerFrame);

    size_t consumed = 0;
    while (consumed < m_pendingUploads.size() && static_cast<int>(uploaded) < maxUploads) {
        auto& job = m_pendingUploads[consumed];
        auto  it  = m_slots.find(job.coord);
        if (it == m_slots.end()) {
            consumed++;
            continue;
        }

        MeshUploadStatus status = MeshUploadStatus::Ok;
        if (m_onUpload) {
            status = m_onUpload(job.coord, job.mesh);
        }

        if (status == MeshUploadStatus::Ok) {
            it->second.hasGpuMesh = true;
            it->second.state      = ChunkState::Ready;
            consumed++;
            uploaded++;

            const int d2 = horizontalDistSq(job.coord, camChunk);
            if (d2 >= m_maxPoolRadiusSq) {
                m_megaPoolConstrained = false;
                m_maxPoolRadiusSq     = std::numeric_limits<int>::max();
            }

            const float elapsedMs = std::chrono::duration<float, std::milli>(Clock::now() - tStart).count();
            if (elapsedMs >= settings.uploadBudgetMs) {
                break;
            }
            continue;
        }

        if (status == MeshUploadStatus::StagingFull) {
            break; // Per-frame staging buffer full; continue next frame
        }

        // status == MeshUploadStatus::PoolFull: evict farthest GPU chunks so closer chunks ahead of camera stream smoothly!
        m_megaPoolConstrained = true;
        if (m_poolEvictCooldown > 0) {
            break; // Waiting 2 frames for deferred VmaVirtualFree slices to return
        }

        const int      jobDistSq = horizontalDistSq(job.coord, camChunk);
        const uint32_t evicted   = evictFarthestGpuChunks(camChunk, jobDistSq, job.urgent, 24u);
        if (evicted > 0) {
            m_poolEvictCooldown = 3u;
            break;
        }

        // MegaPool is 100% filled with closer chunks: release outer pending meshes so RAM & queue don't stall
        m_maxPoolRadiusSq = std::min(m_maxPoolRadiusSq, jobDistSq);
        for (size_t drop = consumed; drop < m_pendingUploads.size(); ++drop) {
            auto dropIt = m_slots.find(m_pendingUploads[drop].coord);
            if (dropIt != m_slots.end() && dropIt->second.state == ChunkState::PendingUpload) {
                dropIt->second.state = ChunkState::Generated;
            }
        }
        consumed = m_pendingUploads.size();
        break;
    }

    if (consumed > 0) {
        m_pendingUploads.erase(m_pendingUploads.begin(),
                               m_pendingUploads.begin() + static_cast<ptrdiff_t>(consumed));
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
    if (unloaded > 0) {
        m_megaPoolConstrained = false;
        m_maxPoolRadiusSq     = std::numeric_limits<int>::max();
    }

    // Track current farthest GPU chunk distance so even when MegaPool is full,
    // walking forward still meshes closer chunks ahead of the camera and evicts behind!
    int maxLoadedGpuDistSq = 0;
    for (const auto& [coord, slot] : m_slots) {
        if (slot.hasGpuMesh) {
            maxLoadedGpuDistSq = std::max(maxLoadedGpuDistSq, horizontalDistSq(coord, camChunk));
        }
    }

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

    // Apply upload-queue backpressure so we don't hoard hundreds of unuploaded CPU meshes
    if (m_pendingUploads.size() < 64) {
        const int effectiveMeshLimitSq = m_megaPoolConstrained
            ? std::min(renderDistSq, std::max(maxLoadedGpuDistSq - 1, 16))
            : renderDistSq;

        std::vector<Candidate> meshCandidates;
        for (const auto& [coord, slot] : m_slots) {
            if (slot.state != ChunkState::Generated && slot.state != ChunkState::Dirty) {
                continue;
            }
            const int d2 = horizontalDistSq(coord, camChunk);
            if (d2 > effectiveMeshLimitSq) continue;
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
}

void World::refreshStats(uint32_t uploadedThisFrame, uint32_t unloadedThisFrame) {
    WorldStats s{};
    s.totalSlots        = static_cast<uint32_t>(m_slots.size());
    s.uploadedLastFrame = uploadedThisFrame;
    s.unloadedLastFrame = unloadedThisFrame;
    s.evictedTotal      = m_evictedTotal;
    s.megaPoolFull      = m_megaPoolConstrained;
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
    processBudgetedUploads(cameraPos, settings);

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

bool World::isPositionChunkLoaded(const glm::ivec3& worldPos) const noexcept {
    if (m_demoMode) {
        return true;
    }
    if (!m_generator) {
        return false;
    }
    const auto& params = m_generator->params();
    ChunkCoord coord = worldToChunkCoord(worldPos);
    coord.y = std::clamp(coord.y, params.minChunkY, params.maxChunkY);
    auto it = m_slots.find(coord);
    return (it != m_slots.end() && it->second.voxels != nullptr);
}

} // namespace voxel
