#pragma once

#include "voxel/editor/editor_tool.h"
#include "voxel/editor/transform_gizmo.h"

#include <glm/vec3.hpp>

#include <cstdint>

namespace voxel {

// Phase A1: 3D Box Selection tool with interactive 3-axis Move & 6-face Resize Gizmo.
class BoxSelectTool final : public IEditorTool {
public:
    BoxSelectTool() = default;

    EditorToolId id() const noexcept override { return EditorToolId::BoxSelect; }
    const char*  name() const noexcept override { return "Box Select"; }
    const char*  shortHint() const noexcept override {
        return "LMB Drag: Sweep Box | Shift+LMB: Set Pos2 | Alt: Air Face | Drag Gizmo: Move/Resize";
    }
    bool isInteracting() const noexcept override { return m_draggingBox || m_gizmo.isDragging(); }

    void onDeactivate(EditHistory& /*history*/) override {
        m_draggingBox = false;
        m_gizmo.reset();
    }
    void onReset() override {
        m_hasPos1     = false;
        m_draggingBox = false;
        m_hasHover    = false;
        m_gizmo.reset();
    }
    void onUpdate(const EditorFrameInput& input, EditorContext& ctx) override;
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const override;

    TransformGizmo3D&       gizmo() noexcept { return m_gizmo; }
    const TransformGizmo3D& gizmo() const noexcept { return m_gizmo; }

    bool       hasPos1() const noexcept { return m_hasPos1; }
    glm::ivec3 pos1() const noexcept { return m_pos1; }
    glm::ivec3 pos2() const noexcept { return m_pos2; }
    void       syncCornersFromSelection(const VoxelSelection& sel) noexcept;

private:
    TransformGizmo3D m_gizmo;
    glm::ivec3       m_pos1{ 0, 0, 0 };
    glm::ivec3       m_pos2{ 0, 0, 0 };
    bool             m_hasPos1     = false;
    bool             m_draggingBox = false;

    // Cached preview state for appendPreviewLines()
    bool             m_hasHover    = false;
    glm::ivec3       m_hoverTarget{ 0, 0, 0 };
    glm::vec3        m_lastCamPos{ 0.0f };
    bool             m_lastSelValid = false;
    bool             m_lastSelIsBox = false;
    glm::vec3        m_lastSelMinW{ 0.0f };
    glm::vec3        m_lastSelMaxW{ 0.0f };
};

enum class MagicSelectMode : uint8_t {
    SameBlock = 0, // Flood-fill all connected voxels matching the clicked BlockId
    SameSurface,   // Flood-fill connected exposed surface voxels of the clicked BlockId
    AnySolid,      // Flood-fill all connected solid voxels (great for boulders / floating islands / structures)
    FlatPlaneY     // 2D XZ flood-fill of matching BlockId at clicked Y layer
};

struct MagicSelectSettings {
    MagicSelectMode mode       = MagicSelectMode::SameBlock;
    int             maxRadius  = 32;     // 4 .. 96
    int             maxVoxels  = 32768;  // 256 .. 200000
    bool            diagonal26 = false;  // false = 6-connected faces, true = 26-connected corners/edges
};

// Phase A1: 3D Flood-Fill Magic Wand selection tool (Replace / Shift=Union / Alt=Subtract).
class MagicSelectTool final : public IEditorTool {
public:
    MagicSelectTool() = default;

    EditorToolId id() const noexcept override { return EditorToolId::MagicSelect; }
    const char*  name() const noexcept override { return "Magic Select"; }
    const char*  shortHint() const noexcept override {
        return "LMB: Flood Select | Shift+LMB: Add (Union) | Alt+LMB: Subtract";
    }

    static const char* modeName(MagicSelectMode mode) noexcept;

    MagicSelectSettings&       settings() noexcept { return m_settings; }
    const MagicSelectSettings& settings() const noexcept { return m_settings; }
    uint32_t                   lastFloodCount() const noexcept { return m_lastFloodCount; }
    bool                       lastHitLimit() const noexcept { return m_lastHitLimit; }

    void onReset() override {
        m_hasHover       = false;
        m_lastFloodCount = 0;
        m_lastHitLimit   = false;
    }
    void onUpdate(const EditorFrameInput& input, EditorContext& ctx) override;
    bool onAdjustSize(float delta) override;
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const override;

    // Directly invokes bounded BFS flood-fill (also callable from unit tests)
    std::vector<glm::ivec3> runFloodFill(const glm::ivec3&    seedPos,
                                         const BlockRegistry& registry,
                                         const World&         world,
                                         bool&                outHitLimit) const;

private:
    MagicSelectSettings m_settings{};
    bool                m_hasHover       = false;
    glm::ivec3          m_hoverBlock{ 0, 0, 0 };
    bool                m_lastShiftDown  = false;
    bool                m_lastAltDown    = false;
    uint32_t            m_lastFloodCount = 0;
    bool                m_lastHitLimit   = false;
};

} // namespace voxel
