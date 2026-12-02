#include "voxel/editor/editor_session.h"

namespace voxel {

EditorSession::EditorSession() {
    auto sculpt  = std::make_unique<SculptBrushTool>();
    m_sculptTool = sculpt.get();
    m_tools.push_back(std::move(sculpt));
    m_activeToolId = EditorToolId::SculptBrush;
}

IEditorTool* EditorSession::findTool(EditorToolId id) noexcept {
    for (auto& t : m_tools) {
        if (t && t->id() == id) return t.get();
    }
    return nullptr;
}

const IEditorTool* EditorSession::findTool(EditorToolId id) const noexcept {
    for (const auto& t : m_tools) {
        if (t && t->id() == id) return t.get();
    }
    return nullptr;
}

void EditorSession::setActiveTool(EditorToolId toolId, EditHistory& history) {
    if (toolId == m_activeToolId) return;
    if (IEditorTool* prev = activeTool()) {
        prev->onDeactivate(history);
    }
    if (findTool(toolId) != nullptr) {
        m_activeToolId = toolId;
    }
}

IEditorTool* EditorSession::activeTool() noexcept {
    return findTool(m_activeToolId);
}

const IEditorTool* EditorSession::activeTool() const noexcept {
    return findTool(m_activeToolId);
}

const char* EditorSession::activeToolName() const noexcept {
    const IEditorTool* tool = activeTool();
    return tool ? tool->name() : "Brush";
}

float EditorSession::activeReachDistance() const noexcept {
    const IEditorTool* tool = activeTool();
    return tool ? tool->reachDistance() : 160.0f;
}

void EditorSession::update(const EditorFrameInput& input,
                           World&                  world,
                           const BlockRegistry&    registry,
                           EditHistory&            history) {
    IEditorTool* tool = activeTool();
    if (!tool) return;
    EditorContext ctx{ world, registry, history, m_mask, m_palette };
    tool->onUpdate(input, ctx);
}

void EditorSession::finishActiveAction(EditHistory& history) {
    if (IEditorTool* tool = activeTool()) {
        tool->onDeactivate(history);
    }
}

void EditorSession::reset() {
    for (auto& t : m_tools) {
        if (t) t->onReset();
    }
}

bool EditorSession::adjustActiveToolSize(float delta) {
    if (IEditorTool* tool = activeTool()) {
        return tool->onAdjustSize(delta);
    }
    return false;
}

void EditorSession::appendPreviewLines(const World& world, DebugLineBatch& outLines) const {
    if (const IEditorTool* tool = activeTool()) {
        tool->appendPreviewLines(world, outLines);
    }
}

} // namespace voxel
