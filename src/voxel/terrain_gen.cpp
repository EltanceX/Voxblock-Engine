#include "voxel/terrain_gen.h"
#include "voxel/chunk.h"
#include "assets/block_registry.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace voxel {

namespace {

inline uint32_t hash2D(int x, int z, int seed) noexcept {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u
               ^ static_cast<uint32_t>(z) * 668265263u
               ^ static_cast<uint32_t>(seed) * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

inline uint32_t hash3D(int x, int y, int z, int seed) noexcept {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u
               ^ static_cast<uint32_t>(y) * 19349663u
               ^ static_cast<uint32_t>(z) * 668265263u
               ^ static_cast<uint32_t>(seed) * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

inline float hashToUnitFloat(uint32_t h) noexcept {
    return static_cast<float>(h & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

// Smoothstep piecewise height curve mapping continentalness [-1, 1] -> elevation offset relative to seaLevel
float shapeContinentalElevation(float c) noexcept {
    // Control points: (-1.0 -> -26), (-0.30 -> -14), (-0.08 -> +1), (0.28 -> +14), (0.62 -> +40), (1.0 -> +78)
    struct Knot { float x; float y; };
    constexpr Knot KNOTS[] = {
        { -1.00f, -26.0f },
        { -0.30f, -14.0f },
        { -0.08f,   1.0f },
        {  0.28f,  14.0f },
        {  0.62f,  42.0f },
        {  1.00f,  78.0f }
    };

    if (c <= KNOTS[0].x) return KNOTS[0].y;
    for (size_t i = 0; i + 1 < std::size(KNOTS); ++i) {
        if (c <= KNOTS[i + 1].x) {
            const float t = (c - KNOTS[i].x) / (KNOTS[i + 1].x - KNOTS[i].x);
            const float s = t * t * (3.0f - 2.0f * t);
            return KNOTS[i].y + (KNOTS[i + 1].y - KNOTS[i].y) * s;
        }
    }
    return KNOTS[std::size(KNOTS) - 1].y;
}

} // namespace

TerrainGenerator::TerrainGenerator() {
    configure(TerrainParams{});
}

TerrainGenerator::TerrainGenerator(const TerrainParams& params) {
    configure(params);
}

void TerrainGenerator::configure(const TerrainParams& params) {
    m_params = params;

    m_continentalNoise.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
    m_continentalNoise.SetFractalType(FastNoiseLite::FractalType_FBm);
    m_continentalNoise.SetFractalOctaves(4);
    m_continentalNoise.SetFractalLacunarity(2.0f);
    m_continentalNoise.SetFractalGain(0.48f);
    m_continentalNoise.SetFrequency(m_params.continentalFreq);
    m_continentalNoise.SetSeed(m_params.seed);

    m_detailNoise.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
    m_detailNoise.SetFractalType(FastNoiseLite::FractalType_FBm);
    m_detailNoise.SetFractalOctaves(3);
    m_detailNoise.SetFractalLacunarity(2.1f);
    m_detailNoise.SetFractalGain(0.45f);
    m_detailNoise.SetFrequency(m_params.detailFreq);
    m_detailNoise.SetSeed(m_params.seed + 101);

    m_ridgeNoise.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
    m_ridgeNoise.SetFractalType(FastNoiseLite::FractalType_Ridged);
    m_ridgeNoise.SetFractalOctaves(3);
    m_ridgeNoise.SetFrequency(m_params.continentalFreq * 1.9f);
    m_ridgeNoise.SetSeed(m_params.seed + 211);

    m_tempNoise.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
    m_tempNoise.SetFractalType(FastNoiseLite::FractalType_FBm);
    m_tempNoise.SetFractalOctaves(2);
    m_tempNoise.SetFrequency(0.0018f);
    m_tempNoise.SetSeed(m_params.seed + 307);

    m_moistureNoise.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
    m_moistureNoise.SetFractalType(FastNoiseLite::FractalType_FBm);
    m_moistureNoise.SetFractalOctaves(2);
    m_moistureNoise.SetFrequency(0.0020f);
    m_moistureNoise.SetSeed(m_params.seed + 409);

    m_caveNoiseA.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
    m_caveNoiseA.SetFractalType(FastNoiseLite::FractalType_FBm);
    m_caveNoiseA.SetFractalOctaves(2);
    m_caveNoiseA.SetFrequency(0.028f);
    m_caveNoiseA.SetSeed(m_params.seed + 521);

    m_caveNoiseB.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
    m_caveNoiseB.SetFractalType(FastNoiseLite::FractalType_FBm);
    m_caveNoiseB.SetFractalOctaves(2);
    m_caveNoiseB.SetFrequency(0.028f);
    m_caveNoiseB.SetSeed(m_params.seed + 631);
}

ColumnSample TerrainGenerator::sampleColumn(int worldX, int worldZ) const {
    const float fx = static_cast<float>(worldX);
    const float fz = static_cast<float>(worldZ);

    const float cont   = m_continentalNoise.GetNoise(fx, fz);
    const float detail = m_detailNoise.GetNoise(fx, fz);
    const float ridge  = m_ridgeNoise.GetNoise(fx, fz);
    const float temp   = m_tempNoise.GetNoise(fx, fz);
    const float moist  = m_moistureNoise.GetNoise(fx, fz);

    // Base elevation from continental spline + detail + highland mountain ridges
    float elev = shapeContinentalElevation(cont);
    const float mountainWeight = std::clamp((cont - 0.20f) / 0.55f, 0.0f, 1.0f);
    elev += detail * (6.5f + 10.0f * mountainWeight);
    elev += std::max(0.0f, ridge) * 24.0f * mountainWeight * mountainWeight;
    elev *= m_params.heightScale;

    const int worldMaxY = (m_params.maxChunkY + 1) * CHUNK_SIZE - 8;
    const int worldMinY = m_params.minChunkY * CHUNK_SIZE + 4;
    const int surfaceY  = std::clamp(m_params.seaLevel + static_cast<int>(std::round(elev)),
                                     worldMinY, worldMaxY);

    BiomeType biome = BiomeType::Plains;
    if (surfaceY < m_params.seaLevel - 2) {
        biome = BiomeType::Ocean;
    } else if (surfaceY <= m_params.seaLevel + 2) {
        biome = BiomeType::Beach;
    } else if (temp < -0.28f || surfaceY >= m_params.seaLevel + 46) {
        biome = BiomeType::Snowy;
    } else if (temp > 0.30f && moist < 0.05f) {
        biome = BiomeType::Desert;
    } else if (moist > 0.12f) {
        biome = BiomeType::Forest;
    } else {
        biome = BiomeType::Plains;
    }

    return ColumnSample{ surfaceY, biome, temp, moist };
}

bool TerrainGenerator::isCaveCarved(int wx, int wy, int wz) const {
    // Stretch Y slightly so caves form flatter, more walkable horizontal tunnels
    const float fx = static_cast<float>(wx);
    const float fy = static_cast<float>(wy) * 1.45f;
    const float fz = static_cast<float>(wz);

    const float a = m_caveNoiseA.GetNoise(fx, fy, fz);
    const float b = m_caveNoiseB.GetNoise(fx, fy, fz);
    return (a * a + b * b) < m_params.caveThreshold;
}

void TerrainGenerator::generateChunk(const ChunkCoord& coord, ChunkVoxelData& outChunk) const {
    outChunk.clear();

    const int baseX    = coord.x * CHUNK_SIZE;
    const int baseY    = coord.y * CHUNK_SIZE;
    const int baseZ    = coord.z * CHUNK_SIZE;
    const int chunkTop = baseY + CHUNK_SIZE - 1;

    // 1. Sample 32x32 column heightmap & biomes once per chunk
    std::array<ColumnSample, CHUNK_AREA> columns{};
    int maxColumnTop = baseY - 1;

    for (int z = 0; z < CHUNK_SIZE; ++z) {
        for (int x = 0; x < CHUNK_SIZE; ++x) {
            const ColumnSample col = sampleColumn(baseX + x, baseZ + z);
            columns[static_cast<size_t>(z * CHUNK_SIZE + x)] = col;

            const int colTop = std::max(col.surfaceY, m_params.seaLevel);
            if (colTop > maxColumnTop) {
                maxColumnTop = colTop;
            }
        }
    }

    // Fast path: chunk is strictly above all terrain, water, and possible tree canopies (+10 blocks)
    if (baseY > maxColumnTop + 10) {
        return;
    }

    // 2. Fill terrain strata & water
    for (int z = 0; z < CHUNK_SIZE; ++z) {
        const int wz = baseZ + z;
        for (int x = 0; x < CHUNK_SIZE; ++x) {
            const int wx = baseX + x;
            const ColumnSample& col = columns[static_cast<size_t>(z * CHUNK_SIZE + x)];
            const int maxFillY = std::min(chunkTop, std::max(col.surfaceY, m_params.seaLevel));
            if (maxFillY < baseY) continue;

            for (int wy = baseY; wy <= maxFillY; ++wy) {
                const int ly = wy - baseY;
                BlockId id = Block::Air;

                if (wy == 0) {
                    id = Block::Bedrock;
                } else if (wy <= 3 && (hash3D(wx, wy, wz, m_params.seed + 7) % static_cast<uint32_t>(wy + 1)) == 0u) {
                    id = Block::Bedrock;
                } else if (wy > col.surfaceY) {
                    // Above ground but <= seaLevel
                    id = Block::Water;
                } else {
                    // Carve 3D spaghetti caves underground (avoid breaching seabed directly under water)
                    const bool nearOceanFloor = (col.surfaceY <= m_params.seaLevel + 2) && (wy >= col.surfaceY - 4);
                    if (m_params.enableCaves && !nearOceanFloor && wy >= 6 && wy <= col.surfaceY - 3) {
                        if (isCaveCarved(wx, wy, wz)) {
                            continue;
                        }
                    }

                    if (wy == col.surfaceY) {
                        switch (col.biome) {
                            case BiomeType::Ocean:
                                id = ((hash2D(wx, wz, m_params.seed + 13) & 7u) == 0u) ? Block::Clay
                                   : (((hash2D(wx, wz, m_params.seed + 19) & 3u) == 0u) ? Block::Gravel : Block::Sand);
                                break;
                            case BiomeType::Beach:
                            case BiomeType::Desert:
                                id = Block::Sand;
                                break;
                            case BiomeType::Snowy:
                                id = (col.surfaceY >= m_params.seaLevel + 56) ? Block::Snow : Block::SnowGrass;
                                break;
                            case BiomeType::Plains:
                            case BiomeType::Forest:
                                id = Block::Grass;
                                break;
                        }
                    } else if (wy >= col.surfaceY - 3) {
                        if (col.biome == BiomeType::Desert || col.biome == BiomeType::Beach) {
                            id = Block::Sand;
                        } else if (col.biome == BiomeType::Ocean) {
                            id = ((hash3D(wx, wy, wz, m_params.seed + 23) & 3u) == 0u) ? Block::Gravel : Block::Sand;
                        } else {
                            id = Block::Dirt;
                        }
                    } else {
                        // Deep stone + deterministic ore veins
                        const uint32_t oreHash = hash3D(wx, wy, wz, m_params.seed + 89);
                        if (wy <= 48 && (oreHash % 53u) == 0u) {
                            id = Block::IronOre;
                        } else if (wy <= 76 && (oreHash % 37u) == 0u) {
                            id = Block::CoalOre;
                        } else {
                            id = Block::Stone;
                        }
                    }
                }

                if (id != Block::Air) {
                    outChunk.set(x, ly, z, id);
                }
            }
        }
    }

    // 3. Stamp deterministic trees (vertically seamless across stacked Y chunks)
    if (m_params.enableTrees) {
        stampTreesForChunk(coord, columns.data(), outChunk);
    }
}

void TerrainGenerator::stampTreesForChunk(const ChunkCoord&   coord,
                                          const ColumnSample* columnGrid,
                                          ChunkVoxelData&     outChunk) const {
    const int baseX    = coord.x * CHUNK_SIZE;
    const int baseY    = coord.y * CHUNK_SIZE;
    const int baseZ    = coord.z * CHUNK_SIZE;
    const int chunkTop = baseY + CHUNK_SIZE - 1;

    // Keep 2-block margin inside X/Z so 5x5 canopy never clips horizontally across chunks in v1
    for (int z = 2; z <= CHUNK_SIZE - 3; ++z) {
        for (int x = 2; x <= CHUNK_SIZE - 3; ++x) {
            const ColumnSample& col = columnGrid[static_cast<size_t>(z * CHUNK_SIZE + x)];
            if (col.biome != BiomeType::Plains && col.biome != BiomeType::Forest) {
                continue;
            }
            if (col.surfaceY <= m_params.seaLevel + 2) {
                continue;
            }

            const int wx = baseX + x;
            const int wz = baseZ + z;

            // Density threshold (forests have ~3.2x more trees than plains)
            const float density = (col.biome == BiomeType::Forest)
                ? (m_params.treeDensity * 2.2f)
                : (m_params.treeDensity * 0.45f);

            const uint32_t h = hash2D(wx, wz, m_params.seed + 997);
            if (hashToUnitFloat(h) >= density) {
                continue;
            }

            // Local-maximum spacing filter in 5x5 neighborhood so trees don't fuse together
            bool isLocalPeak = true;
            for (int dz = -2; dz <= 2 && isLocalPeak; ++dz) {
                for (int dx = -2; dx <= 2; ++dx) {
                    if (dx == 0 && dz == 0) continue;
                    if (hash2D(wx + dx, wz + dz, m_params.seed + 997) > h) {
                        isLocalPeak = false;
                        break;
                    }
                }
            }
            if (!isLocalPeak) continue;

            const int trunkBaseY = col.surfaceY + 1;
            const int trunkH     = 4 + static_cast<int>((h >> 24) % 3u); // 4..6 blocks tall
            const int treeTopY   = trunkBaseY + trunkH + 1;

            // Skip if tree doesn't intersect this chunk's Y range
            if (treeTopY < baseY || trunkBaseY > chunkTop) {
                continue;
            }

            // Stamp trunk
            for (int dy = 0; dy < trunkH; ++dy) {
                const int wy = trunkBaseY + dy;
                if (wy >= baseY && wy <= chunkTop) {
                    outChunk.set(x, wy - baseY, z, Block::OakLog);
                }
            }

            // Stamp 4-layer classic oak canopy (5x5x2 + 3x3x2)
            const int leafBaseY = trunkBaseY + trunkH - 2;
            for (int dy = 0; dy <= 3; ++dy) {
                const int wy = leafBaseY + dy;
                if (wy < baseY || wy > chunkTop) continue;
                const int ly = wy - baseY;

                const int radius = (dy <= 1) ? 2 : 1;
                for (int dz = -radius; dz <= radius; ++dz) {
                    for (int dx = -radius; dx <= radius; ++dx) {
                        if (dy == 3 && (std::abs(dx) + std::abs(dz)) > 1) continue;
                        if (dy <= 1 && std::abs(dx) == 2 && std::abs(dz) == 2) {
                            if (((h + static_cast<uint32_t>(dx * 3 + dz * 5 + dy)) & 1u) == 0u) {
                                continue;
                            }
                        }
                        const int lx = x + dx;
                        const int lz = z + dz;
                        if (outChunk.get(lx, ly, lz) == Block::Air) {
                            outChunk.set(lx, ly, lz, Block::OakLeaves);
                        }
                    }
                }
            }
        }
    }
}

} // namespace voxel
