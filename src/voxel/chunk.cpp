#include "voxel/chunk.h"

#include <algorithm>
#include <cmath>

namespace voxel {

void populateDemoChunk(ChunkVoxelData& chunk) {
    chunk.clear();

    constexpr int WATER_LEVEL = 11;

    // 1. Sculpt rolling terrain + recessed pond + elevated snowy corner
    for (int z = 0; z < CHUNK_SIZE; ++z) {
        for (int x = 0; x < CHUNK_SIZE; ++x) {
            const float fx = static_cast<float>(x);
            const float fz = static_cast<float>(z);

            // Smooth hill wave + snowy peak in (+X, +Z) corner
            float h = 13.0f
                    + 2.4f * std::sin(fx * 0.21f) * std::cos(fz * 0.19f)
                    + 1.4f * std::cos((fx + fz) * 0.14f);

            const float peakDist = std::hypot(fx - 26.0f, fz - 25.0f);
            if (peakDist < 11.0f) {
                const float t = 1.0f - (peakDist / 11.0f);
                h += t * t * 10.5f;
            }

            // Carve pond basin around (10, 18)
            const float pondDist = std::hypot(fx - 10.0f, fz - 18.0f);
            if (pondDist < 7.5f) {
                const float t = 1.0f - (pondDist / 7.5f);
                h -= t * t * 6.5f;
            }

            const int surfaceY = std::clamp(static_cast<int>(std::round(h)), 4, 24);

            for (int y = 0; y <= surfaceY; ++y) {
                BlockId id = Block::Stone;
                if (y == 0) {
                    id = Block::Bedrock;
                } else if (y == surfaceY) {
                    if (surfaceY >= 20) {
                        id = Block::Snow;
                    } else if (surfaceY >= 17) {
                        id = Block::SnowGrass;
                    } else if (surfaceY <= WATER_LEVEL + 1) {
                        id = (pondDist < 4.0f) ? Block::Clay : Block::Sand;
                    } else {
                        id = Block::Grass;
                    }
                } else if (y >= surfaceY - 2) {
                    if (surfaceY <= WATER_LEVEL + 1) {
                        id = ((x + z) % 3 == 0) ? Block::Gravel : Block::Sand;
                    } else {
                        id = Block::Dirt;
                    }
                } else {
                    // Deterministic ore pockets visible on chunk cutaway sides
                    const uint32_t hash = static_cast<uint32_t>(x * 73856093 ^ y * 19349663 ^ z * 83492791);
                    if (y <= 6 && (hash % 17u) == 0u) {
                        id = Block::IronOre;
                    } else if (y <= 9 && (hash % 13u) == 0u) {
                        id = Block::CoalOre;
                    } else {
                        id = Block::Stone;
                    }
                }
                chunk.set(x, y, z, id);
            }

            // Fill pond with water up to WATER_LEVEL
            if (surfaceY < WATER_LEVEL) {
                for (int y = surfaceY + 1; y <= WATER_LEVEL; ++y) {
                    chunk.set(x, y, z, Block::Water);
                }
            }
        }
    }

    // 2. Plant an Oak tree at (20, baseY, 10) to showcase logs, leaves, and under-canopy AO
    {
        const int tx = 20;
        const int tz = 10;
        int baseY = 12;
        for (int y = CHUNK_SIZE - 1; y >= 1; --y) {
            if (chunk.get(tx, y, tz) != Block::Air) {
                baseY = y + 1;
                break;
            }
        }

        const int trunkH = 5;
        for (int i = 0; i < trunkH; ++i) {
            chunk.set(tx, baseY + i, tz, Block::OakLog);
        }

        const int leafBase = baseY + trunkH - 2;
        for (int dy = 0; dy <= 3; ++dy) {
            const int radius = (dy <= 1) ? 2 : 1;
            for (int dz = -radius; dz <= radius; ++dz) {
                for (int dx = -radius; dx <= radius; ++dx) {
                    if (dy == 3 && std::abs(dx) + std::abs(dz) > 1) continue;
                    if (dy <= 1 && std::abs(dx) == 2 && std::abs(dz) == 2 && ((dx + dz + dy) & 1) == 0) continue;
                    const int lx = tx + dx;
                    const int ly = leafBase + dy;
                    const int lz = tz + dz;
                    if (chunk.get(lx, ly, lz) == Block::Air) {
                        chunk.set(lx, ly, lz, Block::OakLeaves);
                    }
                }
            }
        }
    }

    // 3. Build a small Cobblestone + OakPlanks shelter/arch at (5..10, y, 5..9) to inspect crisp 4-level AO
    {
        int floorY = 14;
        for (int z = 5; z <= 9; ++z) {
            for (int x = 5; x <= 10; ++x) {
                for (int y = 0; y <= floorY; ++y) {
                    if (chunk.get(x, y, z) == Block::Air || chunk.get(x, y, z) == Block::Water) {
                        chunk.set(x, y, z, Block::Cobblestone);
                    }
                }
                chunk.set(x, floorY, z, Block::Cobblestone);
                for (int y = floorY + 1; y <= floorY + 6; ++y) {
                    chunk.set(x, y, z, Block::Air);
                }
            }
        }

        // Pillars & back wall + wooden roof overhang (great concave corners for AO verification!)
        for (int y = floorY + 1; y <= floorY + 4; ++y) {
            chunk.set(5,  y, 5, Block::Cobblestone);
            chunk.set(10, y, 5, Block::Cobblestone);
            chunk.set(5,  y, 9, Block::Cobblestone);
            chunk.set(10, y, 9, Block::Cobblestone);
            for (int x = 6; x <= 9; ++x) {
                if (y != floorY + 2 || (x != 7 && x != 8)) {
                    chunk.set(x, y, 5, Block::OakPlanks);
                }
            }
        }
        for (int z = 5; z <= 9; ++z) {
            for (int x = 5; x <= 10; ++x) {
                chunk.set(x, floorY + 5, z, Block::OakPlanks);
            }
        }
        // Step blocks in front
        chunk.set(7, floorY + 1, 8, Block::Cobblestone);
        chunk.set(8, floorY + 1, 8, Block::Cobblestone);
    }
}

} // namespace voxel
