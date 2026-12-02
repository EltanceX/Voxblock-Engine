#pragma once

#include "core/debug_lines.h"
#include "core/types.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <optional>

namespace voxel {

enum class GizmoMode : uint8_t {
    MoveAndResize = 0, // Center 3-axis move arrows + 6 face push/pull resize handles
    MoveOnly,          // Center 3-axis move arrows only
    ResizeOnly,        // 6 face resize handles only
    Hidden
};

enum class GizmoHandle : uint8_t {
    None = 0,
    MoveX,
    MoveY,
    MoveZ,
    ResizePosX,
    ResizeNegX,
    ResizePosY,
    ResizeNegY,
    ResizePosZ,
    ResizeNegZ
};

struct GizmoDragDelta {
    GizmoHandle handle   = GizmoHandle::None;
    int         intDelta = 0; // Signed integer voxel step along the handle's axis/face normal
};

// Analytical 3D viewport transform gizmo (strictly Vulkan & GLFW agnostic).
// Supports distance-adaptive 3-axis Move arrows and 6-face Box Resize handles with integer voxel snapping.
class TransformGizmo3D {
public:
    TransformGizmo3D() = default;

    GizmoMode   mode() const noexcept { return m_mode; }
    void        setMode(GizmoMode m) noexcept { m_mode = m; }
    GizmoHandle hoveredHandle() const noexcept { return m_hovered; }
    GizmoHandle activeHandle() const noexcept { return m_active; }
    bool        isDragging() const noexcept { return m_active != GizmoHandle::None; }
    bool        isHoveredOrDragging() const noexcept { return m_active != GizmoHandle::None || m_hovered != GizmoHandle::None; }

    void reset() noexcept {
        m_hovered             = GizmoHandle::None;
        m_active              = GizmoHandle::None;
        m_dragAppliedIntDelta = 0;
    }

    // Updates hover hit-test and active drag against a world-space AABB [boxMinWorld, boxMaxWorld].
    // Returns a non-zero integer voxel step whenever the user drags past the next integer grid unit.
    GizmoDragDelta update(const glm::vec3& boxMinWorld,
                          const glm::vec3& boxMaxWorld,
                          bool             allowResizeHandles,
                          const glm::vec3& cameraPos,
                          const glm::vec3& rayOrigin,
                          const glm::vec3& rayDir,
                          bool             lmbDown,
                          bool             lmbPressed,
                          bool             allowStartDrag);

    void appendLines(const glm::vec3& boxMinWorld,
                     const glm::vec3& boxMaxWorld,
                     bool             allowResizeHandles,
                     const glm::vec3& cameraPos,
                     DebugLineBatch&  outLines) const;

    static const char* modeName(GizmoMode mode) noexcept;
    static const char* handleName(GizmoHandle handle) noexcept;
    static glm::vec3   handleAxis(GizmoHandle handle) noexcept;
    static bool        isMoveHandle(GizmoHandle handle) noexcept;
    static bool        isResizeHandle(GizmoHandle handle) noexcept;
    static FaceDir     resizeHandleToFace(GizmoHandle handle) noexcept;

private:
    struct HandleGeom {
        GizmoHandle handle = GizmoHandle::None;
        glm::vec3   start{ 0.0f };
        glm::vec3   end{ 0.0f };
        glm::vec3   axis{ 1.0f, 0.0f, 0.0f };
        glm::vec4   color{ 1.0f };
        bool        isMove = false;
    };

    void buildHandleGeoms(const glm::vec3&         boxMinWorld,
                          const glm::vec3&         boxMaxWorld,
                          bool                     allowResizeHandles,
                          const glm::vec3&         cameraPos,
                          std::vector<HandleGeom>& outHandles) const;

    static std::optional<float> projectRayOntoAxis(const glm::vec3& rayOrigin,
                                                   const glm::vec3& rayDir,
                                                   const glm::vec3& anchorPos,
                                                   const glm::vec3& axisDir) noexcept;

    GizmoMode   m_mode                = GizmoMode::MoveAndResize;
    GizmoHandle m_hovered             = GizmoHandle::None;
    GizmoHandle m_active              = GizmoHandle::None;
    glm::vec3   m_dragAnchorPos{ 0.0f };
    glm::vec3   m_dragAxis{ 1.0f, 0.0f, 0.0f };
    float       m_dragStartAxisT      = 0.0f;
    int         m_dragAppliedIntDelta = 0;
};

} // namespace voxel
