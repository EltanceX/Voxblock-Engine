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

float shapeContinentalElevation(float c) noexcept {
    struct Knot { float x; float y; };
    constexpr Knot KNOTS[] = {
        { -1.00f, -26.0f },
        { -0.30f, -14.0f },
        { -0.08f,   1.0f },
        {  0.28f,  14.0f },
        {  0.62f,  46.0f },
        {  1.00f,  92.0f }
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

    float elev = shapeContinentalElevation(cont);
    const float mountainWeight = std::clamp((cont - 0.20f) / 0.55f, 0.0f, 1.0f);
    elev += detail * (6.5f + 10.5f * mountainWeight);
    elev += std::max(0.0f, ridge) * 28.0f * mountainWeight * mountainWeight;
    elev *= m_params.heightScale;

    const int worldMaxY = (m_params.maxChunkY + 1) * CHUNK_SIZE - 16;
    const int worldMinY = m_params.minChunkY * CHUNK_SIZE + 12;
    const int surfaceY  = std::clamp(m_params.seaLevel + static_cast<int>(std::round(elev)),
                                     worldMinY, worldMaxY);

    BiomeType biome = BiomeType::Plains;
    if (surfaceY < m_params.seaLevel - 2) {
        biome = BiomeType::Ocean;
    } else if (surfaceY <= m_params.seaLevel + 2) {
        biome = BiomeType::Beach;
    } else if (temp < -0.28f || surfaceY >= m_params.seaLevel + 48) {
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
    const float fx = static_cast<float>(wx);
    const float fy = static_cast<float>(wy) * 1.45f;
    const float fz = static_cast<float>(wz);

    const float a = m_caveNoiseA.GetNoise(fx, fy, fz);
    const float b = m_caveNoiseB.GetNoise(fx, fy, fz);
    return (a * a + b * b) < m_params.caveThreshold;
}

void TerrainGenerator::generateChunk(const ChunkCoord& coord, ChunkVoxelData& outChunk) const {
    outChunk.clear();

    const int baseX     = coord.x * CHUNK_SIZE;
    const int baseY     = coord.y * CHUNK_SIZE;
    const int baseZ     = coord.z * CHUNK_SIZE;
    const int chunkTop  = baseY + CHUNK_SIZE - 1;
    const int worldBotY = m_params.minChunkY * CHUNK_SIZE;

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

    // Fast path: chunk strictly above terrain, water, and tallest spruce tree (+12 blocks)
    if (baseY > maxColumnTop + 12) {
        return;
    }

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

                if (wy == worldBotY) {
                    id = Block::Bedrock;
                } else if (wy <= worldBotY + 4 &&
                           (hash3D(wx, wy, wz, m_params.seed + 7) % static_cast<uint32_t>(wy - worldBotY + 1)) == 0u) {
                    id = Block::Bedrock;
                } else if (wy > col.surfaceY) {
                    id = Block::Water;
                } else {
                    const bool nearOceanFloor = (col.surfaceY <= m_params.seaLevel + 2) && (wy >= col.surfaceY - 4);
                    if (m_params.enableCaves && !nearOceanFloor && wy >= worldBotY + 5 && wy <= col.surfaceY - 3) {
                        if (isCaveCarved(wx, wy, wz)) {
                            // Fill deep underground cave floors below y=-54 with glowing lava pools
                            if (wy <= worldBotY + 10) {
                                outChunk.set(x, ly, z, Block::Lava);
                            }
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
                                id = Block::Sand;
                                break;
                            case BiomeType::Desert:
                                id = (col.temp > 0.58f) ? Block::RedSand : Block::Sand;
                                break;
                            case BiomeType::Snowy:
                                id = (col.surfaceY >= m_params.seaLevel + 60) ? Block::Snow : Block::SnowGrass;
                                break;
                            case BiomeType::Plains:
                            case BiomeType::Forest:
                                id = Block::Grass;
                                break;
                        }
                    } else if (wy >= col.surfaceY - 3) {
                        if (col.biome == BiomeType::Desert) {
                            id = (wy <= col.surfaceY - 2) ? Block::Sandstone : Block::Sand;
                        } else if (col.biome == BiomeType::Beach) {
                            id = Block::Sand;
                        } else if (col.biome == BiomeType::Ocean) {
                            id = ((hash3D(wx, wy, wz, m_params.seed + 23) & 3u) == 0u) ? Block::Gravel : Block::Sand;
                        } else {
                            id = Block::Dirt;
                        }
                    } else {
                        // Deep underground: smooth stone -> deepslate transition around y = 0
                        const int deepThreshold = static_cast<int>(hash3D(wx, wy, wz, m_params.seed + 41) % 9u) - 4;
                        const bool isDeepslate  = (wy < deepThreshold);
                        const uint32_t oreHash  = hash3D(wx, wy, wz, m_params.seed + 89);

                        if (isDeepslate) {
                            if (wy <= -16 && (oreHash % 181u) == 0u) {
                                id = Block::DeepslateDiamondOre;
                            } else if (wy <= -10 && (oreHash % 97u) == 0u) {
                                id = Block::DeepslateRedstoneOre;
                            } else if (wy <= -4 && (oreHash % 109u) == 0u) {
                                id = Block::DeepslateGoldOre;
                            } else if ((oreHash % 127u) == 0u) {
                                id = Block::DeepslateLapisOre;
                            } else if ((oreHash % 61u) == 0u) {
                                id = Block::DeepslateIronOre;
                            } else if ((oreHash % 71u) == 0u) {
                                id = Block::DeepslateCopperOre;
                            } else if ((hash3D(wx >> 2, wy >> 2, wz >> 2, m_params.seed + 131) % 9u) == 0u) {
                                id = Block::Tuff;
                            } else {
                                id = Block::Deepslate;
                            }
                        } else {
                            if (col.biome == BiomeType::Snowy && wy >= 48 && (oreHash % 163u) == 0u) {
                                id = Block::EmeraldOre;
                            } else if (wy <= 32 && (oreHash % 113u) == 0u) {
                                id = Block::GoldOre;
                            } else if (wy <= 60 && (oreHash % 59u) == 0u) {
                                id = Block::IronOre;
                            } else if (wy <= 72 && (oreHash % 53u) == 0u) {
                                id = Block::CopperOre;
                            } else if (wy <= 96 && (oreHash % 41u) == 0u) {
                                id = Block::CoalOre;
                            } else {
                                const uint32_t rockBlob = hash3D(wx >> 2, wy >> 2, wz >> 2, m_params.seed + 157) % 19u;
                                if (rockBlob == 0u)      id = Block::Granite;
                                else if (rockBlob == 1u) id = Block::Diorite;
                                else if (rockBlob == 2u) id = Block::Andesite;
                                else                     id = Block::Stone;
                            }
                        }
                    }
                }

                if (id != Block::Air) {
                    outChunk.set(x, ly, z, id);
                }
            }
        }
    }

    if (m_params.enableTrees) {
        stampTreesForChunk(coord, columns.data(), outChunk);
    }
    if (m_params.enableFlora) {
        stampFloraForChunk(coord, columns.data(), outChunk);
    }
}

void TerrainGenerator::stampTreesForChunk(const ChunkCoord&   coord,
                                          const ColumnSample* columnGrid,
                                          ChunkVoxelData&     outChunk) const {
    const int baseX    = coord.x * CHUNK_SIZE;
    const int baseY    = coord.y * CHUNK_SIZE;
    const int baseZ    = coord.z * CHUNK_SIZE;
    const int chunkTop = baseY + CHUNK_SIZE - 1;

    for (int z = 2; z <= CHUNK_SIZE - 3; ++z) {
        for (int x = 2; x <= CHUNK_SIZE - 3; ++x) {
            const ColumnSample& col = columnGrid[static_cast<size_t>(z * CHUNK_SIZE + x)];
            const bool canOakBirch  = (col.biome == BiomeType::Plains || col.biome == BiomeType::Forest);
            const bool canSpruce    = (col.biome == BiomeType::Snowy && col.surfaceY < m_params.seaLevel + 54);
            if (!canOakBirch && !canSpruce) continue;
            if (col.surfaceY <= m_params.seaLevel + 2) continue;

            const int wx = baseX + x;
            const int wz = baseZ + z;

            float density = m_params.treeDensity;
            if (col.biome == BiomeType::Forest) density *= 2.2f;
            else if (col.biome == BiomeType::Plains) density *= 0.45f;
            else density *= 0.85f; // Snowy spruce taiga

            const uint32_t h = hash2D(wx, wz, m_params.seed + 997);
            if (hashToUnitFloat(h) >= density) continue;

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

            if (canSpruce) {
                // Conical Spruce tree (6..8 blocks tall)
                const int trunkH   = 6 + static_cast<int>((h >> 24) % 3u);
                const int treeTopY = trunkBaseY + trunkH + 1;
                if (treeTopY < baseY || trunkBaseY > chunkTop) continue;

                for (int dy = 0; dy < trunkH; ++dy) {
                    const int wy = trunkBaseY + dy;
                    if (wy >= baseY && wy <= chunkTop) {
                        outChunk.set(x, wy - baseY, z, Block::SpruceLog);
                    }
                }

                for (int dy = 2; dy <= trunkH + 1; ++dy) {
                    const int wy = trunkBaseY + dy;
                    if (wy < baseY || wy > chunkTop) continue;
                    const int ly = wy - baseY;
                    const int fromTop = (trunkH + 1) - dy;
                    const int radius  = (fromTop == 0) ? 0 : ((fromTop % 2 == 1) ? 1 : 2);
                    for (int dz = -radius; dz <= radius; ++dz) {
                        for (int dx = -radius; dx <= radius; ++dx) {
                            if (radius == 2 && std::abs(dx) == 2 && std::abs(dz) == 2) continue;
                            if (outChunk.get(x + dx, ly, z + dz) == Block::Air) {
                                outChunk.set(x + dx, ly, z + dz, Block::SpruceLeaves);
                            }
                        }
                    }
                }
            } else {
                // Oak or Birch (30% Birch in Forest/Plains)
                const bool    isBirch   = ((h >> 16) % 10u) < 3u;
                const BlockId logBlock  = isBirch ? Block::BirchLog : Block::OakLog;
                const BlockId leafBlock = isBirch ? Block::BirchLeaves : Block::OakLeaves;
                const int     trunkH    = (isBirch ? 5 : 4) + static_cast<int>((h >> 24) % 3u);
                const int     treeTopY  = trunkBaseY + trunkH + 1;
                if (treeTopY < baseY || trunkBaseY > chunkTop) continue;

                for (int dy = 0; dy < trunkH; ++dy) {
                    const int wy = trunkBaseY + dy;
                    if (wy >= baseY && wy <= chunkTop) {
                        outChunk.set(x, wy - baseY, z, logBlock);
                    }
                }

                const int leafBaseY = trunkBaseY + trunkH - 2;
                for (int dy = 0; dy <= 3; ++dy) {
                    const int wy = leafBaseY + dy;
                    if (wy < baseY || wy > chunkTop) continue;
                    const int ly     = wy - baseY;
                    const int radius = (dy <= 1) ? 2 : 1;
                    for (int dz = -radius; dz <= radius; ++dz) {
                        for (int dx = -radius; dx <= radius; ++dx) {
                            if (dy == 3 && (std::abs(dx) + std::abs(dz)) > 1) continue;
                            if (dy <= 1 && std::abs(dx) == 2 && std::abs(dz) == 2) {
                                if (((h + static_cast<uint32_t>(dx * 3 + dz * 5 + dy)) & 1u) == 0u) continue;
                            }
                            if (outChunk.get(x + dx, ly, z + dz) == Block::Air) {
                                outChunk.set(x + dx, ly, z + dz, leafBlock);
                            }
                        }
                    }
                }
            }
        }
    }
}

void TerrainGenerator::stampFloraForChunk(const ChunkCoord&   coord,
                                          const ColumnSample* columnGrid,
                                          ChunkVoxelData&     outChunk) const {
    const int baseX    = coord.x * CHUNK_SIZE;
    const int baseY    = coord.y * CHUNK_SIZE;
    const int baseZ    = coord.z * CHUNK_SIZE;
    const int chunkTop = baseY + CHUNK_SIZE - 1;

    for (int z = 0; z < CHUNK_SIZE; ++z) {
        const int wz = baseZ + z;
        for (int x = 0; x < CHUNK_SIZE; ++x) {
            const int wx = baseX + x;
            const ColumnSample& col = columnGrid[static_cast<size_t>(z * CHUNK_SIZE + x)];
            const int plantY = col.surfaceY + 1;
            if (plantY < baseY || plantY > chunkTop) continue;
            if (col.surfaceY <= m_params.seaLevel) continue;

            const int ly = plantY - baseY;
            if (outChunk.get(x, ly, z) != Block::Air) continue;

            const uint32_t h = hash2D(wx, wz, m_params.seed + 1301);
            const float    r = hashToUnitFloat(h);

            if (col.biome == BiomeType::Plains || col.biome == BiomeType::Forest) {
                if (r < 0.085f) {
                    outChunk.set(x, ly, z, Block::ShortGrass);
                } else if (r < 0.098f) {
                    const uint32_t f = (h >> 20) % 4u;
                    const BlockId flower = (f == 0u) ? Block::Poppy
                                         : (f == 1u) ? Block::Dandelion
                                         : (f == 2u) ? Block::OxeyeDaisy : Block::BlueOrchid;
                    outChunk.set(x, ly, z, flower);
                }
            } else if (col.biome == BiomeType::Beach && col.surfaceY == m_params.seaLevel + 1) {
                if (r < 0.012f) {
                    const int hCane = 2 + static_cast<int>((h >> 22) % 2u);
                    for (int dy = 0; dy < hCane; ++dy) {
                        if (plantY + dy <= chunkTop && outChunk.get(x, ly + dy, z) == Block::Air) {
                            outChunk.set(x, ly + dy, z, Block::SugarCane);
                        }
                    }
                }
            } else if (col.biome == BiomeType::Desert && col.surfaceY > m_params.seaLevel + 3) {
                if (r < 0.005f) {
                    const int hCactus = 2 + static_cast<int>((h >> 22) % 2u);
                    for (int dy = 0; dy < hCactus; ++dy) {
                        if (plantY + dy <= chunkTop && outChunk.get(x, ly + dy, z) == Block::Air) {
                            outChunk.set(x, ly + dy, z, Block::Cactus);
                        }
                    }
                }
            }
        }
    }
}

} // namespace voxel
