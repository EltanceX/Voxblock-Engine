#include "voxel/editor/block_palette.h"

#include <algorithm>
#include <cmath>

namespace voxel {

namespace {

// Deterministic 3D integer hash -> [0, 1)
float spatialHash01(const glm::ivec3& p, int seed) noexcept {
    uint32_t h = static_cast<uint32_t>(p.x) * 374761393u
               ^ static_cast<uint32_t>(p.y) * 668265263u
               ^ static_cast<uint32_t>(p.z) * 2147483647u
               ^ static_cast<uint32_t>(seed) * 1597334677u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= (h >> 16);
    return static_cast<float>(h & 0x00FFFFFFu) / 16777216.0f;
}

} // namespace

BlockPalette::BlockPalette() {
    loadPreset(PalettePreset::StoneCliff);
    mode = PaletteSampleMode::SingleActive; // Default to classic Hotbar block until user activates multi-block mode
}

const char* BlockPalette::sampleModeName(PaletteSampleMode mode) noexcept {
    switch (mode) {
        case PaletteSampleMode::SingleActive:   return "Active Hotbar Block";
        case PaletteSampleMode::WeightedRandom: return "Weighted Random Mix";
        case PaletteSampleMode::Noise3D:        return "3D Noise Patches";
        case PaletteSampleMode::SlopeGradient:  return "Slope Gradient (Flat -> Cliff)";
    }
    return "Active Hotbar Block";
}

const char* BlockPalette::presetName(PalettePreset preset) noexcept {
    switch (preset) {
        case PalettePreset::StoneCliff:  return "Stone Cliff";
        case PalettePreset::ForestFloor: return "Forest Floor";
        case PalettePreset::MossyRuin:   return "Mossy Ruin";
        case PalettePreset::AlpineSlope: return "Alpine Slope";
    }
    return "Stone Cliff";
}

void BlockPalette::addEntry(BlockId blockId, float weight) {
    const float w = std::max(0.05f, weight);
    for (auto& e : entries) {
        if (e.blockId == blockId) {
            e.weight = std::clamp(e.weight + w, 0.05f, 100.0f);
            return;
        }
    }
    entries.push_back(PaletteEntry{ blockId, w });
}

void BlockPalette::removeEntry(size_t index) {
    if (index < entries.size()) {
        entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(index));
    }
}

void BlockPalette::loadPreset(PalettePreset preset) {
    entries.clear();
    switch (preset) {
        case PalettePreset::StoneCliff:
            entries = {
                { Block::Stone,       0.55f },
                { Block::Cobblestone, 0.25f },
                { Block::Andesite,    0.20f }
            };
            mode       = PaletteSampleMode::Noise3D;
            noiseScale = 0.14f;
            break;
        case PalettePreset::ForestFloor:
            entries = {
                { Block::Grass,     0.50f },
                { Block::MossBlock, 0.25f },
                { Block::Podzol,    0.15f },
                { Block::Dirt,      0.10f }
            };
            mode       = PaletteSampleMode::Noise3D;
            noiseScale = 0.16f;
            break;
        case PalettePreset::MossyRuin:
            entries = {
                { Block::StoneBricks, 0.45f },
                { Block::Cobblestone, 0.30f },
                { Block::MossBlock,   0.15f },
                { Block::Gravel,      0.10f }
            };
            mode       = PaletteSampleMode::WeightedRandom;
            noiseScale = 0.18f;
            break;
        case PalettePreset::AlpineSlope:
            // Ordered flat -> gentle slope -> rocky cliff
            entries = {
                { Block::Grass,     0.32f },
                { Block::Dirt,      0.18f },
                { Block::Andesite,  0.22f },
                { Block::Stone,     0.28f }
            };
            mode           = PaletteSampleMode::SlopeGradient;
            noiseScale     = 0.10f;
            slopeJitterDeg = 7.0f;
            break;
    }
}

void BlockPalette::syncNoiseCache() const noexcept {
    const float clampedScale = std::clamp(noiseScale, 0.01f, 1.0f);
    if (m_cachedSeed == seed && std::abs(m_cachedScale - clampedScale) < 1e-6f) {
        return;
    }
    m_noise.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
    m_noise.SetFractalType(FastNoiseLite::FractalType_FBm);
    m_noise.SetFractalOctaves(2);
    m_noise.SetSeed(seed);
    m_noise.SetFrequency(clampedScale);
    m_cachedSeed  = seed;
    m_cachedScale = clampedScale;
}

BlockId BlockPalette::pickByUnitValue(float u01, BlockId fallback) const noexcept {
    float totalW = 0.0f;
    for (const auto& e : entries) {
        if (e.weight > 0.0f) {
            totalW += e.weight;
        }
    }
    if (totalW <= 1e-6f) {
        return fallback;
    }

    const float target = std::clamp(u01, 0.0f, 0.999999f) * totalW;
    float accum = 0.0f;
    BlockId lastValid = fallback;
    for (const auto& e : entries) {
        if (e.weight <= 0.0f) continue;
        lastValid = e.blockId;
        accum += e.weight;
        if (target < accum) {
            return e.blockId;
        }
    }
    return lastValid;
}

BlockId BlockPalette::sample(const glm::ivec3&    pos,
                             float                slopeDeg,
                             BlockId              activeHotbarBlock,
                             BlockId              fallbackBlock,
                             const BlockRegistry& registry) const {
    const BlockId singleFallback = (activeHotbarBlock != Block::Air && activeHotbarBlock < registry.count() &&
                                    registry.get(activeHotbarBlock).renderLayer != BlockRenderLayer::None)
        ? activeHotbarBlock
        : fallbackBlock;

    if (mode == PaletteSampleMode::SingleActive || entries.empty()) {
        return singleFallback;
    }

    switch (mode) {
        case PaletteSampleMode::SingleActive:
            return singleFallback;

        case PaletteSampleMode::WeightedRandom:
            return pickByUnitValue(spatialHash01(pos, seed), singleFallback);

        case PaletteSampleMode::Noise3D: {
            syncNoiseCache();
            const float n = m_noise.GetNoise(
                static_cast<float>(pos.x),
                static_cast<float>(pos.y),
                static_cast<float>(pos.z));
            // OpenSimplex2 FBm sits mostly in [-0.75, +0.75]; gently stretch to cover full [0, 1] band
            const float u = std::clamp(n * 0.72f + 0.5f, 0.0f, 0.999999f);
            return pickByUnitValue(u, singleFallback);
        }

        case PaletteSampleMode::SlopeGradient: {
            float effectiveSlope = std::clamp(slopeDeg, 0.0f, 90.0f);
            if (slopeJitterDeg > 0.01f) {
                syncNoiseCache();
                const float n = m_noise.GetNoise(
                    static_cast<float>(pos.x),
                    static_cast<float>(pos.y),
                    static_cast<float>(pos.z));
                effectiveSlope = std::clamp(effectiveSlope + n * slopeJitterDeg, 0.0f, 90.0f);
            }
            const float u = std::clamp(effectiveSlope / 90.0f, 0.0f, 0.999999f);
            return pickByUnitValue(u, singleFallback);
        }
    }

    return singleFallback;
}

} // namespace voxel
