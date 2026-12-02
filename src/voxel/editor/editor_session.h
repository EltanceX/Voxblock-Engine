#pragma once

#include "voxel/editor/block_mask.h"
#include "voxel/editor/block_palette.h"
#include "voxel/editor/editor_tool.h"
#include "voxel/editor/sculpt_brush_tool.h"

#include <memory>
#include <vector>

namespace voxel {

// Central Axiom-style Edit Mode workspace coordinator (strictly Vulkan & GLFW agnostic).
// Owns shared global editing state (BlockMask, BlockPalette; plus Selection/Clipboard/Symmetry in A1-A4)
// and dispatches frame updates and 3D preview overlays to the active IEditorTool.
class EditorSession {
public:
    EditorSession();

    EditorToolId activeToolId() const noexcept { return m_activeToolId; }
    void         setActiveTool(EditorToolId toolId, EditHistory& history);

    IEditorTool*       activeTool() noexcept;
    const IEditorTool* activeTool() const noexcept;
    const char*        activeToolName() const noexcept;
    float              activeReachDistance() const noexcept;

    BlockMask&          mask() noexcept { return m_mask; }
    const BlockMask&    mask() const noexcept { return m_mask; }
    BlockPalette&       palette() noexcept { return m_palette; }
    const BlockPalette& palette() const noexcept { return m_palette; }

    // Direct typed access to the Phase A0 sculpt brush tool
    LandscapeEditor&       sculptEditor() noexcept { return m_sculptTool->landscapeEditor(); }
    const LandscapeEditor& sculptEditor() const noexcept { return m_sculptTool->landscapeEditor(); }

    void update(const EditorFrameInput& input,
                World&                  world,
                const BlockRegistry&    registry,
                EditHistory&            history);
    void finishActiveAction(EditHistory& history);
    void reset();
    bool adjustActiveToolSize(float delta);
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const;

private:
    IEditorTool* findTool(EditorToolId id) noexcept;
    const IEditorTool* findTool(EditorToolId id) const noexcept;

    BlockMask                                 m_mask;
    BlockPalette                              m_palette;
    std::vector<std::unique_ptr<IEditorTool>> m_tools;
    SculptBrushTool*                          m_sculptTool   = nullptr;
    EditorToolId                              m_activeToolId = EditorToolId::SculptBrush;
};

} // namespace voxel
