#include "voxel/landscape_editor.h"

#include <glm/gtc/constants.hpp>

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
    m_lastShiftDown          = false;
    m_strokeActive           = false;
    m_altPickConsumed        = false;
    m_hasLastStampPos        = false;
    m_stampCooldownSec       = 0.0f;
    m_activeStrokeVoxelCount = 0;
    m_strokeColumns.clear();
    m_editScratch.clear();
    m_undoScratch.clear();
}

void LandscapeEditor::finishStroke(EditHistory& history) {
    if (!m_strokeActive) return;

    m_strokeActive = false;
    m_strokeColumns.clear();
    m_hasLastStampPos = false;
    m_stampCooldownSec = 0.0f;

    if (history.hasActiveTransaction()) {
        if (history.commitTransaction()) {
            m_lastStrokeVoxelCount = m_activeStrokeVoxelCount;
        }
    }
    m_activeStrokeVoxelCount = 0;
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
                                              std::vector<VoxelBlockEdit>& outEdits) {
    if (!col.valid) return;
    targetIntY = std::clamp(targetIntY, minWorldY + 1, maxWorldY);
    if (targetIntY == col.currentIntY) return;

    if (targetIntY > col.currentIntY) {
        // Turn old cap into subsurface block before stacking new column above it
        outEdits.push_back(VoxelBlockEdit{ { wx, col.currentIntY, wz }, col.subBlock });
        for (int y = col.currentIntY + 1; y < targetIntY; ++y) {
            const int depthFromTop = targetIntY - y;
            const BlockId fill = (depthFromTop >= 4 && col.subBlock == Block::Dirt) ? Block::Stone : col.subBlock;
            outEdits.push_back(VoxelBlockEdit{ { wx, y, wz }, fill });
        }
        outEdits.push_back(VoxelBlockEdit{ { wx, targetIntY, wz }, col.surfaceBlock });
    } else {
        // Carve downward and keep natural surface cap on the newly exposed top
        for (int y = targetIntY + 1; y <= col.currentIntY; ++y) {
            outEdits.push_back(VoxelBlockEdit{ { wx, y, wz }, Block::Air });
        }
        outEdits.push_back(VoxelBlockEdit{ { wx, targetIntY, wz }, col.surfaceBlock });
    }

    col.currentIntY = targetIntY;
}

void LandscapeEditor::commitBatch(World& world, EditHistory& history) {
    if (m_editScratch.empty()) return;

    m_undoScratch.clear();
    const uint32_t modified = world.applyBlockEditsBatch(m_editScratch, &m_undoScratch);
    if (modified > 0) {
        history.recordEdits(m_undoScratch);
        m_activeStrokeVoxelCount += modified;
    }
    m_editScratch.clear();
}

void LandscapeEditor::applySculpt(float                dt,
                                  const glm::ivec3&    center,
                                  bool                 invert,
                                  BlockId              activeBlock,
                                  const BlockRegistry& registry,
                                  World&               world,
                                  EditHistory&         history) {
    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float radius   = std::clamp(m_settings.radius, 1.0f, 28.0f);
    const int   iRadius  = static_cast<int>(std::ceil(radius));
    const float dir      = invert ? -1.0f : 1.0f;
    const float rate     = 18.0f * m_settings.strength * dt;
    const BlockId capOvr = m_settings.sculptUseHotbarBlock ? activeBlock : Block::Air;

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

            col.floatHeight = std::clamp(col.floatHeight + dir * rate * w,
                                         static_cast<float>(minWorldY + 1),
                                         static_cast<float>(maxWorldY));
            const int targetIntY = static_cast<int>(std::lround(col.floatHeight));
            appendColumnHeightDelta(wx, wz, col, targetIntY, minWorldY, maxWorldY, m_editScratch);
        }
    }

    commitBatch(world, history);
}

void LandscapeEditor::applySmooth(float                dt,
                                  const glm::ivec3&    center,
                                  const BlockRegistry& registry,
                                  World&               world,
                                  EditHistory&         history) {
    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float radius   = std::clamp(m_settings.radius, 1.0f, 28.0f);
    const int   iRadius  = static_cast<int>(std::ceil(radius));
    const int   kernelR  = (radius >= 8.0f) ? 2 : 1; // 5x5 for large brushes, 3x3 for compact brushes
    const float blendMax = std::clamp(m_settings.strength * 7.0f * dt, 0.0f, 0.85f);

    // Pre-populate columns + 1..2 ring border so neighborhood average reads consistent heights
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

            float sumH   = 0.0f;
            float sumW   = 0.0f;
            for (int kz = -kernelR; kz <= kernelR; ++kz) {
                for (int kx = -kernelR; kx <= kernelR; ++kx) {
                    auto nbIt = m_strokeColumns.find(packColumnKey(wx + kx, wz + kz));
                    if (nbIt == m_strokeColumns.end() || !nbIt->second.valid) continue;
                    // Mild Gaussian kernel weight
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
        it->second.floatHeight = p.nextHeight;
        const int targetIntY   = static_cast<int>(std::lround(p.nextHeight));
        appendColumnHeightDelta(p.wx, p.wz, it->second, targetIntY, minWorldY, maxWorldY, m_editScratch);
    }

    commitBatch(world, history);
}

void LandscapeEditor::applyFlatten(float                dt,
                                   const glm::ivec3&    center,
                                   bool                 shaveOnly,
                                   const BlockRegistry& registry,
                                   World&               world,
                                   EditHistory&         history) {
    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float radius   = std::clamp(m_settings.radius, 1.0f, 28.0f);
    const int   iRadius  = static_cast<int>(std::ceil(radius));
    const float targetYf = static_cast<float>(std::clamp(m_settings.flattenTargetY, minWorldY + 1, maxWorldY));
    const float maxStep  = 22.0f * m_settings.strength * dt;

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
                continue; // Shift+LMB only lowers terrain above targetY
            }

            const float step = maxStep * w;
            if (std::abs(diff) <= step) {
                col.floatHeight = targetYf;
            } else {
                col.floatHeight += (diff > 0.0f ? step : -step);
            }

            const int targetIntY = static_cast<int>(std::lround(col.floatHeight));
            appendColumnHeightDelta(wx, wz, col, targetIntY, minWorldY, maxWorldY, m_editScratch);
        }
    }

    commitBatch(world, history);
}

void LandscapeEditor::applyPaint(const glm::ivec3&    center,
                                 BlockId              paintBlock,
                                 const BlockRegistry& registry,
                                 World&               world,
                                 EditHistory&         history) {
    if (paintBlock == Block::Air || !registry.get(paintBlock).isSolid) {
        paintBlock = Block::Grass;
    }

    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const float radius  = std::clamp(m_settings.radius, 1.0f, 28.0f);
    const int   iRadius = static_cast<int>(std::ceil(radius));

    m_editScratch.clear();

    if (m_settings.paintSphere3D) {
        for (int dy = -iRadius; dy <= iRadius; ++dy) {
            const int wy = center.y + dy;
            if (wy < minWorldY || wy > maxWorldY) continue;
            for (int dz = -iRadius; dz <= iRadius; ++dz) {
                for (int dx = -iRadius; dx <= iRadius; ++dx) {
                    const float dist = std::sqrt(static_cast<float>(dx * dx + dy * dy + dz * dz));
                    if (dist > radius) continue;
                    const float w = evalFalloff(dist / radius, m_settings.falloff, m_settings.falloffShape);
                    if (w < 0.15f) continue;

                    const glm::ivec3 p{ center.x + dx, wy, center.z + dz };
                    const BlockId cur = world.getBlock(p);
                    if (cur != Block::Air && cur != paintBlock && registry.get(cur).isSolid) {
                        m_editScratch.push_back(VoxelBlockEdit{ p, paintBlock });
                    }
                }
            }
        }
    } else {
        const int depth = std::clamp(m_settings.paintDepth, 1, 5);
        for (int dz = -iRadius; dz <= iRadius; ++dz) {
            for (int dx = -iRadius; dx <= iRadius; ++dx) {
                const float dist = std::sqrt(static_cast<float>(dx * dx + dz * dz));
                if (dist > radius) continue;

                const float w = evalFalloff(dist / radius, m_settings.falloff, m_settings.falloffShape);
                // Deterministic spatial dither at soft brush rim for organic material transitions
                const uint32_t h = static_cast<uint32_t>((center.x + dx) * 73856093 ^ (center.z + dz) * 19349663);
                const float dither = static_cast<float>(h & 0xFFu) / 255.0f;
                if (w < 0.12f || (w < 0.99f && dither > w * std::clamp(m_settings.strength * 1.6f, 0.25f, 1.0f))) {
                    continue;
                }

                const int wx = center.x + dx;
                const int wz = center.z + dz;
                const auto surf = world.findSurfaceY(wx, wz, center.y, 48, true);
                if (!surf.has_value()) continue;

                for (int d = 0; d < depth; ++d) {
                    const int wy = *surf - d;
                    if (wy < minWorldY) break;
                    const glm::ivec3 p{ wx, wy, wz };
                    const BlockId cur = world.getBlock(p);
                    if (cur != Block::Air && cur != paintBlock && registry.get(cur).isSolid) {
                        m_editScratch.push_back(VoxelBlockEdit{ p, paintBlock });
                    }
                }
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
                                  EditHistory&         history) {
    const BlockId targetBlock = carve
        ? Block::Air
        : ((fillBlock != Block::Air && registry.get(fillBlock).isSolid) ? fillBlock : Block::Stone);

    m_stampCooldownSec = std::max(0.0f, m_stampCooldownSec - dt);
    const glm::vec3 curPos = glm::vec3(center);
    const float     minStepDist = std::max(0.75f, m_settings.radius * 0.22f);
    if (m_hasLastStampPos) {
        const glm::vec3 delta = curPos - m_lastStampPos;
        const float distMoved = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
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
                if (cur == targetBlock) continue;
                // Carve removes everything; Add fills Air/Fluids/Flora (or overwrites softly)
                if (!carve && cur != Block::Air && registry.get(cur).isSolid) {
                    continue;
                }
                m_editScratch.push_back(VoxelBlockEdit{ p, targetBlock });
            }
        }
    }

    commitBatch(world, history);
    m_hasLastStampPos  = true;
    m_lastStampPos     = curPos;
    m_stampCooldownSec = std::clamp(0.18f - m_settings.strength * 0.13f, 0.04f, 0.18f);
}

void LandscapeEditor::update(float                dt,
                             const RaycastHit&    hoverHit,
                             bool                 lmbDown,
                             bool                 shiftDown,
                             bool                 altDown,
                             bool                 allowStartStroke,
                             BlockId              activeHotbarBlock,
                             const BlockRegistry& registry,
                             World&               world,
                             EditHistory&         history) {
    m_lastHit       = hoverHit;
    m_lastShiftDown = shiftDown;

    if (!lmbDown) {
        m_altPickConsumed = false;
        if (m_strokeActive) {
            finishStroke(history);
        }
        return;
    }

    // Alt + LMB in Flatten mode picks target height without modifying terrain
    if (altDown && m_settings.tool == LandscapeTool::Flatten && hoverHit.hit && allowStartStroke) {
        if (!m_altPickConsumed) {
            m_settings.flattenTargetY    = hoverHit.blockPos.y;
            m_settings.lockFlattenHeight = true;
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

        if (m_settings.tool == LandscapeTool::Flatten && !m_settings.lockFlattenHeight) {
            m_settings.flattenTargetY = hoverHit.blockPos.y;
        }

        std::string txLabel = std::string("Landscape ") + toolName(m_settings.tool);
        if (shiftDown && (m_settings.tool == LandscapeTool::Sculpt || m_settings.tool == LandscapeTool::Sphere)) {
            txLabel += (m_settings.tool == LandscapeTool::Sculpt) ? " (Lower)" : " (Carve)";
        }
        history.beginTransaction(std::move(txLabel));
    }

    const float safeDt = std::clamp(dt, 0.001f, 0.05f);

    switch (m_settings.tool) {
        case LandscapeTool::Sculpt:
            applySculpt(safeDt, hoverHit.blockPos, shiftDown, activeHotbarBlock, registry, world, history);
            break;
        case LandscapeTool::Smooth:
            applySmooth(safeDt, hoverHit.blockPos, registry, world, history);
            break;
        case LandscapeTool::Flatten:
            applyFlatten(safeDt, hoverHit.blockPos, shiftDown, registry, world, history);
            break;
        case LandscapeTool::Paint:
            applyPaint(hoverHit.blockPos, activeHotbarBlock, registry, world, history);
            break;
        case LandscapeTool::Sphere:
            applySphere(safeDt, hoverHit.blockPos, shiftDown, activeHotbarBlock, registry, world, history);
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

    // 2.5D Ground-conforming dual ring preview (outer influence ring + inner full-strength core ring)
    constexpr int kSegments = 48;
    const float   cx        = hitCenter.x;
    const float   cz        = hitCenter.z;
    const int     hintY     = m_lastHit.blockPos.y;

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

    // Flatten target plane reference ring when Flatten height is locked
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

    // Center crosshair on surface
    const glm::vec3 crossCenter(cx, static_cast<float>(hintY) + 1.15f, cz);
    outLines.addCross(crossCenter, 0.42f, { 1.0f, 1.0f, 1.0f, 0.92f });
}

} // namespace voxel
