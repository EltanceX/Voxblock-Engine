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
    bool undoEdit              = false;
    bool redoEdit              = false;
    bool openCreativeInventory = false;
};

// Axiom-style Edit Mode UI (visible only in EngineMode::Edit):
// - Left compact vertical tool strip
// - Right inspector panel with Tool Settings, Global Block Palette, Global Mask, History, and Telemetry
class EditorUi {
public:
    EditorUi() = default;

    EditorUiActions buildWidgets(EditorSession& session, const EditorUiContext& ctx);
};

} // namespace voxel
