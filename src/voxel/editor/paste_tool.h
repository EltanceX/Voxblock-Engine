#pragma once

#include "voxel/editor/editor_tool.h"
#include "voxel/editor/transform_gizmo.h"

#include <glm/vec3.hpp>

#include <cstdint>

namespace voxel {

struct PasteSettings {
    bool    ignoreAir            = true;  // Skip Air voxels when stamping
    bool    respectMask          = true;  // Filter destination voxels through Global Mask when enabled
    bool    keepActiveAfterPaste = true;  // Stay in Paste preview after Enter for rapid multi-stamping
    float   previewOpacity       = 0.72f; // 0.20 .. 0.95
    int     stackCount           = 1;     // 1 .. 32 copies
    FaceDir stackDirection       = FaceDir::PosX;
    int     stackGap             = 0;     // -8 .. 32 blocks gap between stacked copies
};

// Phase A2: Holographic Ghost Preview Paste / Move / Rotate / Mirror / Stack tool.
class PasteMoveTool final : public IEditorTool {
public:
    PasteMoveTool();

    EditorToolId id() const noexcept override { return EditorToolId::PasteMove; }
    const char*  name() const noexcept override { return "Paste / Move"; }
    const char*  shortHint() const noexcept override {
        return "Drag Gizmo: Move | LMB: Snap to Surface | R: Rotate 90 | F: Flip | Enter: Stamp | Esc: Cancel";
    }
    bool isInteracting() const noexcept override { return m_gizmo.isDragging(); }

    void onDeactivate(EditHistory& /*history*/) override { m_gizmo.reset(); }
    void onReset() override {
        m_gizmo.reset();
        m_hasOrigin = false;
    }
    void onUpdate(const EditorFrameInput& input, EditorContext& ctx) override;
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const override;

    PasteSettings&       settings() noexcept { return m_settings; }
    const PasteSettings& settings() const noexcept { return m_settings; }

    bool       hasOrigin() const noexcept { return m_hasOrigin; }
    glm::ivec3 origin() const noexcept { return m_origin; }
    void       setOrigin(const glm::ivec3& origin) noexcept {
        m_origin    = origin;
        m_hasOrigin = true;
    }

    // Snaps buffer base center onto the hovered block face
    void snapToHit(const RaycastHit& hit, const glm::ivec3& bufSize) noexcept;

    // Rotates clipboard 90 deg CW around Y while preserving XZ center position in world
    void rotateClipboardY90(VoxelBuffer& clipboard, int quarterTurnsCW = 1, const BlockRegistry* optRegistry = nullptr);
    void flipClipboardAxis(VoxelBuffer& clipboard, int axis, const BlockRegistry* optRegistry = nullptr);

    glm::ivec3 computeStackStep(const VoxelBuffer& clipboard) const noexcept;

    TransformGizmo3D&       gizmo() noexcept { return m_gizmo; }
    const TransformGizmo3D& gizmo() const noexcept { return m_gizmo; }

private:
    PasteSettings    m_settings{};
    TransformGizmo3D m_gizmo;
    glm::ivec3       m_origin{ 0, 64, 0 };
    bool             m_hasOrigin = false;

    // Cached preview state for appendPreviewLines()
    glm::vec3  m_lastCamPos{ 0.0f };
    glm::ivec3 m_lastBufSize{ 0, 0, 0 };
    glm::ivec3 m_lastStackStep{ 0, 0, 0 };
    bool       m_lastHasBuffer = false;
};

} // namespace voxel
