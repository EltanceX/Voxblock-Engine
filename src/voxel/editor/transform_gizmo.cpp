#include "voxel/editor/transform_gizmo.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace voxel {

namespace {

// Distance between camera ray (O + t*D, t >= 0) and line segment [A, B]
struct RaySegHit {
    float dist = std::numeric_limits<float>::max();
    float tRay = std::numeric_limits<float>::max();
};

RaySegHit raySegmentDistance(const glm::vec3& rayOrigin,
                             const glm::vec3& rayDir,
                             const glm::vec3& segA,
                             const glm::vec3& segB) noexcept {
    const glm::vec3 u  = rayDir;
    const glm::vec3 v  = segB - segA;
    const glm::vec3 w0 = rayOrigin - segA;

    const float a     = glm::dot(u, u);
    const float b     = glm::dot(u, v);
    const float c     = glm::dot(v, v);
    const float d     = glm::dot(u, w0);
    const float e     = glm::dot(v, w0);
    const float denom = a * c - b * b;

    float tSeg = 0.0f;
    if (c <= 1e-8f) {
        tSeg = 0.0f;
    } else if (denom <= 1e-6f) {
        tSeg = std::clamp(e / c, 0.0f, 1.0f);
    } else {
        tSeg = std::clamp((a * e - b * d) / denom, 0.0f, 1.0f);
    }

    const glm::vec3 pSeg = segA + v * tSeg;
    const float     tRay = std::max(0.0f, glm::dot(pSeg - rayOrigin, u));
    const glm::vec3 pRay = rayOrigin + u * tRay;
    return { glm::length(pRay - pSeg), tRay };
}

void buildOrthoBasis(const glm::vec3& axis, glm::vec3& outU, glm::vec3& outV) noexcept {
    const glm::vec3 n   = glm::normalize(axis);
    const glm::vec3 ref = (std::abs(n.y) < 0.9f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    outU                = glm::normalize(glm::cross(ref, n));
    outV                = glm::normalize(glm::cross(n, outU));
}

void drawThickShaft(DebugLineBatch&  outLines,
                    const glm::vec3& a,
                    const glm::vec3& b,
                    const glm::vec3& u,
                    const glm::vec3& v,
                    float            halfThick,
                    const glm::vec4& color) {
    outLines.addLine(a, b, color);
    outLines.addLine(a + u * halfThick, b + u * halfThick, color);
    outLines.addLine(a - u * halfThick, b - u * halfThick, color);
    outLines.addLine(a + v * halfThick, b + v * halfThick, color);
    outLines.addLine(a - v * halfThick, b - v * halfThick, color);
}

void drawArrowHead(DebugLineBatch&  outLines,
                   const glm::vec3& tip,
                   const glm::vec3& axis,
                   const glm::vec3& u,
                   const glm::vec3& v,
                   float            headLen,
                   float            headRadius,
                   const glm::vec4& color) {
    const glm::vec3 base = tip - axis * headLen;
    const glm::vec3 c[4] = {
        base + u * headRadius,
        base + v * headRadius,
        base - u * headRadius,
        base - v * headRadius
    };
    for (int i = 0; i < 4; ++i) {
        outLines.addLine(tip, c[i], color);
        outLines.addLine(c[i], c[(i + 1) & 3], color);
    }
}

void drawFaceKnob(DebugLineBatch&  outLines,
                  const glm::vec3& center,
                  const glm::vec3& axis,
                  const glm::vec3& u,
                  const glm::vec3& v,
                  float            halfSize,
                  const glm::vec4& color) {
    const glm::vec3 a = center + u * halfSize + v * halfSize;
    const glm::vec3 b = center - u * halfSize + v * halfSize;
    const glm::vec3 c = center - u * halfSize - v * halfSize;
    const glm::vec3 d = center + u * halfSize - v * halfSize;
    outLines.addLine(a, b, color);
    outLines.addLine(b, c, color);
    outLines.addLine(c, d, color);
    outLines.addLine(d, a, color);
    // Small outward pyramid tip so direction reads clearly
    const glm::vec3 tip = center + axis * (halfSize * 1.35f);
    outLines.addLine(a, tip, color);
    outLines.addLine(b, tip, color);
    outLines.addLine(c, tip, color);
    outLines.addLine(d, tip, color);
}

} // namespace

const char* TransformGizmo3D::modeName(GizmoMode mode) noexcept {
    switch (mode) {
        case GizmoMode::MoveAndResize: return "Move + Face Resize";
        case GizmoMode::MoveOnly:      return "Move Only (3-Axis)";
        case GizmoMode::ResizeOnly:    return "Face Resize Only (6-Face)";
        case GizmoMode::Hidden:        return "Hidden";
    }
    return "Move + Face Resize";
}

const char* TransformGizmo3D::handleName(GizmoHandle handle) noexcept {
    switch (handle) {
        case GizmoHandle::None:       return "None";
        case GizmoHandle::MoveX:      return "Move X";
        case GizmoHandle::MoveY:      return "Move Y";
        case GizmoHandle::MoveZ:      return "Move Z";
        case GizmoHandle::ResizePosX: return "Resize +X";
        case GizmoHandle::ResizeNegX: return "Resize -X";
        case GizmoHandle::ResizePosY: return "Resize +Y";
        case GizmoHandle::ResizeNegY: return "Resize -Y";
        case GizmoHandle::ResizePosZ: return "Resize +Z";
        case GizmoHandle::ResizeNegZ: return "Resize -Z";
    }
    return "None";
}

glm::vec3 TransformGizmo3D::handleAxis(GizmoHandle handle) noexcept {
    switch (handle) {
        case GizmoHandle::MoveX:
        case GizmoHandle::ResizePosX: return {  1.0f,  0.0f,  0.0f };
        case GizmoHandle::ResizeNegX: return { -1.0f,  0.0f,  0.0f };
        case GizmoHandle::MoveY:
        case GizmoHandle::ResizePosY: return {  0.0f,  1.0f,  0.0f };
        case GizmoHandle::ResizeNegY: return {  0.0f, -1.0f,  0.0f };
        case GizmoHandle::MoveZ:
        case GizmoHandle::ResizePosZ: return {  0.0f,  0.0f,  1.0f };
        case GizmoHandle::ResizeNegZ: return {  0.0f,  0.0f, -1.0f };
        case GizmoHandle::None:       return {  0.0f,  1.0f,  0.0f };
    }
    return { 0.0f, 1.0f, 0.0f };
}

bool TransformGizmo3D::isMoveHandle(GizmoHandle handle) noexcept {
    return handle == GizmoHandle::MoveX || handle == GizmoHandle::MoveY || handle == GizmoHandle::MoveZ;
}

bool TransformGizmo3D::isResizeHandle(GizmoHandle handle) noexcept {
    return handle >= GizmoHandle::ResizePosX && handle <= GizmoHandle::ResizeNegZ;
}

FaceDir TransformGizmo3D::resizeHandleToFace(GizmoHandle handle) noexcept {
    switch (handle) {
        case GizmoHandle::ResizePosX: return FaceDir::PosX;
        case GizmoHandle::ResizeNegX: return FaceDir::NegX;
        case GizmoHandle::ResizePosY: return FaceDir::PosY;
        case GizmoHandle::ResizeNegY: return FaceDir::NegY;
        case GizmoHandle::ResizePosZ: return FaceDir::PosZ;
        case GizmoHandle::ResizeNegZ: return FaceDir::NegZ;
        default:                      return FaceDir::PosY;
    }
}

void TransformGizmo3D::buildHandleGeoms(const glm::vec3&         boxMinWorld,
                                        const glm::vec3&         boxMaxWorld,
                                        bool                     allowResizeHandles,
                                        const glm::vec3&         cameraPos,
                                        std::vector<HandleGeom>& outHandles) const {
    outHandles.clear();
    if (m_mode == GizmoMode::Hidden) return;

    const glm::vec3 center = (boxMinWorld + boxMaxWorld) * 0.5f;
    const float     camDist = std::max(1.0f, glm::length(center - cameraPos));
    const float     moveLen = std::clamp(camDist * 0.14f, 1.8f, 18.0f);
    const float     faceLen = std::clamp(camDist * 0.085f, 1.0f, 10.0f);

    static constexpr glm::vec4 kColX{ 0.98f, 0.28f, 0.28f, 0.98f };
    static constexpr glm::vec4 kColY{ 0.28f, 0.96f, 0.36f, 0.98f };
    static constexpr glm::vec4 kColZ{ 0.30f, 0.56f, 1.00f, 0.98f };

    if (m_mode == GizmoMode::MoveAndResize || m_mode == GizmoMode::MoveOnly) {
        outHandles.push_back({ GizmoHandle::MoveX, center, center + glm::vec3(moveLen, 0.0f, 0.0f), { 1, 0, 0 }, kColX, true });
        outHandles.push_back({ GizmoHandle::MoveY, center, center + glm::vec3(0.0f, moveLen, 0.0f), { 0, 1, 0 }, kColY, true });
        outHandles.push_back({ GizmoHandle::MoveZ, center, center + glm::vec3(0.0f, 0.0f, moveLen), { 0, 0, 1 }, kColZ, true });
    }

    if (allowResizeHandles && (m_mode == GizmoMode::MoveAndResize || m_mode == GizmoMode::ResizeOnly)) {
        const glm::vec3 fPx{ boxMaxWorld.x, center.y, center.z };
        const glm::vec3 fNx{ boxMinWorld.x, center.y, center.z };
        const glm::vec3 fPy{ center.x, boxMaxWorld.y, center.z };
        const glm::vec3 fNy{ center.x, boxMinWorld.y, center.z };
        const glm::vec3 fPz{ center.x, center.y, boxMaxWorld.z };
        const glm::vec3 fNz{ center.x, center.y, boxMinWorld.z };

        outHandles.push_back({ GizmoHandle::ResizePosX, fPx, fPx + glm::vec3( faceLen, 0, 0), {  1, 0, 0 }, kColX, false });
        outHandles.push_back({ GizmoHandle::ResizeNegX, fNx, fNx + glm::vec3(-faceLen, 0, 0), { -1, 0, 0 }, kColX, false });
        outHandles.push_back({ GizmoHandle::ResizePosY, fPy, fPy + glm::vec3(0,  faceLen, 0), { 0,  1, 0 }, kColY, false });
        outHandles.push_back({ GizmoHandle::ResizeNegY, fNy, fNy + glm::vec3(0, -faceLen, 0), { 0, -1, 0 }, kColY, false });
        outHandles.push_back({ GizmoHandle::ResizePosZ, fPz, fPz + glm::vec3(0, 0,  faceLen), { 0, 0,  1 }, kColZ, false });
        outHandles.push_back({ GizmoHandle::ResizeNegZ, fNz, fNz + glm::vec3(0, 0, -faceLen), { 0, 0, -1 }, kColZ, false });
    }
}

std::optional<float> TransformGizmo3D::projectRayOntoAxis(const glm::vec3& rayOrigin,
                                                          const glm::vec3& rayDir,
                                                          const glm::vec3& anchorPos,
                                                          const glm::vec3& axisDir) noexcept {
    const glm::vec3 axis = glm::normalize(axisDir);
    const glm::vec3 side = glm::cross(rayDir, axis);
    const float     sideLenSq = glm::dot(side, side);
    if (sideLenSq < 1e-6f) {
        return std::nullopt;
    }
    const glm::vec3 planeNormal = glm::normalize(glm::cross(axis, side));
    const float     denom       = glm::dot(rayDir, planeNormal);
    if (std::abs(denom) < 1e-5f) {
        return std::nullopt;
    }
    const float tRay = glm::dot(anchorPos - rayOrigin, planeNormal) / denom;
    if (tRay < 0.0f) {
        return std::nullopt;
    }
    const glm::vec3 hitPt = rayOrigin + rayDir * tRay;
    return glm::dot(hitPt - anchorPos, axis);
}

GizmoDragDelta TransformGizmo3D::update(const glm::vec3& boxMinWorld,
                                        const glm::vec3& boxMaxWorld,
                                        bool             allowResizeHandles,
                                        const glm::vec3& cameraPos,
                                        const glm::vec3& rayOrigin,
                                        const glm::vec3& rayDir,
                                        bool             lmbDown,
                                        bool             lmbPressed,
                                        bool             allowStartDrag) {
    GizmoDragDelta result{};

    if (m_mode == GizmoMode::Hidden) {
        reset();
        return result;
    }

    // Active drag continuation
    if (m_active != GizmoHandle::None) {
        if (!lmbDown) {
            m_active              = GizmoHandle::None;
            m_dragAppliedIntDelta = 0;
            return result;
        }
        if (auto curT = projectRayOntoAxis(rayOrigin, rayDir, m_dragAnchorPos, m_dragAxis)) {
            const int totalInt = static_cast<int>(std::lround(*curT - m_dragStartAxisT));
            const int step     = totalInt - m_dragAppliedIntDelta;
            if (step != 0) {
                m_dragAppliedIntDelta = totalInt;
                result.handle         = m_active;
                result.intDelta       = step;
            }
        }
        return result;
    }

    // Hover picking across all active handles
    std::vector<HandleGeom> handles;
    handles.reserve(9);
    buildHandleGeoms(boxMinWorld, boxMaxWorld, allowResizeHandles, cameraPos, handles);

    GizmoHandle bestHandle = GizmoHandle::None;
    float       bestScore  = std::numeric_limits<float>::max();
    HandleGeom  bestGeom{};

    for (const auto& h : handles) {
        const RaySegHit hit = raySegmentDistance(rayOrigin, rayDir, h.start, h.end);
        const float     tol = std::max(0.28f, hit.tRay * 0.036f);
        if (hit.dist <= tol) {
            // Prioritize closer & tighter angular hits (slight bias toward move arrows when overlapping center)
            const float score = hit.dist / tol + hit.tRay * 0.0005f;
            if (score < bestScore) {
                bestScore  = score;
                bestHandle = h.handle;
                bestGeom   = h;
            }
        }
    }

    m_hovered = bestHandle;

    if (lmbPressed && allowStartDrag && m_hovered != GizmoHandle::None) {
        if (auto startT = projectRayOntoAxis(rayOrigin, rayDir, bestGeom.end, bestGeom.axis)) {
            m_active              = m_hovered;
            m_dragAnchorPos       = bestGeom.end;
            m_dragAxis            = bestGeom.axis;
            m_dragStartAxisT      = *startT;
            m_dragAppliedIntDelta = 0;
        }
    }

    return result;
}

void TransformGizmo3D::appendLines(const glm::vec3& boxMinWorld,
                                   const glm::vec3& boxMaxWorld,
                                   bool             allowResizeHandles,
                                   const glm::vec3& cameraPos,
                                   DebugLineBatch&  outLines) const {
    if (m_mode == GizmoMode::Hidden) return;

    // Render all 3D Gizmo handles in depth-always overlay mode so they stay crisp above large Ghost Previews & terrain.
    const DebugLineBatch::OverlayScope overlayScope(outLines);

    std::vector<HandleGeom> handles;
    handles.reserve(9);
    buildHandleGeoms(boxMinWorld, boxMaxWorld, allowResizeHandles, cameraPos, handles);

    const glm::vec3 center  = (boxMinWorld + boxMaxWorld) * 0.5f;
    const float     camDist = std::max(1.0f, glm::length(center - cameraPos));
    const float     thick   = std::clamp(camDist * 0.0022f, 0.018f, 0.22f);

    if (m_mode == GizmoMode::MoveAndResize || m_mode == GizmoMode::MoveOnly) {
        const float cHalf = std::clamp(camDist * 0.014f, 0.16f, 1.2f);
        outLines.addBox(center - glm::vec3(cHalf), center + glm::vec3(cHalf), { 1.0f, 1.0f, 1.0f, 0.92f });
    }

    for (const auto& h : handles) {
        const bool      isHot = (h.handle == m_active) || (m_active == GizmoHandle::None && h.handle == m_hovered);
        const glm::vec4 col   = isHot ? glm::vec4{ 1.00f, 0.96f, 0.36f, 1.00f } : h.color;

        glm::vec3 u{}, v{};
        buildOrthoBasis(h.axis, u, v);
        drawThickShaft(outLines, h.start, h.end, u, v, isHot ? thick * 1.6f : thick, col);

        const float len = glm::length(h.end - h.start);
        if (h.isMove) {
            drawArrowHead(outLines, h.end, h.axis, u, v, len * 0.24f, len * 0.10f, col);
        } else {
            drawFaceKnob(outLines, h.end, h.axis, u, v, len * 0.22f, col);
        }
    }
}

} // namespace voxel
