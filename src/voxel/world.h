#pragma once

#include "core/types.h"
#include "voxel/chunk.h"
#include "voxel/chunk_mesher.h"
#include "voxel/terrain_gen.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <functional>
#include <unordered_map>

namespace voxel {

class BlockRegistry;

struct WorldStats {
    uint32_t totalChunks      = 0;
    uint32_t nonEmptyChunks   = 0;
    uint32_t emptyChunks      = 0;
    uint32_t totalOpaqueQuads = 0;
    uint32_t totalWaterQuads  = 0;
    float    genTimeMs        = 0.0f;
    float    meshTimeMs       = 0.0f;
    float    uploadTimeMs     = 0.0f;
};

class World {
public:
    using MeshUploadCallback = std::function<void(const ChunkCoord&, const ChunkMeshData&)>;

    World() = default;

    // M2: generates a static (2*radiusXZ + 1)^2 x vertical chunk world and meshes with full 26-neighbor stitching.
    void buildStaticTerrain(int                       radiusXZ,
                            const TerrainParams&      params,
                            const BlockRegistry&      registry,
                            const MeshUploadCallback& onChunkMeshed);

    // Optional fallback: single M1 diorama chunk at (0,0,0)
    void buildDemoChunk(const BlockRegistry&      registry,
                        const MeshUploadCallback& onChunkMeshed);

    void clear();

    const ChunkVoxelData* findChunk(const ChunkCoord& coord) const;
    glm::vec3             recommendedSpawnPosition() const;

    const TerrainGenerator& generator() const { return m_generator; }
    const WorldStats&       stats() const { return m_stats; }
    int                     staticRadiusXZ() const { return m_radiusXZ; }
    bool                    isDemoMode() const { return m_demoMode; }

private:
    ChunkNeighborPointers gatherNeighbors(const ChunkCoord& coord) const;

    TerrainGenerator                                              m_generator;
    std::unordered_map<ChunkCoord, ChunkVoxelData, ChunkCoordHash> m_chunks;
    WorldStats                                                    m_stats{};
    int                                                           m_radiusXZ = 3;
    bool                                                          m_demoMode = false;
};

} // namespace voxel
