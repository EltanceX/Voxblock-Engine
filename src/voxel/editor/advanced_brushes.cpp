#include "voxel/editor/advanced_brushes.h"

#include <glm/common.hpp>
#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>

namespace voxel {

namespace {

void getWorldYBounds(const World& world, int& outMinY, int& outMaxY) noexcept {
    if (world.isDemoMode()) {
        outMinY = 0;
        outMaxY = CHUNK_SIZE - 1;
    } else {
        const auto& p = world.generator().params();
        outMinY       = p.minChunkY * CHUNK_SIZE;
        outMaxY       = (p.maxChunkY + 1) * CHUNK_SIZE - 1;
    }
}

uint32_t hash3D(int x, int y, int z, uint32_t seed) noexcept {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u +
                 static_cast<uint32_t>(y) * 668265263u +
                 static_cast<uint32_t>(z) * 2147483647u +
                 seed * 1597334677u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return h ^ (h >> 16u);
}

float hashUnit01(int x, int y, int z, uint32_t seed) noexcept {
    return static_cast<float>(hash3D(x, y, z, seed) & 0xFFFFFFu) / 16777216.0f;
}

bool isClearableClutterBlock(BlockId id, const BlockRegistry& registry) noexcept {
    if (id == Block::Air) return false;
    const BlockDef& def = registry.get(id);
    return def.shape == BlockShape::CrossQuad;
}

bool findColumnSurfaceNear(const World&         world,
                           const BlockRegistry& registry,
                           int                  wx,
                           int                  wz,
                           int                  refY,
                           int                  halfRange,
                           int                  minWorldY,
                           int                  maxWorldY,
                           int&                 outSurfaceY) noexcept {
    const int yLo = std::max(minWorldY, refY - halfRange);
    const int yHi = std::min(maxWorldY - 1, refY + halfRange);

    int  bestY    = refY;
    int  bestDist = 1 << 28;
    bool found    = false;

    for (int y = yHi; y >= yLo; --y) {
        const BlockId b = world.getBlock({ wx, y, wz });
        if (!registry.get(b).isSolid) continue;
        const BlockId above = world.getBlock({ wx, y + 1, wz });
        if (above != Block::Air) continue;
        const int d = std::abs(y - refY);
        if (d < bestDist) {
            bestDist = d;
            bestY    = y;
            found    = true;
        }
    }
    if (found) outSurfaceY = bestY;
    return found;
}

BlockId pickMajorityNeighborBlock(const std::vector<BlockId>& origBlocks,
                                  const std::vector<uint8_t>& occ,
                                  int                         sx,
                                  int                         sy,
                                  int                         sz,
                                  int                         x,
                                  int                         y,
                                  int                         z,
                                  BlockId                     fallback) noexcept {
    auto idx3 = [sx, sz](int ix, int iy, int iz) noexcept -> size_t {
        return static_cast<size_t>((iy * sz + iz) * sx + ix);
    };
    static constexpr int kDirs[6][3] = {
        { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }
    };
    std::array<BlockId, 6> found{};
    int count = 0;
    for (const auto& d : kDirs) {
        const int nx = x + d[0];
        const int ny = y + d[1];
        const int nz = z + d[2];
        if (nx < 0 || ny < 0 || nz < 0 || nx >= sx || ny >= sy || nz >= sz) continue;
        const size_t ni = idx3(nx, ny, nz);
        if (occ[ni] != 0u && origBlocks[ni] != Block::Air && origBlocks[ni] != Block::Bedrock) {
            found[static_cast<size_t>(count++)] = origBlocks[ni];
        }
    }
    if (count == 0) return fallback;
    BlockId bestId    = found[0];
    int     bestVotes = 1;
    for (int i = 0; i < count; ++i) {
        int votes = 0;
        for (int j = 0; j < count; ++j) {
            if (found[static_cast<size_t>(j)] == found[static_cast<size_t>(i)]) ++votes;
        }
        if (votes > bestVotes) {
            bestVotes = votes;
            bestId    = found[static_cast<size_t>(i)];
        }
    }
    return bestId;
}

} // namespace

AdvancedBrushTool::AdvancedBrushTool() {
    m_noise.SetNoiseType(FastNoiseLite::NoiseType_OpenSimplex2);
    m_noise.SetFractalType(FastNoiseLite::FractalType_FBm);
    m_noise.SetFractalOctaves(3);
    syncNoise();
}

const char* AdvancedBrushTool::modeName(AdvancedBrushMode mode) noexcept {
    switch (mode) {
        case AdvancedBrushMode::Rock:    return "Rock";
        case AdvancedBrushMode::Erode:   return "Erode";
        case AdvancedBrushMode::Weld:    return "Weld";
        case AdvancedBrushMode::Clutter: return "Clutter";
    }
    return "Rock";
}

const char* AdvancedBrushTool::clutterPresetName(ClutterPreset preset) noexcept {
    switch (preset) {
        case ClutterPreset::MeadowFlora:    return "Meadow Flora";
        case ClutterPreset::ForestFloor:    return "Forest Floor";
        case ClutterPreset::RockyDebris:    return "Rocky Debris";
        case ClutterPreset::ActivePalette:  return "Active Palette / Block";
        case ClutterPreset::BlueprintStamp: return "Blueprint / Clipboard Stamp";
    }
    return "Meadow Flora";
}

const char* AdvancedBrushTool::shortHint() const noexcept {
    switch (m_settings.mode) {
        case AdvancedBrushMode::Rock:
            return "LMB: Sculpt Noisy Rock/Boulders | Shift+LMB: Carve Natural Caverns | [/]: Radius";
        case AdvancedBrushMode::Erode:
            return "LMB: Thermal Erode & Melt Slopes | Shift+LMB: Fill Crevices | [/]: Radius";
        case AdvancedBrushMode::Weld:
            return "LMB: Bridge Gaps & Weld Seams | Shift+LMB: Aggressive Fillet | [/]: Radius";
        case AdvancedBrushMode::Clutter:
            return "LMB: Scatter Flora/Debris/Blueprints | Shift+LMB: Clear Flora | [/]: Radius";
    }
    return "";
}

void AdvancedBrushTool::syncNoise() noexcept {
    if (m_cachedSeed != m_settings.seed || std::abs(m_cachedFreq - m_settings.noiseFrequency) > 1e-5f) {
        m_noise.SetSeed(m_settings.seed);
        m_noise.SetFrequency(std::clamp(m_settings.noiseFrequency, 0.02f, 0.35f));
        m_cachedSeed = m_settings.seed;
        m_cachedFreq = m_settings.noiseFrequency;
    }
}

void AdvancedBrushTool::setClutterBlueprint(VoxelBuffer buffer, std::string name) {
    m_clutterBlueprint     = std::move(buffer);
    m_clutterBlueprintName = std::move(name);
}

void AdvancedBrushTool::clearClutterBlueprint() noexcept {
    m_clutterBlueprint.clear();
    m_clutterBlueprintName.clear();
}

void AdvancedBrushTool::onDeactivate(EditHistory& history) {
    if (m_strokeActive) {
        history.commitTransaction();
        m_strokeActive = false;
    }
}

void AdvancedBrushTool::onReset() {
    m_strokeActive       = false;
    m_strokeCooldown     = 0.0f;
    m_lastStrokeModified = 0;
    m_lastHoverHit       = {};
}

bool AdvancedBrushTool::onAdjustSize(float delta) {
    if (std::abs(delta) < 1e-4f) return false;
    m_settings.radius = std::clamp(m_settings.radius + delta, 2.0f, 28.0f);
    return true;
}

uint32_t AdvancedBrushTool::runRockDab(const glm::ivec3&            center,
                                       bool                         invert,
                                       const World&                 world,
                                       const BlockPalette&          palette,
                                       BlockId                      activeHotbarBlock,
                                       const BlockMask&             mask,
                                       const VoxelSelection&        selection,
                                       const BlockRegistry&         registry,
                                       std::vector<VoxelBlockEdit>& outEdits) {
    syncNoise();

    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float R       = std::clamp(m_settings.radius, 2.0f, 28.0f);
    const float warp    = std::clamp(m_settings.warpStrength, 0.05f, 0.90f);
    const float stretch = std::clamp(m_settings.verticalStretch, 0.35f, 2.50f);

    const int boundXZ = std::clamp(static_cast<int>(std::ceil(R * (1.0f + warp))), 2, 34);
    const int boundY  = std::clamp(static_cast<int>(std::ceil(R * stretch * (1.0f + warp))), 2, 34);

    const bool            useMask = (m_settings.respectMask && mask.enabled);
    const VoxelSelection* optSel  = (!selection.empty()) ? &selection : nullptr;
    const bool            needSlope =
        (palette.mode == PaletteSampleMode::SlopeGradient && !palette.entries.empty()) ||
        (useMask && mask.enableSlopeRange);

    auto evalSdf = [&](float wx, float wy, float wz) noexcept -> float {
        const float dx = (wx - static_cast<float>(center.x)) / R;
        const float dy = (wy - static_cast<float>(center.y)) / (R * stretch);
        const float dz = (wz - static_cast<float>(center.z)) / R;
        const float d  = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float n  = m_noise.GetNoise(wx, wy, wz);
        return (d - 1.0f) + n * warp;
    };

    const BlockId fallbackBlock = (activeHotbarBlock != Block::Air &&
                                   registry.get(activeHotbarBlock).renderLayer != BlockRenderLayer::None)
                                      ? activeHotbarBlock
                                      : Block::Stone;

    uint32_t count = 0;
    for (int dy = -boundY; dy <= boundY; ++dy) {
        const int wy = center.y + dy;
        if (wy < minWorldY || wy > maxWorldY) continue;
        for (int dz = -boundXZ; dz <= boundXZ; ++dz) {
            const int wz = center.z + dz;
            for (int dx = -boundXZ; dx <= boundXZ; ++dx) {
                const int wx = center.x + dx;
                const float sdf = evalSdf(static_cast<float>(wx), static_cast<float>(wy), static_cast<float>(wz));
                if (sdf > 0.0f) continue;

                const glm::ivec3 wp{ wx, wy, wz };
                const BlockId    cur = world.getBlock(wp);
                if (cur == Block::Bedrock) continue;

                float slopeDeg = -1.0f;
                if (needSlope) {
                    const glm::vec3 g{
                        evalSdf(static_cast<float>(wx + 1), static_cast<float>(wy), static_cast<float>(wz)) -
                            evalSdf(static_cast<float>(wx - 1), static_cast<float>(wy), static_cast<float>(wz)),
                        evalSdf(static_cast<float>(wx), static_cast<float>(wy + 1), static_cast<float>(wz)) -
                            evalSdf(static_cast<float>(wx), static_cast<float>(wy - 1), static_cast<float>(wz)),
                        evalSdf(static_cast<float>(wx), static_cast<float>(wy), static_cast<float>(wz + 1)) -
                            evalSdf(static_cast<float>(wx), static_cast<float>(wy), static_cast<float>(wz - 1))
                    };
                    if (glm::dot(g, g) > 1e-5f) {
                        slopeDeg = BlockMask::slopeDegFromNormal(glm::normalize(g));
                    } else {
                        slopeDeg = 0.0f;
                    }
                }

                if (useMask && !mask.matches(wp, cur, slopeDeg, -1, registry, world, optSel)) {
                    continue;
                }

                if (!invert) {
                    if (registry.get(cur).isSolid) continue;
                    const BlockId target = palette.sample(wp, std::max(0.0f, slopeDeg), activeHotbarBlock, fallbackBlock, registry);
                    if (target != cur) {
                        outEdits.push_back(VoxelBlockEdit{ wp, target });
                        ++count;
                    }
                } else {
                    if (cur == Block::Air) continue;
                    outEdits.push_back(VoxelBlockEdit{ wp, Block::Air });
                    ++count;
                }
            }
        }
    }
    return count;
}

uint32_t AdvancedBrushTool::runErodeDab(const glm::ivec3&            center,
                                        bool                         invert,
                                        const World&                 world,
                                        const BlockPalette&          palette,
                                        BlockId                      activeHotbarBlock,
                                        const BlockMask&             mask,
                                        const VoxelSelection&        selection,
                                        const BlockRegistry&         registry,
                                        std::vector<VoxelBlockEdit>& outEdits) const {
    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float R     = std::clamp(m_settings.radius, 2.0f, 24.0f);
    const int   ri    = static_cast<int>(std::ceil(R));
    const int   pad   = ri + 1;
    const int   sx    = pad * 2 + 1;
    const int   sy    = pad * 2 + 1;
    const int   sz    = pad * 2 + 1;
    const size_t total = static_cast<size_t>(sx) * static_cast<size_t>(sy) * static_cast<size_t>(sz);

    auto idx3 = [sx, sz](int x, int y, int z) noexcept -> size_t {
        return static_cast<size_t>((y * sz + z) * sx + x);
    };

    const glm::ivec3 baseOrigin = center - glm::ivec3(pad);
    std::vector<BlockId> origBlocks(total, Block::Air);
    std::vector<uint8_t> occ(total, 0u);

    for (int y = 0; y < sy; ++y) {
        const int wy = baseOrigin.y + y;
        const bool yValid = (wy >= minWorldY && wy <= maxWorldY);
        for (int z = 0; z < sz; ++z) {
            const int wz = baseOrigin.z + z;
            for (int x = 0; x < sx; ++x) {
                const size_t i = idx3(x, y, z);
                if (!yValid) {
                    occ[i] = (wy < minWorldY) ? 1u : 0u;
                    continue;
                }
                const BlockId b = world.getBlock({ baseOrigin.x + x, wy, wz });
                origBlocks[i]   = b;
                occ[i]          = registry.get(b).isSolid ? 1u : 0u;
            }
        }
    }

    const int   iters    = std::clamp(m_settings.erodeIterations, 1, 4);
    const float strength = std::clamp(m_settings.strength, 0.10f, 1.0f);
    std::vector<uint8_t> nextOcc = occ;

    for (int iter = 0; iter < iters; ++iter) {
        nextOcc = occ;
        for (int y = 1; y < sy - 1; ++y) {
            const float dy = static_cast<float>(y - pad);
            for (int z = 1; z < sz - 1; ++z) {
                const float dz = static_cast<float>(z - pad);
                for (int x = 1; x < sx - 1; ++x) {
                    const float dx = static_cast<float>(x - pad);
                    const float d  = std::sqrt(dx * dx + dy * dy + dz * dz);
                    if (d > R) continue;

                    const size_t curIdx = idx3(x, y, z);
                    if (origBlocks[curIdx] == Block::Bedrock) continue;

                    // Compute weighted 26-neighbor solid support (face=2, edge=1, corner=0.5, total=28)
                    float support = 0.0f;
                    for (int ny = -1; ny <= 1; ++ny) {
                        for (int nz = -1; nz <= 1; ++nz) {
                            for (int nx = -1; nx <= 1; ++nx) {
                                if (nx == 0 && ny == 0 && nz == 0) continue;
                                if (occ[idx3(x + nx, y + ny, z + nz)] == 0u) continue;
                                const int manh = std::abs(nx) + std::abs(ny) + std::abs(nz);
                                support += (manh == 1) ? 2.0f : ((manh == 2) ? 1.0f : 0.5f);
                            }
                        }
                    }
                    const float ratio   = support / 28.0f;
                    const float falloff = 1.0f - (d / R);
                    const float w       = falloff * falloff * (3.0f - 2.0f * falloff) * strength;

                    if (!invert) {
                        // Thermal erosion / melt: dissolve low-support protrusions & sharp corners
                        if (occ[curIdx] != 0u) {
                            const float erodeThresh = 0.42f + 0.14f * w;
                            if (ratio < erodeThresh) {
                                nextOcc[curIdx] = 0u;
                            }
                        } else if (m_settings.talusDeposit) {
                            // Talus deposition at concave cliff feet (solid below + strong side support)
                            const bool hasFloor = (occ[idx3(x, y - 1, z)] != 0u);
                            const float depThresh = 0.54f - 0.10f * w;
                            if (hasFloor && ratio >= depThresh) {
                                nextOcc[curIdx] = 1u;
                            }
                        }
                    } else {
                        // Inverted: harden / fill concave notches without shaving peaks
                        if (occ[curIdx] == 0u) {
                            const float fillThresh = 0.50f - 0.14f * w;
                            if (ratio >= fillThresh) {
                                nextOcc[curIdx] = 1u;
                            }
                        }
                    }
                }
            }
        }
        occ.swap(nextOcc);
    }

    const bool            useMask = (m_settings.respectMask && mask.enabled);
    const VoxelSelection* optSel  = (!selection.empty()) ? &selection : nullptr;
    const BlockId fallbackBlock   = (activeHotbarBlock != Block::Air &&
                                     registry.get(activeHotbarBlock).renderLayer != BlockRenderLayer::None)
                                        ? activeHotbarBlock
                                        : Block::Stone;

    uint32_t count = 0;
    for (int y = 1; y < sy - 1; ++y) {
        const int wy = baseOrigin.y + y;
        if (wy < minWorldY || wy > maxWorldY) continue;
        for (int z = 1; z < sz - 1; ++z) {
            const int wz = baseOrigin.z + z;
            for (int x = 1; x < sx - 1; ++x) {
                const int    wx = baseOrigin.x + x;
                const size_t i  = idx3(x, y, z);
                const bool   wasSolid = registry.get(origBlocks[i]).isSolid;
                const bool   isSolid  = (occ[i] != 0u);
                if (wasSolid == isSolid) continue;

                const glm::ivec3 wp{ wx, wy, wz };
                const BlockId    cur = origBlocks[i];
                if (useMask && !mask.matches(wp, cur, -1.0f, -1, registry, world, optSel)) {
                    continue;
                }

                if (!isSolid) {
                    outEdits.push_back(VoxelBlockEdit{ wp, Block::Air });
                    ++count;
                } else {
                    const BlockId inherited = pickMajorityNeighborBlock(origBlocks, occ, sx, sy, sz, x, y, z, fallbackBlock);
                    const BlockId target    = palette.isMultiBlockActive()
                                                  ? palette.sample(wp, 35.0f, activeHotbarBlock, inherited, registry)
                                                  : inherited;
                    outEdits.push_back(VoxelBlockEdit{ wp, target });
                    ++count;
                }
            }
        }
    }
    return count;
}

uint32_t AdvancedBrushTool::runWeldDab(const glm::ivec3&            center,
                                       bool                         invert,
                                       const World&                 world,
                                       const BlockPalette&          palette,
                                       BlockId                      activeHotbarBlock,
                                       const BlockMask&             mask,
                                       const VoxelSelection&        selection,
                                       const BlockRegistry&         registry,
                                       std::vector<VoxelBlockEdit>& outEdits) const {
    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float R    = std::clamp(m_settings.radius, 2.0f, 22.0f);
    const int   span = std::clamp(m_settings.weldSpan, 2, 8);
    const int   ri   = static_cast<int>(std::ceil(R));
    const int   pad  = ri + span;
    const int   sx   = pad * 2 + 1;
    const int   sy   = pad * 2 + 1;
    const int   sz   = pad * 2 + 1;
    const size_t total = static_cast<size_t>(sx) * static_cast<size_t>(sy) * static_cast<size_t>(sz);

    auto idx3 = [sx, sz](int x, int y, int z) noexcept -> size_t {
        return static_cast<size_t>((y * sz + z) * sx + x);
    };

    const glm::ivec3 baseOrigin = center - glm::ivec3(pad);
    std::vector<BlockId> origBlocks(total, Block::Air);
    std::vector<uint8_t> occ(total, 0u);

    for (int y = 0; y < sy; ++y) {
        const int wy = baseOrigin.y + y;
        const bool yValid = (wy >= minWorldY && wy <= maxWorldY);
        for (int z = 0; z < sz; ++z) {
            const int wz = baseOrigin.z + z;
            for (int x = 0; x < sx; ++x) {
                const size_t i = idx3(x, y, z);
                if (!yValid) continue;
                const BlockId b = world.getBlock({ baseOrigin.x + x, wy, wz });
                origBlocks[i]   = b;
                occ[i]          = registry.get(b).isSolid ? 1u : 0u;
            }
        }
    }

    // 13 unique 3D opposing ray axis pairs (3 cardinal + 6 face-diagonal + 4 space-diagonal)
    static constexpr int kAxes[13][3] = {
        { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 },
        { 1, 1, 0 }, { 1, -1, 0 }, { 1, 0, 1 }, { 1, 0, -1 }, { 0, 1, 1 }, { 0, 1, -1 },
        { 1, 1, 1 }, { 1, 1, -1 }, { 1, -1, 1 }, { 1, -1, -1 }
    };

    std::vector<uint8_t> bridged = occ;
    for (int y = span; y < sy - span; ++y) {
        const float dy = static_cast<float>(y - pad);
        for (int z = span; z < sz - span; ++z) {
            const float dz = static_cast<float>(z - pad);
            for (int x = span; x < sx - span; ++x) {
                const float dx = static_cast<float>(x - pad);
                if (dx * dx + dy * dy + dz * dz > R * R) continue;
                const size_t i = idx3(x, y, z);
                if (occ[i] != 0u) continue;

                int cardinalBridges = 0;
                int totalBridges    = 0;

                for (int a = 0; a < 13; ++a) {
                    const int ax = kAxes[a][0];
                    const int ay = kAxes[a][1];
                    const int az = kAxes[a][2];

                    int posDist = 0;
                    for (int s = 1; s <= span; ++s) {
                        if (occ[idx3(x + ax * s, y + ay * s, z + az * s)] != 0u) {
                            posDist = s;
                            break;
                        }
                    }
                    if (posDist == 0) continue;

                    int negDist = 0;
                    for (int s = 1; s <= span; ++s) {
                        if (occ[idx3(x - ax * s, y - ay * s, z - az * s)] != 0u) {
                            negDist = s;
                            break;
                        }
                    }
                    if (negDist == 0) continue;

                    if (posDist + negDist <= span + 2) {
                        ++totalBridges;
                        if (a < 3) ++cardinalBridges;
                    }
                }

                const bool doBridge = invert
                                          ? (totalBridges >= 1)
                                          : (cardinalBridges >= 1 || totalBridges >= 2);
                if (doBridge) {
                    bridged[i] = 1u;
                }
            }
        }
    }

    // Optional smoothing pass over newly added voxels to keep seams organic
    if (m_settings.weldSmoothPass) {
        std::vector<uint8_t> smoothed = bridged;
        for (int y = span; y < sy - span; ++y) {
            const float dy = static_cast<float>(y - pad);
            for (int z = span; z < sz - span; ++z) {
                const float dz = static_cast<float>(z - pad);
                for (int x = span; x < sx - span; ++x) {
                    const float dx = static_cast<float>(x - pad);
                    if (dx * dx + dy * dy + dz * dz > R * R) continue;
                    const size_t i = idx3(x, y, z);
                    if (occ[i] != 0u || bridged[i] == 0u) continue;
                    int solid6 = 0;
                    solid6 += bridged[idx3(x + 1, y, z)] != 0u ? 1 : 0;
                    solid6 += bridged[idx3(x - 1, y, z)] != 0u ? 1 : 0;
                    solid6 += bridged[idx3(x, y + 1, z)] != 0u ? 1 : 0;
                    solid6 += bridged[idx3(x, y - 1, z)] != 0u ? 1 : 0;
                    solid6 += bridged[idx3(x, y, z + 1)] != 0u ? 1 : 0;
                    solid6 += bridged[idx3(x, y, z - 1)] != 0u ? 1 : 0;
                    if (solid6 < 2) {
                        smoothed[i] = 0u;
                    }
                }
            }
        }
        bridged.swap(smoothed);
    }

    const bool            useMask = (m_settings.respectMask && mask.enabled);
    const VoxelSelection* optSel  = (!selection.empty()) ? &selection : nullptr;
    const BlockId fallbackBlock   = (activeHotbarBlock != Block::Air &&
                                     registry.get(activeHotbarBlock).renderLayer != BlockRenderLayer::None)
                                        ? activeHotbarBlock
                                        : Block::Stone;

    uint32_t count = 0;
    for (int y = span; y < sy - span; ++y) {
        const int wy = baseOrigin.y + y;
        if (wy < minWorldY || wy > maxWorldY) continue;
        for (int z = span; z < sz - span; ++z) {
            const int wz = baseOrigin.z + z;
            for (int x = span; x < sx - span; ++x) {
                const size_t i = idx3(x, y, z);
                if (occ[i] != 0u || bridged[i] == 0u) continue;

                const glm::ivec3 wp{ baseOrigin.x + x, wy, wz };
                const BlockId    cur = origBlocks[i];
                if (useMask && !mask.matches(wp, cur, -1.0f, -1, registry, world, optSel)) {
                    continue;
                }

                const BlockId inherited = pickMajorityNeighborBlock(origBlocks, occ, sx, sy, sz, x, y, z, fallbackBlock);
                const BlockId target    = palette.isMultiBlockActive()
                                              ? palette.sample(wp, 45.0f, activeHotbarBlock, inherited, registry)
                                              : inherited;
                outEdits.push_back(VoxelBlockEdit{ wp, target });
                ++count;
            }
        }
    }
    return count;
}

uint32_t AdvancedBrushTool::runClutterDab(const glm::ivec3&            center,
                                          bool                         invert,
                                          const World&                 world,
                                          const BlockPalette&          palette,
                                          BlockId                      activeHotbarBlock,
                                          const BlockMask&             mask,
                                          const VoxelSelection&        selection,
                                          const VoxelBuffer&           clipboard,
                                          const BlockRegistry&         registry,
                                          std::vector<VoxelBlockEdit>& outEdits) {
    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float R  = std::clamp(m_settings.radius, 2.0f, 28.0f);
    const int   ri = static_cast<int>(std::ceil(R));

    const bool            useMask = (m_settings.respectMask && mask.enabled);
    const VoxelSelection* optSel  = (!selection.empty()) ? &selection : nullptr;

    // Inverted mode: quickly clear CrossQuad flora inside brush sphere
    if (invert) {
        uint32_t count = 0;
        for (int dy = -ri; dy <= ri; ++dy) {
            const int wy = center.y + dy;
            if (wy < minWorldY || wy > maxWorldY) continue;
            for (int dz = -ri; dz <= ri; ++dz) {
                for (int dx = -ri; dx <= ri; ++dx) {
                    if (static_cast<float>(dx * dx + dy * dy + dz * dz) > R * R) continue;
                    const glm::ivec3 wp{ center.x + dx, wy, center.z + dz };
                    const BlockId    cur = world.getBlock(wp);
                    if (!isClearableClutterBlock(cur, registry)) continue;
                    if (useMask && !mask.matches(wp, cur, -1.0f, -1, registry, world, optSel)) continue;
                    outEdits.push_back(VoxelBlockEdit{ wp, Block::Air });
                    ++count;
                }
            }
        }
        return count;
    }

    const float density    = std::clamp(m_settings.clutterDensity, 0.02f, 0.95f);
    const float maxSlope   = std::clamp(m_settings.clutterMaxSlope, 5.0f, 85.0f);
    const int   minSpacing = std::clamp(m_settings.clutterSpacing, 1, 12);
    const uint32_t dabSeed = static_cast<uint32_t>(m_settings.seed) ^ (m_strokeDabCounter * 2654435761u);
    ++m_strokeDabCounter;

    // Resolve blueprint source when ClutterPreset::BlueprintStamp is active
    const VoxelBuffer* stampSource = nullptr;
    if (m_settings.clutterPreset == ClutterPreset::BlueprintStamp) {
        if (!m_clutterBlueprint.empty()) {
            stampSource = &m_clutterBlueprint;
        } else if (!clipboard.empty()) {
            stampSource = &clipboard;
        }
    }

    std::vector<glm::ivec2> placedXZ;
    placedXZ.reserve(128u);

    auto tooCloseToPlaced = [&](int wx, int wz) noexcept -> bool {
        const int spSq = minSpacing * minSpacing;
        for (const glm::ivec2& p : placedXZ) {
            const int ddx = p.x - wx;
            const int ddz = p.y - wz;
            if (ddx * ddx + ddz * ddz < spSq) return true;
        }
        return false;
    };

    const BlockId fallbackBlock = (activeHotbarBlock != Block::Air &&
                                   registry.get(activeHotbarBlock).renderLayer != BlockRenderLayer::None)
                                      ? activeHotbarBlock
                                      : Block::ShortGrass;

    uint32_t count = 0;
    for (int dz = -ri; dz <= ri; ++dz) {
        for (int dx = -ri; dx <= ri; ++dx) {
            const float dist2D = std::sqrt(static_cast<float>(dx * dx + dz * dz));
            if (dist2D > R) continue;

            const int wx = center.x + dx;
            const int wz = center.z + dz;

            // Smooth radial density falloff toward brush edge
            const float edgeFalloff = std::clamp(1.15f - 0.55f * (dist2D / R), 0.25f, 1.0f);
            const float prob        = density * edgeFalloff;
            if (hashUnit01(wx, center.y, wz, dabSeed) > prob) continue;
            if (tooCloseToPlaced(wx, wz)) continue;

            int surfY = center.y;
            if (!findColumnSurfaceNear(world, registry, wx, wz, center.y, ri + 4, minWorldY, maxWorldY, surfY)) {
                continue;
            }
            if (surfY + 1 > maxWorldY) continue;

            // Reject waterlogged or steep cliff surfaces
            const BlockId groundBlock = world.getBlock({ wx, surfY, wz });
            if (groundBlock == Block::Water || groundBlock == Block::Lava) continue;

            int hPX = surfY, hNX = surfY, hPZ = surfY, hNZ = surfY;
            findColumnSurfaceNear(world, registry, wx + 1, wz, surfY, 6, minWorldY, maxWorldY, hPX);
            findColumnSurfaceNear(world, registry, wx - 1, wz, surfY, 6, minWorldY, maxWorldY, hNX);
            findColumnSurfaceNear(world, registry, wx, wz + 1, surfY, 6, minWorldY, maxWorldY, hPZ);
            findColumnSurfaceNear(world, registry, wx, wz - 1, surfY, 6, minWorldY, maxWorldY, hNZ);

            const glm::vec3 n = glm::normalize(glm::vec3(
                static_cast<float>(hNX - hPX) * 0.5f,
                1.0f,
                static_cast<float>(hNZ - hPZ) * 0.5f));
            const float slopeDeg = BlockMask::slopeDegFromNormal(n);
            if (slopeDeg > maxSlope) continue;

            const glm::ivec3 placePos{ wx, surfY + 1, wz };
            const BlockId    curAbove = world.getBlock(placePos);
            if (curAbove != Block::Air) continue;
            if (useMask && !mask.matches(placePos, curAbove, slopeDeg, 1, registry, world, optSel)) {
                continue;
            }

            // Blueprint stamp scatter (e.g. custom trees or rock formations from blueprints/*.vxstruct)
            if (m_settings.clutterPreset == ClutterPreset::BlueprintStamp && stampSource != nullptr) {
                VoxelBuffer rotated = *stampSource;
                if (m_settings.clutterRandYaw90) {
                    const int turns = static_cast<int>(hash3D(wx, surfY, wz, dabSeed ^ 0x55AA55AAu) & 3u);
                    if (turns > 0) rotated.rotateY90(turns, &registry);
                }
                const glm::ivec3 sz     = rotated.size();
                const glm::ivec3 origin = { wx - sz.x / 2, surfY + 1, wz - sz.z / 2 };
                for (int by = 0; by < sz.y; ++by) {
                    const int wy = origin.y + by;
                    if (wy < minWorldY || wy > maxWorldY) continue;
                    for (int bz = 0; bz < sz.z; ++bz) {
                        for (int bx = 0; bx < sz.x; ++bx) {
                            if (!rotated.isPresent({ bx, by, bz })) continue;
                            const BlockId bid = rotated.getVoxel({ bx, by, bz });
                            if (bid == Block::Air) continue;
                            const glm::ivec3 wp{ origin.x + bx, wy, origin.z + bz };
                            const BlockId    cur = world.getBlock(wp);
                            if (cur == bid) continue;
                            if (useMask && !mask.matches(wp, cur, -1.0f, -1, registry, world, optSel)) continue;
                            outEdits.push_back(VoxelBlockEdit{ wp, bid });
                            ++count;
                        }
                    }
                }
                placedXZ.push_back({ wx, wz });
                continue;
            }

            const float rPick = hashUnit01(wx, surfY, wz, dabSeed ^ 0x9E3779B9u);
            BlockId chosen    = Block::ShortGrass;

            switch (m_settings.clutterPreset) {
                case ClutterPreset::MeadowFlora: {
                    if (rPick < 0.62f)      chosen = Block::ShortGrass;
                    else if (rPick < 0.74f) chosen = Block::Poppy;
                    else if (rPick < 0.86f) chosen = Block::Dandelion;
                    else if (rPick < 0.93f) chosen = Block::BlueOrchid;
                    else                    chosen = Block::OxeyeDaisy;
                    break;
                }
                case ClutterPreset::ForestFloor: {
                    if (rPick < 0.46f)      chosen = Block::ShortGrass;
                    else if (rPick < 0.66f) chosen = Block::OakLeaves;
                    else if (rPick < 0.78f) chosen = Block::MossBlock;
                    else if (rPick < 0.86f) chosen = Block::Cobblestone;
                    else if (rPick < 0.93f) chosen = Block::Poppy;
                    else                    chosen = Block::Dandelion;
                    break;
                }
                case ClutterPreset::RockyDebris: {
                    if (rPick < 0.36f)      chosen = Block::Cobblestone;
                    else if (rPick < 0.60f) chosen = Block::Andesite;
                    else if (rPick < 0.78f) chosen = Block::Tuff;
                    else if (rPick < 0.92f) chosen = Block::Gravel;
                    else                    chosen = Block::CobbledDeepslate;
                    break;
                }
                case ClutterPreset::ActivePalette:
                case ClutterPreset::BlueprintStamp: {
                    chosen = palette.sample(placePos, slopeDeg, activeHotbarBlock, fallbackBlock, registry);
                    break;
                }
            }

            if (chosen != Block::Air) {
                outEdits.push_back(VoxelBlockEdit{ placePos, chosen });
                ++count;
                placedXZ.push_back({ wx, wz });
            }
        }
    }

    return count;
}

uint32_t AdvancedBrushTool::applyDabAt(const glm::ivec3&     center,
                                       bool                  invert,
                                       World&                world,
                                       const BlockPalette&   palette,
                                       BlockId               activeHotbarBlock,
                                       const BlockMask&      mask,
                                       const VoxelSelection& selection,
                                       const VoxelBuffer&    clipboard,
                                       const BlockRegistry&  registry,
                                       EditHistory&          history,
                                       bool                  insideActiveStroke,
                                       const SymmetryState*  optSymmetry) {
    std::vector<VoxelBlockEdit> edits;
    edits.reserve(2048u);

    switch (m_settings.mode) {
        case AdvancedBrushMode::Rock:
            runRockDab(center, invert, world, palette, activeHotbarBlock, mask, selection, registry, edits);
            break;
        case AdvancedBrushMode::Erode:
            runErodeDab(center, invert, world, palette, activeHotbarBlock, mask, selection, registry, edits);
            break;
        case AdvancedBrushMode::Weld:
            runWeldDab(center, invert, world, palette, activeHotbarBlock, mask, selection, registry, edits);
            break;
        case AdvancedBrushMode::Clutter:
            runClutterDab(center, invert, world, palette, activeHotbarBlock, mask, selection, clipboard, registry, edits);
            break;
    }

    if (edits.empty()) return 0;

    std::vector<VoxelBlockUndoEntry> undoEntries;
    const uint32_t modified = SymmetryState::applyEditsOptional(optSymmetry, world, edits, &undoEntries, &registry);
    if (modified > 0 && !undoEntries.empty()) {
        if (insideActiveStroke) {
            history.recordEdits(undoEntries);
        } else {
            const std::string label = std::string(modeName(m_settings.mode)) + (invert ? " (Invert)" : " Brush");
            history.pushEdits(label, undoEntries);
        }
    }
    m_lastStrokeModified += modified;
    return modified;
}

void AdvancedBrushTool::onUpdate(const EditorFrameInput& input, EditorContext& ctx) {
    m_lastHoverHit = input.hoverHit;
    m_strokeCooldown = std::max(0.0f, m_strokeCooldown - input.dt);

    if (!input.lmbDown) {
        if (m_strokeActive) {
            ctx.history.commitTransaction();
            m_strokeActive = false;
        }
        return;
    }

    if (!m_strokeActive) {
        if (!input.allowStartAction || !input.hoverHit.hit) return;
        const std::string label = std::string(modeName(m_settings.mode)) + (input.shiftDown ? " (Invert)" : " Brush");
        ctx.history.beginTransaction(label);
        m_strokeActive       = true;
        m_lastStrokeModified = 0;
        m_strokeCooldown     = 0.0f;
    }

    if (!input.hoverHit.hit || m_strokeCooldown > 0.0f) return;

    const glm::ivec3 dabCenter =
        (m_settings.mode == AdvancedBrushMode::Rock && !input.shiftDown)
            ? (input.hoverHit.blockPos + input.hoverHit.faceNormal)
            : input.hoverHit.blockPos;

    applyDabAt(dabCenter,
               input.shiftDown,
               ctx.world,
               ctx.palette,
               input.activeHotbarBlock,
               ctx.mask,
               ctx.selection,
               ctx.clipboard,
               ctx.registry,
               ctx.history,
               true,
               &ctx.symmetry);

    m_strokeCooldown = (m_settings.mode == AdvancedBrushMode::Clutter) ? 0.11f : 0.065f;
}

void AdvancedBrushTool::appendPreviewLines(const World& /*world*/, DebugLineBatch& outLines) const {
    if (!m_lastHoverHit.hit) return;

    const glm::vec3 center = glm::vec3(m_lastHoverHit.blockPos) + glm::vec3(0.5f);
    const float     R      = std::clamp(m_settings.radius, 2.0f, 28.0f);

    glm::vec4 col{ 0.96f, 0.62f, 0.24f, 0.92f };
    if (m_settings.mode == AdvancedBrushMode::Erode)   col = { 0.88f, 0.56f, 0.28f, 0.92f };
    if (m_settings.mode == AdvancedBrushMode::Weld)    col = { 0.35f, 0.88f, 1.00f, 0.92f };
    if (m_settings.mode == AdvancedBrushMode::Clutter) col = { 0.34f, 0.94f, 0.42f, 0.92f };

    constexpr int kSegs = 40;
    const float   twoPi = 6.28318530718f;

    auto drawCircle = [&](const glm::vec3& uAxis, const glm::vec3& vAxis, float rx, float ry, const glm::vec4& c) {
        glm::vec3 prev = center + uAxis * rx;
        for (int i = 1; i <= kSegs; ++i) {
            const float     a = twoPi * static_cast<float>(i) / static_cast<float>(kSegs);
            const glm::vec3 p = center + uAxis * (std::cos(a) * rx) + vAxis * (std::sin(a) * ry);
            outLines.addLine(prev, p, c);
            prev = p;
        }
    };

    // Horizontal XZ brush ring
    drawCircle({ 1, 0, 0 }, { 0, 0, 1 }, R, R, col);

    if (m_settings.mode != AdvancedBrushMode::Clutter) {
        const float ry = (m_settings.mode == AdvancedBrushMode::Rock)
                             ? (R * std::clamp(m_settings.verticalStretch, 0.35f, 2.50f))
                             : R;
        const glm::vec4 faintCol{ col.r, col.g, col.b, 0.48f };
        drawCircle({ 1, 0, 0 }, { 0, 1, 0 }, R, ry, faintCol);
        drawCircle({ 0, 0, 1 }, { 0, 1, 0 }, R, ry, faintCol);
    }

    // Center voxel box
    const glm::vec3 b = glm::vec3(m_lastHoverHit.blockPos);
    outLines.addBox(b - glm::vec3(0.01f), b + glm::vec3(1.01f), { 1.0f, 1.0f, 1.0f, 0.85f });
}

} // namespace voxel
