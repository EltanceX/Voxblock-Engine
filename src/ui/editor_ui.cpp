#include "ui/editor_ui.h"
#include "render/icon_atlas.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace voxel {

namespace {

const char* toolDescription(LandscapeTool tool, BrushSpaceMode spaceMode) noexcept {
    const bool is3D = (spaceMode == BrushSpaceMode::Surface3D);
    switch (tool) {
        case LandscapeTool::Sculpt:
            return is3D
                ? "LMB: Clay build outward along 3D normal\nShift+LMB: Carve inward at any angle"
                : "LMB: Smoothly raise terrain (XZ)\nShift+LMB: Smoothly lower terrain (XZ)";
        case LandscapeTool::Smooth:
            return is3D
                ? "LMB: 3D volumetric curvature smooth\n(works on cliffs, arches & overhangs)"
                : "LMB: Soften jagged slopes & cliffs\n(2.5D Gaussian height filter)";
        case LandscapeTool::Flatten:
            return is3D
                ? "LMB: Flatten onto 3D tangent plane\nShift+LMB: Scrape bumps | Alt+LMB: Pick plane"
                : "LMB: Pull terrain to target Y\nShift+LMB: Shave peaks | Alt+LMB: Pick Y";
        case LandscapeTool::Paint:
            return is3D
                ? "LMB: Paint exposed 3D surface shell\n(cliffs, overhangs, caves & ground)"
                : "LMB: Repaint solid surface layers\nusing active block or Block Palette";
        case LandscapeTool::Sphere:
            return "LMB: Add 3D voxel sphere\nShift+LMB: Carve caves & tunnels";
    }
    return "";
}

BlockId resolveActivePlaceableBlock(const EditorUiContext& ctx, BlockId fallback) noexcept {
    if (!ctx.itemRegistry || !ctx.blockRegistry) return fallback;
    if (ctx.activeEditBlockState != Block::Air &&
        ctx.blockRegistry->get(ctx.activeEditBlockState).renderLayer != BlockRenderLayer::None) {
        return ctx.activeEditBlockState;
    }
    const ItemDef& def = ctx.itemRegistry->get(ctx.activeHotbarItem);
    if (def.kind == ItemKind::Block && ctx.blockRegistry->get(def.blockId).renderLayer != BlockRenderLayer::None) {
        return def.blockId;
    }
    return fallback;
}

void drawBlockIconSmall(BlockId blockId, const EditorUiContext& ctx, float iconPx = 20.0f) {
    const ImTextureID texId = static_cast<ImTextureID>(ctx.iconAtlasTextureId);
    if (texId == 0 || !ctx.itemRegistry) return;
    const ItemId itemId = ctx.itemRegistry->itemForBlock(blockId);
    if (itemId == Item::None) return;
    const ItemDef&   def = ctx.itemRegistry->get(itemId);
    const IconUvRect uv  = IconAtlas::uvRect(def.atlasSlot);
    ImGui::Image(texId, ImVec2(iconPx, iconPx), ImVec2(uv.u0, uv.v0), ImVec2(uv.u1, uv.v1));
}

void drawActiveMaterialPreview(const EditorUiContext& ctx, const char* fallbackNote) {
    if (!ctx.itemRegistry) return;

    const ItemDef& def      = ctx.itemRegistry->get(ctx.activeHotbarItem);
    const bool     hasBlock = (def.kind == ItemKind::Block) &&
                              ctx.blockRegistry &&
                              ctx.blockRegistry->get(def.blockId).renderLayer != BlockRenderLayer::None;
    const ImTextureID texId = static_cast<ImTextureID>(ctx.iconAtlasTextureId);

    ImGui::Separator();
    ImGui::TextUnformatted("Active Brush Material (Hotbar):");

    if (texId != 0 && def.kind != ItemKind::None) {
        const IconUvRect uv = IconAtlas::uvRect(def.atlasSlot);
        ImGui::Image(texId, ImVec2(40.0f, 40.0f), ImVec2(uv.u0, uv.v0), ImVec2(uv.u1, uv.v1));
        ImGui::SameLine(0.0f, 10.0f);
    }

    ImGui::BeginGroup();
    if (hasBlock) {
        const BlockId activeState = resolveActivePlaceableBlock(ctx, def.blockId);
        const std::string stateStr = ctx.blockRegistry->formatStateString(activeState);
        ImGui::Text("%s", def.name.c_str());
        ImGui::TextDisabled("%s", stateStr.c_str());
    } else {
        ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.30f, 1.0f), "Non-block item (%s)", def.name.c_str());
        ImGui::TextDisabled("Fallback: %s (pick a block in Hotbar / E)", fallbackNote);
    }
    ImGui::EndGroup();
}

void drawLeftToolStrip(EditorSession& session, const ImGuiViewport* vp, EditorUiActions& actions) {
    auto&              editor     = session.sculptEditor();
    auto&              cfg        = editor.settings();
    auto&              advTool    = session.advancedBrushTool();
    auto&              acfg       = advTool.settings();
    const EditorToolId activeTool = session.activeToolId();

    constexpr float stripW = 120.0f;
    const float     posX   = vp->WorkPos.x + 12.0f;
    const float     posY   = vp->WorkPos.y + 52.0f;

    ImGui::SetNextWindowPos(ImVec2(posX, posY), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(stripW, 0.0f), ImGuiCond_Always);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 7.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.07f, 0.09f, 0.12f, 0.88f));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoScrollbar |
                                   ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_AlwaysAutoResize;
    if (ImGui::Begin("Tools##AxiomToolStrip", nullptr, flags)) {
        const float btnW  = ImGui::GetContentRegionAvail().x;
        const float halfW = (btnW - 4.0f) * 0.5f;

        auto styledButton = [](const char* label, bool active, const ImVec4& activeCol, const ImVec2& sz) -> bool {
            const ImVec4 col = active ? activeCol : ImVec4(0.15f, 0.19f, 0.25f, 0.90f);
            const ImVec4 hov = active
                                   ? ImVec4(std::min(1.0f, activeCol.x + 0.10f),
                                            std::min(1.0f, activeCol.y + 0.10f),
                                            std::min(1.0f, activeCol.z + 0.10f), 1.0f)
                                   : ImVec4(0.24f, 0.30f, 0.40f, 0.96f);
            ImGui::PushStyleColor(ImGuiCol_Button, col);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hov);
            const bool clicked = ImGui::Button(label, sz);
            ImGui::PopStyleColor(2);
            return clicked;
        };

        // Selection & Clipboard (Phase A1 & A2)
        ImGui::TextDisabled("SELECT");
        if (styledButton("Box", activeTool == EditorToolId::BoxSelect, ImVec4(0.14f, 0.56f, 0.76f, 0.98f), ImVec2(halfW, 24.0f))) {
            actions.switchTool = true;
            actions.targetTool = EditorToolId::BoxSelect;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("3D Box Selection + Move/Resize Gizmo");
        ImGui::SameLine(0.0f, 4.0f);
        if (styledButton("Magic", activeTool == EditorToolId::MagicSelect, ImVec4(0.56f, 0.28f, 0.78f, 0.98f), ImVec2(halfW, 24.0f))) {
            actions.switchTool = true;
            actions.targetTool = EditorToolId::MagicSelect;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("3D Flood-Fill Magic Wand (Shift: Add | Alt: Subtract)");

        {
            const bool isPaste = (activeTool == EditorToolId::PasteMove);
            const bool hasClip = !session.clipboard().empty();
            ImGui::BeginDisabled(!hasClip && !isPaste);
            if (styledButton("Paste / Move", isPaste, ImVec4(0.14f, 0.64f, 0.46f, 0.98f), ImVec2(btnW, 23.0f))) {
                actions.beginPaste = true;
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip(hasClip
                                      ? "Holographic Ghost Paste / Move / Stack [Ctrl+V]"
                                      : "Copy a selection [Ctrl+C] or load a Blueprint first");
            }
        }

        // Procedural Modeling (Phase A3)
        ImGui::Separator();
        ImGui::TextDisabled("CREATE");
        if (styledButton("Shape", activeTool == EditorToolId::Shape, ImVec4(0.14f, 0.62f, 0.52f, 0.98f), ImVec2(halfW, 24.0f))) {
            actions.switchTool = true;
            actions.targetTool = EditorToolId::Shape;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Procedural 3D Shapes (Sphere/Cylinder/Cone/Torus/Arch/Pyramid/Box)");
        ImGui::SameLine(0.0f, 4.0f);
        if (styledButton("Spline", activeTool == EditorToolId::Spline, ImVec4(0.74f, 0.52f, 0.14f, 0.98f), ImVec2(halfW, 24.0f))) {
            actions.switchTool = true;
            actions.targetTool = EditorToolId::Spline;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("3D Catmull-Rom Spline (Roads, Bridges, Tubes, Walls)");

        if (styledButton("Extrude", activeTool == EditorToolId::Extrude, ImVec4(0.22f, 0.58f, 0.34f, 0.98f), ImVec2(btnW, 23.0f))) {
            actions.switchTool = true;
            actions.targetTool = EditorToolId::Extrude;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Coplanar Connected-Face Normal Push / Pull Extrusion");

        // Sculpting Brushes (Phase A0)
        ImGui::Separator();
        ImGui::TextDisabled("SCULPT");

        const bool is3D = (cfg.spaceMode == BrushSpaceMode::Surface3D);
        ImGui::PushStyleColor(ImGuiCol_Button,
                              is3D ? ImVec4(0.16f, 0.50f, 0.66f, 0.96f) : ImVec4(0.22f, 0.52f, 0.32f, 0.96f));
        if (ImGui::Button(is3D ? "3D Normal" : "2.5D XZ", ImVec2(btnW, 22.0f))) {
            cfg.spaceMode = is3D ? BrushSpaceMode::Heightmap2D : BrushSpaceMode::Surface3D;
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Toggle Blender 3D Normal Sculpt vs Unreal 2.5D Heightmap");
        }

        const LandscapeTool tools[5] = {
            LandscapeTool::Sculpt,
            LandscapeTool::Smooth,
            LandscapeTool::Flatten,
            LandscapeTool::Paint,
            LandscapeTool::Sphere
        };
        const char* shortNames[5] = { "Sculpt", "Smooth", "Flatten", "Paint", "Sphere" };

        for (int i = 0; i < 5; ++i) {
            const bool active = (activeTool == EditorToolId::SculptBrush) && (cfg.tool == tools[i]);
            const float w     = (i == 4) ? btnW : halfW;
            if (styledButton(shortNames[i], active, ImVec4(0.76f, 0.46f, 0.12f, 0.98f), ImVec2(w, 23.0f))) {
                cfg.tool           = tools[i];
                actions.switchTool = true;
                actions.targetTool = EditorToolId::SculptBrush;
            }
            if ((i % 2) == 0 && i < 4) {
                ImGui::SameLine(0.0f, 4.0f);
            }
        }

        // Advanced Terrain & Eco Brushes (Phase A3)
        ImGui::Separator();
        ImGui::TextDisabled("FX BRUSH");
        const AdvancedBrushMode advModes[4] = {
            AdvancedBrushMode::Rock,
            AdvancedBrushMode::Erode,
            AdvancedBrushMode::Weld,
            AdvancedBrushMode::Clutter
        };
        const char* advNames[4] = { "Rock", "Erode", "Weld", "Clutter" };
        const ImVec4 advCols[4] = {
            ImVec4(0.68f, 0.38f, 0.20f, 0.98f),
            ImVec4(0.64f, 0.44f, 0.18f, 0.98f),
            ImVec4(0.18f, 0.56f, 0.72f, 0.98f),
            ImVec4(0.22f, 0.62f, 0.28f, 0.98f)
        };
        for (int i = 0; i < 4; ++i) {
            const bool active = (activeTool == EditorToolId::AdvancedBrush) && (acfg.mode == advModes[i]);
            if (styledButton(advNames[i], active, advCols[i], ImVec2(halfW, 23.0f))) {
                acfg.mode          = advModes[i];
                actions.switchTool = true;
                actions.targetTool = EditorToolId::AdvancedBrush;
            }
            if ((i % 2) == 0) {
                ImGui::SameLine(0.0f, 4.0f);
            }
        }

        ImGui::Separator();
        ImGui::TextDisabled("GLOBAL");

        auto& mask = session.mask();
        ImGui::PushStyleColor(ImGuiCol_Button,
                              mask.enabled ? ImVec4(0.72f, 0.24f, 0.28f, 0.96f) : ImVec4(0.15f, 0.19f, 0.25f, 0.85f));
        if (ImGui::Button(mask.enabled ? "Mask*" : "Mask", ImVec2(halfW, 22.0f))) {
            mask.enabled = !mask.enabled;
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toggle Global Voxel Mask");

        ImGui::SameLine(0.0f, 4.0f);

        auto&      pal   = session.palette();
        const bool mixOn = pal.isMultiBlockActive();
        ImGui::PushStyleColor(ImGuiCol_Button,
                              mixOn ? ImVec4(0.32f, 0.48f, 0.78f, 0.96f) : ImVec4(0.15f, 0.19f, 0.25f, 0.85f));
        if (ImGui::Button(mixOn ? "Mix*" : "Mix", ImVec2(halfW, 22.0f))) {
            pal.mode = mixOn ? PaletteSampleMode::SingleActive : PaletteSampleMode::Noise3D;
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toggle Multi-Block Palette Mix");

        auto&      sym   = session.symmetry();
        const bool symOn = sym.isActive();
        ImGui::PushStyleColor(ImGuiCol_Button,
                              symOn ? ImVec4(0.74f, 0.24f, 0.62f, 0.98f) : ImVec4(0.15f, 0.19f, 0.25f, 0.85f));
        const char* symLbl = symOn ? SymmetryState::shortModeBadge(sym.mode) : "Sym: OFF";
        if (ImGui::Button(symLbl, ImVec2(btnW, 22.0f))) {
            const uint8_t next = (static_cast<uint8_t>(sym.mode) + 1u) % 5u;
            sym.mode = static_cast<SymmetryMode>(next);
            if (sym.isActive() && sym.origin == glm::ivec3(0, 64, 0)) {
                actions.setSymmetryAtCamera = true;
            }
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Cycle Global Symmetry (Off -> X -> Z -> XZ 4x -> Radial 4x)");
        }

        if (!session.selection().empty()) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.45f, 0.22f, 0.24f, 0.92f));
            if (ImGui::Button("Clear Sel", ImVec2(btnW, 22.0f))) {
                actions.clearSelection = true;
            }
            ImGui::PopStyleColor();
        }
    }
    ImGui::End();

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(2);
}

void drawSelectionAndRegionOpsSection(EditorSession& session, const EditorUiContext& ctx, EditorUiActions& actions) {
    auto&      sel    = session.selection();
    const bool hasSel = !sel.empty();

    char headerLabel[96];
    if (hasSel) {
        const glm::ivec3 s = sel.size();
        std::snprintf(headerLabel, sizeof(headerLabel),
                      "Selection & Region Ops  [%s %dx%dx%d]###AxiomSelectionSection",
                      sel.isBox() ? "Box" : "Sparse", s.x, s.y, s.z);
    } else {
        std::snprintf(headerLabel, sizeof(headerLabel), "Selection & Region Ops  [Empty]###AxiomSelectionSection");
    }

    if (hasSel) {
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.14f, 0.44f, 0.58f, 0.88f));
    }
    const bool open = ImGui::CollapsingHeader(headerLabel, hasSel ? ImGuiTreeNodeFlags_DefaultOpen : 0);
    if (hasSel) {
        ImGui::PopStyleColor();
    }
    if (!open) return;

    if (!hasSel) {
        ImGui::TextDisabled("No active selection. Use 'Box Sel' or 'Magic' on the left bar.");
        if (!session.clipboard().empty()) {
            const glm::ivec3 csz = session.clipboard().size();
            ImGui::Text("Clipboard Ready: %dx%dx%d (%u blocks)", csz.x, csz.y, csz.z, session.clipboard().nonAirCount());
            if (ImGui::Button("Enter Paste Preview [Ctrl+V]", ImVec2(-1.0f, 0.0f))) {
                actions.beginPaste = true;
            }
        }
        return;
    }

    const glm::ivec3 sz = sel.size();
    ImGui::Text("Type: %s | Size: %d x %d x %d | Voxels: %llu",
                sel.isBox() ? "Box (AABB)" : "Sparse (Magic/Bool)",
                sz.x, sz.y, sz.z,
                static_cast<unsigned long long>(sel.voxelCount()));

    if (sel.isBox()) {
        glm::ivec3 lo = sel.minPos();
        glm::ivec3 hi = sel.maxPos();
        bool changed  = false;
        if (ImGui::DragInt3("Min XYZ##SelMin", &lo.x, 0.25f)) changed = true;
        if (ImGui::DragInt3("Max XYZ##SelMax", &hi.x, 0.25f)) changed = true;
        if (changed) {
            sel.setBox(lo, hi);
            session.boxSelectTool().syncCornersFromSelection(sel);
        }

        if (ImGui::SmallButton("Expand +1")) {
            sel.expandBox(1);
            session.boxSelectTool().syncCornersFromSelection(sel);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Shrink -1")) {
            sel.expandBox(-1);
            session.boxSelectTool().syncCornersFromSelection(sel);
        }
        ImGui::SameLine();
    }

    if (ImGui::SmallButton("Clear [Esc]")) {
        actions.clearSelection = true;
    }

    // Phase A2: Clipboard quick actions (Copy / Cut+Move / Paste)
    ImGui::Separator();
    const float clipBtnW = (ImGui::GetContentRegionAvail().x - 12.0f) / 3.0f;
    if (ImGui::Button("Copy [C]", ImVec2(clipBtnW, 25.0f))) {
        actions.copySelection = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copy selection into Clipboard [Ctrl+C]");
    ImGui::SameLine(0.0f, 6.0f);
    if (ImGui::Button("Move [X]", ImVec2(clipBtnW, 25.0f))) {
        actions.cutSelection = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Cut selection & float with 3D Gizmo to move [Ctrl+X]");
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::BeginDisabled(session.clipboard().empty());
    if (ImGui::Button("Paste [V]", ImVec2(clipBtnW, 25.0f))) {
        actions.beginPaste = true;
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Float Clipboard hologram for placement [Ctrl+V]");
    }

    if (!session.lastClipboardStatus().empty()) {
        ImGui::TextColored(ImVec4(0.45f, 0.92f, 0.78f, 1.0f), "%s", session.lastClipboardStatus().c_str());
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Region Batch Operations (Atomic Undo):");

    const float btnW = (ImGui::GetContentRegionAvail().x - 12.0f) / 3.0f;
    struct OpButton {
        RegionOpKind kind;
        const char*  label;
        const char*  tip;
    };
    static constexpr OpButton kOps[8] = {
        { RegionOpKind::Fill,    "Fill",    "Fill selection with active block / Block Palette" },
        { RegionOpKind::Replace, "Replace", "Replace matching source block (or Global Mask) with Palette" },
        { RegionOpKind::Delete,  "Delete",  "Clear selected voxels to Air [Delete]" },
        { RegionOpKind::Walls,   "Walls",   "Build 4 vertical perimeter walls using Palette" },
        { RegionOpKind::Outline, "Outline", "Build 6-sided outer shell using Palette" },
        { RegionOpKind::Hollow,  "Hollow",  "Clear interior solid voxels, keeping outer shell intact" },
        { RegionOpKind::Overlay, "Overlay", "Lay Palette layers atop exposed solid surfaces" },
        { RegionOpKind::Smooth,  "Smooth",  "Run 3D Gaussian curvature smoothing across selection" }
    };

    for (int i = 0; i < 8; ++i) {
        if (i % 3 != 0) ImGui::SameLine(0.0f, 6.0f);
        const bool isDel = (kOps[i].kind == RegionOpKind::Delete);
        if (isDel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.20f, 0.22f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.76f, 0.26f, 0.28f, 1.00f));
        }
        if (ImGui::Button(kOps[i].label, ImVec2(btnW, 25.0f))) {
            actions.executeRegionOp = true;
            actions.regionOpKind    = kOps[i].kind;
        }
        if (isDel) {
            ImGui::PopStyleColor(2);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", kOps[i].tip);
        }
    }

    auto& opParams = session.regionOpParams();
    ImGui::Spacing();
    ImGui::SliderInt("Wall/Shell Thick##RegThick", &opParams.thickness, 1, 6);
    ImGui::SliderInt("Overlay Depth##RegOvl", &opParams.overlayDepth, 1, 5);
    ImGui::SliderInt("Smooth Iters##RegSm", &opParams.smoothIterations, 1, 5);
    ImGui::Checkbox("Async ThreadPool (>100k voxels)##RegAsync", &opParams.autoAsyncLargeOps);

    if (session.hasActiveAsyncRegionOp()) {
        const float pct = session.asyncRegionOpProgress();
        char        progBuf[96];
        std::snprintf(progBuf, sizeof(progBuf), "%s  %.0f%%",
                      session.asyncRegionOpLabel().c_str(), pct * 100.0f);
        ImGui::ProgressBar(pct, ImVec2(ImGui::GetContentRegionAvail().x - 66.0f, 20.0f), progBuf);
        ImGui::SameLine(0.0f, 6.0f);
        if (ImGui::Button("Cancel##AsyncCancel", ImVec2(60.0f, 20.0f))) {
            actions.cancelAsyncRegionOp = true;
        }
    }

    ImGui::Checkbox("Replace Using Global Mask Only##RegRepMask", &opParams.replaceUseMaskOnly);
    if (!opParams.replaceUseMaskOnly) {
        drawBlockIconSmall(opParams.replaceSourceBlock, ctx, 18.0f);
        ImGui::SameLine(0.0f, 6.0f);
        const char* srcName = (ctx.blockRegistry && opParams.replaceSourceBlock < ctx.blockRegistry->count())
            ? ctx.blockRegistry->get(opParams.replaceSourceBlock).name.c_str()
            : "Stone";
        ImGui::Text("Replace From: %s", srcName);
        ImGui::SameLine();
        if (ImGui::SmallButton("Hotbar##RegRepSrc")) {
            opParams.replaceSourceBlock = resolveActivePlaceableBlock(ctx, Block::Stone);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Air##RegRepAir")) {
            opParams.replaceSourceBlock = Block::Air;
        }
    }

    const auto& lastRes = session.lastRegionOpResult();
    if (!lastRes.message.empty()) {
        ImGui::TextColored(lastRes.ok ? ImVec4(0.38f, 0.94f, 0.56f, 1.0f) : ImVec4(1.0f, 0.45f, 0.35f, 1.0f),
                           "%s", lastRes.message.c_str());
    }
}

void drawBlockStatePickerSection(EditorSession& session, const EditorUiContext& ctx) {
    if (!ctx.itemRegistry || !ctx.blockRegistry) return;

    const ItemDef& itemDef = ctx.itemRegistry->get(ctx.activeHotbarItem);
    if (itemDef.kind != ItemKind::Block) return;

    const BlockRegistry& reg    = *ctx.blockRegistry;
    const BlockId        baseId = reg.baseState(itemDef.blockId);
    const BlockDef&      bdef   = reg.get(baseId);
    if (bdef.stateKind == BlockStateKind::None) return;

    const BlockId   curId  = session.resolveEditBlock(baseId, reg);
    const BlockDef& curDef = reg.get(curId);
    BlockStateProps props  = curDef.state;
    const bool      overridden = session.hasEditStateOverride(baseId);

    char headerLabel[128];
    std::snprintf(headerLabel, sizeof(headerLabel), "Block State: %s%s###AxiomBlockStateSection",
                  bdef.name.c_str(), overridden ? " *" : "");

    if (overridden) {
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.18f, 0.48f, 0.62f, 0.88f));
    }
    const bool open = ImGui::CollapsingHeader(headerLabel, ImGuiTreeNodeFlags_DefaultOpen);
    if (overridden) {
        ImGui::PopStyleColor();
    }
    if (!open) return;

    const std::string stateStr = reg.formatStateString(curId);
    ImGui::TextColored(ImVec4(0.55f, 0.88f, 1.0f, 1.0f), "%s", stateStr.c_str());

    auto stateBtn = [&](const char* label, bool selected, float width = 0.0f) -> bool {
        ImGui::PushStyleColor(ImGuiCol_Button,
                              selected ? ImVec4(0.18f, 0.56f, 0.78f, 0.98f) : ImVec4(0.16f, 0.20f, 0.27f, 0.90f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              selected ? ImVec4(0.24f, 0.66f, 0.90f, 1.00f) : ImVec4(0.24f, 0.30f, 0.40f, 0.95f));
        const bool clicked = ImGui::Button(label, ImVec2(width, 22.0f));
        ImGui::PopStyleColor(2);
        return clicked;
    };

    bool changed = false;
    const float availW = ImGui::GetContentRegionAvail().x;

    auto drawFacingRow = [&]() {
        ImGui::TextDisabled("Facing:");
        ImGui::SameLine();
        const float w4 = std::max(38.0f, (ImGui::GetContentRegionAvail().x - 12.0f) * 0.25f);
        const char* labels[4] = { "N##BSFN", "E##BSFE", "S##BSFS", "W##BSFW" };
        for (int i = 0; i < 4; ++i) {
            const auto f = static_cast<HorizontalFacing>(i);
            if (stateBtn(labels[i], props.facing == f, w4)) {
                props.facing = f;
                changed      = true;
            }
            if (i < 3) ImGui::SameLine(0.0f, 4.0f);
        }
    };

    auto drawHalfRow = [&]() {
        ImGui::TextDisabled("Half:  ");
        ImGui::SameLine();
        const float w2 = std::max(60.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
        if (stateBtn("Bottom##BSHB", props.half == BlockHalf::Bottom, w2)) {
            props.half = BlockHalf::Bottom;
            changed    = true;
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (stateBtn("Top (Inverted)##BSHT", props.half == BlockHalf::Top, w2)) {
            props.half = BlockHalf::Top;
            changed    = true;
        }
    };

    auto drawOpenRow = [&]() {
        ImGui::TextDisabled("Open:  ");
        ImGui::SameLine();
        const float w2 = std::max(60.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
        if (stateBtn("Closed##BSOC", !props.open, w2)) {
            props.open = false;
            changed    = true;
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (stateBtn("Open##BSOO", props.open, w2)) {
            props.open = true;
            changed    = true;
        }
    };

    switch (bdef.stateKind) {
        case BlockStateKind::Axis: {
            const float w3 = std::max(50.0f, (availW - 8.0f) / 3.0f);
            if (stateBtn("Axis Y (Up)##BSAY", props.axis == BlockAxis::Y, w3)) { props.axis = BlockAxis::Y; changed = true; }
            ImGui::SameLine(0.0f, 4.0f);
            if (stateBtn("Axis X (E-W)##BSAX", props.axis == BlockAxis::X, w3)) { props.axis = BlockAxis::X; changed = true; }
            ImGui::SameLine(0.0f, 4.0f);
            if (stateBtn("Axis Z (N-S)##BSAZ", props.axis == BlockAxis::Z, w3)) { props.axis = BlockAxis::Z; changed = true; }
            break;
        }
        case BlockStateKind::Torch: {
            const float w5 = std::max(40.0f, (availW - 16.0f) / 5.0f);
            if (stateBtn("Floor##BSTF", !props.wallMounted, w5)) {
                props.wallMounted = false;
                changed           = true;
            }
            const char* wLabels[4] = { "W-N##BSTN", "W-E##BSTE", "W-S##BSTS", "W-W##BSTW" };
            for (int i = 0; i < 4; ++i) {
                ImGui::SameLine(0.0f, 4.0f);
                const auto f = static_cast<HorizontalFacing>(i);
                if (stateBtn(wLabels[i], props.wallMounted && props.facing == f, w5)) {
                    props.wallMounted = true;
                    props.facing      = f;
                    changed           = true;
                }
            }
            break;
        }
        case BlockStateKind::Slab: {
            const float w3 = std::max(50.0f, (availW - 8.0f) / 3.0f);
            if (stateBtn("Bottom##BSSB", props.slabType == SlabType::Bottom, w3)) { props.slabType = SlabType::Bottom; changed = true; }
            ImGui::SameLine(0.0f, 4.0f);
            if (stateBtn("Top##BSST", props.slabType == SlabType::Top, w3)) { props.slabType = SlabType::Top; changed = true; }
            ImGui::SameLine(0.0f, 4.0f);
            if (stateBtn("Double##BSSD", props.slabType == SlabType::Double, w3)) { props.slabType = SlabType::Double; changed = true; }
            break;
        }
        case BlockStateKind::Stairs:
            drawFacingRow();
            drawHalfRow();
            break;
        case BlockStateKind::FenceGate:
            drawFacingRow();
            drawOpenRow();
            break;
        case BlockStateKind::Trapdoor:
            drawFacingRow();
            drawHalfRow();
            drawOpenRow();
            break;
        case BlockStateKind::Lantern: {
            const float w2 = std::max(60.0f, (availW - 4.0f) * 0.5f);
            if (stateBtn("Standing (Floor)##BSLS", !props.hanging, w2)) { props.hanging = false; changed = true; }
            ImGui::SameLine(0.0f, 4.0f);
            if (stateBtn("Hanging (Ceiling)##BSLH", props.hanging, w2)) { props.hanging = true; changed = true; }
            break;
        }
        case BlockStateKind::Ladder:
            drawFacingRow();
            break;
        case BlockStateKind::None:
            break;
    }

    if (changed) {
        const BlockId targetId = reg.findStateVariant(baseId, props);
        session.setEditStateOverride(baseId, targetId);
    }

    if (overridden) {
        if (ImGui::SmallButton("Reset Default State##BSReset")) {
            session.clearEditStateOverride(baseId);
        }
    }
    ImGui::TextDisabled("Applies to Fill/Replace/Shape/Spline/Brush/Palette.");
}

void drawSymmetrySection(EditorSession& session, EditorUiActions& actions) {
    auto&      sym   = session.symmetry();
    const bool symOn = sym.isActive();

    char headerLabel[96];
    std::snprintf(headerLabel, sizeof(headerLabel),
                  "Symmetry  [%s]###AxiomSymmetrySection",
                  SymmetryState::modeName(sym.mode));

    if (symOn) {
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.58f, 0.20f, 0.48f, 0.90f));
    }
    const bool open = ImGui::CollapsingHeader(headerLabel, symOn ? ImGuiTreeNodeFlags_DefaultOpen : 0);
    if (symOn) {
        ImGui::PopStyleColor();
    }
    if (!open) return;

    const char* modeNames[5] = {
        "Off",
        "Mirror X (2x)",
        "Mirror Z (2x)",
        "Mirror XZ (4x)",
        "Radial 90 deg (4x)"
    };
    int mIdx = static_cast<int>(sym.mode);
    if (ImGui::Combo("Mode##SymMode", &mIdx, modeNames, 5)) {
        sym.mode = static_cast<SymmetryMode>(mIdx);
        if (!sym.isActive()) sym.resetGizmo();
    }

    if (!sym.isActive()) {
        ImGui::TextDisabled("Enable Mirror or Radial symmetry to mirror every brush, Shape, Spline, Paste & Extrude.");
        return;
    }

    ImGui::DragInt3("Center XYZ##SymOrigin", &sym.origin.x, 0.5f);
    if (ImGui::SmallButton("Center @ Camera##SymCam")) {
        actions.setSymmetryAtCamera = true;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(session.selection().empty());
    if (ImGui::SmallButton("Center @ Selection##SymSel")) {
        actions.setSymmetryAtSelection = true;
    }
    ImGui::EndDisabled();

    ImGui::Checkbox("Drag Center with 3D Gizmo##SymGizmo", &sym.editOriginGizmo);
    ImGui::Checkbox("Even-Width Pivot (+0.5 Edge)##SymHalf", &sym.halfBlockCenter);
    ImGui::Checkbox("Show Mirror Reference Planes##SymPlanes", &sym.showReferencePlanes);
    if (sym.showReferencePlanes) {
        ImGui::SliderFloat("Plane Radius##SymExt", &sym.planeExtent, 8.0f, 64.0f, "%.0f");
    }
}

void drawBlueprintsSection(EditorSession&         session,
                           const EditorUiContext& ctx,
                           char                   (&nameBuf)[64],
                           BlueprintFormat&       saveFormat,
                           EditorUiActions&       actions) {
    const size_t bpCount = ctx.blueprints ? ctx.blueprints->size() : 0u;
    char headerLabel[96];
    std::snprintf(headerLabel, sizeof(headerLabel), "Blueprints & Schematics  (%zu)###AxiomBlueprintsSection", bpCount);

    if (!ImGui::CollapsingHeader(headerLabel)) {
        return;
    }

    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputText("##BpNameInput", nameBuf, sizeof(nameBuf));

    const char* fmtLabels[3] = {
        "Native (.vxstruct)",
        "MC Sponge v2 (.schem)",
        "Litematica v6 (.litematic)"
    };
    int fmtIdx = static_cast<int>(saveFormat);
    if (ImGui::Combo("Export Format##BpFmt", &fmtIdx, fmtLabels, 3)) {
        saveFormat = static_cast<BlueprintFormat>(fmtIdx);
    }

    const float halfW = (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f;
    ImGui::BeginDisabled(session.selection().empty() || nameBuf[0] == '\0');
    if (ImGui::Button("Save Selection", ImVec2(halfW, 24.0f))) {
        actions.saveBlueprintFromSelection = true;
        actions.blueprintName              = nameBuf;
        actions.saveBlueprintFormat        = saveFormat;
    }
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::BeginDisabled(session.clipboard().empty() || nameBuf[0] == '\0');
    if (ImGui::Button("Save Clipboard", ImVec2(halfW, 24.0f))) {
        actions.saveBlueprintFromClipboard = true;
        actions.blueprintName              = nameBuf;
        actions.saveBlueprintFormat        = saveFormat;
    }
    ImGui::EndDisabled();

    if (ImGui::SmallButton("Refresh blueprints/")) {
        actions.refreshBlueprints = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Supports .vxstruct / .schem / .litematic");

    if (!ctx.lastBlueprintStatus.empty()) {
        ImGui::TextColored(ctx.lastBlueprintOk ? ImVec4(0.38f, 0.94f, 0.56f, 1.0f) : ImVec4(1.0f, 0.45f, 0.35f, 1.0f),
                           "%s", ctx.lastBlueprintStatus.c_str());
    }

    if (ctx.blueprints) {
        if (ImGui::BeginChild("BlueprintsList", ImVec2(0.0f, 124.0f), true)) {
            if (ctx.blueprints->empty()) {
                ImGui::TextDisabled("Drop .vxstruct / .schem / .litematic files into blueprints/ or Save Selection!");
            } else {
                for (size_t i = 0; i < ctx.blueprints->size(); ++i) {
                    const BlueprintInfo& bp = (*ctx.blueprints)[i];
                    ImGui::PushID(static_cast<int>(i));

                    ImVec4 badgeCol{ 0.35f, 0.88f, 0.98f, 1.0f };
                    if (bp.format == BlueprintFormat::SpongeSchem) badgeCol = { 0.42f, 0.94f, 0.48f, 1.0f };
                    if (bp.format == BlueprintFormat::Litematic)   badgeCol = { 0.98f, 0.72f, 0.32f, 1.0f };

                    ImGui::TextColored(badgeCol, "[%s]", BlueprintCodec::formatBadge(bp.format));
                    ImGui::SameLine(0.0f, 4.0f);
                    ImGui::Text("%s (%dx%dx%d)", bp.name.c_str(), bp.size.x, bp.size.y, bp.size.z);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Place")) {
                        actions.loadBlueprint       = true;
                        actions.targetBlueprintPath = bp.path;
                    }
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();
    }
}

void drawPaletteSection(BlockPalette& palette, const EditorUiContext& ctx) {
    const bool mixActive = palette.isMultiBlockActive();
    char headerLabel[96];
    std::snprintf(headerLabel, sizeof(headerLabel),
                  "Block Palette  [%s]###AxiomPaletteSection",
                  mixActive ? BlockPalette::sampleModeName(palette.mode) : "Hotbar Single");

    if (mixActive) {
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.22f, 0.38f, 0.62f, 0.88f));
    }
    const bool open = ImGui::CollapsingHeader(headerLabel, mixActive ? ImGuiTreeNodeFlags_DefaultOpen : 0);
    if (mixActive) {
        ImGui::PopStyleColor();
    }
    if (!open) return;

    const char* modeLabels[4] = {
        "Active Hotbar Block",
        "Weighted Random Mix",
        "3D Noise Patches",
        "Slope Gradient (Flat -> Cliff)"
    };
    int modeIdx = static_cast<int>(palette.mode);
    if (ImGui::Combo("Mode##PalMode", &modeIdx, modeLabels, 4)) {
        palette.mode = static_cast<PaletteSampleMode>(modeIdx);
    }

    ImGui::TextDisabled("Presets:");
    for (int i = 0; i < 4; ++i) {
        if (i % 2 == 1) ImGui::SameLine(0.0f, 6.0f);
        const auto preset = static_cast<PalettePreset>(i);
        if (ImGui::SmallButton(BlockPalette::presetName(preset))) {
            palette.loadPreset(preset);
        }
    }

    if (palette.mode != PaletteSampleMode::SingleActive) {
        if (palette.mode == PaletteSampleMode::Noise3D || palette.mode == PaletteSampleMode::SlopeGradient) {
            ImGui::SliderFloat("Noise Scale##PalScale", &palette.noiseScale, 0.03f, 0.45f, "%.2f");
        }
        if (palette.mode == PaletteSampleMode::SlopeGradient) {
            ImGui::SliderFloat("Slope Jitter##PalJitter", &palette.slopeJitterDeg, 0.0f, 25.0f, "%.1f deg");
        }
        ImGui::InputInt("Seed##PalSeed", &palette.seed);

        const BlockId activeBlock = resolveActivePlaceableBlock(ctx, Block::Stone);
        if (ImGui::Button("+ Add Hotbar Block##PalAdd")) {
            palette.addEntry(activeBlock, 0.25f);
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear##PalClear")) {
            palette.clearEntries();
        }

        float totalW = 0.0f;
        for (const auto& e : palette.entries) {
            totalW += std::max(0.0f, e.weight);
        }
        if (totalW <= 1e-6f) totalW = 1.0f;

        if (palette.entries.empty()) {
            ImGui::TextDisabled("Palette empty (using Active Hotbar Block).");
        } else {
            for (size_t i = 0; i < palette.entries.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                auto& entry = palette.entries[i];

                drawBlockIconSmall(entry.blockId, ctx, 20.0f);
                ImGui::SameLine(0.0f, 6.0f);

                const char* bname = (ctx.blockRegistry && entry.blockId < ctx.blockRegistry->count())
                    ? ctx.blockRegistry->get(entry.blockId).name.c_str()
                    : "Block";
                const float pct = (std::max(0.0f, entry.weight) / totalW) * 100.0f;
                ImGui::SetNextItemWidth(105.0f);
                ImGui::SliderFloat("##W", &entry.weight, 0.05f, 5.0f, "%.2f");
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::Text("%.0f%% %s", pct, bname);

                if (i > 0) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("^")) {
                        std::swap(palette.entries[i], palette.entries[i - 1]);
                    }
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) {
                    palette.removeEntry(i);
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
        }
    }
}

void drawMaskSection(BlockMask& mask, const VoxelSelection& sel, const EditorUiContext& ctx) {
    char headerLabel[96];
    const std::string sum = ctx.blockRegistry ? mask.summary(*ctx.blockRegistry) : std::string(mask.enabled ? "ON" : "OFF");
    std::snprintf(headerLabel, sizeof(headerLabel), "Global Mask  [%s]###AxiomMaskSection", sum.c_str());

    if (mask.enabled) {
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.62f, 0.22f, 0.26f, 0.88f));
    }
    const bool open = ImGui::CollapsingHeader(headerLabel, mask.enabled ? ImGuiTreeNodeFlags_DefaultOpen : 0);
    if (mask.enabled) {
        ImGui::PopStyleColor();
    }
    if (!open) return;

    ImGui::Checkbox("Enable Global Mask", &mask.enabled);
    ImGui::SameLine();
    ImGui::Checkbox("Invert All", &mask.invertAll);
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset##MaskReset")) {
        mask.reset();
    }

    ImGui::BeginDisabled(!mask.enabled);

    ImGui::Checkbox("Restrict Brushes to Selection##MaskInSel", &mask.restrictToSelection);
    if (mask.restrictToSelection && sel.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.30f, 1.0f), "(No Sel)");
    }

    const char* blockModes[5] = {
        "Any Block",
        "Air Only",
        "Solid Only",
        "Only Listed (Whitelist)",
        "Exclude Listed (Blacklist)"
    };
    int bmIdx = static_cast<int>(mask.blockMode);
    if (ImGui::Combo("Block Rule##MaskBM", &bmIdx, blockModes, 5)) {
        mask.blockMode = static_cast<MaskBlockMode>(bmIdx);
    }

    if (mask.blockMode == MaskBlockMode::Whitelist || mask.blockMode == MaskBlockMode::Blacklist) {
        const BlockId activeBlock = resolveActivePlaceableBlock(ctx, Block::Stone);
        if (ImGui::SmallButton("+ Add Hotbar Block##MaskAdd")) {
            mask.addBlock(activeBlock);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Air##MaskAddAir")) {
            mask.addBlock(Block::Air);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear##MaskClr")) {
            mask.clearBlocks();
        }

        if (mask.blockList.empty()) {
            ImGui::TextDisabled("(Block list empty)");
        } else {
            for (size_t i = 0; i < mask.blockList.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                const BlockId bid = mask.blockList[i];
                drawBlockIconSmall(bid, ctx, 18.0f);
                ImGui::SameLine(0.0f, 4.0f);
                const char* bname = (ctx.blockRegistry && bid < ctx.blockRegistry->count())
                    ? ctx.blockRegistry->get(bid).name.c_str()
                    : "Block";
                ImGui::TextUnformatted(bname);
                ImGui::SameLine();
                if (ImGui::SmallButton("x##MaskRem")) {
                    mask.removeBlock(bid);
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
        }
    }

    const char* surfModes[3] = { "Any", "Exposed Surface Only", "Interior Solid Only" };
    int smIdx = static_cast<int>(mask.surfaceFilter);
    if (ImGui::Combo("Surface##MaskSurf", &smIdx, surfModes, 3)) {
        mask.surfaceFilter = static_cast<MaskSurfaceFilter>(smIdx);
    }

    ImGui::Checkbox("Y Height Range##MaskY", &mask.enableYRange);
    if (mask.enableYRange) {
        ImGui::SetNextItemWidth(110.0f);
        ImGui::DragInt("Min Y##MaskMinY", &mask.minY, 1.0f, -64, 319);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110.0f);
        ImGui::DragInt("Max Y##MaskMaxY", &mask.maxY, 1.0f, -64, 319);
    }

    ImGui::Checkbox("Slope Angle Range##MaskSlope", &mask.enableSlopeRange);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("0 deg = flat ground, 45 deg = hillside, 90 deg = vertical cliff, >90 deg = ceiling/overhang");
    }
    if (mask.enableSlopeRange) {
        ImGui::SliderFloat("Min Slope##MaskMinS", &mask.minSlopeDeg, 0.0f, 180.0f, "%.0f deg");
        ImGui::SliderFloat("Max Slope##MaskMaxS", &mask.maxSlopeDeg, 0.0f, 180.0f, "%.0f deg");
    }

    ImGui::Checkbox("6-Neighbor Filter##MaskNb", &mask.enableNeighbor);
    if (mask.enableNeighbor) {
        ImGui::SameLine();
        ImGui::Checkbox("Not##MaskNbInv", &mask.invertNeighbor);
        drawBlockIconSmall(mask.requiredNeighbor, ctx, 18.0f);
        ImGui::SameLine(0.0f, 4.0f);
        const char* nbName = (ctx.blockRegistry && mask.requiredNeighbor < ctx.blockRegistry->count())
            ? ctx.blockRegistry->get(mask.requiredNeighbor).name.c_str()
            : "Air";
        ImGui::Text("Near: %s", nbName);
        ImGui::SameLine();
        if (ImGui::SmallButton("Hotbar##MaskNbSet")) {
            mask.requiredNeighbor = resolveActivePlaceableBlock(ctx, Block::Stone);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Air##MaskNbAir")) {
            mask.requiredNeighbor = Block::Air;
        }
    }

    ImGui::EndDisabled();
}

} // namespace

EditorUiActions EditorUi::buildWidgets(EditorSession& session, const EditorUiContext& ctx) {
    EditorUiActions actions{};

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp) return actions;

    // 1. Left compact Axiom-style tool strip
    drawLeftToolStrip(session, vp, actions);

    // 2. Right docked inspector window
    auto&              editor     = session.sculptEditor();
    const EditorToolId activeTool = session.activeToolId();

    constexpr float panelW = 356.0f;
    const float     panelH = std::min(750.0f, std::max(440.0f, vp->WorkSize.y - 120.0f));
    const float     posX   = vp->WorkPos.x + vp->WorkSize.x - panelW - 14.0f;
    const float     posY   = vp->WorkPos.y + 52.0f;

    ImGui::SetNextWindowPos(ImVec2(posX, posY), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelW, panelH), ImGuiCond_FirstUseEver);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.10f, 0.13f, 0.90f));

    if (ImGui::Begin("Voxel Editor  [Edit Mode]")) {
        if (activeTool == EditorToolId::PasteMove) {
            auto& pasteTool = session.pasteMoveTool();
            auto& pcfg      = pasteTool.settings();
            auto& clip      = session.clipboard();
            const glm::ivec3 csz = clip.size();

            ImGui::TextColored(ImVec4(0.30f, 0.96f, 0.72f, 1.0f),
                               "Active Tool: Ghost Paste / Move / Stack");
            ImGui::Text("Clipboard: %dx%dx%d (%u solid/placeable blocks)", csz.x, csz.y, csz.z, clip.nonAirCount());
            ImGui::TextDisabled("Drag Gizmo: Move | LMB: Snap | R: Rot90 | F: Flip");
            ImGui::Separator();

            const float halfTop = (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f;
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.62f, 0.42f, 0.98f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.20f, 0.74f, 0.50f, 1.00f));
            if (ImGui::Button("Stamp [Enter]", ImVec2(halfTop, 28.0f))) {
                actions.confirmPaste = true;
            }
            ImGui::PopStyleColor(2);

            ImGui::SameLine(0.0f, 6.0f);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.22f, 0.24f, 0.95f));
            if (ImGui::Button("Exit [Esc]", ImVec2(halfTop, 28.0f))) {
                actions.cancelPaste = true;
            }
            ImGui::PopStyleColor();

            glm::ivec3 orig = pasteTool.origin();
            if (ImGui::DragInt3("Origin XYZ##PasteOrig", &orig.x, 0.25f)) {
                pasteTool.setOrigin(orig);
            }

            // Transform buttons
            if (ImGui::SmallButton("Rot Y +90 [R]")) {
                actions.rotatePasteCW = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Flip X [F]")) {
                actions.flipPaste     = true;
                actions.flipPasteAxis = 0;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Flip Y")) {
                actions.flipPaste     = true;
                actions.flipPasteAxis = 1;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Flip Z")) {
                actions.flipPaste     = true;
                actions.flipPasteAxis = 2;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Crop")) {
                actions.cropClipboard = true;
            }

            ImGui::Checkbox("Ignore Air##PasteIgnAir", &pcfg.ignoreAir);
            ImGui::SameLine();
            ImGui::Checkbox("Use Mask##PasteMask", &pcfg.respectMask);
            ImGui::Checkbox("Keep Preview After Stamp##PasteKeep", &pcfg.keepActiveAfterPaste);
            ImGui::SliderFloat("Hologram Opacity##PasteOp", &pcfg.previewOpacity, 0.20f, 0.95f, "%.2f");

            ImGui::Separator();
            ImGui::TextUnformatted("Stack / Array Copies:");
            ImGui::SliderInt("Stack Count##PasteStkCnt", &pcfg.stackCount, 1, 32);
            if (pcfg.stackCount > 1) {
                const char* dirLabels[6] = { "+X (East)", "-X (West)", "+Y (Up)", "-Y (Down)", "+Z (South)", "-Z (North)" };
                int dIdx = static_cast<int>(pcfg.stackDirection);
                if (ImGui::Combo("Stack Dir##PasteStkDir", &dIdx, dirLabels, 6)) {
                    pcfg.stackDirection = static_cast<FaceDir>(dIdx);
                }
                ImGui::SliderInt("Stack Gap##PasteStkGap", &pcfg.stackGap, -8, 32);
            }

            if (!session.lastClipboardStatus().empty()) {
                ImGui::TextColored(ImVec4(0.45f, 0.92f, 0.78f, 1.0f), "%s", session.lastClipboardStatus().c_str());
            }
        } else if (activeTool == EditorToolId::BoxSelect) {
            auto& boxTool = session.boxSelectTool();
            ImGui::TextColored(ImVec4(0.32f, 0.88f, 1.0f, 1.0f), "Active Tool: Box Select + 3D Gizmo");
            ImGui::TextDisabled("LMB Drag: Sweep Box | Shift+LMB: Set Pos2");
            ImGui::TextDisabled("Alt+LMB: Target Air Face | Drag Gizmo: Move/Resize");
            ImGui::Separator();

            const char* gizmoModes[4] = {
                "Move + Face Resize",
                "Move Only (3-Axis)",
                "Face Resize Only (6-Face)",
                "Hidden"
            };
            int gmIdx = static_cast<int>(boxTool.gizmo().mode());
            if (ImGui::Combo("Gizmo Mode##BoxGizmo", &gmIdx, gizmoModes, 4)) {
                boxTool.gizmo().setMode(static_cast<GizmoMode>(gmIdx));
            }
            if (boxTool.gizmo().isHoveredOrDragging()) {
                const GizmoHandle h = boxTool.gizmo().isDragging()
                    ? boxTool.gizmo().activeHandle()
                    : boxTool.gizmo().hoveredHandle();
                ImGui::TextColored(ImVec4(1.0f, 0.94f, 0.36f, 1.0f), "Gizmo Handle: %s",
                                   TransformGizmo3D::handleName(h));
            }

            if (ImGui::Button("Set Pos1 @ Camera")) {
                actions.setCornerAtCamera = true;
                actions.cameraCornerIdx   = 0;
            }
            ImGui::SameLine();
            if (ImGui::Button("Set Pos2 @ Camera")) {
                actions.setCornerAtCamera = true;
                actions.cameraCornerIdx   = 1;
            }
        } else if (activeTool == EditorToolId::MagicSelect) {
            auto& magicTool = session.magicSelectTool();
            auto& mcfg      = magicTool.settings();
            ImGui::TextColored(ImVec4(0.84f, 0.56f, 1.0f, 1.0f), "Active Tool: Magic Wand (3D Flood Fill)");
            ImGui::TextDisabled("LMB: Select | Shift+LMB: Add | Alt+LMB: Subtract");
            ImGui::Separator();

            const char* magicModes[4] = {
                "Same Block Type (3D)",
                "Same Exposed Surface",
                "Any Connected Solid",
                "Flat Y Layer (2D)"
            };
            int mmIdx = static_cast<int>(mcfg.mode);
            if (ImGui::Combo("Match Mode##MagicMode", &mmIdx, magicModes, 4)) {
                mcfg.mode = static_cast<MagicSelectMode>(mmIdx);
            }
            ImGui::SliderInt("Max Radius [ / ]##MagicR", &mcfg.maxRadius, 4, 96);
            ImGui::SliderInt("Max Voxels##MagicCap", &mcfg.maxVoxels, 256, 200000);
            ImGui::Checkbox("26-Connected Diagonals##MagicDiag", &mcfg.diagonal26);

            if (magicTool.lastFloodCount() > 0) {
                ImGui::TextDisabled("Last Flood: %u voxel(s)%s",
                                    magicTool.lastFloodCount(),
                                    magicTool.lastHitLimit() ? " (limit reached)" : "");
            }
        } else if (activeTool == EditorToolId::Shape) {
            auto& shapeTool = session.shapeTool();
            auto& scfg      = shapeTool.settings();

            ImGui::TextColored(ImVec4(0.28f, 0.96f, 0.72f, 1.0f), "Active Tool: Procedural Shape Generator");
            ImGui::TextDisabled("LMB: Place | Drag Gizmo: Move/Resize | R: Yaw | Enter: Stamp");
            ImGui::Separator();

            const bool hasPlaced = shapeTool.hasPlacement();
            const float halfTop  = (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f;
            ImGui::BeginDisabled(!hasPlaced);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.62f, 0.42f, 0.98f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.74f, 0.50f, 1.00f));
            if (ImGui::Button("Stamp Shape [Enter]", ImVec2(halfTop, 28.0f))) {
                actions.confirmShape = true;
            }
            ImGui::PopStyleColor(2);
            ImGui::EndDisabled();

            ImGui::SameLine(0.0f, 6.0f);
            ImGui::BeginDisabled(!hasPlaced);
            if (ImGui::Button("Clear [Esc]", ImVec2(halfTop, 28.0f))) {
                actions.clearShape = true;
            }
            ImGui::EndDisabled();

            if (hasPlaced) {
                const glm::ivec3 c   = shapeTool.center();
                const glm::ivec3 bsz = shapeTool.previewBuffer().size();
                ImGui::Text("Center: (%d, %d, %d) | %u voxels (%dx%dx%d)",
                            c.x, c.y, c.z, shapeTool.previewBuffer().nonAirCount(), bsz.x, bsz.y, bsz.z);
            } else {
                ImGui::TextDisabled("Click any surface in viewport to place holographic preview.");
            }

            const char* shapeNames[8] = {
                "Sphere", "Ellipsoid", "Cylinder", "Cone", "Torus", "Arch", "Pyramid", "Box"
            };
            int kIdx = static_cast<int>(scfg.kind);
            if (ImGui::Combo("Shape Type##ShapeKind", &kIdx, shapeNames, 8)) {
                scfg.kind = static_cast<ShapeKind>(kIdx);
                shapeTool.markPreviewDirty();
            }

            if (scfg.kind == ShapeKind::Sphere) {
                if (ImGui::SliderInt("Radius [ / ]##ShapeR", &scfg.halfExtents.x, 1, 32)) {
                    scfg.halfExtents.y = scfg.halfExtents.x;
                    scfg.halfExtents.z = scfg.halfExtents.x;
                    shapeTool.markPreviewDirty();
                }
            } else {
                if (ImGui::SliderInt("Radius X##ShapeRX", &scfg.halfExtents.x, 1, 32)) shapeTool.markPreviewDirty();
                if (ImGui::SliderInt("Half-Height Y##ShapeRY", &scfg.halfExtents.y, 1, 32)) shapeTool.markPreviewDirty();
                if (ImGui::SliderInt("Radius Z##ShapeRZ", &scfg.halfExtents.z, 1, 32)) shapeTool.markPreviewDirty();
            }

            if (scfg.kind == ShapeKind::Torus || scfg.kind == ShapeKind::Arch) {
                if (ImGui::SliderInt(scfg.kind == ShapeKind::Torus ? "Tube Radius##ShapeTube" : "Arch Thickness##ShapeTube",
                                     &scfg.tubeRadius, 1, 16)) {
                    shapeTool.markPreviewDirty();
                }
            }

            if (ImGui::Checkbox("Hollow Shell##ShapeHollow", &scfg.hollow)) {
                shapeTool.markPreviewDirty();
            }
            if (scfg.hollow) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(100.0f);
                if (ImGui::SliderInt("Wall##ShapeWall", &scfg.wallThickness, 1, 8)) {
                    shapeTool.markPreviewDirty();
                }
            }

            if (ImGui::SliderFloat("Yaw Deg [R]##ShapeYaw", &scfg.yawDeg, -180.0f, 180.0f, "%.0f")) {
                shapeTool.markPreviewDirty();
            }
            if (ImGui::SliderFloat("Pitch Deg##ShapePitch", &scfg.pitchDeg, -90.0f, 90.0f, "%.0f")) {
                shapeTool.markPreviewDirty();
            }
            if (ImGui::SmallButton("Yaw +45")) shapeTool.rotateYaw(45.0f);
            ImGui::SameLine();
            if (ImGui::SmallButton("Yaw +90")) shapeTool.rotateYaw(90.0f);
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset Rot")) {
                scfg.yawDeg   = 0.0f;
                scfg.pitchDeg = 0.0f;
                shapeTool.markPreviewDirty();
            }

            ImGui::Checkbox("Use Mask##ShapeMask", &scfg.respectMask);
            ImGui::SameLine();
            ImGui::Checkbox("Keep Preview##ShapeKeep", &scfg.keepActiveAfterStamp);
            ImGui::SliderFloat("Hologram Opacity##ShapeOp", &scfg.previewOpacity, 0.20f, 0.95f, "%.2f");

            if (!session.palette().isMultiBlockActive()) {
                drawActiveMaterialPreview(ctx, "Stone");
            }
            if (!session.lastClipboardStatus().empty()) {
                ImGui::TextColored(ImVec4(0.45f, 0.92f, 0.78f, 1.0f), "%s", session.lastClipboardStatus().c_str());
            }
        } else if (activeTool == EditorToolId::Spline) {
            auto& splineTool = session.splineTool();
            auto& spcfg      = splineTool.settings();

            ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.30f, 1.0f), "Active Tool: 3D Spline Lofting");
            ImGui::TextDisabled("LMB: Add/Select Node | Drag Gizmo: Move | Enter: Stamp");
            ImGui::Separator();

            const bool canStamp = (splineTool.nodes().size() >= 2u);
            const float halfTop = (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f;
            ImGui::BeginDisabled(!canStamp);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.76f, 0.52f, 0.14f, 0.98f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.88f, 0.62f, 0.20f, 1.00f));
            if (ImGui::Button("Stamp Spline [Enter]", ImVec2(halfTop, 28.0f))) {
                actions.confirmSpline = true;
            }
            ImGui::PopStyleColor(2);
            ImGui::EndDisabled();

            ImGui::SameLine(0.0f, 6.0f);
            ImGui::BeginDisabled(!splineTool.hasNodes());
            if (ImGui::Button("Clear Nodes [Esc]", ImVec2(halfTop, 28.0f))) {
                actions.clearSpline = true;
            }
            ImGui::EndDisabled();

            ImGui::Text("Nodes: %zu | Preview Voxels: %u",
                        splineTool.nodes().size(), splineTool.previewBuffer().nonAirCount());
            if (splineTool.hasNodes()) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Del Node [Bksp]")) {
                    actions.removeSplineNode = true;
                }
            }

            const char* profNames[4] = { "Road (Flat Deck)", "Bridge (Deck + Rail + Pillars)", "Tube (3D Pipe / Branch)", "Wall (Vertical Ribbon)" };
            int pIdx = static_cast<int>(spcfg.profile);
            if (ImGui::Combo("Profile##SplineProf", &pIdx, profNames, 4)) {
                spcfg.profile = static_cast<SplineProfile>(pIdx);
                if (spcfg.profile == SplineProfile::Bridge) {
                    spcfg.snapToTerrain = false;
                } else if (spcfg.profile == SplineProfile::Road) {
                    spcfg.snapToTerrain = true;
                }
                splineTool.markPreviewDirty();
            }

            const int minR = (spcfg.profile == SplineProfile::Wall) ? 0 : 1;
            if (spcfg.radius < minR) spcfg.radius = minR;
            if (ImGui::SliderInt(spcfg.profile == SplineProfile::Tube ? "Tube Radius [ / ]##SpR" : "Half-Width [ / ]##SpR",
                                 &spcfg.radius, minR, 12)) {
                splineTool.markPreviewDirty();
            }
            if (spcfg.profile != SplineProfile::Tube) {
                const char* hLabel = (spcfg.profile == SplineProfile::Wall) ? "Wall Height##SpH" : "Deck Depth##SpH";
                if (ImGui::SliderInt(hLabel, &spcfg.height, 1, 16)) {
                    splineTool.markPreviewDirty();
                }
            } else {
                if (ImGui::Checkbox("Hollow Tube##SpHollow", &spcfg.hollow)) {
                    splineTool.markPreviewDirty();
                }
            }

            if (spcfg.profile != SplineProfile::Bridge) {
                if (ImGui::Checkbox("Snap Curve to Terrain##SpSnap", &spcfg.snapToTerrain)) {
                    splineTool.markPreviewDirty();
                }
            } else {
                if (ImGui::Checkbox("Side Parapets##SpPara", &spcfg.addParapet)) splineTool.markPreviewDirty();
                ImGui::SameLine();
                if (ImGui::Checkbox("Support Pillars##SpPill", &spcfg.addPillars)) splineTool.markPreviewDirty();
                if (spcfg.addPillars) {
                    if (ImGui::SliderInt("Pillar Spacing##SpPSp", &spcfg.pillarSpacing, 4, 24)) {
                        splineTool.markPreviewDirty();
                    }
                }
            }

            if (ImGui::Checkbox("Closed Loop##SpLoop", &spcfg.closedLoop)) splineTool.markPreviewDirty();
            ImGui::SameLine();
            ImGui::Checkbox("Use Mask##SpMask", &spcfg.respectMask);
            ImGui::SliderFloat("Hologram Opacity##SpOp", &spcfg.previewOpacity, 0.20f, 0.95f, "%.2f");

            if (splineTool.selectedNodeIndex() >= 0 &&
                splineTool.selectedNodeIndex() < static_cast<int>(splineTool.nodes().size())) {
                const int selIdx = splineTool.selectedNodeIndex();
                glm::ivec3 pos   = splineTool.nodes()[static_cast<size_t>(selIdx)];
                char lbl[48];
                std::snprintf(lbl, sizeof(lbl), "Node #%d XYZ##SpNodeXYZ", selIdx);
                if (ImGui::DragInt3(lbl, &pos.x, 0.25f)) {
                    splineTool.setNodePosition(selIdx, pos);
                }
            }

            if (!session.palette().isMultiBlockActive()) {
                drawActiveMaterialPreview(ctx, "Stone");
            }
            if (!session.lastClipboardStatus().empty()) {
                ImGui::TextColored(ImVec4(0.45f, 0.92f, 0.78f, 1.0f), "%s", session.lastClipboardStatus().c_str());
            }
        } else if (activeTool == EditorToolId::Extrude) {
            auto& extTool = session.extrudeTool();
            auto& ecfg    = extTool.settings();

            ImGui::TextColored(ImVec4(0.32f, 0.96f, 0.62f, 1.0f), "Active Tool: Normal Face Extrude");
            ImGui::TextDisabled("LMB Click: +1 Out | Shift+LMB: -1 In | LMB Drag: Pull/Push");
            ImGui::Separator();

            ImGui::Text("Hovered Face Patch: %u block(s)", extTool.hoveredFaceCount());
            if (extTool.isInteracting()) {
                ImGui::TextColored(ImVec4(1.0f, 0.88f, 0.28f, 1.0f), "Dragging Extrude: %+d layer(s)", extTool.activeDragSteps());
            } else if (extTool.lastModifiedCount() > 0) {
                ImGui::TextDisabled("Last Extrude: %u voxel(s) edited", extTool.lastModifiedCount());
            }

            ImGui::Checkbox("Match Same Block Type##ExtMatch", &ecfg.matchSameBlock);
            ImGui::SliderInt("Max BFS Radius [ / ]##ExtR", &ecfg.maxRadius, 2, 48);
            ImGui::SliderInt("Max Drag Depth##ExtD", &ecfg.maxDepth, 1, 48);
            int cap = static_cast<int>(ecfg.maxFaces);
            if (ImGui::SliderInt("Max Patch Faces##ExtCap", &cap, 64, 8192)) {
                ecfg.maxFaces = static_cast<uint32_t>(cap);
            }
            ImGui::Checkbox("Use Palette / Hotbar on Extend##ExtPal", &ecfg.usePaletteOnExtend);
            ImGui::Checkbox("Use Global Mask##ExtMask", &ecfg.respectMask);
            ImGui::SliderFloat("Hologram Opacity##ExtOp", &ecfg.previewOpacity, 0.20f, 0.95f, "%.2f");
        } else if (activeTool == EditorToolId::AdvancedBrush) {
            auto& advTool = session.advancedBrushTool();
            auto& acfg    = advTool.settings();

            ImGui::TextColored(ImVec4(0.98f, 0.72f, 0.34f, 1.0f), "Active Tool: %s Brush",
                               AdvancedBrushTool::modeName(acfg.mode));
            ImGui::TextWrapped("%s", advTool.shortHint());
            ImGui::Separator();

            const float qW = (ImGui::GetContentRegionAvail().x - 12.0f) * 0.25f;
            const AdvancedBrushMode modes[4] = {
                AdvancedBrushMode::Rock, AdvancedBrushMode::Erode, AdvancedBrushMode::Weld, AdvancedBrushMode::Clutter
            };
            const char* mLabels[4] = { "Rock", "Erode", "Weld", "Clutter" };
            for (int i = 0; i < 4; ++i) {
                const bool on = (acfg.mode == modes[i]);
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      on ? ImVec4(0.76f, 0.46f, 0.14f, 0.98f) : ImVec4(0.16f, 0.20f, 0.27f, 0.90f));
                if (ImGui::Button(mLabels[i], ImVec2(qW, 24.0f))) {
                    acfg.mode = modes[i];
                }
                ImGui::PopStyleColor();
                if (i < 3) ImGui::SameLine(0.0f, 4.0f);
            }

            ImGui::Spacing();
            ImGui::SliderFloat("Radius [ / ]##AdvR", &acfg.radius, 2.0f, 28.0f, "%.1f");
            if (acfg.mode == AdvancedBrushMode::Erode || acfg.mode == AdvancedBrushMode::Weld) {
                ImGui::SliderFloat("Strength##AdvStr", &acfg.strength, 0.10f, 1.0f, "%.2f");
            }
            ImGui::SliderFloat("Edit Reach##AdvReach", &acfg.reachDistance, 32.0f, 240.0f, "%.0f");
            ImGui::Checkbox("Use Global Mask##AdvMask", &acfg.respectMask);

            ImGui::Separator();
            if (acfg.mode == AdvancedBrushMode::Rock) {
                ImGui::SliderFloat("Noise Freq##RockFreq", &acfg.noiseFrequency, 0.03f, 0.30f, "%.3f");
                ImGui::SliderFloat("Warp Strength##RockWarp", &acfg.warpStrength, 0.10f, 0.85f, "%.2f");
                ImGui::SliderFloat("Vertical Stretch##RockStr", &acfg.verticalStretch, 0.40f, 2.50f, "%.2f");
                ImGui::SetNextItemWidth(110.0f);
                ImGui::InputInt("Seed##RockSeed", &acfg.seed);
                if (!session.palette().isMultiBlockActive()) {
                    drawActiveMaterialPreview(ctx, "Stone");
                }
            } else if (acfg.mode == AdvancedBrushMode::Erode) {
                ImGui::SliderInt("Erosion Passes##ErodeIt", &acfg.erodeIterations, 1, 4);
                ImGui::Checkbox("Talus Deposition at Cliff Foot##ErodeTalus", &acfg.talusDeposit);
                ImGui::TextDisabled("LMB: Melt jagged peaks & deposit talus | Shift+LMB: Fill crevices");
            } else if (acfg.mode == AdvancedBrushMode::Weld) {
                ImGui::SliderInt("Bridge Span (blocks)##WeldSpan", &acfg.weldSpan, 2, 8);
                ImGui::Checkbox("Smooth Welded Seam##WeldSm", &acfg.weldSmoothPass);
                ImGui::TextDisabled("LMB: Bridge gaps between solid surfaces | Shift+LMB: Strong fillet");
            } else if (acfg.mode == AdvancedBrushMode::Clutter) {
                const char* clutterNames[5] = {
                    "Meadow Flora (Grass & Flowers)",
                    "Forest Floor (Shrubs, Moss & Flora)",
                    "Rocky Debris (Cobble, Andesite, Gravel)",
                    "Active Palette / Hotbar Block",
                    "Blueprint / Clipboard Stamp"
                };
                int cpIdx = static_cast<int>(acfg.clutterPreset);
                if (ImGui::Combo("Scatter Preset##ClutPre", &cpIdx, clutterNames, 5)) {
                    acfg.clutterPreset = static_cast<ClutterPreset>(cpIdx);
                }
                ImGui::SliderFloat("Density##ClutDen", &acfg.clutterDensity, 0.04f, 0.90f, "%.2f");
                ImGui::SliderFloat("Max Slope (deg)##ClutSlp", &acfg.clutterMaxSlope, 5.0f, 80.0f, "%.0f");
                ImGui::SliderInt("Min Spacing##ClutSpc", &acfg.clutterSpacing, 1, 12);

                if (acfg.clutterPreset == ClutterPreset::BlueprintStamp) {
                    ImGui::Checkbox("Random 90 deg Y-Rotation##ClutYaw", &acfg.clutterRandYaw90);
                    if (advTool.hasClutterBlueprint()) {
                        ImGui::TextColored(ImVec4(0.40f, 0.95f, 0.65f, 1.0f),
                                           "Stamp Blueprint: %s", advTool.clutterBlueprintName().c_str());
                    } else if (!session.clipboard().empty()) {
                        ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f),
                                           "Stamp Source: Active Clipboard (%u blocks)", session.clipboard().nonAirCount());
                    } else {
                        ImGui::TextColored(ImVec4(1.0f, 0.68f, 0.30f, 1.0f),
                                           "Copy a structure or bind a Blueprint below:");
                    }
                    if (ctx.blueprints && !ctx.blueprints->empty()) {
                        ImGui::TextDisabled("Bind from blueprints/:");
                        for (size_t i = 0; i < ctx.blueprints->size() && i < 6u; ++i) {
                            const auto& bp = (*ctx.blueprints)[i];
                            ImGui::PushID(static_cast<int>(i));
                            if (ImGui::SmallButton(bp.name.c_str())) {
                                actions.loadClutterBlueprint       = true;
                                actions.targetClutterBlueprintPath = bp.path;
                            }
                            if ((i + 1) % 3 != 0 && i + 1 < ctx.blueprints->size() && i + 1 < 6u) {
                                ImGui::SameLine();
                            }
                            ImGui::PopID();
                        }
                    }
                }
            }

            if (advTool.lastStrokeModified() > 0) {
                ImGui::TextDisabled("Last stroke: %u voxel(s) edited", advTool.lastStrokeModified());
            }
        } else {
            auto&      cfg  = editor.settings();
            const bool is3D = (cfg.spaceMode == BrushSpaceMode::Surface3D);

            ImGui::TextUnformatted("Brush Direction Mode");
            const float halfTopW = (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f;
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  is3D ? ImVec4(0.16f, 0.52f, 0.68f, 0.98f) : ImVec4(0.16f, 0.20f, 0.27f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                  is3D ? ImVec4(0.22f, 0.62f, 0.78f, 1.00f) : ImVec4(0.24f, 0.30f, 0.40f, 0.95f));
            if (ImGui::Button("3D Sculpt (Normal)", ImVec2(halfTopW, 25.0f))) {
                cfg.spaceMode = BrushSpaceMode::Surface3D;
            }
            ImGui::PopStyleColor(2);

            ImGui::SameLine(0.0f, 6.0f);

            ImGui::PushStyleColor(ImGuiCol_Button,
                                  !is3D ? ImVec4(0.24f, 0.54f, 0.34f, 0.98f) : ImVec4(0.16f, 0.20f, 0.27f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                  !is3D ? ImVec4(0.30f, 0.64f, 0.40f, 1.00f) : ImVec4(0.24f, 0.30f, 0.40f, 0.95f));
            if (ImGui::Button("2.5D Terrain (XZ)", ImVec2(halfTopW, 25.0f))) {
                cfg.spaceMode = BrushSpaceMode::Heightmap2D;
            }
            ImGui::PopStyleColor(2);

            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.75f, 0.85f, 0.98f, 0.95f), "%s", toolDescription(cfg.tool, cfg.spaceMode));
            ImGui::Separator();

            if (ImGui::CollapsingHeader("Brush Settings", ImGuiTreeNodeFlags_DefaultOpen)) {
                const float maxRadius = (is3D && cfg.tool != LandscapeTool::Sphere) ? 18.0f : 28.0f;
                if (cfg.radius > maxRadius) {
                    cfg.radius = maxRadius;
                }
                ImGui::SliderFloat("Radius [ / ]", &cfg.radius, 1.0f, maxRadius, "%.1f");
                ImGui::SliderFloat("Falloff", &cfg.falloff, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Strength", &cfg.strength, 0.05f, 1.0f, "%.2f");
                ImGui::SliderFloat("Edit Reach", &cfg.reachDistance, 32.0f, 240.0f, "%.0f");

                const char* shapeNames[4] = { "Smoothstep", "Linear", "Spherical", "Tip (Peak)" };
                int shapeIdx = static_cast<int>(cfg.falloffShape);
                if (ImGui::Combo("Falloff Curve", &shapeIdx, shapeNames, 4)) {
                    cfg.falloffShape = static_cast<LandscapeFalloffShape>(shapeIdx);
                }

                constexpr int kCurveSamples = 65;
                std::array<float, kCurveSamples> curve{};
                for (int i = 0; i < kCurveSamples; ++i) {
                    const float x = (static_cast<float>(i) / static_cast<float>(kCurveSamples - 1)) * 2.0f - 1.0f;
                    curve[static_cast<size_t>(i)] =
                        LandscapeEditor::evalFalloff(std::abs(x), cfg.falloff, cfg.falloffShape) * cfg.strength;
                }
                ImGui::PlotLines("##FalloffCurvePlot",
                                 curve.data(),
                                 kCurveSamples,
                                 0,
                                 "Brush Profile (-R .. +R)",
                                 0.0f,
                                 1.05f,
                                 ImVec2(-1.0f, 42.0f));

                if (cfg.tool == LandscapeTool::Sculpt) {
                    ImGui::Checkbox("Use Hotbar Block Material", &cfg.sculptUseHotbarBlock);
                    if (cfg.sculptUseHotbarBlock && !session.palette().isMultiBlockActive()) {
                        drawActiveMaterialPreview(ctx, "Surface Material");
                    }
                } else if (cfg.tool == LandscapeTool::Flatten) {
                    if (is3D) {
                        ImGui::Checkbox("Lock 3D Flatten Plane", &cfg.lockFlattenHeight);
                        const glm::vec3 pn = editor.flattenPlaneNormal();
                        ImGui::TextDisabled("Plane Normal: (%.2f, %.2f, %.2f)", pn.x, pn.y, pn.z);
                        ImGui::TextDisabled("Tip: Alt+LMB any face to lock its 3D plane.");
                    } else {
                        ImGui::Checkbox("Lock Flatten Target Y", &cfg.lockFlattenHeight);
                        ImGui::DragInt("Target Y", &cfg.flattenTargetY, 0.5f, -63, 319);
                        ImGui::TextDisabled("Tip: Alt+LMB terrain to sample & lock Target Y.");
                    }
                } else if (cfg.tool == LandscapeTool::Paint) {
                    ImGui::Checkbox(is3D ? "Fill Deep Interior (Full Sphere)" : "3D Sphere Paint (Cliffs/Caves)",
                                    &cfg.paintSphere3D);
                    if (!is3D && !cfg.paintSphere3D) {
                        ImGui::SliderInt("Surface Depth", &cfg.paintDepth, 1, 5);
                    }
                    if (!session.palette().isMultiBlockActive()) {
                        drawActiveMaterialPreview(ctx, "Grass Block");
                    }
                    if (ImGui::Button("Choose Material in Inventory [E]", ImVec2(-1.0f, 0.0f))) {
                        actions.openCreativeInventory = true;
                    }
                } else if (cfg.tool == LandscapeTool::Sphere) {
                    if (!session.palette().isMultiBlockActive()) {
                        drawActiveMaterialPreview(ctx, "Stone");
                    }
                    if (ImGui::Button("Choose Material in Inventory [E]", ImVec2(-1.0f, 0.0f))) {
                        actions.openCreativeInventory = true;
                    }
                }
            }
        }

        // Phase B1: Interactive BlockState Property Picker (when holding a stateful block)
        drawBlockStatePickerSection(session, ctx);

        // Phase A1 / A4: Selection & Region Ops + Async Progress + Clipboard Row
        drawSelectionAndRegionOpsSection(session, ctx, actions);

        // Phase A4: Global Symmetry (Mirror X/Z/XZ / Radial 4x)
        drawSymmetrySection(session, actions);

        // Phase A2 / A4: Blueprints & Schematics Browser (.vxstruct / .schem / .litematic)
        drawBlueprintsSection(session, ctx, m_blueprintNameBuf, m_saveFormat, actions);

        // Phase A0: Global Multi-Block Palette & Global Voxel Mask
        drawPaletteSection(session.palette(), ctx);
        drawMaskSection(session.mask(), session.selection(), ctx);

        // Undo / Redo & Live Target Telemetry
        ImGui::Separator();
        const double memMB = static_cast<double>(ctx.historyMemoryBytes) / (1024.0 * 1024.0);
        ImGui::Text("History: %u Undo | %u Redo (%.2f MB)", ctx.undoCount, ctx.redoCount, memMB);
        const float halfW = (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f;
        ImGui::BeginDisabled(ctx.undoCount == 0);
        if (ImGui::Button("Undo [Ctrl+Z]", ImVec2(halfW, 0.0f))) {
            actions.undoEdit = true;
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::BeginDisabled(ctx.redoCount == 0);
        if (ImGui::Button("Redo [Ctrl+Y]", ImVec2(halfW, 0.0f))) {
            actions.redoEdit = true;
        }
        ImGui::EndDisabled();

        if (ctx.undoCount > 0 && !ctx.nextUndoLabel.empty()) {
            ImGui::TextDisabled("Next Undo: %s", ctx.nextUndoLabel.c_str());
        }

        if (activeTool == EditorToolId::SculptBrush) {
            ImGui::Separator();
            if (editor.hasHoverHit()) {
                const auto& h = editor.lastHit();
                ImGui::Text("Target: (%d, %d, %d)  Dist: %.1f", h.blockPos.x, h.blockPos.y, h.blockPos.z, h.distance);
                if (editor.settings().spaceMode == BrushSpaceMode::Surface3D) {
                    const glm::vec3 n = editor.surfaceNormal();
                    ImGui::TextDisabled("Normal: (%.2f, %.2f, %.2f) | Slope: %.1f deg",
                                        n.x, n.y, n.z, editor.hoverSlopeDeg());
                }
            } else {
                ImGui::TextDisabled("Target: <aim cursor at voxels>");
            }
            if (editor.isStrokeActive()) {
                ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.55f, 1.0f),
                                   "Sculpting... (%u voxels this stroke)", editor.activeStrokeVoxelCount());
            } else if (editor.lastStrokeVoxelCount() > 0) {
                ImGui::TextDisabled("Last stroke: %u voxel(s) edited", editor.lastStrokeVoxelCount());
            }
        }

        ImGui::Separator();
        ImGui::TextDisabled("Ctrl+C/X/V: Copy/Move/Paste | R/F/Enter: Ghost");
    }
    ImGui::End();

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);

    return actions;
}

} // namespace voxel
