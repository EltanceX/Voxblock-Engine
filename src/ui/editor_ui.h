#pragma once

#include "assets/item_registry.h"
#include "voxel/editor/editor_session.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace voxel {

struct EditorUiContext {
    const ItemRegistry*  itemRegistry       = nullptr;
    const BlockRegistry* blockRegistry      = nullptr;
    uint64_t             iconAtlasTextureId = 0;
    ItemId               activeHotbarItem   = Item::None;
    uint32_t             undoCount          = 0;
    uint32_t             redoCount          = 0;
    size_t               historyMemoryBytes = 0;
    std::string          nextUndoLabel;
    std::string          nextRedoLabel;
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
};

// Axiom-style Edit Mode UI (visible only in EngineMode::Edit):
// - Left compact vertical tool strip (Selection tools + Sculpt brushes + Global toggles)
// - Right inspector panel (Active Tool Settings, Selection & Region Ops, Block Palette, Global Mask, History, Telemetry)
class EditorUi {
public:
    EditorUi() = default;

    EditorUiActions buildWidgets(EditorSession& session, const EditorUiContext& ctx);
};

} // namespace voxel
