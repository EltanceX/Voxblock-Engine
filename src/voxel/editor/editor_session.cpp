#include "voxel/editor/editor_session.h"

#include <cstdio>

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

    auto pasteMove  = std::make_unique<PasteMoveTool>();
    m_pasteMoveTool = pasteMove.get();
    m_tools.push_back(std::move(pasteMove));

    auto shape  = std::make_unique<ShapeTool>();
    m_shapeTool = shape.get();
    m_tools.push_back(std::move(shape));

    auto spline  = std::make_unique<SplineTool>();
    m_splineTool = spline.get();
    m_tools.push_back(std::move(spline));

    auto extrude  = std::make_unique<ExtrudeTool>();
    m_extrudeTool = extrude.get();
    m_tools.push_back(std::move(extrude));

    auto advBrush       = std::make_unique<AdvancedBrushTool>();
    m_advancedBrushTool = advBrush.get();
    m_tools.push_back(std::move(advBrush));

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
    if (m_symmetry.isGizmoDragging()) return true;
    const IEditorTool* tool = activeTool();
    return tool ? tool->isInteracting() : false;
}

void EditorSession::update(const EditorFrameInput& input,
                           World&                  world,
                           const BlockRegistry&    registry,
                           EditHistory&            history) {
    m_lastCameraPos = input.cameraPos;

    // Phase A4: Optional draggable 3D Gizmo on Symmetry pivot consumes pointer before active tool
    const bool symConsumed = m_symmetry.updateGizmo(
        input.cameraPos, input.rayOrigin, input.rayDir,
        input.lmbDown, input.lmbPressed, input.allowStartAction);

    IEditorTool* tool = activeTool();
    if (!tool) return;

    EditorFrameInput filteredInput = input;
    if (symConsumed || m_symmetry.isGizmoHoveredOrDragging()) {
        filteredInput.allowStartAction = false;
        filteredInput.lmbPressed       = false;
        if (symConsumed) {
            filteredInput.lmbDown = false;
        }
    }

    EditorContext ctx{ world, registry, history, m_mask, m_palette, m_selection, m_clipboard, m_symmetry };
    tool->onUpdate(filteredInput, ctx);
}

void EditorSession::finishActiveAction(EditHistory& history) {
    if (IEditorTool* tool = activeTool()) {
        tool->onDeactivate(history);
    }
}

void EditorSession::reset() {
    cancelAsyncRegionOp();
    m_symmetry.resetGizmo();
    for (auto& t : m_tools) {
        if (t) t->onReset();
    }
    m_selection.clear();
    m_stateOverrides.clear();
    m_lastRegionOpResult = {};
    if (m_activeToolId == EditorToolId::PasteMove) {
        m_activeToolId = EditorToolId::SculptBrush;
    }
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
    if (m_symmetry.isActive()) {
        m_symmetry.appendPreviewLines(outLines, m_lastCameraPos);
    }
    if (!m_selection.empty() && m_activeToolId != EditorToolId::PasteMove) {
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
                                              EditHistory&         history,
                                              bool                 forceAsync) {
    finishActiveAction(history);

    if (m_activeAsyncJob) {
        RegionOpResult busy{};
        busy.ok          = false;
        busy.queuedAsync = true;
        busy.message     = "Another async RegionOp is already running";
        m_lastRegionOpResult = busy;
        return busy;
    }

    const uint64_t voxelCount = m_selection.voxelCount();
    const bool     runAsync   = !m_selection.empty() &&
                                (forceAsync || (m_regionOpParams.autoAsyncLargeOps &&
                                                voxelCount >= RegionOps::ASYNC_THRESHOLD_VOXELS));
    if (runAsync) {
        m_activeAsyncJob = RegionOps::startAsync(
            kind,
            m_regionOpParams,
            m_selection,
            activeHotbarBlock,
            m_mask,
            m_palette,
            registry,
            world,
            &m_symmetry);
        RegionOpResult queued{};
        queued.ok          = true;
        queued.queuedAsync = true;
        queued.message     = std::string(RegionOps::opName(kind)) + " running in background...";
        m_lastRegionOpResult = queued;
        return queued;
    }

    m_lastRegionOpResult = RegionOps::execute(
        kind,
        m_regionOpParams,
        m_selection,
        activeHotbarBlock,
        m_mask,
        m_palette,
        registry,
        world,
        history,
        &m_symmetry);
    return m_lastRegionOpResult;
}

std::optional<RegionOpResult> EditorSession::pollAsyncRegionOp(World& world, EditHistory& history) {
    if (!m_activeAsyncJob) return std::nullopt;
    if (!m_activeAsyncJob->finished.load(std::memory_order_acquire)) {
        return std::nullopt;
    }
    const RegionOpResult res = RegionOps::finishAsync(*m_activeAsyncJob, world, history);
    m_activeAsyncJob.reset();
    m_lastRegionOpResult = res;
    return res;
}

void EditorSession::cancelAsyncRegionOp() {
    if (m_activeAsyncJob) {
        m_activeAsyncJob->cancelRequested.store(true, std::memory_order_relaxed);
    }
}

float EditorSession::asyncRegionOpProgress() const noexcept {
    return m_activeAsyncJob ? m_activeAsyncJob->progress.load(std::memory_order_relaxed) : 0.0f;
}

const std::string& EditorSession::asyncRegionOpLabel() const noexcept {
    static const std::string kEmpty;
    return m_activeAsyncJob ? m_activeAsyncJob->label : kEmpty;
}

bool EditorSession::copySelection(const World& world, const BlockRegistry& registry, bool ignoreAir) {
    if (m_selection.empty()) {
        m_lastClipboardStatus = "Copy failed: no active selection";
        return false;
    }
    if (!m_clipboard.captureFromWorld(world, m_selection, registry, ignoreAir) || m_clipboard.empty()) {
        m_lastClipboardStatus = "Copy failed: selection empty or exceeds 512k limit";
        return false;
    }
    const glm::ivec3 sz = m_clipboard.size();
    char buf[128];
    std::snprintf(buf, sizeof(buf), "Copied %u block(s) (%dx%dx%d)",
                  m_clipboard.nonAirCount(), sz.x, sz.y, sz.z);
    m_lastClipboardStatus = buf;
    return true;
}

bool EditorSession::cutSelection(World&               world,
                                 const BlockRegistry& registry,
                                 EditHistory&         history,
                                 bool                 ignoreAir,
                                 bool                 enterPasteMode) {
    if (m_selection.empty()) {
        m_lastClipboardStatus = "Cut failed: no active selection";
        return false;
    }
    const glm::ivec3 origMin = m_selection.minPos();
    if (!copySelection(world, registry, ignoreAir)) {
        return false;
    }

    // Clear source voxels using an unfiltered Delete (preserving atomic Undo)
    BlockMask noMask{};
    const RegionOpResult delRes = RegionOps::execute(
        RegionOpKind::Delete,
        m_regionOpParams,
        m_selection,
        Block::Air,
        noMask,
        m_palette,
        registry,
        world,
        history);

    const glm::ivec3 sz = m_clipboard.size();
    char buf[128];
    std::snprintf(buf, sizeof(buf), "Cut %u block(s) (%dx%dx%d); drag Gizmo & Enter to place",
                  delRes.modifiedVoxels, sz.x, sz.y, sz.z);
    m_lastClipboardStatus = buf;

    if (enterPasteMode && m_pasteMoveTool) {
        m_pasteMoveTool->setOrigin(origMin);
        setActiveTool(EditorToolId::PasteMove, history);
    }
    return true;
}

bool EditorSession::beginPastePreview(const glm::ivec3& suggestedOrigin, EditHistory& history) {
    if (m_clipboard.empty()) {
        m_lastClipboardStatus = "Clipboard is empty (Copy or Load a Blueprint first)";
        return false;
    }
    if (m_pasteMoveTool) {
        m_pasteMoveTool->setOrigin(suggestedOrigin);
    }
    setActiveTool(EditorToolId::PasteMove, history);
    return true;
}

uint32_t EditorSession::confirmPaste(World& world, const BlockRegistry& registry, EditHistory& history) {
    if (m_clipboard.empty() || !m_pasteMoveTool || !m_pasteMoveTool->hasOrigin()) {
        return 0;
    }
    const auto&      cfg  = m_pasteMoveTool->settings();
    const BlockMask* mask = (cfg.respectMask && m_mask.enabled) ? &m_mask : nullptr;
    const glm::ivec3 step = m_pasteMoveTool->computeStackStep(m_clipboard);

    std::string label = (cfg.stackCount > 1)
        ? ("Paste Stack x" + std::to_string(cfg.stackCount))
        : std::string("Paste Clipboard");

    const VoxelSelection* optSel = (!m_selection.empty()) ? &m_selection : nullptr;
    const uint32_t modified = m_clipboard.commitToWorld(
        world,
        m_pasteMoveTool->origin(),
        cfg.ignoreAir,
        mask,
        registry,
        history,
        label,
        cfg.stackCount,
        step,
        optSel,
        &m_symmetry);

    char buf[128];
    std::snprintf(buf, sizeof(buf), "Stamped %u voxel(s)%s",
                  modified, (cfg.stackCount > 1) ? " (stacked)" : "");
    m_lastClipboardStatus = buf;

    if (!cfg.keepActiveAfterPaste) {
        setActiveTool(EditorToolId::BoxSelect, history);
    }
    return modified;
}

void EditorSession::cancelPastePreview(EditHistory& history) {
    if (m_activeToolId == EditorToolId::PasteMove) {
        setActiveTool(EditorToolId::BoxSelect, history);
    }
}

void EditorSession::rotateClipboardY90(int quarterTurnsCW, const BlockRegistry* optRegistry) {
    if (m_clipboard.empty() || !m_pasteMoveTool) return;
    m_pasteMoveTool->rotateClipboardY90(m_clipboard, quarterTurnsCW, optRegistry);
}

void EditorSession::flipClipboardAxis(int axis, const BlockRegistry* optRegistry) {
    if (m_clipboard.empty() || !m_pasteMoveTool) return;
    m_pasteMoveTool->flipClipboardAxis(m_clipboard, axis, optRegistry);
}

uint32_t EditorSession::confirmActiveGhost(BlockId              activeHotbarBlock,
                                           World&               world,
                                           const BlockRegistry& registry,
                                           EditHistory&         history) {
    if (m_activeToolId == EditorToolId::PasteMove) {
        return confirmPaste(world, registry, history);
    }
    if (m_activeToolId == EditorToolId::Shape && m_shapeTool) {
        const uint32_t n = m_shapeTool->commitShape(
            world, m_palette, activeHotbarBlock, m_mask, m_selection, registry, history, &m_symmetry);
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Stamped %s (%u voxel(s))",
                      ShapeTool::shapeKindName(m_shapeTool->settings().kind), n);
        m_lastClipboardStatus = buf;
        return n;
    }
    if (m_activeToolId == EditorToolId::Spline && m_splineTool) {
        const uint32_t n = m_splineTool->commitSpline(
            world, m_palette, activeHotbarBlock, m_mask, m_selection, registry, history, &m_symmetry);
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Stamped Spline %s (%u voxel(s))",
                      SplineTool::profileName(m_splineTool->settings().profile), n);
        m_lastClipboardStatus = buf;
        return n;
    }
    return 0;
}

bool EditorSession::cancelActivePreview(EditHistory& history) {
    if (m_activeToolId == EditorToolId::PasteMove) {
        cancelPastePreview(history);
        return true;
    }
    if (m_activeToolId == EditorToolId::Shape && m_shapeTool && m_shapeTool->hasPlacement()) {
        m_shapeTool->clearPlacement();
        return true;
    }
    if (m_activeToolId == EditorToolId::Spline && m_splineTool && m_splineTool->hasNodes()) {
        m_splineTool->clearNodes();
        return true;
    }
    return false;
}

BlockId EditorSession::resolveEditBlock(BlockId hotbarBlock, const BlockRegistry& registry) const noexcept {
    if (hotbarBlock == Block::Air) return Block::Air;
    const BlockId baseId = registry.baseState(hotbarBlock);
    auto          it     = m_stateOverrides.find(baseId);
    if (it != m_stateOverrides.end() && it->second < registry.count()) {
        return it->second;
    }
    return hotbarBlock;
}

void EditorSession::setEditStateOverride(BlockId baseId, BlockId stateId) {
    if (baseId == Block::Air || stateId == baseId) {
        m_stateOverrides.erase(baseId);
    } else {
        m_stateOverrides[baseId] = stateId;
    }
}

void EditorSession::clearEditStateOverride(BlockId baseId) {
    m_stateOverrides.erase(baseId);
}

bool EditorSession::hasEditStateOverride(BlockId baseId) const noexcept {
    return m_stateOverrides.find(baseId) != m_stateOverrides.end();
}

GhostPreviewInfo EditorSession::queryGhostPreview() const noexcept {
    GhostPreviewInfo info{};
    if (m_activeToolId == EditorToolId::PasteMove && !m_clipboard.empty() &&
        m_pasteMoveTool && m_pasteMoveTool->hasOrigin()) {
        const auto& cfg = m_pasteMoveTool->settings();
        info.visible    = true;
        info.buffer     = &m_clipboard;
        info.origin     = m_pasteMoveTool->origin();
        info.stackCount = cfg.stackCount;
        info.stackStep  = m_pasteMoveTool->computeStackStep(m_clipboard);
        info.opacity    = cfg.previewOpacity;
        info.tintColor  = { 0.30f, 0.85f, 1.0f };
        info.revision   = m_clipboard.revision();
        return info;
    }
    if (m_activeToolId == EditorToolId::Shape && m_shapeTool &&
        m_shapeTool->hasPlacement() && !m_shapeTool->previewBuffer().empty()) {
        info.visible    = true;
        info.buffer     = &m_shapeTool->previewBuffer();
        info.origin     = m_shapeTool->previewOrigin();
        info.stackCount = 1;
        info.stackStep  = { 0, 0, 0 };
        info.opacity    = m_shapeTool->settings().previewOpacity;
        info.tintColor  = { 0.25f, 0.96f, 0.72f };
        info.revision   = m_shapeTool->previewBuffer().revision();
        return info;
    }
    if (m_activeToolId == EditorToolId::Spline && m_splineTool &&
        !m_splineTool->previewBuffer().empty()) {
        info.visible    = true;
        info.buffer     = &m_splineTool->previewBuffer();
        info.origin     = m_splineTool->previewOrigin();
        info.stackCount = 1;
        info.stackStep  = { 0, 0, 0 };
        info.opacity    = m_splineTool->settings().previewOpacity;
        info.tintColor  = { 0.98f, 0.80f, 0.30f };
        info.revision   = m_splineTool->previewBuffer().revision();
        return info;
    }
    if (m_activeToolId == EditorToolId::Extrude && m_extrudeTool &&
        m_extrudeTool->hasGhostPreview()) {
        info.visible    = true;
        info.buffer     = &m_extrudeTool->previewBuffer();
        info.origin     = m_extrudeTool->previewOrigin();
        info.stackCount = 1;
        info.stackStep  = { 0, 0, 0 };
        info.opacity    = m_extrudeTool->settings().previewOpacity;
        info.tintColor  = { 1.0f, 0.85f, 0.28f };
        info.revision   = m_extrudeTool->previewBuffer().revision();
        return info;
    }
    return info;
}

} // namespace voxel
