#pragma once

#include "assets/item_registry.h"
#include "core/types.h"

#include <cstdint>
#include <optional>

namespace voxel {

class BlockRegistry;
class Camera;
struct InteractionState;

struct HudUiContext {
    const Camera*        camera             = nullptr;
    const ItemRegistry*  itemRegistry       = nullptr;
    const BlockRegistry* blockRegistry      = nullptr;
    uint64_t             iconAtlasTextureId = 0;
    bool                 cursorLocked       = false;
    EngineMode           mode               = EngineMode::Play;
    bool                 playerFlying       = false;
    bool                 playerOnGround     = false;
    bool                 playerInWater      = false;
    bool                 playerWaitingChunk = false;
    const char*          editToolName        = nullptr;
    const char*          editSpaceModeName   = nullptr;
    const char*          editToolHint        = nullptr;
    float                editBrushRadius     = 0.0f;
    bool                 editIsBrushTool     = true;
    bool                 editMaskActive      = false;
    bool                 editPaletteActive   = false;
    uint64_t             editSelectionVoxels = 0;
};

struct HudUiActions {
    bool       requestCursorLockChange = false;
    bool       targetCursorLocked      = false;
    bool       requestModeChange       = false;
    EngineMode targetMode              = EngineMode::Play;
};

// In-game HUD & Creative Inventory UI (built on Dear ImGui):
// - Center crosshair (when cursor is locked)
// - Bottom 9-slot 3D/2D icon Hotbar (click, drag-swap, drag-assign from inventory)
// - 'E'-key Creative Inventory modal (6 category tabs, live search, tooltips, LMB / 1-9 / Drag & Drop)
class HudUi {
public:
    HudUi() = default;

    bool isInventoryOpen() const noexcept { return m_inventoryOpen; }

    // Toggles inventory open/closed. Returns desired cursor-lock state if it should change.
    std::optional<bool> toggleInventory(bool currentCursorLocked);

    // Closes inventory if currently open. Returns desired cursor-lock state if it should change.
    std::optional<bool> closeInventory();

    // Item currently hovered inside the Creative Inventory grid (Item::None if none).
    // Used by Application for Minecraft-style hover + [1..9] quick slot assignment.
    ItemId hoveredInventoryItem() const noexcept { return m_hoveredInventoryItem; }

    HudUiActions buildWidgets(InteractionState& interaction, const HudUiContext& ctx);

private:
    void drawModeBar(const HudUiContext& ctx, HudUiActions& actions) const;
    void drawCrosshair(const HudUiContext& ctx) const;
    void drawHotbar(InteractionState& interaction, const HudUiContext& ctx);
    void drawCreativeInventory(InteractionState& interaction, const HudUiContext& ctx, HudUiActions& actions);

    bool   m_inventoryOpen            = false;
    bool   m_restoreCursorLockOnClose = false;
    bool   m_focusSearchOnOpen        = false;
    int    m_activeCategoryTab        = 0; // 0 = All, 1..5 = ItemCategory
    char   m_searchFilter[64]{};
    ItemId m_hoveredInventoryItem     = Item::None;
};

} // namespace voxel
