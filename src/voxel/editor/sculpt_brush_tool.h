#pragma once

#include "voxel/editor/editor_tool.h"
#include "voxel/landscape_editor.h"

namespace voxel {

// Adapts the 3D/2.5D Sculpt & Landscape brush engine to the modular IEditorTool interface.
class SculptBrushTool final : public IEditorTool {
public:
    SculptBrushTool() = default;

    EditorToolId id() const noexcept override { return EditorToolId::SculptBrush; }
    const char*  name() const noexcept override { return LandscapeEditor::toolName(m_editor.settings().tool); }
    const char*  shortHint() const noexcept override { return "LMB: Apply | Shift+LMB: Invert | [/] or Alt+Wheel: Size"; }
    float        reachDistance() const noexcept override { return m_editor.settings().reachDistance; }
    bool         isInteracting() const noexcept override { return m_editor.isStrokeActive(); }

    void onDeactivate(EditHistory& history) override { m_editor.finishStroke(history); }
    void onReset() override { m_editor.reset(); }
    void onUpdate(const EditorFrameInput& input, EditorContext& ctx) override;
    bool onAdjustSize(float delta) override {
        m_editor.adjustRadius(delta);
        return true;
    }
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const override {
        m_editor.appendPreviewLines(world, outLines);
    }

    LandscapeEditor&       landscapeEditor() noexcept { return m_editor; }
    const LandscapeEditor& landscapeEditor() const noexcept { return m_editor; }

private:
    LandscapeEditor m_editor;
};

} // namespace voxel
