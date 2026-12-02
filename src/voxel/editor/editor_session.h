#pragma once

#include "voxel/editor/block_mask.h"
#include "voxel/editor/block_palette.h"
#include "voxel/editor/editor_tool.h"
#include "voxel/editor/region_ops.h"
#include "voxel/editor/sculpt_brush_tool.h"
#include "voxel/editor/select_tools.h"
#include "voxel/editor/voxel_selection.h"

#include <memory>
#include <vector>

namespace voxel {

// Central Axiom-style Edit Mode workspace coordinator (strictly Vulkan & GLFW agnostic).
// Owns shared global editing state (BlockMask, BlockPalette, VoxelSelection; plus Clipboard/Symmetry in A2-A4)
// and dispatches frame updates, region operations, and 3D preview overlays to the active IEditorTool.
class EditorSession {
public:
    EditorSession();

    EditorToolId activeToolId() const noexcept { return m_activeToolId; }
    void         setActiveTool(EditorToolId toolId, EditHistory& history);

    IEditorTool*       activeTool() noexcept;
    const IEditorTool* activeTool() const noexcept;
    const char*        activeToolName() const noexcept;
    const char*        activeToolShortHint() const noexcept;
    float              activeReachDistance() const noexcept;
    bool               isInteracting() const noexcept;

    BlockMask&            mask() noexcept { return m_mask; }
    const BlockMask&      mask() const noexcept { return m_mask; }
    BlockPalette&         palette() noexcept { return m_palette; }
    const BlockPalette&   palette() const noexcept { return m_palette; }
    VoxelSelection&       selection() noexcept { return m_selection; }
    const VoxelSelection& selection() const noexcept { return m_selection; }

    RegionOpParams&       regionOpParams() noexcept { return m_regionOpParams; }
    const RegionOpParams& regionOpParams() const noexcept { return m_regionOpParams; }
    const RegionOpResult& lastRegionOpResult() const noexcept { return m_lastRegionOpResult; }

    // Direct typed access to registered Phase A0 & A1 tools
    LandscapeEditor&       sculptEditor() noexcept { return m_sculptTool->landscapeEditor(); }
    const LandscapeEditor& sculptEditor() const noexcept { return m_sculptTool->landscapeEditor(); }
    BoxSelectTool&         boxSelectTool() noexcept { return *m_boxSelectTool; }
    const BoxSelectTool&   boxSelectTool() const noexcept { return *m_boxSelectTool; }
    MagicSelectTool&       magicSelectTool() noexcept { return *m_magicSelectTool; }
    const MagicSelectTool& magicSelectTool() const noexcept { return *m_magicSelectTool; }

    void update(const EditorFrameInput& input,
                World&                  world,
                const BlockRegistry&    registry,
                EditHistory&            history);
    void finishActiveAction(EditHistory& history);
    void reset();
    void clearSelection();
    bool adjustActiveToolSize(float delta);
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const;

    RegionOpResult executeRegionOp(RegionOpKind         kind,
                                   BlockId              activeHotbarBlock,
                                   World&               world,
                                   const BlockRegistry& registry,
                                   EditHistory&         history);

private:
    IEditorTool*       findTool(EditorToolId id) noexcept;
    const IEditorTool* findTool(EditorToolId id) const noexcept;

    BlockMask                                 m_mask;
    BlockPalette                              m_palette;
    VoxelSelection                            m_selection;
    RegionOpParams                            m_regionOpParams{};
    RegionOpResult                            m_lastRegionOpResult{};
    std::vector<std::unique_ptr<IEditorTool>> m_tools;
    SculptBrushTool*                          m_sculptTool      = nullptr;
    BoxSelectTool*                            m_boxSelectTool   = nullptr;
    MagicSelectTool*                          m_magicSelectTool = nullptr;
    EditorToolId                              m_activeToolId    = EditorToolId::SculptBrush;
};

} // namespace voxel
