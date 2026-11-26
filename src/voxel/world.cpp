#include "voxel/world.h"
#include "assets/block_registry.h"
#include "core/log.h"

#include <algorithm>
#include <chrono>

namespace voxel {

void World::clear() {
    m_chunks.clear();
    m_stats = {};
}

const ChunkVoxelData* World::findChunk(const ChunkCoord& coord) const {
    auto it = m_chunks.find(coord);
    return (it != m_chunks.end()) ? &it->second : nullptr;
}

ChunkNeighborPointers World::gatherNeighbors(const ChunkCoord& coord) const {
    ChunkNeighborPointers nb{};
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                nb.set(dx, dy, dz, findChunk(coord + ChunkCoord{ dx, dy, dz }));
            }
        }
    }
    return nb;
}

void World::buildStaticTerrain(int                       radiusXZ,
                               const TerrainParams&      params,
                               const BlockRegistry&      registry,
                               const MeshUploadCallback& onChunkMeshed) {
    using Clock = std::chrono::steady_clock;

    clear();
    m_demoMode = false;
    m_radiusXZ = std::clamp(radiusXZ, 1, 8);
    m_generator.configure(params);

    const int minY = params.minChunkY;
    const int maxY = params.maxChunkY;
    const int spanXZ = 2 * m_radiusXZ + 1;
    const int spanY  = maxY - minY + 1;
    m_chunks.reserve(static_cast<size_t>(spanXZ * spanXZ * spanY));

    // Phase 1: Terrain voxel generation
    const auto tGenStart = Clock::now();
    for (int cz = -m_radiusXZ; cz <= m_radiusXZ; ++cz) {
        for (int cx = -m_radiusXZ; cx <= m_radiusXZ; ++cx) {
            for (int cy = minY; cy <= maxY; ++cy) {
                const ChunkCoord coord{ cx, cy, cz };
                auto [it, inserted] = m_chunks.try_emplace(coord);
                m_generator.generateChunk(coord, it->second);

                m_stats.totalChunks++;
                if (it->second.nonAirCount > 0) {
                    m_stats.nonEmptyChunks++;
                } else {
                    m_stats.emptyChunks++;
                }
            }
        }
    }
    const auto tGenEnd = Clock::now();
    m_stats.genTimeMs = std::chrono::duration<float, std::milli>(tGenEnd - tGenStart).count();

    // Phase 2: Seamless 26-neighbor meshing & GPU upload callback
    float meshAccumMs   = 0.0f;
    float uploadAccumMs = 0.0f;

    for (const auto& [coord, chunkData] : m_chunks) {
        if (chunkData.nonAirCount == 0) continue;

        const auto tMesh0 = Clock::now();
        const ChunkNeighborPointers neighbors = gatherNeighbors(coord);
        const ChunkMeshData mesh = buildChunkMesh(chunkData, registry, &neighbors);
        const auto tMesh1 = Clock::now();
        meshAccumMs += std::chrono::duration<float, std::milli>(tMesh1 - tMesh0).count();

        m_stats.totalOpaqueQuads += mesh.opaqueQuadCount();
        m_stats.totalWaterQuads  += mesh.waterQuadCount();

        if (!mesh.empty() && onChunkMeshed) {
            const auto tUp0 = Clock::now();
            onChunkMeshed(coord, mesh);
            const auto tUp1 = Clock::now();
            uploadAccumMs += std::chrono::duration<float, std::milli>(tUp1 - tUp0).count();
        }
    }

    m_stats.meshTimeMs   = meshAccumMs;
    m_stats.uploadTimeMs = uploadAccumMs;

    log::info("Static terrain built (radius=%d, %ux%ux%u=%u chunks, nonEmpty=%u, empty=%u): "
              "gen=%.1f ms, mesh=%.1f ms, upload=%.1f ms, opaqueQuads=%u, waterQuads=%u",
              m_radiusXZ, spanXZ, spanY, spanXZ,
              m_stats.totalChunks, m_stats.nonEmptyChunks, m_stats.emptyChunks,
              m_stats.genTimeMs, m_stats.meshTimeMs, m_stats.uploadTimeMs,
              m_stats.totalOpaqueQuads, m_stats.totalWaterQuads);
}

void World::buildDemoChunk(const BlockRegistry&      registry,
                           const MeshUploadCallback& onChunkMeshed) {
    using Clock = std::chrono::steady_clock;

    clear();
    m_demoMode = true;
    const ChunkCoord origin{ 0, 0, 0 };

    const auto t0 = Clock::now();
    auto& chunk = m_chunks[origin];
    populateDemoChunk(chunk);
    const auto t1 = Clock::now();
    const ChunkMeshData mesh = buildChunkMesh(chunk, registry, nullptr);
    const auto t2 = Clock::now();

    if (onChunkMeshed) {
        onChunkMeshed(origin, mesh);
    }
    const auto t3 = Clock::now();

    m_stats.totalChunks      = 1;
    m_stats.nonEmptyChunks   = 1;
    m_stats.emptyChunks      = 0;
    m_stats.totalOpaqueQuads = mesh.opaqueQuadCount();
    m_stats.totalWaterQuads  = mesh.waterQuadCount();
    m_stats.genTimeMs        = std::chrono::duration<float, std::milli>(t1 - t0).count();
    m_stats.meshTimeMs       = std::chrono::duration<float, std::milli>(t2 - t1).count();
    m_stats.uploadTimeMs     = std::chrono::duration<float, std::milli>(t3 - t2).count();
}

glm::vec3 World::recommendedSpawnPosition() const {
    if (m_demoMode) {
        return { -10.0f, 26.0f, -10.0f };
    }
    const ColumnSample center = m_generator.sampleColumn(16, 16);
    const float spawnY = static_cast<float>(std::max(center.surfaceY, m_generator.params().seaLevel)) + 26.0f;
    return { 16.0f, spawnY, 16.0f };
}

} // namespace voxel
