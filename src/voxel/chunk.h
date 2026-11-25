#pragma once

#include "assets/block_registry.h"
#include "core/types.h"

#include <array>
#include <cstdint>

namespace voxel {

struct ChunkVoxelData {
    std::array<BlockId, CHUNK_VOLUME> blocks{};
    uint32_t                          nonAirCount = 0;

    static constexpr size_t indexOf(int x, int y, int z) noexcept {
        return static_cast<size_t>(x + (z << 5) + (y << 10));
    }

    static constexpr bool inBounds(int x, int y, int z) noexcept {
        return (x >= 0 && x < CHUNK_SIZE &&
                y >= 0 && y < CHUNK_SIZE &&
                z >= 0 && z < CHUNK_SIZE);
    }

    BlockId get(int x, int y, int z) const noexcept {
        if (!inBounds(x, y, z)) return Block::Air;
        return blocks[indexOf(x, y, z)];
    }

    void set(int x, int y, int z, BlockId id) noexcept {
        if (!inBounds(x, y, z)) return;
        BlockId& slot = blocks[indexOf(x, y, z)];
        if (slot == Block::Air && id != Block::Air) {
            nonAirCount++;
        } else if (slot != Block::Air && id == Block::Air) {
            nonAirCount--;
        }
        slot = id;
    }

    void clear() noexcept {
        blocks.fill(Block::Air);
        nonAirCount = 0;
    }
};

// Populates a 32x32x32 miniature diorama chunk showcasing all v1 blocks,
// water pond, oak tree, cobblestone/planks arch (AO test), snow hill, and ores.
void populateDemoChunk(ChunkVoxelData& chunk);

} // namespace voxel
