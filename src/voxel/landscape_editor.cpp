#include "voxel/landscape_editor.h"
#include "voxel/editor/symmetry.h"

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace voxel {

namespace {

BlockId inferSubsurfaceBlock(BlockId surfaceBlock) noexcept {
    switch (surfaceBlock) {
        case Block::Grass:
        case Block::Podzol:
        case Block::MossBlock:
        case Block::Dirt:
            return Block::Dirt;
        case Block::Sand:
            return Block::Sandstone;
        case Block::RedSand:
            return Block::RedSand;
        case Block::Snow:
            return Block::Dirt;
        case Block::Gravel:
            return Block::Gravel;
        case Block::Clay:
            return Block::Clay;
        case Block::Mud:
            return Block::Mud;
        default:
            return surfaceBlock;
    }
}

void getWorldYBounds(const World& world, int& outMinY, int& outMaxY) noexcept {
    if (world.isDemoMode()) {
        outMinY = 0;
        outMaxY = CHUNK_SIZE - 1;
    } else {
        const auto& p = world.generator().params();
        outMinY = p.minChunkY * CHUNK_SIZE;
        outMaxY = (p.maxChunkY + 1) * CHUNK_SIZE - 1;
    }
}

void buildOrthonormalBasis(const glm::vec3& normal, glm::vec3& outT, glm::vec3& outB) noexcept {
    const glm::vec3 n = (glm::dot(normal, normal) > 1e-6f) ? glm::normalize(normal) : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 ref = (std::abs(n.y) < 0.95f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    outT = glm::normalize(glm::cross(ref, n));
    outB = glm::normalize(glm::cross(n, outT));
}

// Helper to pick the most frequent solid neighbor material around (gx, gy, gz) in a cached block grid
BlockId findLocalMaterial(const std::vector<BlockId>& blockGrid,
                          const std::vector<uint8_t>& solidGrid,
                          int                         dim,
                          int                         gx,
                          int                         gy,
                          int                         gz,
                          BlockId                     fallback) noexcept {
    static constexpr int kDirs[6][3] = {
        { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }
    };
    BlockId cands[6]{};
    int     counts[6]{};
    int     numCands = 0;

    for (const auto& d : kDirs) {
        const int nx = gx + d[0];
        const int ny = gy + d[1];
        const int nz = gz + d[2];
        if (nx < 0 || ny < 0 || nz < 0 || nx >= dim || ny >= dim || nz >= dim) continue;
        const size_t idx = static_cast<size_t>((ny * dim + nz) * dim + nx);
        if (!solidGrid[idx]) continue;
        const BlockId bid = blockGrid[idx];
        int found = -1;
        for (int k = 0; k < numCands; ++k) {
            if (cands[k] == bid) {
                found = k;
                break;
            }
        }
        if (found >= 0) {
            counts[found]++;
        } else if (numCands < 6) {
            cands[numCands]  = bid;
            counts[numCands] = 1;
            numCands++;
        }
    }

    if (numCands == 0) return fallback;
    int best = 0;
    for (int k = 1; k < numCands; ++k) {
        if (counts[k] > counts[best]) best = k;
    }
    return cands[best];
}

// Fast 3x3x3 local surface slope estimation directly on the cached solid grid (0=flat, 90=cliff, 180=ceiling)
float computeGridSlopeDeg(const std::vector<uint8_t>& solidGrid,
                          int                         dim,
                          int                         gx,
                          int                         gy,
                          int                         gz) noexcept {
    glm::vec3 accum(0.0f);
    for (int dy = -1; dy <= 1; ++dy) {
        const int ny = gy + dy;
        if (ny < 0 || ny >= dim) continue;
        for (int dz = -1; dz <= 1; ++dz) {
            const int nz = gz + dz;
            if (nz < 0 || nz >= dim) continue;
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                const int nx = gx + dx;
                if (nx < 0 || nx >= dim) continue;
                const bool  solid = (solidGrid[static_cast<size_t>((ny * dim + nz) * dim + nx)] != 0u);
                const float sign  = solid ? -1.0f : 1.0f;
                const float d2    = static_cast<float>(dx * dx + dy * dy + dz * dz);
                accum += glm::vec3(static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz)) * (sign / d2);
            }
        }
    }
    return BlockMask::slopeDegFromNormal(accum);
}

// 2.5D terrain column slope estimation via central finite difference
float computeColumnSlopeDeg(int wx, int wz, int surfY, const World& world) {
    const auto hPx = world.findSurfaceY(wx + 1, wz, surfY, 12, true);
    const auto hNx = world.findSurfaceY(wx - 1, wz, surfY, 12, true);
    const auto hPz = world.findSurfaceY(wx, wz + 1, surfY, 12, true);
    const auto hNz = world.findSurfaceY(wx, wz - 1, surfY, 12, true);
    const float dhdx = 0.5f * static_cast<float>((hPx ? *hPx : surfY) - (hNx ? *hNx : surfY));
    const float dhdz = 0.5f * static_cast<float>((hPz ? *hPz : surfY) - (hNz ? *hNz : surfY));
    return glm::degrees(std::atan(std::hypot(dhdx, dhdz)));
}

inline bool passesMask(const BlockMask*      mask,
                       const glm::ivec3&     pos,
                       BlockId               curId,
                       float                 slopeDeg,
                       int                   exposedFlag,
                       const BlockRegistry&  registry,
                       const World&          world,
                       const VoxelSelection* selection = nullptr) {
    if (!mask || !mask->enabled) return true;
    return mask->matches(pos, curId, slopeDeg, exposedFlag, registry, world, selection);
}

inline BlockId sampleBrushMaterial(const BlockPalette*  palette,
                                   const glm::ivec3&    pos,
                                   float                slopeDeg,
                                   BlockId              activeBlock,
                                   BlockId              fallbackBlock,
                                   const BlockRegistry& registry) {
    if (palette) {
        return palette->sample(pos, slopeDeg, activeBlock, fallbackBlock, registry);
    }
    return (activeBlock != Block::Air && registry.get(activeBlock).isSolid) ? activeBlock : fallbackBlock;
}

} // namespace

float LandscapeEditor::evalFalloff(float normalizedDist, float falloff, LandscapeFalloffShape shape) noexcept {
    if (normalizedDist >= 1.0f) return 0.0f;
    if (normalizedDist <= 0.0f) return 1.0f;

    const float clampedFalloff = std::clamp(falloff, 0.0f, 1.0f);
    const float rInner         = 1.0f - clampedFalloff;
    if (normalizedDist <= rInner) {
        return 1.0f;
    }

    const float denom = std::max(1e-4f, 1.0f - rInner);
    const float t     = std::clamp((normalizedDist - rInner) / denom, 0.0f, 1.0f);

    switch (shape) {
        case LandscapeFalloffShape::Smoothstep:
            return 1.0f - t * t * (3.0f - 2.0f * t);
        case LandscapeFalloffShape::Linear:
            return 1.0f - t;
        case LandscapeFalloffShape::Spherical:
            return std::sqrt(std::max(0.0f, 1.0f - t * t));
        case LandscapeFalloffShape::Tip: {
            const float inv = 1.0f - t;
            return inv * inv;
        }
    }
    return 1.0f - t;
}

const char* LandscapeEditor::toolName(LandscapeTool tool) noexcept {
    switch (tool) {
        case LandscapeTool::Sculpt:  return "Sculpt";
        case LandscapeTool::Smooth:  return "Smooth";
        case LandscapeTool::Flatten: return "Flatten";
        case LandscapeTool::Paint:   return "Paint";
        case LandscapeTool::Sphere:  return "Sphere 3D";
    }
    return "Sculpt";
}

const char* LandscapeEditor::spaceModeName(BrushSpaceMode mode) noexcept {
    switch (mode) {
        case BrushSpaceMode::Surface3D:   return "3D";
        case BrushSpaceMode::Heightmap2D: return "2.5D";
    }
    return "3D";
}

const char* LandscapeEditor::falloffShapeName(LandscapeFalloffShape shape) noexcept {
    switch (shape) {
        case LandscapeFalloffShape::Smoothstep: return "Smoothstep";
        case LandscapeFalloffShape::Linear:     return "Linear";
        case LandscapeFalloffShape::Spherical:  return "Spherical";
        case LandscapeFalloffShape::Tip:        return "Tip (Peak)";
    }
    return "Smoothstep";
}

void LandscapeEditor::adjustRadius(float delta) noexcept {
    m_settings.radius = std::clamp(m_settings.radius + delta, 1.0f, 28.0f);
}

void LandscapeEditor::reset() {
    m_lastHit                = {};
    m_hoverNormal            = { 0.0f, 1.0f, 0.0f };
    m_hasFlattenPlane        = false;
    m_lastShiftDown          = false;
    m_strokeActive           = false;
    m_altPickConsumed        = false;
    m_hasLastStampPos        = false;
    m_stampCooldownSec       = 0.0f;
    m_activeStrokeVoxelCount = 0;
    m_strokeColumns.clear();
    m_strokeDensity.clear();
    m_editScratch.clear();
    m_undoScratch.clear();
}

void LandscapeEditor::finishStroke(EditHistory& history) {
    if (!m_strokeActive) return;

    m_strokeActive = false;
    m_strokeColumns.clear();
    m_strokeDensity.clear();
    m_hasLastStampPos  = false;
    m_stampCooldownSec = 0.0f;

    if (history.hasActiveTransaction()) {
        if (history.commitTransaction()) {
            m_lastStrokeVoxelCount = m_activeStrokeVoxelCount;
        }
    }
    m_activeStrokeVoxelCount = 0;
}

glm::vec3 LandscapeEditor::estimateSurfaceNormal(const glm::ivec3&    center,
                                                 const glm::ivec3&    fallbackFaceNormal,
                                                 float                brushRadius,
                                                 const BlockRegistry& registry,
                                                 const World&         world) {
    const int sampleR   = std::clamp(static_cast<int>(std::round(brushRadius * 0.40f)), 2, 4);
    const int sampleRSq = sampleR * sampleR;

    glm::vec3 accum(0.0f);
    for (int dy = -sampleR; dy <= sampleR; ++dy) {
        for (int dz = -sampleR; dz <= sampleR; ++dz) {
            for (int dx = -sampleR; dx <= sampleR; ++dx) {
                const int d2 = dx * dx + dy * dy + dz * dz;
                if (d2 == 0 || d2 > sampleRSq) continue;
                const BlockId id    = world.getBlock(center + glm::ivec3(dx, dy, dz));
                const bool    solid = (id != Block::Air && registry.get(id).isSolid);
                const float   w     = 1.0f / (1.0f + static_cast<float>(d2));
                const float   sign  = solid ? -1.0f : 1.0f; // Air side = outward normal direction
                accum += glm::vec3(static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz)) * (sign * w);
            }
        }
    }

    const float lenSq = glm::dot(accum, accum);
    if (lenSq > 1e-4f) {
        return accum / std::sqrt(lenSq);
    }
    const glm::vec3 fb(fallbackFaceNormal);
    if (glm::dot(fb, fb) > 1e-4f) {
        return glm::normalize(fb);
    }
    return { 0.0f, 1.0f, 0.0f };
}

LandscapeEditor::ColumnHeightState& LandscapeEditor::ensureColumnState(int                  wx,
                                                                       int                  wz,
                                                                       int                  hintY,
                                                                       BlockId              overrideCapBlock,
                                                                       const BlockRegistry& registry,
                                                                       const World&         world) {
    const int64_t key = packColumnKey(wx, wz);
    auto it = m_strokeColumns.find(key);
    if (it != m_strokeColumns.end()) {
        return it->second;
    }

    ColumnHeightState st{};
    const auto foundY = world.findSurfaceY(wx, wz, hintY, 48, true);
    if (foundY.has_value()) {
        st.valid       = true;
        st.baseIntY    = *foundY;
        st.currentIntY = *foundY;
        st.floatHeight = static_cast<float>(*foundY);

        const BlockId topId = world.getBlock({ wx, *foundY, wz });
        if (overrideCapBlock != Block::Air && registry.get(overrideCapBlock).isSolid) {
            st.surfaceBlock = overrideCapBlock;
            st.subBlock     = inferSubsurfaceBlock(overrideCapBlock);
        } else if (topId != Block::Air && registry.get(topId).isSolid) {
            st.surfaceBlock = topId;
            st.subBlock     = inferSubsurfaceBlock(topId);
        } else {
            st.surfaceBlock = Block::Grass;
            st.subBlock     = Block::Dirt;
        }
    }

    auto [inserted, _] = m_strokeColumns.emplace(key, st);
    return inserted->second;
}

void LandscapeEditor::appendColumnHeightDelta(int                          wx,
                                              int                          wz,
                                              ColumnHeightState&           col,
                                              int                          targetIntY,
                                              int                          minWorldY,
                                              int                          maxWorldY,
                                              float                        columnSlopeDeg,
                                              BlockId                      activeBlock,
                                              const BlockRegistry&         registry,
                                              const World&                 world,
                                              const BlockMask*             mask,
                                              const BlockPalette*          palette,
                                              std::vector<VoxelBlockEdit>& outEdits) {
    if (!col.valid) return;
    targetIntY = std::clamp(targetIntY, minWorldY + 1, maxWorldY);
    if (targetIntY == col.currentIntY) return;

    const bool usePaletteCap = (palette && palette->isMultiBlockActive()) || m_settings.sculptUseHotbarBlock;
    auto pushIfMasked = [&](int wy, BlockId newId, int exposedFlag) {
        const glm::ivec3 wp{ wx, wy, wz };
        if (mask && mask->enabled) {
            const BlockId cur = world.getBlock(wp);
            if (!mask->matches(wp, cur, columnSlopeDeg, exposedFlag, registry, world, m_activeSelection)) {
                return;
            }
        }
        outEdits.push_back(VoxelBlockEdit{ wp, newId });
    };

    if (targetIntY > col.currentIntY) {
        pushIfMasked(col.currentIntY, col.subBlock, 1);
        for (int y = col.currentIntY + 1; y < targetIntY; ++y) {
            const int     depthFromTop = targetIntY - y;
            const BlockId fill         = (depthFromTop >= 4 && col.subBlock == Block::Dirt) ? Block::Stone : col.subBlock;
            pushIfMasked(y, fill, 1);
        }
        const BlockId capBlock = usePaletteCap
            ? sampleBrushMaterial(palette, { wx, targetIntY, wz }, columnSlopeDeg, activeBlock, col.surfaceBlock, registry)
            : col.surfaceBlock;
        pushIfMasked(targetIntY, capBlock, 1);
    } else {
        for (int y = targetIntY + 1; y <= col.currentIntY; ++y) {
            pushIfMasked(y, Block::Air, 1);
        }
        const BlockId capBlock = usePaletteCap
            ? sampleBrushMaterial(palette, { wx, targetIntY, wz }, columnSlopeDeg, activeBlock, col.surfaceBlock, registry)
            : col.surfaceBlock;
        pushIfMasked(targetIntY, capBlock, 1);
    }

    col.currentIntY = targetIntY;
}

void LandscapeEditor::commitBatch(World& world, EditHistory& history) {
    if (m_editScratch.empty()) return;

    m_undoScratch.clear();
    const uint32_t modified = SymmetryState::applyEditsOptional(
        m_activeSymmetry, world, m_editScratch, &m_undoScratch, m_activeRegistry);
    if (modified > 0) {
        history.recordEdits(m_undoScratch);
        m_activeStrokeVoxelCount += modified;
    }
    m_editScratch.clear();
}

// -----------------------------------------------------------------------------
// 2.5D Heightmap Tools (Unreal Landscape style)
// -----------------------------------------------------------------------------

void LandscapeEditor::applySculpt2D(float                dt,
                                    const glm::ivec3&    center,
                                    bool                 invert,
                                    BlockId              activeBlock,
                                    const BlockRegistry& registry,
                                    World&               world,
                                    EditHistory&         history,
                                    const BlockMask*     mask,
                                    const BlockPalette*  palette) {
    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float   radius    = std::clamp(m_settings.radius, 1.0f, 28.0f);
    const int     iRadius   = static_cast<int>(std::ceil(radius));
    const float   dir       = invert ? -1.0f : 1.0f;
    const float   rate      = 18.0f * m_settings.strength * dt;
    const BlockId capOvr    = m_settings.sculptUseHotbarBlock ? activeBlock : Block::Air;
    const bool    needSlope = (mask && mask->enabled && mask->enableSlopeRange) ||
                              (palette && palette->mode == PaletteSampleMode::SlopeGradient);

    m_editScratch.clear();
    for (int dz = -iRadius; dz <= iRadius; ++dz) {
        for (int dx = -iRadius; dx <= iRadius; ++dx) {
            const float dist = std::sqrt(static_cast<float>(dx * dx + dz * dz));
            if (dist > radius) continue;

            const float w = evalFalloff(dist / radius, m_settings.falloff, m_settings.falloffShape);
            if (w <= 1e-4f) continue;

            const int wx = center.x + dx;
            const int wz = center.z + dz;
            ColumnHeightState& col = ensureColumnState(wx, wz, center.y, capOvr, registry, world);
            if (!col.valid) continue;

            const float colSlope = needSlope ? computeColumnSlopeDeg(wx, wz, col.currentIntY, world) : 0.0f;
            col.floatHeight = std::clamp(col.floatHeight + dir * rate * w,
                                         static_cast<float>(minWorldY + 1),
                                         static_cast<float>(maxWorldY));
            const int targetIntY = static_cast<int>(std::lround(col.floatHeight));
            appendColumnHeightDelta(wx, wz, col, targetIntY, minWorldY, maxWorldY,
                                    colSlope, activeBlock, registry, world, mask, palette, m_editScratch);
        }
    }

    commitBatch(world, history);
}

void LandscapeEditor::applySmooth2D(float                dt,
                                    const glm::ivec3&    center,
                                    const BlockRegistry& registry,
                                    World&               world,
                                    EditHistory&         history,
                                    const BlockMask*     mask) {
    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float radius    = std::clamp(m_settings.radius, 1.0f, 28.0f);
    const int   iRadius   = static_cast<int>(std::ceil(radius));
    const int   kernelR   = (radius >= 8.0f) ? 2 : 1;
    const float blendMax  = std::clamp(m_settings.strength * 7.0f * dt, 0.0f, 0.85f);
    const bool  needSlope = (mask && mask->enabled && mask->enableSlopeRange);

    for (int dz = -iRadius - kernelR; dz <= iRadius + kernelR; ++dz) {
        for (int dx = -iRadius - kernelR; dx <= iRadius + kernelR; ++dx) {
            if (dx * dx + dz * dz > (iRadius + kernelR) * (iRadius + kernelR)) continue;
            ensureColumnState(center.x + dx, center.z + dz, center.y, Block::Air, registry, world);
        }
    }

    struct PendingHeight {
        int   wx;
        int   wz;
        float nextHeight;
    };
    std::vector<PendingHeight> nextHeights;
    nextHeights.reserve(static_cast<size_t>((2 * iRadius + 1) * (2 * iRadius + 1)));

    for (int dz = -iRadius; dz <= iRadius; ++dz) {
        for (int dx = -iRadius; dx <= iRadius; ++dx) {
            const float dist = std::sqrt(static_cast<float>(dx * dx + dz * dz));
            if (dist > radius) continue;

            const float w = evalFalloff(dist / radius, m_settings.falloff, m_settings.falloffShape);
            if (w <= 1e-4f) continue;

            const int wx = center.x + dx;
            const int wz = center.z + dz;
            auto it = m_strokeColumns.find(packColumnKey(wx, wz));
            if (it == m_strokeColumns.end() || !it->second.valid) continue;

            float sumH = 0.0f;
            float sumW = 0.0f;
            for (int kz = -kernelR; kz <= kernelR; ++kz) {
                for (int kx = -kernelR; kx <= kernelR; ++kx) {
                    auto nbIt = m_strokeColumns.find(packColumnKey(wx + kx, wz + kz));
                    if (nbIt == m_strokeColumns.end() || !nbIt->second.valid) continue;
                    const float gw = 1.0f / (1.0f + 0.5f * static_cast<float>(kx * kx + kz * kz));
                    sumH += nbIt->second.floatHeight * gw;
                    sumW += gw;
                }
            }
            if (sumW <= 1e-4f) continue;

            const float avgH  = sumH / sumW;
            const float alpha = std::clamp(blendMax * w, 0.0f, 0.85f);
            const float nextH = it->second.floatHeight + (avgH - it->second.floatHeight) * alpha;
            nextHeights.push_back(PendingHeight{ wx, wz, nextH });
        }
    }

    m_editScratch.clear();
    for (const auto& p : nextHeights) {
        auto it = m_strokeColumns.find(packColumnKey(p.wx, p.wz));
        if (it == m_strokeColumns.end() || !it->second.valid) continue;
        const float colSlope = needSlope ? computeColumnSlopeDeg(p.wx, p.wz, it->second.currentIntY, world) : 0.0f;
        it->second.floatHeight = p.nextHeight;
        const int targetIntY   = static_cast<int>(std::lround(p.nextHeight));
        appendColumnHeightDelta(p.wx, p.wz, it->second, targetIntY, minWorldY, maxWorldY,
                                colSlope, Block::Air, registry, world, mask, nullptr, m_editScratch);
    }

    commitBatch(world, history);
}

void LandscapeEditor::applyFlatten2D(float                dt,
                                     const glm::ivec3&    center,
                                     bool                 shaveOnly,
                                     const BlockRegistry& registry,
                                     World&               world,
                                     EditHistory&         history,
                                     const BlockMask*     mask) {
    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float radius    = std::clamp(m_settings.radius, 1.0f, 28.0f);
    const int   iRadius   = static_cast<int>(std::ceil(radius));
    const float targetYf  = static_cast<float>(std::clamp(m_settings.flattenTargetY, minWorldY + 1, maxWorldY));
    const float maxStep   = 22.0f * m_settings.strength * dt;
    const bool  needSlope = (mask && mask->enabled && mask->enableSlopeRange);

    m_editScratch.clear();
    for (int dz = -iRadius; dz <= iRadius; ++dz) {
        for (int dx = -iRadius; dx <= iRadius; ++dx) {
            const float dist = std::sqrt(static_cast<float>(dx * dx + dz * dz));
            if (dist > radius) continue;

            const float w = evalFalloff(dist / radius, m_settings.falloff, m_settings.falloffShape);
            if (w <= 1e-4f) continue;

            const int wx = center.x + dx;
            const int wz = center.z + dz;
            ColumnHeightState& col = ensureColumnState(wx, wz, center.y, Block::Air, registry, world);
            if (!col.valid) continue;

            const float diff = targetYf - col.floatHeight;
            if (shaveOnly && diff > 0.0f) {
                continue;
            }

            const float colSlope = needSlope ? computeColumnSlopeDeg(wx, wz, col.currentIntY, world) : 0.0f;
            const float step = maxStep * w;
            if (std::abs(diff) <= step) {
                col.floatHeight = targetYf;
            } else {
                col.floatHeight += (diff > 0.0f ? step : -step);
            }

            const int targetIntY = static_cast<int>(std::lround(col.floatHeight));
            appendColumnHeightDelta(wx, wz, col, targetIntY, minWorldY, maxWorldY,
                                    colSlope, Block::Air, registry, world, mask, nullptr, m_editScratch);
        }
    }

    commitBatch(world, history);
}

void LandscapeEditor::applyPaint2D(const glm::ivec3&    center,
                                   BlockId              paintBlock,
                                   const BlockRegistry& registry,
                                   World&               world,
                                   EditHistory&         history,
                                   const BlockMask*     mask,
                                   const BlockPalette*  palette) {
    if (paintBlock == Block::Air || !registry.get(paintBlock).isSolid) {
        paintBlock = Block::Grass;
    }

    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float radius    = std::clamp(m_settings.radius, 1.0f, 28.0f);
    const int   iRadius   = static_cast<int>(std::ceil(radius));
    const int   depth     = std::clamp(m_settings.paintDepth, 1, 5);
    const bool  needSlope = (mask && mask->enabled && mask->enableSlopeRange) ||
                            (palette && palette->mode == PaletteSampleMode::SlopeGradient);

    m_editScratch.clear();
    for (int dz = -iRadius; dz <= iRadius; ++dz) {
        for (int dx = -iRadius; dx <= iRadius; ++dx) {
            const float dist = std::sqrt(static_cast<float>(dx * dx + dz * dz));
            if (dist > radius) continue;

            const float w = evalFalloff(dist / radius, m_settings.falloff, m_settings.falloffShape);
            const uint32_t h = static_cast<uint32_t>((center.x + dx) * 73856093 ^ (center.z + dz) * 19349663);
            const float dither = static_cast<float>(h & 0xFFu) / 255.0f;
            if (w < 0.12f || (w < 0.99f && dither > w * std::clamp(m_settings.strength * 1.6f, 0.25f, 1.0f))) {
                continue;
            }

            const int wx = center.x + dx;
            const int wz = center.z + dz;
            const auto surf = world.findSurfaceY(wx, wz, center.y, 48, true);
            if (!surf.has_value()) continue;

            const float colSlope = needSlope ? computeColumnSlopeDeg(wx, wz, *surf, world) : 0.0f;
            for (int d = 0; d < depth; ++d) {
                const int wy = *surf - d;
                if (wy < minWorldY) break;
                const glm::ivec3 p{ wx, wy, wz };
                const BlockId cur = world.getBlock(p);
                if (cur == Block::Air || !registry.get(cur).isSolid) continue;
                if (!passesMask(mask, p, cur, colSlope, (d == 0) ? 1 : -1, registry, world, m_activeSelection)) {
                    continue;
                }
                const BlockId mat = sampleBrushMaterial(palette, p, colSlope, paintBlock, Block::Grass, registry);
                if (cur != mat) {
                    m_editScratch.push_back(VoxelBlockEdit{ p, mat });
                }
            }
        }
    }

    commitBatch(world, history);
}

// -----------------------------------------------------------------------------
// 3D Surface-Normal Tools (Blender Sculpt Mode style — arbitrary 3D orientation!)
// -----------------------------------------------------------------------------

void LandscapeEditor::applySculpt3D(float                dt,
                                    const glm::ivec3&    center,
                                    const glm::vec3&     normal,
                                    bool                 carve,
                                    BlockId              activeBlock,
                                    const BlockRegistry& registry,
                                    World&               world,
                                    EditHistory&         history,
                                    const BlockMask*     mask,
                                    const BlockPalette*  palette) {
    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    // Cap 3D volumetric sampling radius at 18 blocks for smooth 60+ FPS even on large strokes
    const float radius  = std::clamp(m_settings.radius, 1.0f, 18.0f);
    const int   iRadius = static_cast<int>(std::ceil(radius));
    const int   pad     = iRadius + 1;
    const int   dim     = pad * 2 + 1;
    const size_t gridN  = static_cast<size_t>(dim) * dim * dim;

    m_solidGridScratch.assign(gridN, 0u);
    m_blockGridScratch.assign(gridN, Block::Air);

    const glm::ivec3 origin = center - glm::ivec3(pad);
    for (int gy = 0; gy < dim; ++gy) {
        const int wy = origin.y + gy;
        if (wy < minWorldY || wy > maxWorldY) continue;
        for (int gz = 0; gz < dim; ++gz) {
            const int wz = origin.z + gz;
            const size_t rowBase = static_cast<size_t>((gy * dim + gz) * dim);
            for (int gx = 0; gx < dim; ++gx) {
                const BlockId id = world.getBlock({ origin.x + gx, wy, wz });
                m_blockGridScratch[rowBase + gx] = id;
                m_solidGridScratch[rowBase + gx] = (id != Block::Air && registry.get(id).isSolid) ? 1u : 0u;
            }
        }
    }

    const BlockId fillFallback = (m_settings.sculptUseHotbarBlock && activeBlock != Block::Air &&
                                  registry.get(activeBlock).isSolid)
        ? activeBlock
        : m_strokeSampledBlock;
    const bool  usePalette = (palette && palette->isMultiBlockActive()) || m_settings.sculptUseHotbarBlock;
    const bool  needSlope  = (mask && mask->enabled && mask->enableSlopeRange) ||
                             (palette && palette->mode == PaletteSampleMode::SlopeGradient);
    const float rate = 9.0f * m_settings.strength * dt;

    auto gridIdx = [&](int gx, int gy, int gz) -> size_t {
        return static_cast<size_t>((gy * dim + gz) * dim + gx);
    };

    m_editScratch.clear();
    for (int dy = -iRadius; dy <= iRadius; ++dy) {
        const int wy = center.y + dy;
        if (wy < minWorldY + 1 || wy > maxWorldY) continue;
        const int gy = dy + pad;
        for (int dz = -iRadius; dz <= iRadius; ++dz) {
            const int gz = dz + pad;
            for (int dx = -iRadius; dx <= iRadius; ++dx) {
                const float dist = std::sqrt(static_cast<float>(dx * dx + dy * dy + dz * dz));
                if (dist > radius) continue;

                const float w = evalFalloff(dist / radius, m_settings.falloff, m_settings.falloffShape);
                if (w <= 1e-4f) continue;

                const int gx = dx + pad;
                const size_t idx = gridIdx(gx, gy, gz);
                const bool isSolid = (m_solidGridScratch[idx] != 0u);

                // Restrict 3D Sculpt to the active surface frontier (6-connected boundary)
                // biased toward the brush surface normal hemisphere so thin walls don't erupt on their back face.
                if (!carve) {
                    if (isSolid) continue;
                    const bool hasSolidNb =
                        m_solidGridScratch[gridIdx(gx + 1, gy, gz)] ||
                        m_solidGridScratch[gridIdx(gx - 1, gy, gz)] ||
                        m_solidGridScratch[gridIdx(gx, gy + 1, gz)] ||
                        m_solidGridScratch[gridIdx(gx, gy - 1, gz)] ||
                        m_solidGridScratch[gridIdx(gx, gy, gz + 1)] ||
                        m_solidGridScratch[gridIdx(gx, gy, gz - 1)];
                    if (!hasSolidNb) continue;

                    // Directional bias along outward normal: keep growth on the front side of the hit surface
                    const float nProj = glm::dot(glm::vec3(static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz)), normal);
                    if (nProj < -radius * 0.45f) continue;

                    const glm::ivec3 wp{ center.x + dx, wy, center.z + dz };
                    const float localSlope = needSlope ? computeGridSlopeDeg(m_solidGridScratch, dim, gx, gy, gz) : 0.0f;
                    if (!passesMask(mask, wp, m_blockGridScratch[idx], localSlope, 1, registry, world, m_activeSelection)) {
                        continue;
                    }

                    auto [it, inserted] = m_strokeDensity.emplace(wp, -0.5f);
                    it->second += rate * w;
                    if (it->second >= 0.0f) {
                        BlockId mat = usePalette
                            ? sampleBrushMaterial(palette, wp, localSlope, activeBlock, fillFallback, registry)
                            : findLocalMaterial(m_blockGridScratch, m_solidGridScratch, dim, gx, gy, gz, fillFallback);
                        // Keep grass only when top is open air; side/overhang faces use dirt if grass was inherited
                        if (!usePalette && mat == Block::Grass && m_solidGridScratch[gridIdx(gx, gy + 1, gz)]) {
                            mat = Block::Dirt;
                        }
                        m_editScratch.push_back(VoxelBlockEdit{ wp, mat });
                        it->second = 0.5f;
                    }
                } else {
                    if (!isSolid) continue;
                    const bool hasAirNb =
                        !m_solidGridScratch[gridIdx(gx + 1, gy, gz)] ||
                        !m_solidGridScratch[gridIdx(gx - 1, gy, gz)] ||
                        !m_solidGridScratch[gridIdx(gx, gy + 1, gz)] ||
                        !m_solidGridScratch[gridIdx(gx, gy - 1, gz)] ||
                        !m_solidGridScratch[gridIdx(gx, gy, gz + 1)] ||
                        !m_solidGridScratch[gridIdx(gx, gy, gz - 1)];
                    if (!hasAirNb) continue;

                    const glm::ivec3 wp{ center.x + dx, wy, center.z + dz };
                    const float localSlope = needSlope ? computeGridSlopeDeg(m_solidGridScratch, dim, gx, gy, gz) : 0.0f;
                    if (!passesMask(mask, wp, m_blockGridScratch[idx], localSlope, 1, registry, world, m_activeSelection)) {
                        continue;
                    }

                    auto [it, inserted] = m_strokeDensity.emplace(wp, 0.5f);
                    it->second -= rate * w;
                    if (it->second <= 0.0f) {
                        m_editScratch.push_back(VoxelBlockEdit{ wp, Block::Air });
                        it->second = -0.5f;
                    }
                }
            }
        }
    }

    commitBatch(world, history);
}

void LandscapeEditor::applySmooth3D(float                dt,
                                    const glm::ivec3&    center,
                                    const BlockRegistry& registry,
                                    World&               world,
                                    EditHistory&         history,
                                    const BlockMask*     mask) {
    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float radius  = std::clamp(m_settings.radius, 1.0f, 18.0f);
    const int   iRadius = static_cast<int>(std::ceil(radius));
    const int   pad     = iRadius + 1;
    const int   dim     = pad * 2 + 1;
    const size_t gridN  = static_cast<size_t>(dim) * dim * dim;

    m_solidGridScratch.assign(gridN, 0u);
    m_blockGridScratch.assign(gridN, Block::Air);

    const glm::ivec3 origin = center - glm::ivec3(pad);
    for (int gy = 0; gy < dim; ++gy) {
        const int wy = origin.y + gy;
        if (wy < minWorldY || wy > maxWorldY) continue;
        for (int gz = 0; gz < dim; ++gz) {
            const int wz = origin.z + gz;
            const size_t rowBase = static_cast<size_t>((gy * dim + gz) * dim);
            for (int gx = 0; gx < dim; ++gx) {
                const BlockId id = world.getBlock({ origin.x + gx, wy, wz });
                m_blockGridScratch[rowBase + gx] = id;
                m_solidGridScratch[rowBase + gx] = (id != Block::Air && registry.get(id).isSolid) ? 1u : 0u;
            }
        }
    }

    auto gridIdx = [&](int gx, int gy, int gz) -> size_t {
        return static_cast<size_t>((gy * dim + gz) * dim + gx);
    };

    // 3D Gaussian 3x3x3 mean-curvature smoothing:
    // Center=4, 6 face neighbors=4, 12 edge neighbors=2, 8 corner neighbors=1 => total weight = 60.
    constexpr float kInvTotalWeight = 1.0f / 60.0f;
    const float     blendScale      = std::clamp(m_settings.strength * 8.0f * dt, 0.0f, 0.85f);
    const bool      needSlope       = (mask && mask->enabled && mask->enableSlopeRange);

    m_editScratch.clear();
    for (int dy = -iRadius; dy <= iRadius; ++dy) {
        const int wy = center.y + dy;
        if (wy < minWorldY + 1 || wy > maxWorldY) continue;
        const int gy = dy + pad;
        for (int dz = -iRadius; dz <= iRadius; ++dz) {
            const int gz = dz + pad;
            for (int dx = -iRadius; dx <= iRadius; ++dx) {
                const float dist = std::sqrt(static_cast<float>(dx * dx + dy * dy + dz * dz));
                if (dist > radius) continue;

                const float w = evalFalloff(dist / radius, m_settings.falloff, m_settings.falloffShape);
                if (w <= 1e-4f) continue;

                const int gx = dx + pad;
                float weightedSolid = 0.0f;
                for (int ky = -1; ky <= 1; ++ky) {
                    for (int kz = -1; kz <= 1; ++kz) {
                        for (int kx = -1; kx <= 1; ++kx) {
                            if (!m_solidGridScratch[gridIdx(gx + kx, gy + ky, gz + kz)]) continue;
                            const int manhattan = std::abs(kx) + std::abs(ky) + std::abs(kz);
                            const float kw = (manhattan <= 1) ? 4.0f : (manhattan == 2 ? 2.0f : 1.0f);
                            weightedSolid += kw;
                        }
                    }
                }

                // Skip completely interior (60) or completely empty air (0) voxels
                if (weightedSolid <= 0.5f || weightedSolid >= 59.5f) continue;

                const float avgOcc      = weightedSolid * kInvTotalWeight; // [0, 1]
                const float targetField = avgOcc * 2.0f - 1.0f;            // [-1, +1]
                const size_t idx        = gridIdx(gx, gy, gz);
                const bool  curSolid    = (m_solidGridScratch[idx] != 0u);

                const glm::ivec3 wp{ center.x + dx, wy, center.z + dz };
                const float localSlope = needSlope ? computeGridSlopeDeg(m_solidGridScratch, dim, gx, gy, gz) : 0.0f;
                if (!passesMask(mask, wp, m_blockGridScratch[idx], localSlope, 1, registry, world, m_activeSelection)) {
                    continue;
                }

                auto [it, inserted] = m_strokeDensity.emplace(wp, curSolid ? 0.35f : -0.35f);
                const float alpha   = std::clamp(blendScale * w, 0.0f, 0.85f);
                it->second += (targetField - it->second) * alpha;

                // Hysteresis threshold (+0.08 / -0.08) keeps flat walls & floors rock-steady
                if (!curSolid && it->second >= 0.08f) {
                    const BlockId mat = findLocalMaterial(
                        m_blockGridScratch, m_solidGridScratch, dim, gx, gy, gz, m_strokeSampledBlock);
                    m_editScratch.push_back(VoxelBlockEdit{ wp, mat });
                } else if (curSolid && it->second <= -0.08f) {
                    m_editScratch.push_back(VoxelBlockEdit{ wp, Block::Air });
                }
            }
        }
    }

    commitBatch(world, history);
}

void LandscapeEditor::applyFlatten3D(float                dt,
                                     const glm::ivec3&    center,
                                     bool                 scrapeOnly,
                                     BlockId              activeBlock,
                                     const BlockRegistry& registry,
                                     World&               world,
                                     EditHistory&         history,
                                     const BlockMask*     mask,
                                     const BlockPalette*  palette) {
    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float radius  = std::clamp(m_settings.radius, 1.0f, 18.0f);
    const int   iRadius = static_cast<int>(std::ceil(radius));
    const int   pad     = iRadius + 1;
    const int   dim     = pad * 2 + 1;
    const size_t gridN  = static_cast<size_t>(dim) * dim * dim;

    m_solidGridScratch.assign(gridN, 0u);
    m_blockGridScratch.assign(gridN, Block::Air);

    const glm::ivec3 origin = center - glm::ivec3(pad);
    for (int gy = 0; gy < dim; ++gy) {
        const int wy = origin.y + gy;
        if (wy < minWorldY || wy > maxWorldY) continue;
        for (int gz = 0; gz < dim; ++gz) {
            const int wz = origin.z + gz;
            const size_t rowBase = static_cast<size_t>((gy * dim + gz) * dim);
            for (int gx = 0; gx < dim; ++gx) {
                const BlockId id = world.getBlock({ origin.x + gx, wy, wz });
                m_blockGridScratch[rowBase + gx] = id;
                m_solidGridScratch[rowBase + gx] = (id != Block::Air && registry.get(id).isSolid) ? 1u : 0u;
            }
        }
    }

    auto gridIdx = [&](int gx, int gy, int gz) -> size_t {
        return static_cast<size_t>((gy * dim + gz) * dim + gx);
    };

    const BlockId fillFallback = (m_settings.sculptUseHotbarBlock && activeBlock != Block::Air &&
                                  registry.get(activeBlock).isSolid)
        ? activeBlock
        : m_strokeSampledBlock;
    const bool  usePalette = (palette && palette->isMultiBlockActive()) || m_settings.sculptUseHotbarBlock;
    const bool  needSlope  = (mask && mask->enabled && mask->enableSlopeRange) ||
                             (palette && palette->mode == PaletteSampleMode::SlopeGradient);
    const float rate = 11.0f * m_settings.strength * dt;

    m_editScratch.clear();
    for (int dy = -iRadius; dy <= iRadius; ++dy) {
        const int wy = center.y + dy;
        if (wy < minWorldY + 1 || wy > maxWorldY) continue;
        const int gy = dy + pad;
        for (int dz = -iRadius; dz <= iRadius; ++dz) {
            const int gz = dz + pad;
            for (int dx = -iRadius; dx <= iRadius; ++dx) {
                const float dist = std::sqrt(static_cast<float>(dx * dx + dy * dy + dz * dz));
                if (dist > radius) continue;

                const float w = evalFalloff(dist / radius, m_settings.falloff, m_settings.falloffShape);
                if (w <= 1e-4f) continue;

                const int        gx          = dx + pad;
                const size_t     idx         = gridIdx(gx, gy, gz);
                const glm::ivec3 wp{ center.x + dx, wy, center.z + dz };
                const glm::vec3  voxelCenter = glm::vec3(wp) + glm::vec3(0.5f);
                const float      sd          = glm::dot(voxelCenter - m_flattenPlanePoint, m_flattenPlaneNormal);
                const bool       curSolid    = (m_solidGridScratch[idx] != 0u);

                if (curSolid && sd > 0.35f) {
                    const float localSlope = needSlope ? computeGridSlopeDeg(m_solidGridScratch, dim, gx, gy, gz) : 0.0f;
                    if (!passesMask(mask, wp, m_blockGridScratch[idx], localSlope, -1, registry, world, m_activeSelection)) {
                        continue;
                    }
                    // Above the flatten plane -> shave away smoothly
                    auto [it, inserted] = m_strokeDensity.emplace(wp, 0.45f);
                    it->second -= rate * w;
                    if (it->second <= 0.0f) {
                        m_editScratch.push_back(VoxelBlockEdit{ wp, Block::Air });
                        it->second = -0.45f;
                    }
                } else if (!scrapeOnly && !curSolid && sd < -0.35f) {
                    // Recessed behind the flatten plane -> fill flush to plane (only adjacent to existing solid)
                    const bool hasSolidNb =
                        m_solidGridScratch[gridIdx(gx + 1, gy, gz)] ||
                        m_solidGridScratch[gridIdx(gx - 1, gy, gz)] ||
                        m_solidGridScratch[gridIdx(gx, gy + 1, gz)] ||
                        m_solidGridScratch[gridIdx(gx, gy - 1, gz)] ||
                        m_solidGridScratch[gridIdx(gx, gy, gz + 1)] ||
                        m_solidGridScratch[gridIdx(gx, gy, gz - 1)];
                    if (!hasSolidNb) continue;

                    const float localSlope = needSlope ? BlockMask::slopeDegFromNormal(m_flattenPlaneNormal) : 0.0f;
                    if (!passesMask(mask, wp, m_blockGridScratch[idx], localSlope, 1, registry, world, m_activeSelection)) {
                        continue;
                    }

                    auto [it, inserted] = m_strokeDensity.emplace(wp, -0.45f);
                    it->second += rate * w;
                    if (it->second >= 0.0f) {
                        const BlockId mat = usePalette
                            ? sampleBrushMaterial(palette, wp, localSlope, activeBlock, fillFallback, registry)
                            : findLocalMaterial(m_blockGridScratch, m_solidGridScratch, dim, gx, gy, gz, fillFallback);
                        m_editScratch.push_back(VoxelBlockEdit{ wp, mat });
                        it->second = 0.45f;
                    }
                }
            }
        }
    }

    commitBatch(world, history);
}

void LandscapeEditor::applyPaint3D(const glm::ivec3&    center,
                                   BlockId              paintBlock,
                                   const BlockRegistry& registry,
                                   World&               world,
                                   EditHistory&         history,
                                   const BlockMask*     mask,
                                   const BlockPalette*  palette) {
    if (paintBlock == Block::Air || !registry.get(paintBlock).isSolid) {
        paintBlock = Block::Grass;
    }

    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float radius  = std::clamp(m_settings.radius, 1.0f, 18.0f);
    const int   iRadius = static_cast<int>(std::ceil(radius));
    const int   pad     = iRadius + 1;
    const int   dim     = pad * 2 + 1;
    const size_t gridN  = static_cast<size_t>(dim) * dim * dim;

    m_solidGridScratch.assign(gridN, 0u);
    m_blockGridScratch.assign(gridN, Block::Air);

    const glm::ivec3 origin = center - glm::ivec3(pad);
    for (int gy = 0; gy < dim; ++gy) {
        const int wy = origin.y + gy;
        if (wy < minWorldY || wy > maxWorldY) continue;
        for (int gz = 0; gz < dim; ++gz) {
            const int wz = origin.z + gz;
            const size_t rowBase = static_cast<size_t>((gy * dim + gz) * dim);
            for (int gx = 0; gx < dim; ++gx) {
                const BlockId id = world.getBlock({ origin.x + gx, wy, wz });
                m_blockGridScratch[rowBase + gx] = id;
                m_solidGridScratch[rowBase + gx] = (id != Block::Air && registry.get(id).isSolid) ? 1u : 0u;
            }
        }
    }

    auto gridIdx = [&](int gx, int gy, int gz) -> size_t {
        return static_cast<size_t>((gy * dim + gz) * dim + gx);
    };

    const bool fullVolume = m_settings.paintSphere3D;
    const bool needSlope  = (mask && mask->enabled && mask->enableSlopeRange) ||
                            (palette && palette->mode == PaletteSampleMode::SlopeGradient);

    m_editScratch.clear();
    for (int dy = -iRadius; dy <= iRadius; ++dy) {
        const int wy = center.y + dy;
        if (wy < minWorldY || wy > maxWorldY) continue;
        const int gy = dy + pad;
        for (int dz = -iRadius; dz <= iRadius; ++dz) {
            const int gz = dz + pad;
            for (int dx = -iRadius; dx <= iRadius; ++dx) {
                const float dist = std::sqrt(static_cast<float>(dx * dx + dy * dy + dz * dz));
                if (dist > radius) continue;

                const float w = evalFalloff(dist / radius, m_settings.falloff, m_settings.falloffShape);
                if (w < 0.15f) continue;

                const int gx = dx + pad;
                const size_t idx = gridIdx(gx, gy, gz);
                if (!m_solidGridScratch[idx]) continue;

                const bool exposed =
                    !m_solidGridScratch[gridIdx(gx + 1, gy, gz)] ||
                    !m_solidGridScratch[gridIdx(gx - 1, gy, gz)] ||
                    !m_solidGridScratch[gridIdx(gx, gy + 1, gz)] ||
                    !m_solidGridScratch[gridIdx(gx, gy - 1, gz)] ||
                    !m_solidGridScratch[gridIdx(gx, gy, gz + 1)] ||
                    !m_solidGridScratch[gridIdx(gx, gy, gz - 1)];

                // Unless full-volume 3D paint is toggled, paint only exposed surface shells (cliffs/ceilings/floors)
                if (!fullVolume && !exposed) continue;

                const glm::ivec3 wp{ center.x + dx, wy, center.z + dz };
                const float localSlope = needSlope ? computeGridSlopeDeg(m_solidGridScratch, dim, gx, gy, gz) : 0.0f;
                if (!passesMask(mask, wp, m_blockGridScratch[idx], localSlope, exposed ? 1 : 0, registry, world, m_activeSelection)) {
                    continue;
                }

                const BlockId mat = sampleBrushMaterial(palette, wp, localSlope, paintBlock, Block::Grass, registry);
                if (m_blockGridScratch[idx] == mat) continue;

                const uint32_t h = static_cast<uint32_t>(wp.x * 73856093 ^ wp.y * 19349663 ^ wp.z * 83492791);
                const float dither = static_cast<float>(h & 0xFFu) / 255.0f;
                if (w < 0.99f && dither > w * std::clamp(m_settings.strength * 1.6f, 0.25f, 1.0f)) {
                    continue;
                }

                m_editScratch.push_back(VoxelBlockEdit{ wp, mat });
            }
        }
    }

    commitBatch(world, history);
}

void LandscapeEditor::applySphere(float                dt,
                                  const glm::ivec3&    center,
                                  bool                 carve,
                                  BlockId              fillBlock,
                                  const BlockRegistry& registry,
                                  World&               world,
                                  EditHistory&         history,
                                  const BlockMask*     mask,
                                  const BlockPalette*  palette) {
    const BlockId fallbackFill = (fillBlock != Block::Air && registry.get(fillBlock).isSolid) ? fillBlock : Block::Stone;

    m_stampCooldownSec = std::max(0.0f, m_stampCooldownSec - dt);
    const glm::vec3 curPos      = glm::vec3(center);
    const float     minStepDist = std::max(0.75f, m_settings.radius * 0.22f);
    if (m_hasLastStampPos) {
        const glm::vec3 delta     = curPos - m_lastStampPos;
        const float     distMoved = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
        if (distMoved < minStepDist && m_stampCooldownSec > 0.0f) {
            return;
        }
    }

    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float radius  = std::clamp(m_settings.radius, 1.0f, 28.0f);
    const float rSq     = radius * radius;
    const int   iRadius = static_cast<int>(std::ceil(radius));

    m_editScratch.clear();
    for (int dy = -iRadius; dy <= iRadius; ++dy) {
        const int wy = center.y + dy;
        if (wy < minWorldY || wy > maxWorldY) continue;
        for (int dz = -iRadius; dz <= iRadius; ++dz) {
            for (int dx = -iRadius; dx <= iRadius; ++dx) {
                const float dSq = static_cast<float>(dx * dx + dy * dy + dz * dz);
                if (dSq > rSq) continue;

                const glm::ivec3 p{ center.x + dx, wy, center.z + dz };
                const BlockId cur = world.getBlock(p);
                const float sphereSlope = (dSq > 1e-4f)
                    ? BlockMask::slopeDegFromNormal(glm::vec3(static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz)))
                    : 0.0f;

                if (!passesMask(mask, p, cur, sphereSlope, -1, registry, world, m_activeSelection)) {
                    continue;
                }

                if (carve) {
                    if (cur == Block::Air) continue;
                    m_editScratch.push_back(VoxelBlockEdit{ p, Block::Air });
                } else {
                    if (cur != Block::Air && registry.get(cur).isSolid && (!mask || !mask->enabled)) {
                        continue;
                    }
                    const BlockId targetBlock = sampleBrushMaterial(palette, p, sphereSlope, fillBlock, fallbackFill, registry);
                    if (cur == targetBlock) continue;
                    m_editScratch.push_back(VoxelBlockEdit{ p, targetBlock });
                }
            }
        }
    }

    commitBatch(world, history);
    m_hasLastStampPos  = true;
    m_lastStampPos     = curPos;
    m_stampCooldownSec = std::clamp(0.18f - m_settings.strength * 0.13f, 0.04f, 0.18f);
}

void LandscapeEditor::update(float                 dt,
                             const RaycastHit&     hoverHit,
                             bool                  lmbDown,
                             bool                  shiftDown,
                             bool                  altDown,
                             bool                  allowStartStroke,
                             BlockId               activeHotbarBlock,
                             const BlockRegistry&  registry,
                             World&                world,
                             EditHistory&          history,
                             const BlockMask*      mask,
                             const BlockPalette*   palette,
                             const VoxelSelection* selection,
                             const SymmetryState*  symmetry) {
    m_lastHit         = hoverHit;
    m_lastShiftDown   = shiftDown;
    m_activeSelection = selection;
    m_activeSymmetry  = symmetry;
    m_activeRegistry  = &registry;

    if (hoverHit.hit && m_settings.spaceMode == BrushSpaceMode::Surface3D) {
        const glm::vec3 rawNormal = estimateSurfaceNormal(
            hoverHit.blockPos, hoverHit.faceNormal, m_settings.radius, registry, world);
        // Smooth temporal blend during hover so cursor disc glides without jitter
        if (glm::dot(m_hoverNormal, rawNormal) > 0.2f) {
            const glm::vec3 blended = m_hoverNormal * 0.45f + rawNormal * 0.55f;
            m_hoverNormal = (glm::dot(blended, blended) > 1e-6f) ? glm::normalize(blended) : rawNormal;
        } else {
            m_hoverNormal = rawNormal;
        }
    } else if (hoverHit.hit) {
        m_hoverNormal = { 0.0f, 1.0f, 0.0f };
    }

    if (!lmbDown) {
        m_altPickConsumed = false;
        if (m_strokeActive) {
            finishStroke(history);
        }
        return;
    }

    // Alt + LMB in Flatten mode picks target Y (2.5D) or target 3D tangent plane (Surface3D)
    if (altDown && m_settings.tool == LandscapeTool::Flatten && hoverHit.hit && allowStartStroke) {
        if (!m_altPickConsumed) {
            m_settings.flattenTargetY    = hoverHit.blockPos.y;
            m_settings.lockFlattenHeight = true;
            m_flattenPlanePoint          = glm::vec3(hoverHit.blockPos) + glm::vec3(0.5f);
            m_flattenPlaneNormal         = m_hoverNormal;
            m_hasFlattenPlane            = true;
            m_altPickConsumed            = true;
        }
        return;
    }

    if (!hoverHit.hit) {
        return;
    }

    if (!m_strokeActive) {
        if (!allowStartStroke) {
            return;
        }
        m_strokeActive           = true;
        m_activeStrokeVoxelCount = 0;
        m_hasLastStampPos        = false;
        m_stampCooldownSec       = 0.0f;
        m_strokeColumns.clear();
        m_strokeDensity.clear();

        const BlockId hitMat = world.getBlock(hoverHit.blockPos);
        m_strokeSampledBlock = (hitMat != Block::Air && registry.get(hitMat).isSolid) ? hitMat : Block::Stone;

        if (m_settings.tool == LandscapeTool::Flatten && !m_settings.lockFlattenHeight) {
            m_settings.flattenTargetY = hoverHit.blockPos.y;
            m_flattenPlanePoint       = glm::vec3(hoverHit.blockPos) + glm::vec3(0.5f);
            m_flattenPlaneNormal      = m_hoverNormal;
            m_hasFlattenPlane         = true;
        } else if (m_settings.tool == LandscapeTool::Flatten && !m_hasFlattenPlane) {
            m_flattenPlanePoint  = { static_cast<float>(hoverHit.blockPos.x) + 0.5f,
                                     static_cast<float>(m_settings.flattenTargetY) + 0.5f,
                                     static_cast<float>(hoverHit.blockPos.z) + 0.5f };
            m_flattenPlaneNormal = m_hoverNormal;
            m_hasFlattenPlane    = true;
        }

        std::string txLabel = std::string(m_settings.spaceMode == BrushSpaceMode::Surface3D ? "Sculpt3D " : "Landscape ")
                            + toolName(m_settings.tool);
        if (shiftDown && (m_settings.tool == LandscapeTool::Sculpt || m_settings.tool == LandscapeTool::Sphere)) {
            txLabel += " (Carve)";
        }
        if (mask && mask->isActive()) {
            txLabel += " [Mask]";
        }
        history.beginTransaction(std::move(txLabel));
    }

    const float safeDt  = std::clamp(dt, 0.001f, 0.05f);
    const bool  is3D    = (m_settings.spaceMode == BrushSpaceMode::Surface3D);

    switch (m_settings.tool) {
        case LandscapeTool::Sculpt:
            if (is3D) {
                applySculpt3D(safeDt, hoverHit.blockPos, m_hoverNormal, shiftDown, activeHotbarBlock, registry, world, history, mask, palette);
            } else {
                applySculpt2D(safeDt, hoverHit.blockPos, shiftDown, activeHotbarBlock, registry, world, history, mask, palette);
            }
            break;
        case LandscapeTool::Smooth:
            if (is3D) {
                applySmooth3D(safeDt, hoverHit.blockPos, registry, world, history, mask);
            } else {
                applySmooth2D(safeDt, hoverHit.blockPos, registry, world, history, mask);
            }
            break;
        case LandscapeTool::Flatten:
            if (is3D) {
                applyFlatten3D(safeDt, hoverHit.blockPos, shiftDown, activeHotbarBlock, registry, world, history, mask, palette);
            } else {
                applyFlatten2D(safeDt, hoverHit.blockPos, shiftDown, registry, world, history, mask);
            }
            break;
        case LandscapeTool::Paint:
            if (is3D || m_settings.paintSphere3D) {
                applyPaint3D(hoverHit.blockPos, activeHotbarBlock, registry, world, history, mask, palette);
            } else {
                applyPaint2D(hoverHit.blockPos, activeHotbarBlock, registry, world, history, mask, palette);
            }
            break;
        case LandscapeTool::Sphere:
            applySphere(safeDt, hoverHit.blockPos, shiftDown, activeHotbarBlock, registry, world, history, mask, palette);
            break;
    }
}

void LandscapeEditor::appendPreviewLines(const World& world, DebugLineBatch& outLines) const {
    if (!m_lastHit.hit) {
        return;
    }

    glm::vec4 outerColor{ 0.22f, 0.92f, 1.00f, 0.96f };
    switch (m_settings.tool) {
        case LandscapeTool::Sculpt:
            outerColor = m_lastShiftDown
                ? glm::vec4{ 1.00f, 0.36f, 0.28f, 0.96f }
                : glm::vec4{ 0.20f, 0.92f, 1.00f, 0.96f };
            break;
        case LandscapeTool::Smooth:
            outerColor = { 0.35f, 0.98f, 0.58f, 0.96f };
            break;
        case LandscapeTool::Flatten:
            outerColor = { 1.00f, 0.80f, 0.24f, 0.96f };
            break;
        case LandscapeTool::Paint:
            outerColor = { 0.92f, 0.46f, 1.00f, 0.96f };
            break;
        case LandscapeTool::Sphere:
            outerColor = m_lastShiftDown
                ? glm::vec4{ 1.00f, 0.36f, 0.28f, 0.96f }
                : glm::vec4{ 0.28f, 0.88f, 1.00f, 0.96f };
            break;
    }

    const glm::vec3 hitCenter = glm::vec3(m_lastHit.blockPos) + glm::vec3(0.5f);

    if (m_settings.tool == LandscapeTool::Sphere ||
        (m_settings.tool == LandscapeTool::Paint && m_settings.paintSphere3D)) {
        outLines.addSphereWireframe(hitCenter, m_settings.radius, outerColor, 48);
        outLines.addCross(hitCenter, 0.45f, { 1.0f, 1.0f, 1.0f, 0.92f });
        return;
    }

    constexpr int kSegments = 48;

    // Blender Sculpt-style 3D surface-normal-aligned dual-ring disc + outward normal indicator
    if (m_settings.spaceMode == BrushSpaceMode::Surface3D) {
        const float previewR = std::clamp(m_settings.radius, 1.0f, 18.0f);
        const glm::vec3 discNormal = (m_settings.tool == LandscapeTool::Flatten &&
                                      (m_strokeActive || m_settings.lockFlattenHeight) && m_hasFlattenPlane)
            ? m_flattenPlaneNormal
            : m_hoverNormal;

        glm::vec3 tangent{};
        glm::vec3 bitangent{};
        buildOrthonormalBasis(discNormal, tangent, bitangent);

        // Place disc slightly outside the hit face along the surface normal so it is never z-occluded
        const glm::vec3 discCenter = hitCenter + discNormal * 0.62f;

        auto drawTangentRing = [&](float ringRadius, const glm::vec4& color) {
            if (ringRadius < 0.35f) return;
            const float step = glm::two_pi<float>() / static_cast<float>(kSegments);
            for (int i = 0; i < kSegments; ++i) {
                const float a0 = step * static_cast<float>(i);
                const float a1 = step * static_cast<float>((i + 1) % kSegments);
                const glm::vec3 p0 = discCenter + (tangent * std::cos(a0) + bitangent * std::sin(a0)) * ringRadius;
                const glm::vec3 p1 = discCenter + (tangent * std::cos(a1) + bitangent * std::sin(a1)) * ringRadius;
                outLines.addLine(p0, p1, color);
            }
        };

        drawTangentRing(previewR, outerColor);

        const float rInner = previewR * (1.0f - std::clamp(m_settings.falloff, 0.0f, 1.0f));
        if (m_settings.falloff > 0.03f && rInner >= 0.40f) {
            drawTangentRing(rInner, { 1.0f, 1.0f, 1.0f, 0.72f });
        }

        // Outward surface normal needle + subtle tangent center cross (Blender Sculpt feel)
        const float needleLen = std::clamp(previewR * 0.30f, 0.8f, 2.5f);
        outLines.addLine(discCenter, discCenter + discNormal * needleLen, { 1.0f, 1.0f, 1.0f, 0.95f });
        outLines.addLine(discCenter - tangent * 0.40f, discCenter + tangent * 0.40f, { 1.0f, 1.0f, 1.0f, 0.85f });
        outLines.addLine(discCenter - bitangent * 0.40f, discCenter + bitangent * 0.40f, { 1.0f, 1.0f, 1.0f, 0.85f });
        return;
    }

    // 2.5D Ground-conforming dual ring preview (Unreal Landscape heightmap mode)
    const float cx    = hitCenter.x;
    const float cz    = hitCenter.z;
    const int   hintY = m_lastHit.blockPos.y;

    auto drawGroundRing = [&](float ringRadius, const glm::vec4& color, float yLift) {
        if (ringRadius < 0.35f) return;
        const float step = glm::two_pi<float>() / static_cast<float>(kSegments);
        glm::vec3 prev{};
        glm::vec3 first{};
        for (int i = 0; i < kSegments; ++i) {
            const float a  = step * static_cast<float>(i);
            const float sx = cx + std::cos(a) * ringRadius;
            const float sz = cz + std::sin(a) * ringRadius;
            const auto syOpt = world.findSurfaceY(
                static_cast<int>(std::floor(sx)),
                static_cast<int>(std::floor(sz)),
                hintY, 24, true);
            const float py = syOpt.has_value()
                ? (static_cast<float>(*syOpt) + 1.0f + yLift)
                : (static_cast<float>(hintY) + 1.0f + yLift);
            const glm::vec3 cur(sx, py, sz);
            if (i == 0) {
                first = cur;
            } else {
                outLines.addLine(prev, cur, color);
            }
            prev = cur;
        }
        outLines.addLine(prev, first, color);
    };

    drawGroundRing(m_settings.radius, outerColor, 0.10f);

    const float rInner = m_settings.radius * (1.0f - std::clamp(m_settings.falloff, 0.0f, 1.0f));
    if (m_settings.falloff > 0.03f && rInner >= 0.40f) {
        drawGroundRing(rInner, { 1.0f, 1.0f, 1.0f, 0.70f }, 0.14f);
    }

    if (m_settings.tool == LandscapeTool::Flatten && m_settings.lockFlattenHeight) {
        const float fy   = static_cast<float>(m_settings.flattenTargetY) + 1.05f;
        const float step = glm::two_pi<float>() / static_cast<float>(kSegments);
        const glm::vec4 flatCol{ 1.0f, 0.85f, 0.35f, 0.45f };
        for (int i = 0; i < kSegments; ++i) {
            const float a0 = step * static_cast<float>(i);
            const float a1 = step * static_cast<float>((i + 1) % kSegments);
            outLines.addLine(
                { cx + std::cos(a0) * m_settings.radius, fy, cz + std::sin(a0) * m_settings.radius },
                { cx + std::cos(a1) * m_settings.radius, fy, cz + std::sin(a1) * m_settings.radius },
                flatCol);
        }
    }

    const glm::vec3 crossCenter(cx, static_cast<float>(hintY) + 1.15f, cz);
    outLines.addCross(crossCenter, 0.42f, { 1.0f, 1.0f, 1.0f, 0.92f });
}

} // namespace voxel
