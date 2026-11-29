#pragma once

#include "assets/item_registry.h"
#include "voxel/landscape_editor.h"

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
    std::string          nextUndoLabel;
    std::string          nextRedoLabel;
};

struct EditorUiActions {
    bool undoEdit              = false;
    bool redoEdit              = false;
    bool openCreativeInventory = false;
};

// Right-side Unreal Landscape-style tool panel (visible only in EngineMode::Edit).
class EditorUi {
public:
    EditorUi() = default;

    EditorUiActions buildWidgets(LandscapeEditor& editor, const EditorUiContext& ctx);
};

} // namespace voxel
