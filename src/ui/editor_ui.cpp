#include "ui/editor_ui.h"
#include "render/icon_atlas.h"

#include <imgui.h>

#include <array>
#include <cmath>
#include <cstdio>

namespace voxel {

namespace {

const char* toolDescription(LandscapeTool tool) noexcept {
    switch (tool) {
        case LandscapeTool::Sculpt:
            return "LMB: Smoothly raise terrain\nShift+LMB: Smoothly lower terrain";
        case LandscapeTool::Smooth:
            return "LMB: Soften jagged slopes & cliffs\n(Gaussian neighborhood filter)";
        case LandscapeTool::Flatten:
            return "LMB: Pull terrain to target Y\nShift+LMB: Shave peaks only\nAlt+LMB: Pick target height";
        case LandscapeTool::Paint:
            return "LMB: Repaint solid blocks using\nactive Hotbar block material";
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

    constexpr float panelW = 315.0f;
    const float     panelH = std::min(620.0f, std::max(380.0f, vp->WorkSize.y - 140.0f));
    const float     posX   = vp->WorkPos.x + vp->WorkSize.x - panelW - 14.0f;
    const float     posY   = vp->WorkPos.y + 52.0f;

    ImGui::SetNextWindowPos(ImVec2(posX, posY), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(panelW, panelH), ImGuiCond_FirstUseEver);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.10f, 0.13f, 0.90f));

    if (ImGui::Begin("Landscape Editor  [Edit Mode]")) {
        auto& cfg = editor.settings();

        // 1. Tool Selector (5 Unreal Landscape-style brushes)
        ImGui::TextUnformatted("Terrain Brush Tools");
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
        ImGui::TextColored(ImVec4(0.75f, 0.85f, 0.98f, 0.95f), "%s", toolDescription(cfg.tool));
        ImGui::Separator();

        // 2. Brush Shape & Parameters
        ImGui::TextUnformatted("Brush Settings");
        ImGui::SliderFloat("Radius [ / ]", &cfg.radius, 1.0f, 28.0f, "%.1f");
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
                         ImVec2(-1.0f, 54.0f));

        // 3. Tool-Specific Parameters
        if (cfg.tool == LandscapeTool::Sculpt) {
            ImGui::Separator();
            ImGui::Checkbox("Use Hotbar Block as Surface Cap", &cfg.sculptUseHotbarBlock);
            if (cfg.sculptUseHotbarBlock) {
                drawActiveMaterialPreview(ctx, "Natural Terrain");
            }
        } else if (cfg.tool == LandscapeTool::Flatten) {
            ImGui::Separator();
            ImGui::Checkbox("Lock Flatten Target Y", &cfg.lockFlattenHeight);
            ImGui::DragInt("Target Y", &cfg.flattenTargetY, 0.5f, -63, 319);
            ImGui::TextDisabled("Tip: Alt+LMB terrain to sample & lock Target Y.");
        } else if (cfg.tool == LandscapeTool::Paint) {
            ImGui::Separator();
            ImGui::Checkbox("3D Sphere Paint (Cliffs/Caves)", &cfg.paintSphere3D);
            if (!cfg.paintSphere3D) {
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
        } else {
            ImGui::TextDisabled("Target: <aim cursor at terrain>");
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
