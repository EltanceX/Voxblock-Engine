#include "ui/hud_ui.h"
#include "assets/block_registry.h"
#include "render/icon_atlas.h"
#include "ui/debug_ui.h"
#include "voxel/block_model.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>

namespace voxel {

namespace {

constexpr const char* kDragDropItemPayloadType = "VOXEL_ITEM_ID";

struct DragItemPayload {
    ItemId itemId           = Item::None;
    int    sourceHotbarSlot = -1; // -1 = from Creative Inventory, 0..8 = from Hotbar slot
};

bool containsCaseInsensitive(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    std::string h(haystack);
    std::string n(needle);
    for (char& c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return h.find(n) != std::string::npos;
}

bool matchesInventorySearch(const ItemDef& def, const char* rawQuery) {
    if (!rawQuery || rawQuery[0] == '\0') return true;

    struct BilingualAlias {
        const char* zh;
        const char* en;
    };
    static constexpr BilingualAlias kAliases[] = {
        { "楼梯", "stairs" }, { "半砖", "slab" }, { "台阶", "slab" },
        { "栅栏门", "fence_gate" }, { "栅栏", "fence" }, { "石墙", "wall" }, { "墙", "wall" },
        { "玻璃板", "pane" }, { "玻璃", "glass" }, { "铁栏杆", "iron_bars" },
        { "活板门", "trapdoor" }, { "灯笼", "lantern" }, { "火把", "torch" },
        { "锁链", "chain" }, { "梯子", "ladder" }, { "地毯", "carpet" },
        { "羊毛", "wool" }, { "混凝土", "concrete" }, { "带釉", "glazed" }, { "陶瓦", "terracotta" },
        { "原木", "log" }, { "去皮", "stripped" }, { "木板", "planks" }, { "树叶", "leaves" },
        { "橡木", "oak" }, { "云杉", "spruce" }, { "白桦", "birch" }, { "丛林", "jungle" },
        { "金合欢", "acacia" }, { "深色橡木", "dark_oak" }, { "红树", "mangrove" },
        { "樱花", "cherry" }, { "竹", "bamboo" }, { "绯红", "crimson" }, { "诡异", "warped" },
        { "深板岩", "deepslate" }, { "凝灰岩", "tuff" }, { "黑石", "blackstone" },
        { "石英", "quartz" }, { "海晶", "prismarine" }, { "紫珀", "purpur" },
        { "末地", "end_stone" }, { "下界", "nether" }, { "玄武岩", "basalt" },
        { "砂岩", "sandstone" }, { "泥砖", "mud_brick" }, { "砖", "brick" }, { "铜", "copper" },
        { "白", "white" }, { "红", "red" }, { "蓝", "blue" }, { "绿", "green" },
        { "黄", "yellow" }, { "黑", "black" }, { "灰", "gray" }, { "紫", "purple" },
        { "粉", "pink" }, { "橙", "orange" }, { "青", "cyan" }, { "棕", "brown" }
    };

    const char* catName = ItemRegistry::categoryName(def.category);
    const std::string_view qv(rawQuery);
    size_t pos = 0;
    while (pos < qv.size()) {
        while (pos < qv.size() && (qv[pos] == ' ' || qv[pos] == '\t')) ++pos;
        if (pos >= qv.size()) break;
        size_t end = pos;
        while (end < qv.size() && qv[end] != ' ' && qv[end] != '\t') ++end;
        const std::string_view tok = qv.substr(pos, end - pos);
        pos = end;

        bool matched = containsCaseInsensitive(def.name, tok) ||
                       containsCaseInsensitive(def.namespacedId, tok) ||
                       containsCaseInsensitive(catName, tok);
        if (!matched) {
            for (const BilingualAlias& a : kAliases) {
                if (tok.find(a.zh) != std::string_view::npos) {
                    if (containsCaseInsensitive(def.name, a.en) ||
                        containsCaseInsensitive(def.namespacedId, a.en)) {
                        matched = true;
                        break;
                    }
                }
            }
        }
        if (!matched) return false;
    }
    return true;
}

const char* itemKindLabel(const ItemDef& def, const BlockRegistry* blocks) {
    switch (def.kind) {
        case ItemKind::None:     return "Empty";
        case ItemKind::Tool:     return "Tool (2D Icon)";
        case ItemKind::Material: return "Material (2D Icon)";
        case ItemKind::Block:
            if (blocks) {
                const BlockShape shp = blocks->get(def.blockId).shape;
                if (shp == BlockShape::CrossQuad) return "Block (2D Flora)";
                if (shp == BlockShape::Torch)     return "Block (3D Torch)";
                if (shp == BlockShape::Pane)      return "Block (Connected Pane)";
                if (shp == BlockShape::Ladder)    return "Block (Wall Ladder)";
            }
            return "Block (3D Model)";
    }
    return "Item";
}

const char* itemKindShortTag(const ItemDef& def, const BlockRegistry* blocks) {
    switch (def.kind) {
        case ItemKind::None:     return "";
        case ItemKind::Tool:     return "TOOL";
        case ItemKind::Material: return "ITEM";
        case ItemKind::Block:
            if (blocks) {
                const BlockShape shp = blocks->get(def.blockId).shape;
                if (shp != BlockShape::Cube && !BlockModel::usesIsometricModelIcon(shp)) {
                    return "2D";
                }
            }
            return "3D";
    }
    return "";
}

void drawItemTooltip(const ItemDef&       def,
                     const BlockRegistry* blocks,
                     ImTextureID          atlasTexId,
                     bool                 showAssignHint) {
    ImGui::BeginTooltip();
    if (atlasTexId != 0 && def.kind != ItemKind::None) {
        const IconUvRect uv = IconAtlas::uvRect(def.atlasSlot);
        ImGui::Image(atlasTexId, ImVec2(52.0f, 52.0f), ImVec2(uv.u0, uv.v0), ImVec2(uv.u1, uv.v1));
        ImGui::SameLine(0.0f, 10.0f);
    }
    ImGui::BeginGroup();
    ImGui::Text("%s", def.name.c_str());
    ImGui::TextDisabled("%s", def.namespacedId.c_str());
    ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f), "%s  |  %s",
                       itemKindLabel(def, blocks),
                       ItemRegistry::categoryName(def.category));
    if (showAssignHint) {
        ImGui::TextDisabled("LMB: Set Active Slot | 1-9: Quick Slot | Drag -> Hotbar");
    }
    ImGui::EndGroup();
    ImGui::EndTooltip();
}

void drawDragPreview(const ItemDef& def, ImTextureID atlasTexId) {
    if (atlasTexId != 0 && def.kind != ItemKind::None) {
        const IconUvRect uv = IconAtlas::uvRect(def.atlasSlot);
        ImGui::Image(atlasTexId, ImVec2(44.0f, 44.0f), ImVec2(uv.u0, uv.v0), ImVec2(uv.u1, uv.v1));
        ImGui::SameLine(0.0f, 6.0f);
    }
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s", def.name.c_str());
}

} // namespace

std::optional<bool> HudUi::toggleInventory(bool currentCursorLocked) {
    if (m_inventoryOpen) {
        return closeInventory();
    }
    m_inventoryOpen            = true;
    m_restoreCursorLockOnClose = currentCursorLocked;
    m_focusSearchOnOpen        = false;
    m_hoveredInventoryItem     = Item::None;
    if (currentCursorLocked) {
        return false; // Unlock cursor so user can click/drag in inventory
    }
    return std::nullopt;
}

std::optional<bool> HudUi::closeInventory() {
    if (!m_inventoryOpen) {
        return std::nullopt;
    }
    m_inventoryOpen        = false;
    m_hoveredInventoryItem = Item::None;
    const bool restoreLock = m_restoreCursorLockOnClose;
    m_restoreCursorLockOnClose = false;
    if (restoreLock) {
        return true;
    }
    return std::nullopt;
}

HudUiActions HudUi::buildWidgets(InteractionState& interaction, const HudUiContext& ctx) {
    HudUiActions actions{};
    m_hoveredInventoryItem = Item::None;

    if (interaction.showHud || m_inventoryOpen) {
        drawModeBar(ctx, actions);
    }

    if (m_inventoryOpen) {
        drawCreativeInventory(interaction, ctx, actions);
    } else if (interaction.showHud && ctx.mode == EngineMode::Play) {
        drawCrosshair(ctx);
    }

    if (interaction.showHud || m_inventoryOpen) {
        drawHotbar(interaction, ctx);
    }

    return actions;
}

void HudUi::drawModeBar(const HudUiContext& ctx, HudUiActions& actions) const {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp) return;

    const bool interactive = (!ctx.cursorLocked || m_inventoryOpen);

    char statusBuf[112] = "FREE CAM";
    ImVec4 statusCol(0.98f, 0.78f, 0.36f, 1.0f);
    if (ctx.mode == EngineMode::Play) {
        if (ctx.playerWaitingChunk) {
            std::snprintf(statusBuf, sizeof(statusBuf), "LOADING");
            statusCol = ImVec4(0.95f, 0.72f, 0.30f, 1.0f);
        } else if (ctx.playerFlying) {
            std::snprintf(statusBuf, sizeof(statusBuf), "FLYING");
            statusCol = ImVec4(0.45f, 0.88f, 1.00f, 1.0f);
        } else if (ctx.playerInWater) {
            std::snprintf(statusBuf, sizeof(statusBuf), "SWIMMING");
            statusCol = ImVec4(0.35f, 0.75f, 1.00f, 1.0f);
        } else if (ctx.playerOnGround) {
            std::snprintf(statusBuf, sizeof(statusBuf), "WALK");
            statusCol = ImVec4(0.42f, 0.94f, 0.56f, 1.0f);
        } else {
            std::snprintf(statusBuf, sizeof(statusBuf), "AIR");
            statusCol = ImVec4(0.82f, 0.88f, 0.96f, 1.0f);
        }
    } else if (ctx.editToolName && ctx.editToolName[0] != '\0') {
        const char* maskTag = ctx.editMaskActive ? " [MASK]" : "";
        const char* mixTag  = ctx.editPaletteActive ? " [MIX]" : "";
        char selTag[32]     = "";
        if (ctx.editSelectionVoxels > 0) {
            std::snprintf(selTag, sizeof(selTag), " [SEL:%llu]", static_cast<unsigned long long>(ctx.editSelectionVoxels));
        }
        if (ctx.editIsBrushTool && ctx.editSpaceModeName && ctx.editSpaceModeName[0] != '\0') {
            std::snprintf(statusBuf, sizeof(statusBuf), "%s [%s] R=%.1f%s%s%s",
                          ctx.editToolName, ctx.editSpaceModeName, ctx.editBrushRadius, selTag, maskTag, mixTag);
        } else {
            std::snprintf(statusBuf, sizeof(statusBuf), "%s%s%s%s",
                          ctx.editToolName, selTag, maskTag, mixTag);
        }
    }
    const char* statusText = statusBuf;

    constexpr float barH = 34.0f;
    const float barY     = vp->WorkPos.y + 10.0f;
    const float centerX  = vp->WorkPos.x + vp->WorkSize.x * 0.5f;

    ImGui::SetNextWindowPos(ImVec2(centerX, barY), ImGuiCond_Always, ImVec2(0.5f, 0.0f));

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar |
                             ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoScrollbar |
                             ImGuiWindowFlags_NoScrollWithMouse |
                             ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_AlwaysAutoResize;
    if (!interactive) {
        flags |= ImGuiWindowFlags_NoInputs;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 5.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(0.0f, barH));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.06f, 0.08f, 0.11f, 0.82f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.32f, 0.42f, 0.56f, 0.72f));

    if (ImGui::Begin("##VoxelModeBar", nullptr, flags)) {
        const bool isPlay = (ctx.mode == EngineMode::Play);
        const bool isEdit = (ctx.mode == EngineMode::Edit);

        // Play mode pill button
        ImGui::PushStyleColor(ImGuiCol_Button,
                              isPlay ? ImVec4(0.16f, 0.50f, 0.36f, 0.95f) : ImVec4(0.14f, 0.17f, 0.22f, 0.75f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              isPlay ? ImVec4(0.20f, 0.58f, 0.42f, 1.00f) : ImVec4(0.22f, 0.27f, 0.34f, 0.90f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.14f, 0.44f, 0.32f, 1.00f));
        if (ImGui::Button("  Play  ") && !isPlay) {
            actions.requestModeChange = true;
            actions.targetMode        = EngineMode::Play;
        }
        ImGui::PopStyleColor(3);

        ImGui::SameLine(0.0f, 6.0f);

        // Edit mode pill button
        ImGui::PushStyleColor(ImGuiCol_Button,
                              isEdit ? ImVec4(0.70f, 0.44f, 0.12f, 0.95f) : ImVec4(0.14f, 0.17f, 0.22f, 0.75f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              isEdit ? ImVec4(0.80f, 0.52f, 0.16f, 1.00f) : ImVec4(0.22f, 0.27f, 0.34f, 0.90f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.62f, 0.38f, 0.10f, 1.00f));
        if (ImGui::Button("  Edit  ") && !isEdit) {
            actions.requestModeChange = true;
            actions.targetMode        = EngineMode::Edit;
        }
        ImGui::PopStyleColor(3);

        ImGui::SameLine(0.0f, 10.0f);
        ImGui::TextDisabled("[F2]");
        ImGui::SameLine(0.0f, 8.0f);
        ImGui::TextColored(statusCol, "%s", statusText);
    }
    ImGui::End();

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
}

void HudUi::drawCrosshair(const HudUiContext& ctx) const {
    if (!ctx.cursorLocked) return;

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp) return;

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 center(vp->WorkPos.x + vp->WorkSize.x * 0.5f,
                        vp->WorkPos.y + vp->WorkSize.y * 0.5f);

    constexpr float arm = 9.0f;
    constexpr float gap = 2.0f;
    const ImU32 shadow  = IM_COL32(0, 0, 0, 195);
    const ImU32 white   = IM_COL32(255, 255, 255, 238);

    dl->AddLine(ImVec2(center.x - arm - 1.0f, center.y), ImVec2(center.x - gap + 1.0f, center.y), shadow, 3.0f);
    dl->AddLine(ImVec2(center.x + gap - 1.0f, center.y), ImVec2(center.x + arm + 1.0f, center.y), shadow, 3.0f);
    dl->AddLine(ImVec2(center.x, center.y - arm - 1.0f), ImVec2(center.x, center.y - gap + 1.0f), shadow, 3.0f);
    dl->AddLine(ImVec2(center.x, center.y + gap - 1.0f), ImVec2(center.x, center.y + arm + 1.0f), shadow, 3.0f);

    dl->AddLine(ImVec2(center.x - arm, center.y), ImVec2(center.x - gap, center.y), white, 1.8f);
    dl->AddLine(ImVec2(center.x + gap, center.y), ImVec2(center.x + arm, center.y), white, 1.8f);
    dl->AddLine(ImVec2(center.x, center.y - arm), ImVec2(center.x, center.y - gap), white, 1.8f);
    dl->AddLine(ImVec2(center.x, center.y + gap), ImVec2(center.x, center.y + arm), white, 1.8f);
}

void HudUi::drawHotbar(InteractionState& interaction, const HudUiContext& ctx) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp) return;

    const ImTextureID atlasTexId = static_cast<ImTextureID>(ctx.iconAtlasTextureId);
    const bool interactive       = (!ctx.cursorLocked || m_inventoryOpen);

    constexpr float slotSize = 58.0f;
    constexpr float slotGap  = 5.0f;
    constexpr float padX     = 8.0f;
    constexpr float padY     = 7.0f;
    const float barW = static_cast<float>(InteractionState::HOTBAR_SIZE) * slotSize +
                       static_cast<float>(InteractionState::HOTBAR_SIZE - 1) * slotGap +
                       padX * 2.0f;
    const float barH = slotSize + padY * 2.0f;
    const float barX = vp->WorkPos.x + (vp->WorkSize.x - barW) * 0.5f;
    const float barY = vp->WorkPos.y + vp->WorkSize.y - barH - 12.0f;

    // Caption pill directly above the Hotbar
    if (ctx.itemRegistry) {
        const ItemDef& activeDef = ctx.itemRegistry->get(interaction.activeItem());
        char caption[224];
        if (m_inventoryOpen) {
            std::snprintf(caption, sizeof(caption),
                          "[%s] (%s)  |  Drag items onto Hotbar or Right-Click slot to clear",
                          activeDef.name.c_str(),
                          itemKindLabel(activeDef, ctx.blockRegistry));
        } else if (ctx.mode == EngineMode::Edit) {
            const char* toolStr = (ctx.editToolName && ctx.editToolName[0] != '\0') ? ctx.editToolName : "Brush";
            const char* matStr  = ctx.editPaletteActive ? "Palette Mix" : activeDef.name.c_str();
            const char* maskStr = ctx.editMaskActive ? " | MASK" : "";
            if (!ctx.editIsBrushTool && ctx.editToolHint && ctx.editToolHint[0] != '\0') {
                std::snprintf(caption, sizeof(caption),
                              "[Edit: %s%s]  %s | Del: Clear Voxels | Esc: Clear Sel | F2: Play",
                              toolStr, maskStr, ctx.editToolHint);
            } else {
                std::snprintf(caption, sizeof(caption),
                              "[Edit: %s | %s%s]  LMB: Apply | Shift+LMB: Invert | WASD/Space/Q,C: Fly | [/]: Size | Ctrl+Z: Undo | F2: Play",
                              toolStr, matStr, maskStr);
            }
        } else if (ctx.cursorLocked) {
            const char* flyHint = ctx.playerFlying ? "2xSpace: Land | Space/Shift: Up/Down" : "2xSpace: Fly";
            if (activeDef.kind == ItemKind::Block) {
                std::snprintf(caption, sizeof(caption),
                              "[%s]  LMB: Break | RMB: Place | MMB: Pick | %s | E: Inv | F2: Edit",
                              activeDef.name.c_str(), flyHint);
            } else if (activeDef.kind != ItemKind::None) {
                std::snprintf(caption, sizeof(caption),
                              "[%s] (%s)  |  LMB: Break | %s | E: Inv | F2: Edit",
                              activeDef.name.c_str(),
                              itemKindLabel(activeDef, ctx.blockRegistry),
                              flyHint);
            } else {
                std::snprintf(caption, sizeof(caption),
                              "[Empty Hand]  LMB: Break | MMB: Pick | %s | E: Inv | F2: Edit",
                              flyHint);
            }
        } else {
            std::snprintf(caption, sizeof(caption),
                          "[%s]  Tab: Lock Cursor | 2xSpace: Fly | E: Inventory | F2: Edit Mode",
                          activeDef.name.c_str());
        }

        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const ImVec2 textSz = ImGui::CalcTextSize(caption);
        const float tx = vp->WorkPos.x + (vp->WorkSize.x - textSz.x) * 0.5f;
        const float ty = barY - textSz.y - 10.0f;
        dl->AddRectFilled(ImVec2(tx - 10.0f, ty - 4.0f),
                          ImVec2(tx + textSz.x + 10.0f, ty + textSz.y + 4.0f),
                          IM_COL32(12, 16, 22, 185), 5.0f);
        dl->AddRect(ImVec2(tx - 10.0f, ty - 4.0f),
                    ImVec2(tx + textSz.x + 10.0f, ty + textSz.y + 4.0f),
                    IM_COL32(82, 98, 122, 140), 5.0f, 0, 1.0f);
        dl->AddText(ImVec2(tx, ty), IM_COL32(242, 246, 255, 245), caption);
    }

    ImGui::SetNextWindowPos(ImVec2(barX, barY), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(barW, barH), ImGuiCond_Always);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar |
                             ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoScrollbar |
                             ImGuiWindowFlags_NoScrollWithMouse |
                             ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoBringToFrontOnFocus;
    if (!interactive) {
        flags |= ImGuiWindowFlags_NoInputs;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, padY));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.2f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.06f, 0.08f, 0.11f, 0.84f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.32f, 0.40f, 0.52f, 0.72f));

    if (ImGui::Begin("##VoxelHotbar", nullptr, flags)) {
        ImDrawList* wdl = ImGui::GetWindowDrawList();

        for (size_t i = 0; i < InteractionState::HOTBAR_SIZE; ++i) {
            if (i > 0) {
                ImGui::SameLine(0.0f, slotGap);
            }

            ImGui::PushID(static_cast<int>(i));
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const ImVec2 p1(p0.x + slotSize, p0.y + slotSize);
            const bool   selected = (static_cast<int>(i) == interaction.activeSlot);
            const ItemId itemId   = interaction.hotbar[i];
            const ItemDef* def    = ctx.itemRegistry ? &ctx.itemRegistry->get(itemId) : nullptr;

            // Invisible interactive button drives click, hover, and drag-and-drop cleanly
            ImGui::InvisibleButton("##HotbarSlot", ImVec2(slotSize, slotSize));
            const bool hovered = interactive && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);

            if (interactive && ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                interaction.activeSlot = static_cast<int>(i);
            }
            if (m_inventoryOpen && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                interaction.hotbar[i] = Item::None;
            }

            // Drag source (swap between hotbar slots)
            if (interactive && def && def->kind != ItemKind::None &&
                ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                DragItemPayload payload{};
                payload.itemId           = itemId;
                payload.sourceHotbarSlot = static_cast<int>(i);
                ImGui::SetDragDropPayload(kDragDropItemPayloadType, &payload, sizeof(payload));
                drawDragPreview(*def, atlasTexId);
                ImGui::EndDragDropSource();
            }

            // Drop target (from Creative Inventory or another Hotbar slot)
            bool isDropHovered = false;
            if (interactive && ImGui::BeginDragDropTarget()) {
                isDropHovered = true;
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kDragDropItemPayloadType)) {
                    if (p->DataSize == static_cast<int>(sizeof(DragItemPayload))) {
                        const auto* data = static_cast<const DragItemPayload*>(p->Data);
                        if (data->sourceHotbarSlot >= 0 &&
                            data->sourceHotbarSlot < static_cast<int>(InteractionState::HOTBAR_SIZE)) {
                            std::swap(interaction.hotbar[i],
                                      interaction.hotbar[static_cast<size_t>(data->sourceHotbarSlot)]);
                        } else {
                            interaction.hotbar[i] = data->itemId;
                        }
                        interaction.activeSlot = static_cast<int>(i);
                    }
                }
                ImGui::EndDragDropTarget();
            }

            // Slot visual background + border
            ImU32 bgCol = IM_COL32(20, 25, 33, 205);
            if (isDropHovered) {
                bgCol = IM_COL32(55, 118, 92, 235);
            } else if (selected) {
                bgCol = IM_COL32(42, 74, 116, 225);
            } else if (hovered) {
                bgCol = IM_COL32(34, 44, 58, 220);
            }

            ImU32 borderCol = IM_COL32(84, 96, 116, 180);
            float borderW   = 1.2f;
            if (isDropHovered) {
                borderCol = IM_COL32(115, 255, 185, 255);
                borderW   = 2.6f;
            } else if (selected) {
                borderCol = IM_COL32(115, 226, 255, 255);
                borderW   = 2.5f;
            } else if (hovered) {
                borderCol = IM_COL32(150, 175, 205, 220);
                borderW   = 1.6f;
            }

            wdl->AddRectFilled(p0, p1, bgCol, 5.0f);
            wdl->AddRect(p0, p1, borderCol, 5.0f, 0, borderW);

            // Render 3D/2D icon from IconAtlas
            if (def && def->kind != ItemKind::None && atlasTexId != 0) {
                const IconUvRect uv = IconAtlas::uvRect(def->atlasSlot);
                constexpr float iconPad = 5.0f;
                wdl->AddImage(atlasTexId,
                              ImVec2(p0.x + iconPad, p0.y + iconPad),
                              ImVec2(p1.x - iconPad, p1.y - iconPad),
                              ImVec2(uv.u0, uv.v0),
                              ImVec2(uv.u1, uv.v1));
            } else if (def && def->kind != ItemKind::None) {
                // Fallback text if IconAtlas failed to upload
                wdl->PushClipRect(ImVec2(p0.x + 3.0f, p0.y + 18.0f), ImVec2(p1.x - 3.0f, p1.y - 3.0f), true);
                wdl->AddText(ImVec2(p0.x + 4.0f, p0.y + 20.0f), IM_COL32(235, 240, 248, 235), def->name.c_str());
                wdl->PopClipRect();
            }

            // Slot number badge (1..9) in top-left corner
            char numBuf[8];
            std::snprintf(numBuf, sizeof(numBuf), "%zu", i + 1);
            wdl->AddText(ImVec2(p0.x + 5.0f, p0.y + 3.0f), IM_COL32(0, 0, 0, 190), numBuf);
            wdl->AddText(ImVec2(p0.x + 4.0f, p0.y + 2.0f),
                         selected ? IM_COL32(255, 255, 255, 255) : IM_COL32(188, 204, 224, 220),
                         numBuf);

            if (hovered && def && def->kind != ItemKind::None && !ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                drawItemTooltip(*def, ctx.blockRegistry, atlasTexId, false);
            }

            ImGui::PopID();
        }
    }
    ImGui::End();

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

void HudUi::drawCreativeInventory(InteractionState&   interaction,
                                  const HudUiContext& ctx,
                                  HudUiActions&       actions) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp) return;

    // Subtle dimmed backdrop behind inventory (drawn on background draw list so Inventory + Hotbar sit above)
    ImGui::GetBackgroundDrawList()->AddRectFilled(
        vp->WorkPos,
        ImVec2(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y),
        IM_COL32(8, 12, 18, 125));

    const float winW = std::clamp(vp->WorkSize.x * 0.80f, 520.0f, 920.0f);
    const float winH = std::clamp(vp->WorkSize.y * 0.72f, 360.0f, 600.0f);
    const float winX = vp->WorkPos.x + (vp->WorkSize.x - winW) * 0.5f;
    // Keep clear margin above bottom Hotbar so dragging to Hotbar is unobstructed
    const float maxBottom = vp->WorkPos.y + vp->WorkSize.y - 114.0f;
    const float winY      = std::max(vp->WorkPos.y + 18.0f,
                                     std::min(vp->WorkPos.y + (vp->WorkSize.y - winH) * 0.44f, maxBottom - winH));

    ImGui::SetNextWindowPos(ImVec2(winX, winY), ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(ImVec2(winW, winH), ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(ImVec2(420.0f, 300.0f),
                                        ImVec2(vp->WorkSize.x - 40.0f, vp->WorkSize.y - 120.0f));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.10f, 0.14f, 0.94f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.36f, 0.48f, 0.64f, 0.85f));

    bool openFlag = m_inventoryOpen;
    const ImGuiWindowFlags winFlags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("Creative Inventory  [E / ESC to Close]", &openFlag, winFlags)) {
        const ImTextureID atlasTexId = static_cast<ImTextureID>(ctx.iconAtlasTextureId);

        // Search bar + hint row
        ImGui::SetNextItemWidth(260.0f);
        if (m_focusSearchOnOpen) {
            ImGui::SetKeyboardFocusHere();
            m_focusSearchOnOpen = false;
        }
        ImGui::InputTextWithHint("##InvSearch", "Search blocks & items...", m_searchFilter, sizeof(m_searchFilter));
        if (m_searchFilter[0] != '\0') {
            ImGui::SameLine();
            if (ImGui::Button("Clear")) {
                m_searchFilter[0] = '\0';
            }
        }
        ImGui::SameLine();
        ImGui::TextDisabled("  LMB: Active Slot  |  Hover + 1-9: Assign  |  Drag -> Hotbar");

        ImGui::Spacing();

        // Category tabs: All + 9 ItemCategory groups
        if (ImGui::BeginTabBar("CreativeInvCategoryTabs", ImGuiTabBarFlags_FittingPolicyScroll)) {
            constexpr int kTabCount = static_cast<int>(ItemCategory::Count) + 1;
            for (int t = 0; t < kTabCount; ++t) {
                const char* tabLabel = (t == 0)
                    ? "All"
                    : ItemRegistry::categoryName(static_cast<ItemCategory>(t - 1));
                if (ImGui::BeginTabItem(tabLabel)) {
                    m_activeCategoryTab = t;
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }

        // Collect matching items
        std::vector<ItemId> filtered;
        if (ctx.itemRegistry) {
            const size_t total = ctx.itemRegistry->count();
            filtered.reserve(total);
            for (ItemId iid = 1; iid < total; ++iid) {
                const ItemDef& def = ctx.itemRegistry->get(iid);
                if (def.kind == ItemKind::None) continue;
                if (m_activeCategoryTab > 0) {
                    const auto wantCat = static_cast<ItemCategory>(m_activeCategoryTab - 1);
                    if (def.category != wantCat) continue;
                }
                if (!matchesInventorySearch(def, m_searchFilter)) {
                    continue;
                }
                filtered.push_back(iid);
            }
        }

        // Scrollable tile grid with ImGuiListClipper (O(visible rows) even with 500+ catalog items)
        const float  footerReserve = 24.0f;
        const ImVec2 avail         = ImGui::GetContentRegionAvail();
        const float  gridH         = std::max(120.0f, avail.y - footerReserve);

        if (ImGui::BeginChild("CreativeInvGrid", ImVec2(0.0f, gridH), true)) {
            if (filtered.empty()) {
                ImGui::TextDisabled("No items match '%s' in this category.", m_searchFilter);
            } else if (ctx.itemRegistry) {
                constexpr float tileW   = 78.0f;
                constexpr float tileH   = 82.0f;
                constexpr float gapX    = 6.0f;
                constexpr float gapY    = 6.0f;
                const float contentW    = ImGui::GetContentRegionAvail().x;
                const int   cols        = std::max(1, static_cast<int>((contentW + gapX) / (tileW + gapX)));
                const int   totalRows   = static_cast<int>((filtered.size() + static_cast<size_t>(cols) - 1u) / static_cast<size_t>(cols));
                ImDrawList* gdl         = ImGui::GetWindowDrawList();
                const ItemId activeId   = interaction.activeItem();

                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gapX, gapY));
                ImGuiListClipper clipper;
                clipper.Begin(totalRows, tileH + gapY);
                while (clipper.Step()) {
                    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                        const size_t rowStart = static_cast<size_t>(row) * static_cast<size_t>(cols);
                        const size_t rowEnd   = std::min(filtered.size(), rowStart + static_cast<size_t>(cols));
                        for (size_t idx = rowStart; idx < rowEnd; ++idx) {
                            const ItemId   iid = filtered[idx];
                            const ItemDef& def = ctx.itemRegistry->get(iid);

                            if (idx > rowStart) {
                                ImGui::SameLine(0.0f, gapX);
                            }

                            ImGui::PushID(static_cast<int>(iid));
                            const ImVec2 p0 = ImGui::GetCursorScreenPos();
                            const ImVec2 p1(p0.x + tileW, p0.y + tileH);

                            ImGui::InvisibleButton("##InvTile", ImVec2(tileW, tileH));
                            const bool hovered  = ImGui::IsItemHovered();
                            const bool isActive = (iid == activeId);

                            if (hovered) {
                                m_hoveredInventoryItem = iid;
                            }

                            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                                interaction.hotbar[static_cast<size_t>(interaction.activeSlot)] = iid;
                            }

                            // Drag from inventory to Hotbar
                            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                                DragItemPayload payload{};
                                payload.itemId           = iid;
                                payload.sourceHotbarSlot = -1;
                                ImGui::SetDragDropPayload(kDragDropItemPayloadType, &payload, sizeof(payload));
                                drawDragPreview(def, atlasTexId);
                                ImGui::EndDragDropSource();
                            }

                            // Tile visuals
                            ImU32 bgCol = IM_COL32(22, 27, 36, 215);
                            if (isActive) {
                                bgCol = IM_COL32(38, 68, 108, 230);
                            } else if (hovered) {
                                bgCol = IM_COL32(38, 48, 64, 230);
                            }

                            ImU32 borderCol = IM_COL32(68, 80, 98, 170);
                            float borderW   = 1.0f;
                            if (isActive) {
                                borderCol = IM_COL32(110, 224, 255, 255);
                                borderW   = 2.0f;
                            } else if (hovered) {
                                borderCol = IM_COL32(155, 190, 230, 235);
                                borderW   = 1.5f;
                            }

                            gdl->AddRectFilled(p0, p1, bgCol, 6.0f);
                            gdl->AddRect(p0, p1, borderCol, 6.0f, 0, borderW);

                            // 3D/2D icon centered in top region of tile
                            if (atlasTexId != 0) {
                                const IconUvRect uv = IconAtlas::uvRect(def.atlasSlot);
                                constexpr float iconSz = 50.0f;
                                const float ix0 = p0.x + (tileW - iconSz) * 0.5f;
                                const float iy0 = p0.y + 6.0f;
                                gdl->AddImage(atlasTexId,
                                              ImVec2(ix0, iy0),
                                              ImVec2(ix0 + iconSz, iy0 + iconSz),
                                              ImVec2(uv.u0, uv.v0),
                                              ImVec2(uv.u1, uv.v1));
                            }

                            // Small 3D/2D/TOOL tag in top-right corner
                            const char* tag = itemKindShortTag(def, ctx.blockRegistry);
                            if (tag[0] != '\0') {
                                const ImU32 tagCol = (def.kind == ItemKind::Block)
                                    ? IM_COL32(130, 200, 245, 175)
                                    : IM_COL32(250, 200, 110, 205);
                                const ImVec2 tsz = ImGui::CalcTextSize(tag);
                                gdl->AddText(ImVec2(p1.x - tsz.x - 4.0f, p0.y + 2.0f), tagCol, tag);
                            }

                            // Clipped 1-line item name at bottom of tile
                            const ImVec2 nameSz = ImGui::CalcTextSize(def.name.c_str());
                            const float  nx     = (nameSz.x < tileW - 8.0f)
                                ? (p0.x + (tileW - nameSz.x) * 0.5f)
                                : (p0.x + 4.0f);
                            gdl->PushClipRect(ImVec2(p0.x + 3.0f, p1.y - 22.0f), ImVec2(p1.x - 3.0f, p1.y - 2.0f), true);
                            gdl->AddText(ImVec2(nx, p1.y - 20.0f),
                                         (isActive || hovered) ? IM_COL32(255, 255, 255, 250) : IM_COL32(210, 218, 230, 225),
                                         def.name.c_str());
                            gdl->PopClipRect();

                            if (hovered && !ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                                drawItemTooltip(def, ctx.blockRegistry, atlasTexId, true);
                            }

                            ImGui::PopID();
                        }
                    }
                }
                clipper.End();
                ImGui::PopStyleVar();
            }
        }
        ImGui::EndChild();

        // Compact status footer
        const size_t totalItems = (ctx.itemRegistry && ctx.itemRegistry->count() > 0)
            ? (ctx.itemRegistry->count() - 1)
            : 0;
        ImGui::TextDisabled("Showing %zu / %zu items  |  Active Hotbar Slot: %d",
                            filtered.size(), totalItems, interaction.activeSlot + 1);
    }
    ImGui::End();

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    // Handle user clicking the [X] close button on the title bar
    if (!openFlag && m_inventoryOpen) {
        if (auto lockOpt = closeInventory()) {
            actions.requestCursorLockChange = true;
            actions.targetCursorLocked      = *lockOpt;
        }
    }
}

} // namespace voxel
