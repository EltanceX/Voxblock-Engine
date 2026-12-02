#include "voxel/editor/extrude_tool.h"

#include <glm/common.hpp>
#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <queue>
#include <string>
#include <unordered_set>

namespace voxel {

namespace {

struct IVec2Hash {
    size_t operator()(const glm::ivec2& v) const noexcept {
        const uint64_t a = static_cast<uint64_t>(static_cast<uint32_t>(v.x));
        const uint64_t b = static_cast<uint64_t>(static_cast<uint32_t>(v.y));
        return static_cast<size_t>((a << 32u) ^ b);
    }
};

void buildTangentAxes(const glm::ivec3& normal, glm::ivec3& outU, glm::ivec3& outV) noexcept {
    if (std::abs(normal.x) > 0) {
        outU = { 0, 1, 0 };
        outV = { 0, 0, 1 };
    } else if (std::abs(normal.y) > 0) {
        outU = { 1, 0, 0 };
        outV = { 0, 0, 1 };
    } else {
        outU = { 1, 0, 0 };
        outV = { 0, 1, 0 };
    }
}

std::optional<float> projectRayOntoNormalAxis(const glm::vec3& rayOrigin,
                                              const glm::vec3& rayDir,
                                              const glm::vec3& anchorPos,
                                              const glm::vec3& axisDir) noexcept {
    const glm::vec3 w0    = anchorPos - rayOrigin;
    const float     b     = glm::dot(axisDir, rayDir);
    const float     d     = glm::dot(axisDir, w0);
    const float     e     = glm::dot(rayDir, w0);
    const float     denom = 1.0f - b * b;
    if (denom < 1e-4f) {
        return std::nullopt;
    }
    return (b * e - d) / denom;
}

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

void appendFaceQuadOutline(DebugLineBatch&   outLines,
                           const glm::ivec3& blockPos,
                           const glm::ivec3& normal,
                           const glm::vec4&  color) {
    glm::ivec3 uAxis{}, vAxis{};
    buildTangentAxes(normal, uAxis, vAxis);

    const glm::vec3 n = glm::vec3(normal);
    const glm::vec3 u = glm::vec3(uAxis);
    const glm::vec3 v = glm::vec3(vAxis);

    // Base corner of the block face shifted slightly outward to avoid Z-fighting
    glm::vec3 base = glm::vec3(blockPos);
    if (normal.x > 0) base.x += 1.0f;
    if (normal.y > 0) base.y += 1.0f;
    if (normal.z > 0) base.z += 1.0f;
    base += n * 0.015f;

    const glm::vec3 p0 = base;
    const glm::vec3 p1 = base + u;
    const glm::vec3 p2 = base + u + v;
    const glm::vec3 p3 = base + v;

    outLines.addLine(p0, p1, color);
    outLines.addLine(p1, p2, color);
    outLines.addLine(p2, p3, color);
    outLines.addLine(p3, p0, color);
}

} // namespace

void ExtrudeTool::onReset() {
    cancelDrag();
    m_hasHover = false;
    m_hoverCells.clear();
    m_hoverDirty   = true;
    m_lastModified = 0;
}

void ExtrudeTool::cancelDrag() noexcept {
    m_dragging  = false;
    m_dragSteps = 0;
    m_dragCells.clear();
    m_previewBuffer.clear();
}

bool ExtrudeTool::onAdjustSize(float delta) {
    const int step = (delta > 0.0f) ? 2 : ((delta < 0.0f) ? -2 : 0);
    if (step == 0) return false;
    m_settings.maxRadius = std::clamp(m_settings.maxRadius + step, 2, 48);
    m_hoverDirty         = true;
    return true;
}

void ExtrudeTool::collectCoplanarFace(const World&                  world,
                                      const BlockRegistry&          registry,
                                      const glm::ivec3&             seedPos,
                                      const glm::ivec3&             faceNormal,
                                      std::vector<ExtrudeSeedCell>& outCells) const {
    outCells.clear();
    if (faceNormal == glm::ivec3(0, 0, 0)) return;

    const BlockId seedBlock = world.getBlock(seedPos);
    if (!registry.get(seedBlock).isSolid) return;
    if (registry.get(world.getBlock(seedPos + faceNormal)).isSolid) return;

    glm::ivec3 uAxis{}, vAxis{};
    buildTangentAxes(faceNormal, uAxis, vAxis);

    const int      maxRad   = std::clamp(m_settings.maxRadius, 2, 48);
    const uint32_t maxFaces = std::clamp(m_settings.maxFaces, 16u, 8192u);

    std::queue<glm::ivec2>                q;
    std::unordered_set<glm::ivec2, IVec2Hash> visited;
    visited.reserve(std::min<size_t>(maxFaces * 2u, 4096u));

    q.push({ 0, 0 });
    visited.insert({ 0, 0 });

    static constexpr glm::ivec2 kDirs[4] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };

    while (!q.empty() && outCells.size() < maxFaces) {
        const glm::ivec2 uv = q.front();
        q.pop();

        const glm::ivec3 wp  = seedPos + uAxis * uv.x + vAxis * uv.y;
        const BlockId    cur = world.getBlock(wp);
        if (m_settings.matchSameBlock) {
            if (cur != seedBlock) continue;
        } else {
            if (!registry.get(cur).isSolid) continue;
        }
        // Must have an exposed face in the extrusion normal direction
        if (registry.get(world.getBlock(wp + faceNormal)).isSolid) {
            continue;
        }

        outCells.push_back(ExtrudeSeedCell{ wp, cur });

        for (const glm::ivec2& d : kDirs) {
            const glm::ivec2 nxt = uv + d;
            if (std::abs(nxt.x) > maxRad || std::abs(nxt.y) > maxRad) continue;
            if (visited.insert(nxt).second) {
                q.push(nxt);
            }
        }
    }
}

uint32_t ExtrudeTool::applyExtrudeCells(const std::vector<ExtrudeSeedCell>& cells,
                                        const glm::ivec3&                   faceNormal,
                                        int                                 signedSteps,
                                        World&                              world,
                                        const BlockPalette&                 palette,
                                        BlockId                             activeHotbarBlock,
                                        const BlockMask&                    mask,
                                        const VoxelSelection&               selection,
                                        const BlockRegistry&                registry,
                                        EditHistory&                        history,
                                        const SymmetryState*                optSymmetry) {
    if (cells.empty() || signedSteps == 0 || faceNormal == glm::ivec3(0, 0, 0)) {
        return 0;
    }

    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const bool            useMask = (m_settings.respectMask && mask.enabled);
    const VoxelSelection* optSel  = (!selection.empty()) ? &selection : nullptr;
    const float           slope   = BlockMask::slopeDegFromNormal(glm::vec3(faceNormal));

    std::vector<VoxelBlockEdit> edits;
    edits.reserve(cells.size() * static_cast<size_t>(std::abs(signedSteps)));

    if (signedSteps > 0) {
        for (int step = 1; step <= signedSteps; ++step) {
            const glm::ivec3 offset = faceNormal * step;
            for (const ExtrudeSeedCell& cell : cells) {
                const glm::ivec3 wp = cell.pos + offset;
                if (wp.y < minWorldY || wp.y > maxWorldY) continue;
                const BlockId cur = world.getBlock(wp);
                const BlockId bid = m_settings.usePaletteOnExtend
                                        ? palette.sample(wp, slope, activeHotbarBlock, cell.blockId, registry)
                                        : cell.blockId;
                if (cur == bid) continue;
                if (useMask && !mask.matches(wp, cur, slope, -1, registry, world, optSel)) {
                    continue;
                }
                edits.push_back(VoxelBlockEdit{ wp, bid });
            }
        }
    } else {
        const int depth = -signedSteps;
        for (int step = 0; step < depth; ++step) {
            const glm::ivec3 offset = -faceNormal * step;
            for (const ExtrudeSeedCell& cell : cells) {
                const glm::ivec3 wp = cell.pos + offset;
                if (wp.y < minWorldY || wp.y > maxWorldY) continue;
                const BlockId cur = world.getBlock(wp);
                if (cur == Block::Air) continue;
                if (useMask && !mask.matches(wp, cur, slope, -1, registry, world, optSel)) {
                    continue;
                }
                edits.push_back(VoxelBlockEdit{ wp, Block::Air });
            }
        }
    }

    if (edits.empty()) return 0;

    std::vector<VoxelBlockUndoEntry> undoEntries;
    const uint32_t modified = SymmetryState::applyEditsOptional(optSymmetry, world, edits, &undoEntries, &registry);
    if (modified > 0 && !undoEntries.empty()) {
        const std::string label = (signedSteps > 0)
                                      ? ("Extrude +" + std::to_string(signedSteps))
                                      : ("Extrude " + std::to_string(signedSteps));
        history.pushEdits(label, undoEntries);
    }
    m_lastModified = modified;
    return modified;
}

uint32_t ExtrudeTool::extrudeAtFace(const glm::ivec3&     seedPos,
                                    const glm::ivec3&     faceNormal,
                                    int                   signedSteps,
                                    World&                world,
                                    const BlockPalette&   palette,
                                    BlockId               activeHotbarBlock,
                                    const BlockMask&      mask,
                                    const VoxelSelection& selection,
                                    const BlockRegistry&  registry,
                                    EditHistory&          history,
                                    const SymmetryState*  optSymmetry) {
    std::vector<ExtrudeSeedCell> cells;
    collectCoplanarFace(world, registry, seedPos, faceNormal, cells);
    m_hoverDirty = true;
    return applyExtrudeCells(cells, faceNormal, signedSteps, world, palette, activeHotbarBlock, mask, selection, registry, history, optSymmetry);
}

void ExtrudeTool::rebuildDragGhostPreview(const BlockPalette&  palette,
                                          BlockId              activeHotbarBlock,
                                          const BlockRegistry& registry) {
    if (!m_dragging || m_dragSteps <= 0 || m_dragCells.empty()) {
        m_previewBuffer.clear();
        return;
    }

    glm::ivec3 minP{ std::numeric_limits<int>::max() };
    glm::ivec3 maxP{ std::numeric_limits<int>::lowest() };
    for (const ExtrudeSeedCell& cell : m_dragCells) {
        const glm::ivec3 p1 = cell.pos + m_dragNormal;
        const glm::ivec3 pN = cell.pos + m_dragNormal * m_dragSteps;
        minP = glm::min(minP, glm::min(p1, pN));
        maxP = glm::max(maxP, glm::max(p1, pN));
    }

    const glm::ivec3 dims = maxP - minP + glm::ivec3(1);
    if (!m_previewBuffer.allocate(dims)) {
        m_previewBuffer.clear();
        return;
    }
    m_previewOrigin = minP;

    const float slope = BlockMask::slopeDegFromNormal(glm::vec3(m_dragNormal));
    for (int step = 1; step <= m_dragSteps; ++step) {
        const glm::ivec3 offset = m_dragNormal * step;
        for (const ExtrudeSeedCell& cell : m_dragCells) {
            const glm::ivec3 wp  = cell.pos + offset;
            const BlockId    bid = m_settings.usePaletteOnExtend
                                       ? palette.sample(wp, slope, activeHotbarBlock, cell.blockId, registry)
                                       : cell.blockId;
            m_previewBuffer.setVoxel(wp - minP, bid, true);
        }
    }
}

void ExtrudeTool::onUpdate(const EditorFrameInput& input, EditorContext& ctx) {
    // 1. Active drag update & commit on release
    if (m_dragging) {
        if (!input.lmbDown) {
            const int finalSteps = (m_dragSteps != 0) ? m_dragSteps : (m_dragShift ? -1 : 1);
            applyExtrudeCells(m_dragCells,
                              m_dragNormal,
                              finalSteps,
                              ctx.world,
                              ctx.palette,
                              input.activeHotbarBlock,
                              ctx.mask,
                              ctx.selection,
                              ctx.registry,
                              ctx.history,
                              &ctx.symmetry);
            cancelDrag();
            m_hoverDirty = true;
            return;
        }

        const auto proj = projectRayOntoNormalAxis(
            input.rayOrigin, input.rayDir, m_dragAnchorWorld, glm::vec3(m_dragNormal));
        if (proj.has_value()) {
            const int maxD  = std::clamp(m_settings.maxDepth, 1, 48);
            const int steps = std::clamp(static_cast<int>(std::lround(*proj - m_dragStartT)), -maxD, maxD);
            if (steps != m_dragSteps) {
                m_dragSteps = steps;
                rebuildDragGhostPreview(ctx.palette, input.activeHotbarBlock, ctx.registry);
            }
        }
        return;
    }

    // 2. Refresh hover coplanar patch when hovered block/face changes
    if (input.hoverHit.hit && input.hoverHit.faceNormal != glm::ivec3(0, 0, 0)) {
        if (!m_hasHover || m_hoverDirty ||
            m_hoverSeedPos != input.hoverHit.blockPos ||
            m_hoverNormal != input.hoverHit.faceNormal) {
            m_hasHover     = true;
            m_hoverSeedPos = input.hoverHit.blockPos;
            m_hoverNormal  = input.hoverHit.faceNormal;
            collectCoplanarFace(ctx.world, ctx.registry, m_hoverSeedPos, m_hoverNormal, m_hoverCells);
            m_hoverDirty   = false;
        }
    } else {
        m_hasHover = false;
        m_hoverCells.clear();
    }

    // 3. LMB press starts interactive normal drag (or single-click +/-1 if released without dragging)
    if (input.allowStartAction && input.lmbPressed && m_hasHover && !m_hoverCells.empty()) {
        m_dragging        = true;
        m_dragShift       = input.shiftDown;
        m_dragNormal      = m_hoverNormal;
        m_dragCells       = m_hoverCells;
        m_dragAnchorWorld = glm::vec3(m_hoverSeedPos) + glm::vec3(0.5f) + glm::vec3(m_hoverNormal) * 0.5f;
        m_dragSteps       = 0;
        const auto proj   = projectRayOntoNormalAxis(
            input.rayOrigin, input.rayDir, m_dragAnchorWorld, glm::vec3(m_dragNormal));
        m_dragStartT = proj.value_or(0.0f);
        m_previewBuffer.clear();
    }
}

void ExtrudeTool::appendPreviewLines(const World& /*world*/, DebugLineBatch& outLines) const {
    if (m_dragging && !m_dragCells.empty()) {
        const glm::vec4 col = (m_dragSteps < 0)
                                  ? glm::vec4(1.0f, 0.34f, 0.24f, 0.96f)
                                  : glm::vec4(1.0f, 0.86f, 0.26f, 0.96f);

        // Draw bounding box of the extruded / recessed volume
        glm::ivec3 minP{ std::numeric_limits<int>::max() };
        glm::ivec3 maxP{ std::numeric_limits<int>::lowest() };
        const int previewDepth = (m_dragSteps != 0) ? m_dragSteps : (m_dragShift ? -1 : 1);
        for (const ExtrudeSeedCell& c : m_dragCells) {
            const glm::ivec3 pA = (previewDepth > 0) ? (c.pos + m_dragNormal) : c.pos;
            const glm::ivec3 pB = (previewDepth > 0)
                                      ? (c.pos + m_dragNormal * previewDepth)
                                      : (c.pos - m_dragNormal * (std::abs(previewDepth) - 1));
            minP = glm::min(minP, glm::min(pA, pB));
            maxP = glm::max(maxP, glm::max(pA, pB));
        }
        outLines.addBox(glm::vec3(minP) - glm::vec3(0.02f), glm::vec3(maxP + glm::ivec3(1)) + glm::vec3(0.02f), col);

        // Normal axis guide line from anchor
        const glm::vec3 tip = m_dragAnchorWorld + glm::vec3(m_dragNormal) * static_cast<float>(previewDepth);
        outLines.addLine(m_dragAnchorWorld, tip, { 1.0f, 1.0f, 1.0f, 0.95f });
        return;
    }

    if (m_hasHover && !m_hoverCells.empty()) {
        // Draw crisp face highlights (stride-sampled if huge patch so debug line budget stays ultra-light)
        const size_t stride = std::max<size_t>(1u, m_hoverCells.size() / 512u);
        const glm::vec4 faceCol{ 0.30f, 0.96f, 0.68f, 0.88f };
        for (size_t i = 0; i < m_hoverCells.size(); i += stride) {
            appendFaceQuadOutline(outLines, m_hoverCells[i].pos, m_hoverNormal, faceCol);
        }

        // Draw short normal indicator at the hovered seed face
        const glm::vec3 center = glm::vec3(m_hoverSeedPos) + glm::vec3(0.5f) + glm::vec3(m_hoverNormal) * 0.52f;
        const glm::vec3 tip    = center + glm::vec3(m_hoverNormal) * 1.4f;
        outLines.addLine(center, tip, { 1.0f, 0.92f, 0.32f, 1.0f });
    }
}

} // namespace voxel
