#pragma once

#include "assets/item_registry.h"
#include "io/blueprint_codec.h"
#include "voxel/editor/editor_session.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace voxel {

struct EditorUiContext {
    const ItemRegistry*               itemRegistry       = nullptr;
    const BlockRegistry*              blockRegistry      = nullptr;
    const std::vector<BlueprintInfo>* blueprints         = nullptr;
    uint64_t                          iconAtlasTextureId   = 0;
    ItemId                            activeHotbarItem     = Item::None;
    BlockId                           activeEditBlockState = Block::Air;
    uint32_t                          undoCount          = 0;
    uint32_t                          redoCount          = 0;
    size_t                            historyMemoryBytes = 0;
    std::string                       nextUndoLabel;
    std::string                       nextRedoLabel;
    std::string                       lastBlueprintStatus;
    bool                              lastBlueprintOk    = true;
};

struct EditorUiActions {
    bool         undoEdit              = false;
    bool         redoEdit              = false;
    bool         openCreativeInventory = false;
    bool         switchTool            = false;
    EditorToolId targetTool            = EditorToolId::SculptBrush;
    bool         executeRegionOp       = false;
    RegionOpKind regionOpKind          = RegionOpKind::Fill;
    bool         clearSelection        = false;
    bool         setCornerAtCamera     = false;
    int          cameraCornerIdx       = 0; // 0 = Pos1, 1 = Pos2

    // Phase A2: Clipboard, Paste/Move/Stack, and Blueprints
    bool                  copySelection              = false;
    bool                  cutSelection               = false;
    bool                  beginPaste                 = false;
    bool                  confirmPaste               = false;
    bool                  cancelPaste                = false;
    bool                  rotatePasteCW              = false;
    bool                  flipPaste                  = false;
    int                   flipPasteAxis              = 0; // 0=X, 1=Y, 2=Z
    bool                  cropClipboard              = false;
    bool                  saveBlueprintFromSelection = false;
    bool                  saveBlueprintFromClipboard = false;
    std::string           blueprintName;
    bool                  refreshBlueprints          = false;
    bool                  loadBlueprint              = false;
    std::filesystem::path targetBlueprintPath;

    // Phase A3: Shape, Spline, and Clutter Blueprint scatter
    bool                  confirmShape               = false;
    bool                  clearShape                 = false;
    bool                  confirmSpline              = false;
    bool                  clearSpline                = false;
    bool                  removeSplineNode           = false;
    bool                  loadClutterBlueprint       = false;
    std::filesystem::path targetClutterBlueprintPath;

    // Phase A4: Global Symmetry, Async Large Ops, and External Schematics (.schem / .litematic)
    bool            cancelAsyncRegionOp   = false;
    bool            setSymmetryAtCamera   = false;
    bool            setSymmetryAtSelection = false;
    BlueprintFormat saveBlueprintFormat   = BlueprintFormat::VxStruct;
};

// Axiom-style Edit Mode UI (visible only in EngineMode::Edit):
// - Left compact vertical tool strip (Selection/Paste/Create/Sculpt/FX tools + Global toggles)
// - Right inspector panel (Active Tool Settings, Selection & Region Ops, Blueprints, Symmetry, Palette, Mask, History)
class EditorUi {
public:
    EditorUi() = default;

    EditorUiActions buildWidgets(EditorSession& session, const EditorUiContext& ctx);

private:
    char            m_blueprintNameBuf[64] = "my_structure";
    BlueprintFormat m_saveFormat           = BlueprintFormat::VxStruct;
};

} // namespace voxel
