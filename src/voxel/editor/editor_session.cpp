#include "voxel/editor/editor_session.h"

namespace voxel {

EditorSession::EditorSession() {
    auto sculpt  = std::make_unique<SculptBrushTool>();
    m_sculptTool = sculpt.get();
    m_tools.push_back(std::move(sculpt));

    auto boxSel     = std::make_unique<BoxSelectTool>();
    m_boxSelectTool = boxSel.get();
    m_tools.push_back(std::move(boxSel));

    auto magicSel     = std::make_unique<MagicSelectTool>();
    m_magicSelectTool = magicSel.get();
    m_tools.push_back(std::move(magicSel));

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
        if (toolId == EditorToolId::BoxSelect && m_boxSelectTool) {
            m_boxSelectTool->syncCornersFromSelection(m_selection);
        }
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

const char* EditorSession::activeToolShortHint() const noexcept {
    const IEditorTool* tool = activeTool();
    return tool ? tool->shortHint() : "";
}

float EditorSession::activeReachDistance() const noexcept {
    const IEditorTool* tool = activeTool();
    return tool ? tool->reachDistance() : 160.0f;
}

bool EditorSession::isInteracting() const noexcept {
    const IEditorTool* tool = activeTool();
    return tool ? tool->isInteracting() : false;
}

void EditorSession::update(const EditorFrameInput& input,
                           World&                  world,
                           const BlockRegistry&    registry,
                           EditHistory&            history) {
    IEditorTool* tool = activeTool();
    if (!tool) return;
    EditorContext ctx{ world, registry, history, m_mask, m_palette, m_selection };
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
    m_selection.clear();
    m_lastRegionOpResult = {};
}

void EditorSession::clearSelection() {
    m_selection.clear();
    if (m_boxSelectTool) {
        m_boxSelectTool->onReset();
    }
}

bool EditorSession::adjustActiveToolSize(float delta) {
    if (IEditorTool* tool = activeTool()) {
        return tool->onAdjustSize(delta);
    }
    return false;
}

void EditorSession::appendPreviewLines(const World& world, DebugLineBatch& outLines) const {
    if (!m_selection.empty()) {
        const bool isSelTool = (m_activeToolId == EditorToolId::BoxSelect ||
                                m_activeToolId == EditorToolId::MagicSelect);
        m_selection.appendPreviewLines(outLines, isSelTool);
    }
    if (const IEditorTool* tool = activeTool()) {
        tool->appendPreviewLines(world, outLines);
    }
}

RegionOpResult EditorSession::executeRegionOp(RegionOpKind         kind,
                                              BlockId              activeHotbarBlock,
                                              World&               world,
                                              const BlockRegistry& registry,
                                              EditHistory&         history) {
    finishActiveAction(history);
    m_lastRegionOpResult = RegionOps::execute(
        kind,
        m_regionOpParams,
        m_selection,
        activeHotbarBlock,
        m_mask,
        m_palette,
        registry,
        world,
        history);
    return m_lastRegionOpResult;
}

} // namespace voxel
