#pragma once

#include "core/types.h"

#include <array>
#include <vector>

namespace voxel {

class BlockRegistry;
struct ChunkVoxelData;

enum class MeshingMode : uint8_t {
    Greedy = 0, // 2D slice greedy quad merging (fewer quads/tris, lower VRAM)
    Naive       // Per-face culling only (useful for A/B comparison)
};

// Optional 3x3x3 neighbor pointers around the center chunk.
// Index = (dx + 1) + (dz + 1) * 3 + (dy + 1) * 9, where dx,dy,dz in {-1, 0, +1}.
struct ChunkNeighborPointers {
    std::array<const ChunkVoxelData*, 27> chunks{};

    void set(int dx, int dy, int dz, const ChunkVoxelData* ptr) noexcept {
        chunks[static_cast<size_t>((dx + 1) + (dz + 1) * 3 + (dy + 1) * 9)] = ptr;
    }

    const ChunkVoxelData* get(int dx, int dy, int dz) const noexcept {
        return chunks[static_cast<size_t>((dx + 1) + (dz + 1) * 3 + (dy + 1) * 9)];
    }
};

struct ChunkMeshData {
    std::vector<PackedVoxelVertex> opaqueVertices;
    std::vector<PackedVoxelVertex> waterVertices;

    uint32_t opaqueQuadCount() const noexcept { return static_cast<uint32_t>(opaqueVertices.size() / 4); }
    uint32_t waterQuadCount() const noexcept { return static_cast<uint32_t>(waterVertices.size() / 4); }
    bool     empty() const noexcept { return opaqueVertices.empty() && waterVertices.empty(); }
};

// Thread-safe pure meshing function using a 34x34x34 local padded volume,
// face culling, 4-level vertex AO (with diagonal flip), and optional 2D Greedy Meshing.
ChunkMeshData buildChunkMesh(const ChunkVoxelData&        center,
                             const BlockRegistry&         registry,
                             const ChunkNeighborPointers* neighbors = nullptr,
                             MeshingMode                  mode      = MeshingMode::Greedy);

} // namespace voxel
