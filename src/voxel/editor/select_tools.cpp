#include "voxel/editor/select_tools.h"

#include <glm/common.hpp>

#include <algorithm>
#include <cmath>
#include <queue>
#include <unordered_set>

namespace voxel {

namespace {

bool isVoxelExposed(const glm::ivec3& p, const BlockRegistry& registry, const World& world) {
    static constexpr glm::ivec3 kDirs[6] = {
        {  1,  0,  0 }, { -1,  0,  0 },
        {  0,  1,  0 }, {  0, -1,  0 },
        {  0,  0,  1 }, {  0,  0, -1 }
    };
    for (const auto& d : kDirs) {
        const BlockId nb = world.getBlock(p + d);
        if (nb == Block::Air || !registry.get(nb).isSolid) {
            return true;
        }
    }
    return false;
}

} // namespace

// -----------------------------------------------------------------------------
// BoxSelectTool
// -----------------------------------------------------------------------------

void BoxSelectTool::syncCornersFromSelection(const VoxelSelection& sel) noexcept {
    if (!sel.empty()) {
        m_pos1    = sel.minPos();
        m_pos2    = sel.maxPos();
        m_hasPos1 = true;
    } else {
        m_hasPos1 = false;
    }
}

void BoxSelectTool::onUpdate(const EditorFrameInput& input, EditorContext& ctx) {
    m_lastCamPos = input.cameraPos;
    m_hasHover   = input.hoverHit.hit;
    if (input.hoverHit.hit) {
        m_hoverTarget = input.altDown
            ? (input.hoverHit.blockPos + input.hoverHit.faceNormal)
            : input.hoverHit.blockPos;
    }

    // 1. Update 3D Gizmo first when a selection exists (Move works for Box & Sparse; Resize works for Box)
    if (!ctx.selection.empty() && !m_draggingBox) {
        const glm::vec3 loW = glm::vec3(ctx.selection.minPos());
        const glm::vec3 hiW = glm::vec3(ctx.selection.maxPos() + glm::ivec3(1));

        const GizmoDragDelta delta = m_gizmo.update(
            loW, hiW,
            ctx.selection.isBox(),
            input.cameraPos,
            input.rayOrigin,
            input.rayDir,
            input.lmbDown,
            input.lmbPressed,
            input.allowStartAction);

        if (delta.handle != GizmoHandle::None && delta.intDelta != 0) {
            if (TransformGizmo3D::isMoveHandle(delta.handle)) {
                const glm::ivec3 axisI = glm::ivec3(glm::round(TransformGizmo3D::handleAxis(delta.handle)));
                ctx.selection.translate(axisI * delta.intDelta);
                syncCornersFromSelection(ctx.selection);
            } else if (TransformGizmo3D::isResizeHandle(delta.handle) && ctx.selection.isBox()) {
                ctx.selection.resizeBoxFace(TransformGizmo3D::resizeHandleToFace(delta.handle), delta.intDelta);
                syncCornersFromSelection(ctx.selection);
            }
        }
    } else if (ctx.selection.empty()) {
        m_gizmo.reset();
    }

    // 2. If Gizmo is actively dragging or captured the press, skip corner placement
    if (!m_gizmo.isDragging()) {
        if (input.lmbPressed && input.allowStartAction && m_hasHover && !m_gizmo.isHoveredOrDragging()) {
            if (input.shiftDown && m_hasPos1) {
                m_pos2 = m_hoverTarget;
                ctx.selection.setBox(m_pos1, m_pos2);
            } else {
                m_pos1        = m_hoverTarget;
                m_pos2        = m_hoverTarget;
                m_hasPos1     = true;
                m_draggingBox = true;
                ctx.selection.setBox(m_pos1, m_pos2);
            }
        } else if (m_draggingBox && input.lmbDown && m_hasHover) {
            if (m_hoverTarget != m_pos2) {
                m_pos2 = m_hoverTarget;
                ctx.selection.setBox(m_pos1, m_pos2);
            }
        } else if (!input.lmbDown) {
            m_draggingBox = false;
        }
    }

    // Cache selection bounds for appendPreviewLines()
    m_lastSelValid = !ctx.selection.empty();
    m_lastSelIsBox = ctx.selection.isBox();
    if (m_lastSelValid) {
        m_lastSelMinW = glm::vec3(ctx.selection.minPos());
        m_lastSelMaxW = glm::vec3(ctx.selection.maxPos() + glm::ivec3(1));
    }
}

void BoxSelectTool::appendPreviewLines(const World& /*world*/, DebugLineBatch& outLines) const {
    // Draw hovered voxel target box when not hovering/dragging a Gizmo handle
    if (m_hasHover && !m_gizmo.isHoveredOrDragging()) {
        constexpr float eps = 0.02f;
        outLines.addBox(
            glm::vec3(m_hoverTarget) - glm::vec3(eps),
            glm::vec3(m_hoverTarget + glm::ivec3(1)) + glm::vec3(eps),
            { 1.00f, 0.90f, 0.25f, 0.95f });
    }

    if (m_lastSelValid) {
        m_gizmo.appendLines(m_lastSelMinW, m_lastSelMaxW, m_lastSelIsBox, m_lastCamPos, outLines);
    }
}

// -----------------------------------------------------------------------------
// MagicSelectTool
// -----------------------------------------------------------------------------

const char* MagicSelectTool::modeName(MagicSelectMode mode) noexcept {
    switch (mode) {
        case MagicSelectMode::SameBlock:   return "Same Block Type (3D)";
        case MagicSelectMode::SameSurface: return "Same Exposed Surface";
        case MagicSelectMode::AnySolid:    return "Any Connected Solid";
        case MagicSelectMode::FlatPlaneY:  return "Flat Y Layer (2D)";
    }
    return "Same Block Type (3D)";
}

bool MagicSelectTool::onAdjustSize(float delta) {
    m_settings.maxRadius = std::clamp(m_settings.maxRadius + static_cast<int>(std::lround(delta * 4.0f)), 4, 96);
    return true;
}

std::vector<glm::ivec3> MagicSelectTool::runFloodFill(const glm::ivec3&    seedPos,
                                                      const BlockRegistry& registry,
                                                      const World&         world,
                                                      bool&                outHitLimit) const {
    outHitLimit = false;
    std::vector<glm::ivec3> result;

    const BlockId seedBlock = world.getBlock(seedPos);
    if (seedBlock == Block::Air || registry.get(seedBlock).renderLayer == BlockRenderLayer::None) {
        return result;
    }

    const int    maxR   = std::clamp(m_settings.maxRadius, 4, 96);
    const int    maxRSq = maxR * maxR;
    const size_t cap    = static_cast<size_t>(std::clamp(m_settings.maxVoxels, 256, 200'000));

    auto matchesSeed = [&](const glm::ivec3& p) -> bool {
        const BlockId id = world.getBlock(p);
        if (id == Block::Air || registry.get(id).renderLayer == BlockRenderLayer::None) return false;
        switch (m_settings.mode) {
            case MagicSelectMode::SameBlock:
            case MagicSelectMode::FlatPlaneY:
                return id == seedBlock;
            case MagicSelectMode::SameSurface:
                return id == seedBlock && isVoxelExposed(p, registry, world);
            case MagicSelectMode::AnySolid:
                return registry.get(id).isSolid || id == seedBlock;
        }
        return false;
    };

    if (!matchesSeed(seedPos)) {
        return result;
    }

    std::unordered_set<glm::ivec3, ChunkCoordHash> visited;
    visited.reserve(std::min<size_t>(cap, 8192u));
    std::queue<glm::ivec3> q;

    visited.insert(seedPos);
    q.push(seedPos);

    static constexpr glm::ivec3 kDirs6[6] = {
        {  1,  0,  0 }, { -1,  0,  0 },
        {  0,  1,  0 }, {  0, -1,  0 },
        {  0,  0,  1 }, {  0,  0, -1 }
    };
    static constexpr glm::ivec3 kDirs4XZ[4] = {
        {  1, 0,  0 }, { -1, 0,  0 },
        {  0, 0,  1 }, {  0, 0, -1 }
    };

    while (!q.empty()) {
        const glm::ivec3 cur = q.front();
        q.pop();

        result.push_back(cur);
        if (result.size() >= cap) {
            outHitLimit = true;
            break;
        }

        auto tryEnqueue = [&](const glm::ivec3& nb) {
            const glm::ivec3 d = nb - seedPos;
            if (d.x * d.x + d.y * d.y + d.z * d.z > maxRSq) return;
            if (visited.find(nb) != visited.end()) return;
            if (!world.isPositionChunkLoaded(nb)) return;
            if (!matchesSeed(nb)) return;
            visited.insert(nb);
            q.push(nb);
        };

        if (m_settings.mode == MagicSelectMode::FlatPlaneY) {
            if (!m_settings.diagonal26) {
                for (const auto& d : kDirs4XZ) tryEnqueue(cur + d);
            } else {
                for (int dz = -1; dz <= 1; ++dz) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dz == 0) continue;
                        tryEnqueue(cur + glm::ivec3{ dx, 0, dz });
                    }
                }
            }
        } else if (!m_settings.diagonal26) {
            for (const auto& d : kDirs6) tryEnqueue(cur + d);
        } else {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0 && dz == 0) continue;
                        tryEnqueue(cur + glm::ivec3{ dx, dy, dz });
                    }
                }
            }
        }
    }

    return result;
}

void MagicSelectTool::onUpdate(const EditorFrameInput& input, EditorContext& ctx) {
    m_hasHover      = input.hoverHit.hit;
    m_hoverBlock    = input.hoverHit.blockPos;
    m_lastShiftDown = input.shiftDown;
    m_lastAltDown   = input.altDown;

    if (!input.lmbPressed || !input.allowStartAction || !input.hoverHit.hit) {
        return;
    }

    SelectionCombineMode combine = SelectionCombineMode::Replace;
    if (input.shiftDown) {
        combine = SelectionCombineMode::Union;
    } else if (input.altDown) {
        combine = SelectionCombineMode::Subtract;
    }

    bool hitLimit = false;
    const std::vector<glm::ivec3> voxels = runFloodFill(input.hoverHit.blockPos, ctx.registry, ctx.world, hitLimit);
    m_lastFloodCount = static_cast<uint32_t>(voxels.size());
    m_lastHitLimit   = hitLimit;
    ctx.selection.applyVoxelList(voxels, combine);
}

void MagicSelectTool::appendPreviewLines(const World& /*world*/, DebugLineBatch& outLines) const {
    if (!m_hasHover) return;

    glm::vec4 col{ 0.85f, 0.45f, 1.00f, 0.98f }; // Replace = violet
    if (m_lastShiftDown) {
        col = { 0.30f, 0.98f, 0.56f, 0.98f };    // Union = green
    } else if (m_lastAltDown) {
        col = { 1.00f, 0.36f, 0.32f, 0.98f };    // Subtract = red
    }

    constexpr float eps = 0.025f;
    outLines.addBox(
        glm::vec3(m_hoverBlock) - glm::vec3(eps),
        glm::vec3(m_hoverBlock + glm::ivec3(1)) + glm::vec3(eps),
        col);
    outLines.addCross(glm::vec3(m_hoverBlock) + glm::vec3(0.5f), 0.55f, { 1.0f, 1.0f, 1.0f, 0.90f });
}

} // namespace voxel
