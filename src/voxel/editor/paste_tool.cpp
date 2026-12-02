#include "voxel/editor/paste_tool.h"

#include <glm/common.hpp>

#include <algorithm>
#include <cmath>

namespace voxel {

namespace {

glm::ivec3 faceDirVector(FaceDir dir) noexcept {
    switch (dir) {
        case FaceDir::PosX: return {  1,  0,  0 };
        case FaceDir::NegX: return { -1,  0,  0 };
        case FaceDir::PosY: return {  0,  1,  0 };
        case FaceDir::NegY: return {  0, -1,  0 };
        case FaceDir::PosZ: return {  0,  0,  1 };
        case FaceDir::NegZ: return {  0,  0, -1 };
    }
    return { 1, 0, 0 };
}

} // namespace

PasteMoveTool::PasteMoveTool() {
    m_gizmo.setMode(GizmoMode::MoveOnly);
}

void PasteMoveTool::snapToHit(const RaycastHit& hit, const glm::ivec3& bufSize) noexcept {
    if (!hit.hit) return;
    const glm::ivec3 anchor = hit.blockPos + hit.faceNormal;
    glm::ivec3       nextOrigin{
        anchor.x - bufSize.x / 2,
        anchor.y,
        anchor.z - bufSize.z / 2
    };
    if (hit.faceNormal.y < 0) {
        nextOrigin.y = anchor.y - std::max(0, bufSize.y - 1);
    } else if (hit.faceNormal.x > 0) {
        nextOrigin.x = anchor.x;
    } else if (hit.faceNormal.x < 0) {
        nextOrigin.x = anchor.x - std::max(0, bufSize.x - 1);
    } else if (hit.faceNormal.z > 0) {
        nextOrigin.z = anchor.z;
    } else if (hit.faceNormal.z < 0) {
        nextOrigin.z = anchor.z - std::max(0, bufSize.z - 1);
    }
    m_origin    = nextOrigin;
    m_hasOrigin = true;
}

void PasteMoveTool::rotateClipboardY90(VoxelBuffer& clipboard, int quarterTurnsCW, const BlockRegistry* optRegistry) {
    if (clipboard.empty()) return;
    const glm::ivec3 oldSz = clipboard.size();
    clipboard.rotateY90(quarterTurnsCW, optRegistry);
    const glm::ivec3 newSz = clipboard.size();
    if (m_hasOrigin) {
        // Keep XZ center stationary while rotating in place
        m_origin.x += (oldSz.x - newSz.x) / 2;
        m_origin.z += (oldSz.z - newSz.z) / 2;
    }
}

void PasteMoveTool::flipClipboardAxis(VoxelBuffer& clipboard, int axis, const BlockRegistry* optRegistry) {
    if (clipboard.empty()) return;
    clipboard.flipAxis(axis, optRegistry);
}

glm::ivec3 PasteMoveTool::computeStackStep(const VoxelBuffer& clipboard) const noexcept {
    const glm::ivec3 sz  = clipboard.size();
    const glm::ivec3 dir = faceDirVector(m_settings.stackDirection);
    const int        gap = std::clamp(m_settings.stackGap, -8, 32);

    int axisExtent = sz.x;
    if (m_settings.stackDirection == FaceDir::PosY || m_settings.stackDirection == FaceDir::NegY) {
        axisExtent = sz.y;
    } else if (m_settings.stackDirection == FaceDir::PosZ || m_settings.stackDirection == FaceDir::NegZ) {
        axisExtent = sz.z;
    }
    const int stride = std::max(1, axisExtent + gap);
    return dir * stride;
}

void PasteMoveTool::onUpdate(const EditorFrameInput& input, EditorContext& ctx) {
    m_lastCamPos    = input.cameraPos;
    m_lastHasBuffer = !ctx.clipboard.empty();
    if (!m_lastHasBuffer) {
        m_gizmo.reset();
        return;
    }

    const glm::ivec3 sz = ctx.clipboard.size();
    m_lastBufSize       = sz;
    m_lastStackStep     = computeStackStep(ctx.clipboard);

    if (!m_hasOrigin) {
        if (input.hoverHit.hit) {
            snapToHit(input.hoverHit, sz);
        } else {
            const glm::vec3 ahead = input.cameraPos + input.rayDir * 12.0f;
            m_origin = {
                static_cast<int>(std::floor(ahead.x)) - sz.x / 2,
                static_cast<int>(std::floor(ahead.y)) - sz.y / 2,
                static_cast<int>(std::floor(ahead.z)) - sz.z / 2
            };
            m_hasOrigin = true;
        }
    }

    const glm::vec3 loW = glm::vec3(m_origin);
    const glm::vec3 hiW = glm::vec3(m_origin + sz);

    const GizmoDragDelta delta = m_gizmo.update(
        loW, hiW,
        false, // Move-only arrows for floating clipboard/blueprint placement
        input.cameraPos,
        input.rayOrigin,
        input.rayDir,
        input.lmbDown,
        input.lmbPressed,
        input.allowStartAction);

    if (delta.handle != GizmoHandle::None && delta.intDelta != 0 && TransformGizmo3D::isMoveHandle(delta.handle)) {
        const glm::ivec3 axisI = glm::ivec3(glm::round(TransformGizmo3D::handleAxis(delta.handle)));
        m_origin += axisI * delta.intDelta;
        return;
    }

    // LMB click on world voxel (when not interacting with Gizmo) snaps the floating build directly there
    if (!m_gizmo.isHoveredOrDragging() && input.lmbPressed && input.allowStartAction && input.hoverHit.hit) {
        snapToHit(input.hoverHit, sz);
    }
}

void PasteMoveTool::appendPreviewLines(const World& /*world*/, DebugLineBatch& outLines) const {
    if (!m_lastHasBuffer || !m_hasOrigin) return;

    constexpr float eps = 0.02f;
    const glm::vec3 loW = glm::vec3(m_origin);
    const glm::vec3 hiW = glm::vec3(m_origin + m_lastBufSize);

    // Primary hologram bounding frame (bright mint-emerald)
    outLines.addBox(loW - glm::vec3(eps), hiW + glm::vec3(eps), { 0.25f, 0.96f, 0.72f, 0.98f });

    // Stacked copies bounding boxes
    const int copies = std::clamp(m_settings.stackCount, 1, 32);
    for (int i = 1; i < copies; ++i) {
        const glm::vec3 off = glm::vec3(m_lastStackStep * i);
        outLines.addBox(loW + off - glm::vec3(eps), hiW + off + glm::vec3(eps), { 0.25f, 0.88f, 0.96f, 0.45f });
    }

    // 3-Axis Move Gizmo centered on primary hologram
    m_gizmo.appendLines(loW, hiW, false, m_lastCamPos, outLines);
}

} // namespace voxel
