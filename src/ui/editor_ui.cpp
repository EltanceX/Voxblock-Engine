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

BlockId resolveActiveSolidBlock(const EditorUiContext& ctx, BlockId fallback) noexcept {
    if (!ctx.itemRegistry || !ctx.blockRegistry) return fallback;
    const ItemDef& def = ctx.itemRegistry->get(ctx.activeHotbarItem);
    if (def.kind == ItemKind::Block && ctx.blockRegistry->get(def.blockId).isSolid) {
        return def.blockId;
    }
    return fallback;
}

void drawBlockIconSmall(BlockId blockId, const EditorUiContext& ctx, float iconPx = 22.0f) {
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
                              ctx.blockRegistry->get(def.blockId).isSolid;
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
        ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.30f, 1.0f), "Non-solid item (%s)", def.name.c_str());
        ImGui::TextDisabled("Fallback: %s (pick a block in Hotbar / E)", fallbackNote);
    }
    ImGui::EndGroup();
}

void drawLeftToolStrip(EditorSession& session, const ImGuiViewport* vp) {
    auto& editor = session.sculptEditor();
    auto& cfg    = editor.settings();

    constexpr float stripW = 94.0f;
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
        const bool  is3D = (cfg.spaceMode == BrushSpaceMode::Surface3D);

        ImGui::PushStyleColor(ImGuiCol_Button,
                              is3D ? ImVec4(0.16f, 0.50f, 0.66f, 0.96f) : ImVec4(0.22f, 0.52f, 0.32f, 0.96f));
        if (ImGui::Button(is3D ? "3D Mode" : "2.5D XZ", ImVec2(btnW, 24.0f))) {
            cfg.spaceMode = is3D ? BrushSpaceMode::Heightmap2D : BrushSpaceMode::Surface3D;
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Toggle Blender 3D Normal Sculpt vs Unreal 2.5D Heightmap");
        }

        ImGui::Separator();

        const LandscapeTool tools[5] = {
            LandscapeTool::Sculpt,
            LandscapeTool::Smooth,
            LandscapeTool::Flatten,
            LandscapeTool::Paint,
            LandscapeTool::Sphere
        };
        const char* shortNames[5] = { "Sculpt", "Smooth", "Flatten", "Paint", "Sphere" };

        for (int i = 0; i < 5; ++i) {
            const bool active = (cfg.tool == tools[i]);
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  active ? ImVec4(0.76f, 0.46f, 0.12f, 0.98f) : ImVec4(0.15f, 0.19f, 0.25f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                  active ? ImVec4(0.86f, 0.54f, 0.18f, 1.00f) : ImVec4(0.24f, 0.30f, 0.40f, 0.96f));
            if (ImGui::Button(shortNames[i], ImVec2(btnW, 28.0f))) {
                cfg.tool = tools[i];
            }
            ImGui::PopStyleColor(2);
        }

        ImGui::Separator();

        // Quick global Mask toggle pill
        auto& mask = session.mask();
        ImGui::PushStyleColor(ImGuiCol_Button,
                              mask.enabled ? ImVec4(0.72f, 0.24f, 0.28f, 0.96f) : ImVec4(0.15f, 0.19f, 0.25f, 0.85f));
        if (ImGui::Button(mask.enabled ? "Mask: ON" : "Mask: OFF", ImVec2(btnW, 24.0f))) {
            mask.enabled = !mask.enabled;
        }
        ImGui::PopStyleColor();

        // Quick Palette mode status indicator
        auto& pal = session.palette();
        const bool mixOn = pal.isMultiBlockActive();
        ImGui::PushStyleColor(ImGuiCol_Button,
                              mixOn ? ImVec4(0.32f, 0.48f, 0.78f, 0.96f) : ImVec4(0.15f, 0.19f, 0.25f, 0.85f));
        if (ImGui::Button(mixOn ? "Mix: ON" : "Mix: OFF", ImVec2(btnW, 24.0f))) {
            pal.mode = mixOn ? PaletteSampleMode::SingleActive : PaletteSampleMode::Noise3D;
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Quick toggle Multi-Block Palette Mix (%s)",
                              BlockPalette::sampleModeName(pal.mode));
        }
    }
    ImGui::End();

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(2);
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

    // Quick 1-click presets
    ImGui::TextDisabled("Presets:");
    const float presetW = (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f;
    for (int i = 0; i < 4; ++i) {
        if (i % 2 == 1) ImGui::SameLine(0.0f, 6.0f);
        const auto preset = static_cast<PalettePreset>(i);
        if (ImGui::SmallButton(BlockPalette::presetName(preset))) {
            palette.loadPreset(preset);
        }
        (void)presetW;
    }

    if (palette.mode != PaletteSampleMode::SingleActive) {
        if (palette.mode == PaletteSampleMode::Noise3D || palette.mode == PaletteSampleMode::SlopeGradient) {
            ImGui::SliderFloat("Noise Scale##PalScale", &palette.noiseScale, 0.03f, 0.45f, "%.2f");
        }
        if (palette.mode == PaletteSampleMode::SlopeGradient) {
            ImGui::SliderFloat("Slope Jitter##PalJitter", &palette.slopeJitterDeg, 0.0f, 25.0f, "%.1f deg");
        }
        ImGui::InputInt("Seed##PalSeed", &palette.seed);

        const BlockId activeBlock = resolveActiveSolidBlock(ctx, Block::Stone);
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

                // Reorder up / remove buttons on same or compact row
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

void drawMaskSection(BlockMask& mask, const EditorUiContext& ctx) {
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
        const BlockId activeBlock = resolveActiveSolidBlock(ctx, Block::Stone);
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
            mask.requiredNeighbor = resolveActiveSolidBlock(ctx, Block::Stone);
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
    drawLeftToolStrip(session, vp);

    // 2. Right docked inspector window
    auto& editor = session.sculptEditor();
    constexpr float panelW = 344.0f;
    const float     panelH = std::min(720.0f, std::max(440.0f, vp->WorkSize.y - 120.0f));
    const float     posX   = vp->WorkPos.x + vp->WorkSize.x - panelW - 14.0f;
    const float     posY   = vp->WorkPos.y + 52.0f;

    ImGui::SetNextWindowPos(ImVec2(posX, posY), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelW, panelH), ImGuiCond_FirstUseEver);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.10f, 0.13f, 0.90f));

    if (ImGui::Begin("Voxel Editor  [Edit Mode]")) {
        auto& cfg = editor.settings();

        // Brush Orientation Mode (Blender 3D Surface Normal vs Unreal 2.5D Heightmap)
        ImGui::TextUnformatted("Brush Direction Mode");
        const float halfTopW = (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f;
        const bool  is3D     = (cfg.spaceMode == BrushSpaceMode::Surface3D);

        ImGui::PushStyleColor(ImGuiCol_Button,
                              is3D ? ImVec4(0.16f, 0.52f, 0.68f, 0.98f) : ImVec4(0.16f, 0.20f, 0.27f, 0.90f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              is3D ? ImVec4(0.22f, 0.62f, 0.78f, 1.00f) : ImVec4(0.24f, 0.30f, 0.40f, 0.95f));
        if (ImGui::Button("3D Sculpt (Normal)", ImVec2(halfTopW, 26.0f))) {
            cfg.spaceMode = BrushSpaceMode::Surface3D;
        }
        ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, 6.0f);

        ImGui::PushStyleColor(ImGuiCol_Button,
                              !is3D ? ImVec4(0.24f, 0.54f, 0.34f, 0.98f) : ImVec4(0.16f, 0.20f, 0.27f, 0.90f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              !is3D ? ImVec4(0.30f, 0.64f, 0.40f, 1.00f) : ImVec4(0.24f, 0.30f, 0.40f, 0.95f));
        if (ImGui::Button("2.5D Terrain (XZ)", ImVec2(halfTopW, 26.0f))) {
            cfg.spaceMode = BrushSpaceMode::Heightmap2D;
        }
        ImGui::PopStyleColor(2);

        ImGui::Separator();

        // Tool Selector (5 brushes)
        ImGui::TextUnformatted("Brush Tools");
        const LandscapeTool tools[5] = {
            LandscapeTool::Sculpt,
            LandscapeTool::Smooth,
            LandscapeTool::Flatten,
            LandscapeTool::Paint,
            LandscapeTool::Sphere
        };

        const float btnW = (ImGui::GetContentRegionAvail().x - 12.0f) / 3.0f;
        for (int i = 0; i < 5; ++i) {
            if (i != 0 && i != 3) {
                ImGui::SameLine(0.0f, 6.0f);
            }
            const bool active = (cfg.tool == tools[i]);
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  active ? ImVec4(0.76f, 0.46f, 0.12f, 0.98f) : ImVec4(0.16f, 0.20f, 0.27f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                  active ? ImVec4(0.86f, 0.54f, 0.18f, 1.00f) : ImVec4(0.24f, 0.30f, 0.40f, 0.95f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.68f, 0.40f, 0.10f, 1.00f));
            if (ImGui::Button(LandscapeEditor::toolName(tools[i]), ImVec2(btnW, 26.0f))) {
                cfg.tool = tools[i];
            }
            ImGui::PopStyleColor(3);
        }

        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.75f, 0.85f, 0.98f, 0.95f), "%s", toolDescription(cfg.tool, cfg.spaceMode));
        ImGui::Separator();

        // Brush Shape & Parameters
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
                             ImVec2(-1.0f, 44.0f));

            // Tool-Specific Parameters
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

        // Phase A0: Global Multi-Block Palette & Global Voxel Mask
        drawPaletteSection(session.palette(), ctx);
        drawMaskSection(session.mask(), ctx);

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

        ImGui::Separator();
        if (editor.hasHoverHit()) {
            const auto& h = editor.lastHit();
            ImGui::Text("Target: (%d, %d, %d)  Dist: %.1f", h.blockPos.x, h.blockPos.y, h.blockPos.z, h.distance);
            if (is3D) {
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

        ImGui::Separator();
        ImGui::TextDisabled("LMB: Apply | Shift+LMB: Invert | RMB: Look");
        ImGui::TextDisabled("WASD/Space/Q,C: Fly | [/] or Alt+Wheel: Size");
    }
    ImGui::End();

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);

    return actions;
}

} // namespace voxel
