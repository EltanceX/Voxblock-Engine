#include "ui/editor_ui.h"
#include "render/icon_atlas.h"

#include <imgui.h>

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
                : "LMB: Repaint solid surface layers\nusing active Hotbar block material";
        case LandscapeTool::Sphere:
            return "LMB: Add 3D voxel sphere\nShift+LMB: Carve caves & tunnels";
    }
    return "";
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
        ImGui::Image(texId, ImVec2(42.0f, 42.0f), ImVec2(uv.u0, uv.v0), ImVec2(uv.u1, uv.v1));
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

} // namespace

EditorUiActions EditorUi::buildWidgets(LandscapeEditor& editor, const EditorUiContext& ctx) {
    EditorUiActions actions{};

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp) return actions;

    constexpr float panelW = 320.0f;
    const float     panelH = std::min(660.0f, std::max(400.0f, vp->WorkSize.y - 140.0f));
    const float     posX   = vp->WorkPos.x + vp->WorkSize.x - panelW - 14.0f;
    const float     posY   = vp->WorkPos.y + 52.0f;

    ImGui::SetNextWindowPos(ImVec2(posX, posY), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelW, panelH), ImGuiCond_FirstUseEver);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.10f, 0.13f, 0.90f));

    if (ImGui::Begin("Landscape & Sculpt Editor  [Edit Mode]")) {
        auto& cfg = editor.settings();

        // 0. Brush Orientation Mode (Blender 3D Surface Normal vs Unreal 2.5D Heightmap)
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

        // 1. Tool Selector (5 brushes)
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
            if (ImGui::Button(LandscapeEditor::toolName(tools[i]), ImVec2(btnW, 28.0f))) {
                cfg.tool = tools[i];
            }
            ImGui::PopStyleColor(3);
        }

        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.75f, 0.85f, 0.98f, 0.95f), "%s", toolDescription(cfg.tool, cfg.spaceMode));
        ImGui::Separator();

        // 2. Brush Shape & Parameters
        ImGui::TextUnformatted("Brush Settings");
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

        // Live symmetric brush falloff profile visualization (-R .. +R)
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
                         ImVec2(-1.0f, 50.0f));

        // 3. Tool-Specific Parameters
        if (cfg.tool == LandscapeTool::Sculpt) {
            ImGui::Separator();
            ImGui::Checkbox("Use Hotbar Block Material", &cfg.sculptUseHotbarBlock);
            if (cfg.sculptUseHotbarBlock) {
                drawActiveMaterialPreview(ctx, "Surface Material");
            }
        } else if (cfg.tool == LandscapeTool::Flatten) {
            ImGui::Separator();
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
            ImGui::Separator();
            ImGui::Checkbox(is3D ? "Fill Deep Interior (Full Sphere)" : "3D Sphere Paint (Cliffs/Caves)",
                            &cfg.paintSphere3D);
            if (!is3D && !cfg.paintSphere3D) {
                ImGui::SliderInt("Surface Depth", &cfg.paintDepth, 1, 5);
            }
            drawActiveMaterialPreview(ctx, "Grass Block");
            if (ImGui::Button("Choose Material in Inventory [E]", ImVec2(-1.0f, 0.0f))) {
                actions.openCreativeInventory = true;
            }
        } else if (cfg.tool == LandscapeTool::Sphere) {
            drawActiveMaterialPreview(ctx, "Stone");
            if (ImGui::Button("Choose Material in Inventory [E]", ImVec2(-1.0f, 0.0f))) {
                actions.openCreativeInventory = true;
            }
        }

        // 4. Undo / Redo & Live Target Telemetry
        ImGui::Separator();
        ImGui::Text("History: %u Undo | %u Redo", ctx.undoCount, ctx.redoCount);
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
                ImGui::TextDisabled("Surface Normal: (%.2f, %.2f, %.2f)", n.x, n.y, n.z);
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
        ImGui::TextDisabled("WASD/Space/Shift: Fly | [/] or Alt+Wheel: Size");
    }
    ImGui::End();

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(1);

    return actions;
}

} // namespace voxel
