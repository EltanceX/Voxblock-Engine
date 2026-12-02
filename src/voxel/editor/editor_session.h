#pragma once

#include "voxel/editor/advanced_brushes.h"
#include "voxel/editor/block_mask.h"
#include "voxel/editor/block_palette.h"
#include "voxel/editor/editor_tool.h"
#include "voxel/editor/extrude_tool.h"
#include "voxel/editor/paste_tool.h"
#include "voxel/editor/region_ops.h"
#include "voxel/editor/sculpt_brush_tool.h"
#include "voxel/editor/select_tools.h"
#include "voxel/editor/shape_tool.h"
#include "voxel/editor/spline_tool.h"
#include "voxel/editor/symmetry.h"
#include "voxel/editor/voxel_buffer.h"
#include "voxel/editor/voxel_selection.h"

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace voxel {

struct GhostPreviewInfo {
    bool               visible     = false;
    const VoxelBuffer* buffer      = nullptr;
    glm::ivec3         origin{ 0, 0, 0 };
    int                stackCount  = 1;
    glm::ivec3         stackStep{ 0, 0, 0 };
    float              opacity     = 0.72f;
    glm::vec3          tintColor{ 0.30f, 0.85f, 1.0f };
    uint64_t           revision    = 0;
};

// Central Axiom-style Edit Mode workspace coordinator (strictly Vulkan & GLFW agnostic).
// Owns shared global editing state (BlockMask, BlockPalette, VoxelSelection, VoxelBuffer Clipboard)
// and dispatches frame updates, region operations, ghost previews, and 3D overlays to the active IEditorTool.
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
    VoxelBuffer&          clipboard() noexcept { return m_clipboard; }
    const VoxelBuffer&    clipboard() const noexcept { return m_clipboard; }
    SymmetryState&        symmetry() noexcept { return m_symmetry; }
    const SymmetryState&  symmetry() const noexcept { return m_symmetry; }

    RegionOpParams&       regionOpParams() noexcept { return m_regionOpParams; }
    const RegionOpParams& regionOpParams() const noexcept { return m_regionOpParams; }
    const RegionOpResult& lastRegionOpResult() const noexcept { return m_lastRegionOpResult; }
    const std::string&    lastClipboardStatus() const noexcept { return m_lastClipboardStatus; }
    void                  setLastClipboardStatus(std::string msg) { m_lastClipboardStatus = std::move(msg); }

    // Direct typed access to registered Phase A0, A1, A2, and A3 tools
    LandscapeEditor&         sculptEditor() noexcept { return m_sculptTool->landscapeEditor(); }
    const LandscapeEditor&   sculptEditor() const noexcept { return m_sculptTool->landscapeEditor(); }
    BoxSelectTool&           boxSelectTool() noexcept { return *m_boxSelectTool; }
    const BoxSelectTool&     boxSelectTool() const noexcept { return *m_boxSelectTool; }
    MagicSelectTool&         magicSelectTool() noexcept { return *m_magicSelectTool; }
    const MagicSelectTool&   magicSelectTool() const noexcept { return *m_magicSelectTool; }
    PasteMoveTool&           pasteMoveTool() noexcept { return *m_pasteMoveTool; }
    const PasteMoveTool&     pasteMoveTool() const noexcept { return *m_pasteMoveTool; }
    ShapeTool&               shapeTool() noexcept { return *m_shapeTool; }
    const ShapeTool&         shapeTool() const noexcept { return *m_shapeTool; }
    SplineTool&              splineTool() noexcept { return *m_splineTool; }
    const SplineTool&        splineTool() const noexcept { return *m_splineTool; }
    ExtrudeTool&             extrudeTool() noexcept { return *m_extrudeTool; }
    const ExtrudeTool&       extrudeTool() const noexcept { return *m_extrudeTool; }
    AdvancedBrushTool&       advancedBrushTool() noexcept { return *m_advancedBrushTool; }
    const AdvancedBrushTool& advancedBrushTool() const noexcept { return *m_advancedBrushTool; }

    void update(const EditorFrameInput& input,
                World&                  world,
                const BlockRegistry&    registry,
                EditHistory&            history);
    void finishActiveAction(EditHistory& history);
    void reset();
    void clearSelection();
    bool adjustActiveToolSize(float delta);
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const;

    // Phase A1 / A4: Atomic Region Operations (sync for small selections, async ThreadPool for large selections)
    RegionOpResult executeRegionOp(RegionOpKind         kind,
                                   BlockId              activeHotbarBlock,
                                   World&               world,
                                   const BlockRegistry& registry,
                                   EditHistory&         history,
                                   bool                 forceAsync = false);

    // Phase A4: Async large-selection job polling & cancellation
    std::optional<RegionOpResult> pollAsyncRegionOp(World& world, EditHistory& history);
    void                          cancelAsyncRegionOp();
    bool                          hasActiveAsyncRegionOp() const noexcept { return m_activeAsyncJob != nullptr; }
    float                         asyncRegionOpProgress() const noexcept;
    const std::string&            asyncRegionOpLabel() const noexcept;

    // Phase A2: Clipboard, Move/Cut, Rotate/Flip, Stack, and Holographic Ghost Preview
    bool     copySelection(const World& world, const BlockRegistry& registry, bool ignoreAir = false);
    bool     cutSelection(World& world, const BlockRegistry& registry, EditHistory& history, bool ignoreAir = false, bool enterPasteMode = true);
    bool     beginPastePreview(const glm::ivec3& suggestedOrigin, EditHistory& history);
    uint32_t confirmPaste(World& world, const BlockRegistry& registry, EditHistory& history);
    void     cancelPastePreview(EditHistory& history);
    void     rotateClipboardY90(int quarterTurnsCW = 1, const BlockRegistry* optRegistry = nullptr);
    void     flipClipboardAxis(int axis, const BlockRegistry* optRegistry = nullptr);

    // Phase A3: Unified Confirm / Cancel / Rotate for Shape, Spline, and Paste Ghost Previews
    uint32_t confirmActiveGhost(BlockId activeHotbarBlock, World& world, const BlockRegistry& registry, EditHistory& history);
    bool     cancelActivePreview(EditHistory& history);

    // Phase B1: Per-block-family BlockState property override for Edit Mode tools
    BlockId resolveEditBlock(BlockId hotbarBlock, const BlockRegistry& registry) const noexcept;
    void    setEditStateOverride(BlockId baseId, BlockId stateId);
    void    clearEditStateOverride(BlockId baseId);
    bool    hasEditStateOverride(BlockId baseId) const noexcept;

    GhostPreviewInfo queryGhostPreview() const noexcept;

private:
    IEditorTool*       findTool(EditorToolId id) noexcept;
    const IEditorTool* findTool(EditorToolId id) const noexcept;

    BlockMask                                 m_mask;
    BlockPalette                              m_palette;
    VoxelSelection                            m_selection;
    VoxelBuffer                               m_clipboard;
    SymmetryState                             m_symmetry;
    std::unordered_map<BlockId, BlockId>      m_stateOverrides;
    std::shared_ptr<AsyncRegionOpJob>         m_activeAsyncJob;
    glm::vec3                                 m_lastCameraPos{ 0.0f };
    RegionOpParams                            m_regionOpParams{};
    RegionOpResult                            m_lastRegionOpResult{};
    std::string                               m_lastClipboardStatus;
    std::vector<std::unique_ptr<IEditorTool>> m_tools;
    SculptBrushTool*                          m_sculptTool        = nullptr;
    BoxSelectTool*                            m_boxSelectTool     = nullptr;
    MagicSelectTool*                          m_magicSelectTool   = nullptr;
    PasteMoveTool*                            m_pasteMoveTool     = nullptr;
    ShapeTool*                                m_shapeTool         = nullptr;
    SplineTool*                               m_splineTool        = nullptr;
    ExtrudeTool*                              m_extrudeTool       = nullptr;
    AdvancedBrushTool*                        m_advancedBrushTool = nullptr;
    EditorToolId                              m_activeToolId      = EditorToolId::SculptBrush;
};

} // namespace voxel
