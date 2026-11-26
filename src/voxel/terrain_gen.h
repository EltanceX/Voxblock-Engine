#pragma once

#include "core/types.h"

#pragma warning(push, 0)
#include <FastNoiseLite.h>
#pragma warning(pop)

#include <cstdint>

namespace voxel {

struct ChunkVoxelData;

enum class BiomeType : uint8_t {
    Ocean = 0,
    Beach,
    Plains,
    Forest,
    Desert,
    Snowy
};

struct TerrainParams {
    int   seed            = 1337;
    int   seaLevel        = 62;
    int   minChunkY       = -2;    // World height y in [-64, 319] (12 layers x 32 = 384 blocks, MC 1.18+ Overworld)
    int   maxChunkY       = 9;
    float heightScale     = 1.0f;
    float continentalFreq = 0.0028f;
    float detailFreq      = 0.0095f;
    bool  enableCaves     = true;
    float caveThreshold   = 0.075f;
    bool  enableTrees     = true;
    float treeDensity     = 0.022f;
    bool  enableFlora     = true;
};

struct ColumnSample {
    int       surfaceY = 64;
    BiomeType biome    = BiomeType::Plains;
    float     temp     = 0.0f;
    float     moisture = 0.0f;
};

// Stateless after configure(): safe to call generateChunk() concurrently from worker threads.
class TerrainGenerator {
public:
    TerrainGenerator();
    explicit TerrainGenerator(const TerrainParams& params);

    void configure(const TerrainParams& params);
    const TerrainParams& params() const { return m_params; }

    ColumnSample sampleColumn(int worldX, int worldZ) const;
    void         generateChunk(const ChunkCoord& coord, ChunkVoxelData& outChunk) const;

private:
    bool isCaveCarved(int wx, int wy, int wz) const;
    void stampTreesForChunk(const ChunkCoord&   coord,
                            const ColumnSample* columnGrid,
                            ChunkVoxelData&     outChunk) const;
    void stampFloraForChunk(const ChunkCoord&   coord,
                            const ColumnSample* columnGrid,
                            ChunkVoxelData&     outChunk) const;

    TerrainParams m_params{};
    FastNoiseLite m_continentalNoise;
    FastNoiseLite m_detailNoise;
    FastNoiseLite m_ridgeNoise;
    FastNoiseLite m_tempNoise;
    FastNoiseLite m_moistureNoise;
    FastNoiseLite m_caveNoiseA;
    FastNoiseLite m_caveNoiseB;
};

} // namespace voxel
