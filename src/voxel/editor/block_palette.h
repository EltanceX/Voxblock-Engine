#pragma once

#include "assets/block_registry.h"
#include "core/types.h"

#include <FastNoiseLite.h>
#include <glm/vec3.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace voxel {

enum class PaletteSampleMode : uint8_t {
    SingleActive = 0, // Classic single-block mode: uses active Hotbar block
    WeightedRandom,   // Deterministic spatial hash sampling by entry weights
    Noise3D,          // 3D OpenSimplex2 noise mapped to cumulative entry weights
    SlopeGradient     // Maps local surface slope (0..90 deg + jitter) across ordered palette entries
};

struct PaletteEntry {
    BlockId blockId = Block::Stone;
    float   weight  = 1.0f;
};

enum class PalettePreset : uint8_t {
    StoneCliff = 0,
    ForestFloor,
    MossyRuin,
    AlpineSlope
};

// Global Axiom-style multi-block weighted / noise / slope palette (strictly Vulkan/GLFW agnostic).
class BlockPalette {
public:
    BlockPalette();

    static const char* sampleModeName(PaletteSampleMode mode) noexcept;
    static const char* presetName(PalettePreset preset) noexcept;

    PaletteSampleMode         mode           = PaletteSampleMode::SingleActive;
    std::vector<PaletteEntry> entries;
    float                     noiseScale     = 0.14f;
    float                     slopeJitterDeg = 6.0f;
    int                       seed           = 1337;

    bool isMultiBlockActive() const noexcept {
        return mode != PaletteSampleMode::SingleActive && !entries.empty();
    }

    void addEntry(BlockId blockId, float weight = 1.0f);
    void removeEntry(size_t index);
    void clearEntries() noexcept { entries.clear(); }
    void loadPreset(PalettePreset preset);

    // Samples a block for world coordinate `pos` and local surface slope `slopeDeg` (0..180).
    // Falls back cleanly to `activeHotbarBlock` (or `fallbackBlock`) when SingleActive or entries are empty.
    BlockId sample(const glm::ivec3&    pos,
                   float                slopeDeg,
                   BlockId              activeHotbarBlock,
                   BlockId              fallbackBlock,
                   const BlockRegistry& registry) const;

private:
    void syncNoiseCache() const noexcept;
    BlockId pickByUnitValue(float u01, BlockId fallback) const noexcept;

    mutable FastNoiseLite m_noise;
    mutable int           m_cachedSeed  = 0;
    mutable float         m_cachedScale = -1.0f;
};

} // namespace voxel
