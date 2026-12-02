#include "voxel/editor/spline_tool.h"

#include <glm/common.hpp>
#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>

namespace voxel {

namespace {

uint64_t fnvMix(uint64_t h, uint64_t v) noexcept {
    h ^= v;
    h *= 1099511628211ull;
    return h;
}

uint64_t floatBits(float f) noexcept {
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return static_cast<uint64_t>(u);
}

struct IVec3Hash {
    size_t operator()(const glm::ivec3& v) const noexcept {
        uint64_t h = static_cast<uint64_t>(static_cast<uint32_t>(v.x)) * 73856093ull;
        h ^= static_cast<uint64_t>(static_cast<uint32_t>(v.y)) * 19349663ull;
        h ^= static_cast<uint64_t>(static_cast<uint32_t>(v.z)) * 83492791ull;
        return static_cast<size_t>(h);
    }
};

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

bool findSurfaceNearY(const World&         world,
                      const BlockRegistry& registry,
                      int                  wx,
                      int                  wz,
                      int                  refY,
                      int                  searchHalfRange,
                      int                  minWorldY,
                      int                  maxWorldY,
                      int&                 outSurfaceY) noexcept {
    const int yLo = std::max(minWorldY, refY - searchHalfRange);
    const int yHi = std::min(maxWorldY, refY + searchHalfRange);

    int bestY    = refY;
    int bestDist = std::numeric_limits<int>::max();
    bool found   = false;

    for (int y = yHi; y >= yLo; --y) {
        const BlockId b = world.getBlock({ wx, y, wz });
        if (!registry.get(b).isSolid) continue;
        const BlockId above = (y + 1 <= maxWorldY) ? world.getBlock({ wx, y + 1, wz }) : Block::Air;
        if (registry.get(above).isSolid) continue;

        const int d = std::abs(y - refY);
        if (d < bestDist) {
            bestDist = d;
            bestY    = y;
            found    = true;
        }
    }

    if (found) {
        outSurfaceY = bestY;
    }
    return found;
}

} // namespace

SplineTool::SplineTool() {
    m_gizmo.setMode(GizmoMode::MoveOnly);
}

const char* SplineTool::profileName(SplineProfile profile) noexcept {
    switch (profile) {
        case SplineProfile::Road:   return "Road";
        case SplineProfile::Bridge: return "Bridge";
        case SplineProfile::Tube:   return "Tube";
        case SplineProfile::Wall:   return "Wall";
    }
    return "Road";
}

void SplineTool::onReset() {
    clearNodes();
    m_lastHoverHit = {};
}

void SplineTool::addNode(const glm::ivec3& pos) {
    if (m_nodes.size() >= 64u) return;
    m_nodes.push_back(pos);
    m_selectedNode = static_cast<int>(m_nodes.size()) - 1;
    m_previewDirty = true;
}

void SplineTool::setNodePosition(int index, const glm::ivec3& pos) {
    if (index < 0 || index >= static_cast<int>(m_nodes.size())) return;
    if (m_nodes[static_cast<size_t>(index)] != pos) {
        m_nodes[static_cast<size_t>(index)] = pos;
        m_previewDirty = true;
    }
}

void SplineTool::selectNode(int index) noexcept {
    if (index >= 0 && index < static_cast<int>(m_nodes.size())) {
        m_selectedNode = index;
    } else {
        m_selectedNode = -1;
    }
    m_gizmo.reset();
}

bool SplineTool::removeSelectedOrLastNode() {
    if (m_nodes.empty()) return false;
    int idx = m_selectedNode;
    if (idx < 0 || idx >= static_cast<int>(m_nodes.size())) {
        idx = static_cast<int>(m_nodes.size()) - 1;
    }
    m_nodes.erase(m_nodes.begin() + idx);
    if (m_nodes.empty()) {
        m_selectedNode = -1;
    } else {
        m_selectedNode = std::clamp(idx - 1, 0, static_cast<int>(m_nodes.size()) - 1);
    }
    m_gizmo.reset();
    m_previewDirty = true;
    return true;
}

void SplineTool::clearNodes() {
    m_nodes.clear();
    m_sampledCurve.clear();
    m_selectedNode = -1;
    m_previewBuffer.clear();
    m_gizmo.reset();
    m_previewDirty = true;
}

bool SplineTool::onAdjustSize(float delta) {
    const int step = (delta > 0.0f) ? 1 : ((delta < 0.0f) ? -1 : 0);
    if (step == 0) return false;
    const int minR = (m_settings.profile == SplineProfile::Wall) ? 0 : 1;
    m_settings.radius = std::clamp(m_settings.radius + step, minR, 12);
    m_previewDirty    = true;
    return true;
}

glm::vec3 SplineTool::evalCatmullRom(const glm::vec3& p0,
                                     const glm::vec3& p1,
                                     const glm::vec3& p2,
                                     const glm::vec3& p3,
                                     float            t) noexcept {
    const float t2 = t * t;
    const float t3 = t2 * t;
    return 0.5f * ((2.0f * p1) +
                   (-p0 + p2) * t +
                   (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 +
                   (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
}

int SplineTool::pickNodeByRay(const glm::vec3& rayOrigin,
                              const glm::vec3& rayDir,
                              const glm::vec3& camPos) const noexcept {
    int   bestIdx  = -1;
    float bestDist = std::numeric_limits<float>::max();

    for (size_t i = 0; i < m_nodes.size(); ++i) {
        const glm::vec3 center = glm::vec3(m_nodes[i]) + glm::vec3(0.5f);
        const float     t      = glm::dot(center - rayOrigin, rayDir);
        if (t <= 0.1f) continue;

        const glm::vec3 closest   = rayOrigin + rayDir * t;
        const float     camDist   = glm::length(center - camPos);
        const float     hitRadius = std::clamp(camDist * 0.042f, 0.55f, 2.2f);
        const float     perpDist  = glm::length(closest - center);
        if (perpDist <= hitRadius && t < bestDist) {
            bestDist = t;
            bestIdx  = static_cast<int>(i);
        }
    }
    return bestIdx;
}

uint64_t SplineTool::computeStateHash(const BlockPalette& palette, BlockId activeHotbarBlock) const noexcept {
    uint64_t h = 14695981039346656037ull;
    h = fnvMix(h, static_cast<uint64_t>(m_settings.profile));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.radius));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.height));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.hollow ? 1u : 0u));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.snapToTerrain ? 1u : 0u));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.addParapet ? 1u : 0u));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.addPillars ? 1u : 0u));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.pillarSpacing));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.closedLoop ? 1u : 0u));
    h = fnvMix(h, static_cast<uint64_t>(m_nodes.size()));
    for (const glm::ivec3& n : m_nodes) {
        h = fnvMix(h, static_cast<uint64_t>(static_cast<uint32_t>(n.x)));
        h = fnvMix(h, static_cast<uint64_t>(static_cast<uint32_t>(n.y)));
        h = fnvMix(h, static_cast<uint64_t>(static_cast<uint32_t>(n.z)));
    }
    h = fnvMix(h, static_cast<uint64_t>(activeHotbarBlock));
    h = fnvMix(h, static_cast<uint64_t>(palette.mode));
    h = fnvMix(h, floatBits(palette.noiseScale));
    h = fnvMix(h, floatBits(palette.slopeJitterDeg));
    h = fnvMix(h, static_cast<uint64_t>(palette.seed));
    h = fnvMix(h, static_cast<uint64_t>(palette.entries.size()));
    for (const auto& e : palette.entries) {
        h = fnvMix(h, static_cast<uint64_t>(e.blockId));
        h = fnvMix(h, floatBits(e.weight));
    }
    return h;
}

void SplineTool::rebuildCurveAndPreview(const World&         world,
                                        const BlockPalette&  palette,
                                        BlockId              activeHotbarBlock,
                                        const BlockRegistry& registry) {
    m_sampledCurve.clear();
    if (m_nodes.size() < 2u) {
        m_previewBuffer.clear();
        m_previewDirty = false;
        return;
    }

    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const size_t n        = m_nodes.size();
    const bool   loop     = m_settings.closedLoop && (n >= 3u);
    const size_t segCount = loop ? n : (n - 1u);

    auto getCtrl = [&](int i) noexcept -> glm::vec3 {
        if (loop) {
            const int wi = ((i % static_cast<int>(n)) + static_cast<int>(n)) % static_cast<int>(n);
            return glm::vec3(m_nodes[static_cast<size_t>(wi)]) + glm::vec3(0.5f);
        }
        if (i < 0) {
            return 2.0f * (glm::vec3(m_nodes[0]) + glm::vec3(0.5f)) - (glm::vec3(m_nodes[1]) + glm::vec3(0.5f));
        }
        if (i >= static_cast<int>(n)) {
            return 2.0f * (glm::vec3(m_nodes[n - 1]) + glm::vec3(0.5f)) - (glm::vec3(m_nodes[n - 2]) + glm::vec3(0.5f));
        }
        return glm::vec3(m_nodes[static_cast<size_t>(i)]) + glm::vec3(0.5f);
    };

    m_sampledCurve.reserve(segCount * 24u);
    for (size_t seg = 0; seg < segCount; ++seg) {
        const glm::vec3 p0 = getCtrl(static_cast<int>(seg) - 1);
        const glm::vec3 p1 = getCtrl(static_cast<int>(seg));
        const glm::vec3 p2 = getCtrl(static_cast<int>(seg) + 1);
        const glm::vec3 p3 = getCtrl(static_cast<int>(seg) + 2);

        const float approxLen = glm::length(p2 - p1);
        const int   steps     = std::clamp(static_cast<int>(std::ceil(approxLen * 2.5f)), 4, 240);
        const int   endK      = (!loop && seg + 1 == segCount) ? steps : (steps - 1);
        for (int k = 0; k <= endK; ++k) {
            const float t = static_cast<float>(k) / static_cast<float>(steps);
            m_sampledCurve.push_back(evalCatmullRom(p0, p1, p2, p3, t));
        }
    }

    if (m_sampledCurve.size() < 2u) {
        m_previewBuffer.clear();
        m_previewDirty = false;
        return;
    }

    // Optional terrain-surface projection (Road / Wall / ground-hugging Tube)
    const bool doSnap = m_settings.snapToTerrain && (m_settings.profile != SplineProfile::Bridge);
    if (doSnap) {
        std::vector<float> snappedY(m_sampledCurve.size(), 0.0f);
        for (size_t i = 0; i < m_sampledCurve.size(); ++i) {
            const glm::ivec3 p = glm::ivec3(glm::floor(m_sampledCurve[i]));
            int sy = p.y;
            if (findSurfaceNearY(world, registry, p.x, p.z, p.y, 24, minWorldY, maxWorldY, sy)) {
                snappedY[i] = static_cast<float>(sy) + 0.5f;
            } else {
                snappedY[i] = m_sampledCurve[i].y;
            }
        }
        // Light 5-tap moving average keeps hill transitions smooth
        for (size_t i = 0; i < m_sampledCurve.size(); ++i) {
            float sum = 0.0f;
            float w   = 0.0f;
            for (int k = -2; k <= 2; ++k) {
                const int j = std::clamp(static_cast<int>(i) + k, 0, static_cast<int>(snappedY.size()) - 1);
                const float wt = (k == 0) ? 2.0f : 1.0f;
                sum += snappedY[static_cast<size_t>(j)] * wt;
                w += wt;
            }
            m_sampledCurve[i].y = sum / w;
        }
    }

    // Rasterize lofted profile into a sparse world-coord map first so arbitrary spline extents stay compact
    constexpr size_t kMaxRasterVoxels = 140'000u;
    std::unordered_map<glm::ivec3, uint8_t, IVec3Hash> voxelTags; // 1 = deck/body, 2 = parapet/pillar
    voxelTags.reserve(std::min<size_t>(m_sampledCurve.size() * 16u, kMaxRasterVoxels));

    auto putVoxel = [&](const glm::ivec3& wp, uint8_t tag) {
        if (wp.y < minWorldY || wp.y > maxWorldY) return;
        if (voxelTags.size() >= kMaxRasterVoxels) return;
        auto it = voxelTags.find(wp);
        if (it == voxelTags.end()) {
            voxelTags.emplace(wp, tag);
        } else if (tag == 1u) {
            // Main body overrides parapet/pillar
            it->second = 1u;
        }
    };

    const int   rad          = std::clamp(m_settings.radius, (m_settings.profile == SplineProfile::Wall) ? 0 : 1, 12);
    const int   height       = std::clamp(m_settings.height, 1, 16);
    const float pillarStep   = static_cast<float>(std::clamp(m_settings.pillarSpacing, 4, 24));
    float       accumArcLen  = 0.0f;
    float       nextPillarAt = pillarStep * 0.65f;

    for (size_t i = 0; i < m_sampledCurve.size(); ++i) {
        const glm::vec3 cur = m_sampledCurve[i];
        const glm::vec3 prev = (i > 0) ? m_sampledCurve[i - 1] : cur;
        const glm::vec3 next = (i + 1 < m_sampledCurve.size()) ? m_sampledCurve[i + 1] : cur;

        if (i > 0) {
            accumArcLen += glm::length(cur - prev);
        }

        glm::vec3 tangent = next - prev;
        if (glm::dot(tangent, tangent) < 1e-6f) tangent = { 1.0f, 0.0f, 0.0f };
        else tangent = glm::normalize(tangent);

        glm::vec3 horizTan{ tangent.x, 0.0f, tangent.z };
        if (glm::dot(horizTan, horizTan) < 1e-5f) horizTan = { 1.0f, 0.0f, 0.0f };
        else horizTan = glm::normalize(horizTan);
        const glm::vec3 right{ -horizTan.z, 0.0f, horizTan.x };

        const int cy = static_cast<int>(std::floor(cur.y));

        switch (m_settings.profile) {
            case SplineProfile::Tube: {
                const float outerR = static_cast<float>(rad) + 0.35f;
                const float innerR = (m_settings.hollow && rad >= 2) ? (static_cast<float>(rad) - 1.0f) : -1.0f;
                const int   ri     = static_cast<int>(std::ceil(outerR));
                const glm::ivec3 cp = glm::ivec3(glm::floor(cur));
                for (int dy = -ri; dy <= ri; ++dy) {
                    for (int dz = -ri; dz <= ri; ++dz) {
                        for (int dx = -ri; dx <= ri; ++dx) {
                            const glm::vec3 vpos = glm::vec3(cp + glm::ivec3(dx, dy, dz)) + glm::vec3(0.5f);
                            const float     d    = glm::length(vpos - cur);
                            if (d <= outerR && (innerR < 0.0f || d >= innerR)) {
                                putVoxel(cp + glm::ivec3(dx, dy, dz), 1u);
                            }
                        }
                    }
                }
                break;
            }
            case SplineProfile::Road: {
                const int stepsAcross = std::max(1, rad * 2 + 1);
                for (int u = -rad; u <= rad; ++u) {
                    // Sub-sample half steps to avoid diagonal hairline gaps on 45-degree turns
                    for (int sub = 0; sub < 2; ++sub) {
                        const float uf = static_cast<float>(u) + (sub == 1 && u < rad ? 0.5f : 0.0f);
                        const glm::vec3 sp = cur + right * uf;
                        const int wx = static_cast<int>(std::floor(sp.x));
                        const int wz = static_cast<int>(std::floor(sp.z));
                        for (int dy = 0; dy < height; ++dy) {
                            putVoxel({ wx, cy - dy, wz }, 1u);
                        }
                    }
                }
                (void)stepsAcross;
                break;
            }
            case SplineProfile::Bridge: {
                const int deckThickness = std::clamp(height, 1, 6);
                for (int u = -rad; u <= rad; ++u) {
                    for (int sub = 0; sub < 2; ++sub) {
                        const float uf = static_cast<float>(u) + (sub == 1 && u < rad ? 0.5f : 0.0f);
                        const glm::vec3 sp = cur + right * uf;
                        const int wx = static_cast<int>(std::floor(sp.x));
                        const int wz = static_cast<int>(std::floor(sp.z));
                        for (int dy = 0; dy < deckThickness; ++dy) {
                            putVoxel({ wx, cy - dy, wz }, 1u);
                        }
                        if (m_settings.addParapet && std::abs(u) == rad && sub == 0) {
                            putVoxel({ wx, cy + 1, wz }, 2u);
                        }
                    }
                }

                // Periodic support pillars descending from bridge underside to solid terrain
                if (m_settings.addPillars && accumArcLen >= nextPillarAt && i + 2 < m_sampledCurve.size()) {
                    nextPillarAt = accumArcLen + pillarStep;
                    const int pillarHalf = (rad >= 3) ? (rad - 1) : 0;
                    const int offsets[2] = { -pillarHalf, pillarHalf };
                    const int count      = (pillarHalf > 0) ? 2 : 1;
                    for (int pIdx = 0; pIdx < count; ++pIdx) {
                        const glm::vec3 pp = cur + right * static_cast<float>(offsets[pIdx]);
                        const int px = static_cast<int>(std::floor(pp.x));
                        const int pz = static_cast<int>(std::floor(pp.z));
                        for (int depth = deckThickness; depth <= deckThickness + 48; ++depth) {
                            const int py = cy - depth;
                            if (py < minWorldY) break;
                            if (registry.get(world.getBlock({ px, py, pz })).isSolid) {
                                break;
                            }
                            putVoxel({ px, py, pz }, 2u);
                        }
                    }
                }
                break;
            }
            case SplineProfile::Wall: {
                for (int u = -rad; u <= rad; ++u) {
                    const glm::vec3 sp = cur + right * static_cast<float>(u);
                    const int wx = static_cast<int>(std::floor(sp.x));
                    const int wz = static_cast<int>(std::floor(sp.z));
                    for (int dy = 0; dy < height; ++dy) {
                        putVoxel({ wx, cy + dy, wz }, 1u);
                    }
                }
                break;
            }
        }
    }

    // Hollow tube pass: carve strictly interior cells along curve centerline if hollow was requested
    if (m_settings.profile == SplineProfile::Tube && m_settings.hollow && rad >= 2) {
        const float carveR = std::max(0.5f, static_cast<float>(rad) - 1.15f);
        const int   ri     = static_cast<int>(std::ceil(carveR));
        for (const glm::vec3& cur : m_sampledCurve) {
            const glm::ivec3 cp = glm::ivec3(glm::floor(cur));
            for (int dy = -ri; dy <= ri; ++dy) {
                for (int dz = -ri; dz <= ri; ++dz) {
                    for (int dx = -ri; dx <= ri; ++dx) {
                        const glm::ivec3 wp = cp + glm::ivec3(dx, dy, dz);
                        const float      d  = glm::length(glm::vec3(wp) + glm::vec3(0.5f) - cur);
                        if (d < carveR) {
                            voxelTags.erase(wp);
                        }
                    }
                }
            }
        }
    }

    if (voxelTags.empty()) {
        m_previewBuffer.clear();
        m_previewDirty = false;
        return;
    }

    glm::ivec3 minP{ std::numeric_limits<int>::max() };
    glm::ivec3 maxP{ std::numeric_limits<int>::lowest() };
    for (const auto& [wp, tag] : voxelTags) {
        minP = glm::min(minP, wp);
        maxP = glm::max(maxP, wp);
    }

    const glm::ivec3 dims = maxP - minP + glm::ivec3(1);
    if (!m_previewBuffer.allocate(dims)) {
        m_previewBuffer.clear();
        m_previewDirty = false;
        return;
    }
    m_previewOrigin = minP;

    for (const auto& [wp, tag] : voxelTags) {
        const float slopeDeg = (tag == 2u) ? 90.0f : 0.0f;
        const BlockId bid    = palette.sample(wp, slopeDeg, activeHotbarBlock, Block::Stone, registry);
        m_previewBuffer.setVoxel(wp - minP, bid, true);
    }

    m_lastBuiltHash = computeStateHash(palette, activeHotbarBlock);
    m_previewDirty  = false;
}

void SplineTool::ensurePreviewBuilt(const World&         world,
                                    const BlockPalette&  palette,
                                    BlockId              activeHotbarBlock,
                                    const BlockRegistry& registry) {
    if (m_nodes.size() < 2u) {
        if (!m_previewBuffer.empty()) m_previewBuffer.clear();
        m_sampledCurve.clear();
        m_previewDirty = false;
        return;
    }
    const uint64_t curHash = computeStateHash(palette, activeHotbarBlock);
    if (m_previewDirty || curHash != m_lastBuiltHash) {
        rebuildCurveAndPreview(world, palette, activeHotbarBlock, registry);
    }
}

uint32_t SplineTool::commitSpline(World&                world,
                                  const BlockPalette&   palette,
                                  BlockId               activeHotbarBlock,
                                  const BlockMask&      mask,
                                  const VoxelSelection& selection,
                                  const BlockRegistry&  registry,
                                  EditHistory&          history,
                                  const SymmetryState*  optSymmetry) {
    if (m_nodes.size() < 2u) return 0;
    ensurePreviewBuilt(world, palette, activeHotbarBlock, registry);
    if (m_previewBuffer.empty()) return 0;

    const BlockMask*      useMask = (m_settings.respectMask && mask.enabled) ? &mask : nullptr;
    const VoxelSelection* useSel  = (!selection.empty()) ? &selection : nullptr;
    const std::string     label   = std::string("Spline: ") + profileName(m_settings.profile);

    return m_previewBuffer.commitToWorld(
        world,
        m_previewOrigin,
        true,
        useMask,
        registry,
        history,
        label,
        1,
        { 0, 0, 0 },
        useSel,
        optSymmetry);
}

void SplineTool::onUpdate(const EditorFrameInput& input, EditorContext& ctx) {
    m_lastCamPos   = input.cameraPos;
    m_lastHoverHit = input.hoverHit;

    // 1. Update MoveOnly Gizmo on the currently selected spline control node
    if (m_selectedNode >= 0 && m_selectedNode < static_cast<int>(m_nodes.size())) {
        const glm::vec3 nMin = glm::vec3(m_nodes[static_cast<size_t>(m_selectedNode)]);
        const glm::vec3 nMax = nMin + glm::vec3(1.0f);

        const GizmoDragDelta drag = m_gizmo.update(
            nMin,
            nMax,
            false,
            input.cameraPos,
            input.rayOrigin,
            input.rayDir,
            input.lmbDown,
            input.lmbPressed,
            input.allowStartAction);

        if (drag.handle != GizmoHandle::None && drag.intDelta != 0 && TransformGizmo3D::isMoveHandle(drag.handle)) {
            const glm::ivec3 step = glm::ivec3(glm::round(TransformGizmo3D::handleAxis(drag.handle))) * drag.intDelta;
            setNodePosition(m_selectedNode, m_nodes[static_cast<size_t>(m_selectedNode)] + step);
            ensurePreviewBuilt(ctx.world, ctx.palette, input.activeHotbarBlock, ctx.registry);
            return;
        }
        if (m_gizmo.isDragging()) {
            ensurePreviewBuilt(ctx.world, ctx.palette, input.activeHotbarBlock, ctx.registry);
            return;
        }
    } else {
        m_gizmo.reset();
    }

    // 2. LMB click: pick existing node first, otherwise append new control node at terrain hit
    if (input.allowStartAction && input.lmbPressed && !m_gizmo.isHoveredOrDragging()) {
        const int picked = pickNodeByRay(input.rayOrigin, input.rayDir, input.cameraPos);
        if (picked >= 0) {
            selectNode(picked);
        } else if (input.hoverHit.hit) {
            const glm::ivec3 pos = input.shiftDown
                                       ? input.hoverHit.blockPos
                                       : (input.hoverHit.blockPos + input.hoverHit.faceNormal);
            addNode(pos);
        }
    }

    ensurePreviewBuilt(ctx.world, ctx.palette, input.activeHotbarBlock, ctx.registry);
}

void SplineTool::appendPreviewLines(const World& /*world*/, DebugLineBatch& outLines) const {
    // Draw smooth Catmull-Rom centerline curve
    if (m_sampledCurve.size() >= 2u) {
        const glm::vec4 curveCol{ 1.0f, 0.84f, 0.25f, 0.96f };
        for (size_t i = 1; i < m_sampledCurve.size(); ++i) {
            outLines.addLine(m_sampledCurve[i - 1], m_sampledCurve[i], curveCol);
        }
    }

    // Draw control polygon faintly when >= 2 nodes
    if (m_nodes.size() >= 2u) {
        const glm::vec4 polyCol{ 0.35f, 0.78f, 1.0f, 0.40f };
        for (size_t i = 1; i < m_nodes.size(); ++i) {
            outLines.addLine(glm::vec3(m_nodes[i - 1]) + glm::vec3(0.5f),
                             glm::vec3(m_nodes[i]) + glm::vec3(0.5f),
                             polyCol);
        }
    }

    // Draw control node cubes in overlay mode so nodes inside thick bridges/tubes stay clearly clickable
    {
        const DebugLineBatch::OverlayScope overlayScope(outLines);
        for (size_t i = 0; i < m_nodes.size(); ++i) {
            const bool      sel  = (static_cast<int>(i) == m_selectedNode);
            const glm::vec3 p    = glm::vec3(m_nodes[i]);
            const glm::vec4 col  = sel ? glm::vec4(1.0f, 0.45f, 0.14f, 1.0f) : glm::vec4(0.22f, 0.92f, 1.0f, 0.92f);
            const float     pad  = sel ? 0.08f : 0.02f;
            outLines.addBox(p - glm::vec3(pad), p + glm::vec3(1.0f + pad), col);
        }
    }

    // Draw 3D Gizmo on selected node
    if (m_selectedNode >= 0 && m_selectedNode < static_cast<int>(m_nodes.size())) {
        const glm::vec3 nMin = glm::vec3(m_nodes[static_cast<size_t>(m_selectedNode)]);
        m_gizmo.appendLines(nMin, nMin + glm::vec3(1.0f), false, m_lastCamPos, outLines);
    }

    // Hover target indicator for next node placement
    if (m_lastHoverHit.hit && !m_gizmo.isHoveredOrDragging()) {
        const glm::vec3 p = glm::vec3(m_lastHoverHit.blockPos + m_lastHoverHit.faceNormal);
        outLines.addBox(p, p + glm::vec3(1.0f), { 1.0f, 0.84f, 0.25f, 0.65f });
    }
}

} // namespace voxel
