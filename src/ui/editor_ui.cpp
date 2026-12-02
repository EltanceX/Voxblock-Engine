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
        ImGui::Text("%s", def.name.c_str());
        ImGui::TextDisabled("%s", def.namespacedId.c_str());
    } else {
        ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.30f, 1.0f), "Non-block item (%s)", def.name.c_str());
        ImGui::TextDisabled("Fallback: %s (pick a block in Hotbar / E)", fallbackNote);
    }
    ImGui::EndGroup();
}

void drawLeftToolStrip(EditorSession& session, const ImGuiViewport* vp, EditorUiActions& actions) {
    auto&              editor     = session.sculptEditor();
    auto&              cfg        = editor.settings();
    const EditorToolId activeTool = session.activeToolId();

    constexpr float stripW = 96.0f;
    const float     posX   = vp->WorkPos.x + 12.0f;
    const float     posY   = vp->WorkPos.y + 52.0f;

    ImGui::SetNextWindowPos(ImVec2(posX, posY), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(stripW, 0.0f), ImGuiCond_Always);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 8.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.07f, 0.09f, 0.12f, 0.88f));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoScrollbar |
                                   ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_AlwaysAutoResize;
    if (ImGui::Begin("Tools##AxiomToolStrip", nullptr, flags)) {
        const float btnW = ImGui::GetContentRegionAvail().x;

        // Selection & Clipboard Tools (Phase A1 & A2)
        ImGui::TextDisabled("SELECT");
        {
            const bool isBox = (activeTool == EditorToolId::BoxSelect);
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  isBox ? ImVec4(0.14f, 0.56f, 0.76f, 0.98f) : ImVec4(0.15f, 0.19f, 0.25f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                  isBox ? ImVec4(0.20f, 0.66f, 0.86f, 1.00f) : ImVec4(0.24f, 0.30f, 0.40f, 0.96f));
            if (ImGui::Button("Box Sel", ImVec2(btnW, 26.0f))) {
                actions.switchTool = true;
                actions.targetTool = EditorToolId::BoxSelect;
            }
            ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("3D Box Selection + Move/Resize Gizmo");
            }
        }
        {
            const bool isMagic = (activeTool == EditorToolId::MagicSelect);
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  isMagic ? ImVec4(0.56f, 0.28f, 0.78f, 0.98f) : ImVec4(0.15f, 0.19f, 0.25f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                  isMagic ? ImVec4(0.66f, 0.36f, 0.88f, 1.00f) : ImVec4(0.24f, 0.30f, 0.40f, 0.96f));
            if (ImGui::Button("Magic", ImVec2(btnW, 26.0f))) {
                actions.switchTool = true;
                actions.targetTool = EditorToolId::MagicSelect;
            }
            ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("3D Flood-Fill Magic Wand (Shift: Add | Alt: Subtract)");
            }
        }
        {
            const bool isPaste = (activeTool == EditorToolId::PasteMove);
            const bool hasClip = !session.clipboard().empty();
            ImGui::BeginDisabled(!hasClip && !isPaste);
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  isPaste ? ImVec4(0.14f, 0.64f, 0.46f, 0.98f) : ImVec4(0.15f, 0.19f, 0.25f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                  isPaste ? ImVec4(0.20f, 0.76f, 0.56f, 1.00f) : ImVec4(0.24f, 0.30f, 0.40f, 0.96f));
            if (ImGui::Button("Paste", ImVec2(btnW, 26.0f))) {
                actions.beginPaste = true;
            }
            ImGui::PopStyleColor(2);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip(hasClip
                                      ? "Holographic Ghost Paste / Move / Stack [Ctrl+V]"
                                      : "Copy a selection [Ctrl+C] or load a Blueprint first");
            }
        }

        ImGui::Separator();
        ImGui::TextDisabled("BRUSH");

        const bool is3D = (cfg.spaceMode == BrushSpaceMode::Surface3D);
        ImGui::PushStyleColor(ImGuiCol_Button,
                              is3D ? ImVec4(0.16f, 0.50f, 0.66f, 0.96f) : ImVec4(0.22f, 0.52f, 0.32f, 0.96f));
        if (ImGui::Button(is3D ? "3D Mode" : "2.5D XZ", ImVec2(btnW, 23.0f))) {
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
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  active ? ImVec4(0.76f, 0.46f, 0.12f, 0.98f) : ImVec4(0.15f, 0.19f, 0.25f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                  active ? ImVec4(0.86f, 0.54f, 0.18f, 1.00f) : ImVec4(0.24f, 0.30f, 0.40f, 0.96f));
            if (ImGui::Button(shortNames[i], ImVec2(btnW, 25.0f))) {
                cfg.tool           = tools[i];
                actions.switchTool = true;
                actions.targetTool = EditorToolId::SculptBrush;
            }
            ImGui::PopStyleColor(2);
        }

        ImGui::Separator();
        ImGui::TextDisabled("GLOBAL");

        auto& mask = session.mask();
        ImGui::PushStyleColor(ImGuiCol_Button,
                              mask.enabled ? ImVec4(0.72f, 0.24f, 0.28f, 0.96f) : ImVec4(0.15f, 0.19f, 0.25f, 0.85f));
        if (ImGui::Button(mask.enabled ? "Mask: ON" : "Mask: OFF", ImVec2(btnW, 23.0f))) {
            mask.enabled = !mask.enabled;
        }
        ImGui::PopStyleColor();

        auto&      pal   = session.palette();
        const bool mixOn = pal.isMultiBlockActive();
        ImGui::PushStyleColor(ImGuiCol_Button,
                              mixOn ? ImVec4(0.32f, 0.48f, 0.78f, 0.96f) : ImVec4(0.15f, 0.19f, 0.25f, 0.85f));
        if (ImGui::Button(mixOn ? "Mix: ON" : "Mix: OFF", ImVec2(btnW, 23.0f))) {
            pal.mode = mixOn ? PaletteSampleMode::SingleActive : PaletteSampleMode::Noise3D;
        }
        ImGui::PopStyleColor();

        if (!session.selection().empty()) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.45f, 0.22f, 0.24f, 0.92f));
            if (ImGui::Button("Clr Sel", ImVec2(btnW, 23.0f))) {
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

void drawBlueprintsSection(EditorSession&         session,
                           const EditorUiContext& ctx,
                           char                   (&nameBuf)[64],
                           EditorUiActions&       actions) {
    const size_t bpCount = ctx.blueprints ? ctx.blueprints->size() : 0u;
    char headerLabel[96];
    std::snprintf(headerLabel, sizeof(headerLabel), "Blueprints  (%zu saved)###AxiomBlueprintsSection", bpCount);

    if (!ImGui::CollapsingHeader(headerLabel)) {
        return;
    }

    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputText("##BpNameInput", nameBuf, sizeof(nameBuf));

    const float halfW = (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f;
    ImGui::BeginDisabled(session.selection().empty() || nameBuf[0] == '\0');
    if (ImGui::Button("Save Selection", ImVec2(halfW, 24.0f))) {
        actions.saveBlueprintFromSelection = true;
        actions.blueprintName              = nameBuf;
    }
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::BeginDisabled(session.clipboard().empty() || nameBuf[0] == '\0');
    if (ImGui::Button("Save Clipboard", ImVec2(halfW, 24.0f))) {
        actions.saveBlueprintFromClipboard = true;
        actions.blueprintName              = nameBuf;
    }
    ImGui::EndDisabled();

    if (ImGui::SmallButton("Refresh blueprints/")) {
        actions.refreshBlueprints = true;
    }
    if (!ctx.lastBlueprintStatus.empty()) {
        ImGui::TextColored(ctx.lastBlueprintOk ? ImVec4(0.38f, 0.94f, 0.56f, 1.0f) : ImVec4(1.0f, 0.45f, 0.35f, 1.0f),
                           "%s", ctx.lastBlueprintStatus.c_str());
    }

    if (ctx.blueprints) {
        if (ImGui::BeginChild("BlueprintsList", ImVec2(0.0f, 118.0f), true)) {
            if (ctx.blueprints->empty()) {
                ImGui::TextDisabled("No .vxstruct blueprints yet. Select a build and click Save Selection!");
            } else {
                for (size_t i = 0; i < ctx.blueprints->size(); ++i) {
                    const BlueprintInfo& bp = (*ctx.blueprints)[i];
                    ImGui::PushID(static_cast<int>(i));
                    ImGui::Text("%s (%dx%dx%d, %u)", bp.name.c_str(), bp.size.x, bp.size.y, bp.size.z, bp.nonAirCount);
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

        // Phase A1: Selection & Region Ops + Clipboard Row
        drawSelectionAndRegionOpsSection(session, ctx, actions);

        // Phase A2: Blueprints Browser (blueprints/*.vxstruct)
        drawBlueprintsSection(session, ctx, m_blueprintNameBuf, actions);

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
