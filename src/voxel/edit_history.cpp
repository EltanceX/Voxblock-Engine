#include "voxel/edit_history.h"

#include <algorithm>

namespace voxel {

namespace {
const std::string kEmptyLabel{};
} // namespace

void EditHistory::beginTransaction(std::string label) {
    if (m_hasActive) {
        commitTransaction();
    }
    m_hasActive = true;
    m_activeTx.label = std::move(label);
    m_activeTx.entries.clear();
    m_activePosToIndex.clear();
}

void EditHistory::recordEdits(std::span<const VoxelBlockUndoEntry> edits) {
    if (!m_hasActive || edits.empty()) {
        return;
    }

    for (const auto& e : edits) {
        auto it = m_activePosToIndex.find(e.pos);
        if (it == m_activePosToIndex.end()) {
            if (e.oldId == e.newId) continue;
            const size_t idx = m_activeTx.entries.size();
            m_activePosToIndex.emplace(e.pos, idx);
            m_activeTx.entries.push_back(e);
        } else {
            // Preserve the very first oldId from before the stroke began; update to latest newId
            m_activeTx.entries[it->second].newId = e.newId;
        }
    }
}

bool EditHistory::commitTransaction() {
    if (!m_hasActive) {
        return false;
    }
    m_hasActive = false;
    m_activePosToIndex.clear();

    // Prune net no-op entries where a voxel was modified and later reverted to its original block within the stroke
    auto& entries = m_activeTx.entries;
    entries.erase(
        std::remove_if(entries.begin(), entries.end(),
                       [](const VoxelBlockUndoEntry& e) { return e.oldId == e.newId; }),
        entries.end());

    if (entries.empty()) {
        m_activeTx.label.clear();
        return false;
    }

    // Any new committed edit invalidates the redo branch
    for (const auto& r : m_redoStack) {
        m_totalEntries -= r.entries.size();
    }
    m_redoStack.clear();

    m_totalEntries += entries.size();
    m_undoStack.push_back(std::move(m_activeTx));
    m_activeTx = {};
    enforceLimits();
    return true;
}

void EditHistory::cancelTransaction() {
    m_hasActive = false;
    m_activeTx  = {};
    m_activePosToIndex.clear();
}

void EditHistory::pushSingleEdit(std::string label, const glm::ivec3& pos, BlockId oldId, BlockId newId) {
    if (oldId == newId) return;
    const VoxelBlockUndoEntry entry{ pos, oldId, newId };
    pushEdits(std::move(label), std::span<const VoxelBlockUndoEntry>(&entry, 1));
}

void EditHistory::pushEdits(std::string label, std::span<const VoxelBlockUndoEntry> edits) {
    if (edits.empty()) return;
    beginTransaction(std::move(label));
    recordEdits(edits);
    commitTransaction();
}

uint32_t EditHistory::undo(World& world) {
    if (m_hasActive) {
        commitTransaction();
    }
    if (m_undoStack.empty()) {
        return 0;
    }

    VoxelEditTransaction tx = std::move(m_undoStack.back());
    m_undoStack.pop_back();

    std::vector<VoxelBlockEdit> reverseEdits;
    reverseEdits.reserve(tx.entries.size());
    for (auto it = tx.entries.rbegin(); it != tx.entries.rend(); ++it) {
        reverseEdits.push_back(VoxelBlockEdit{ it->pos, it->oldId });
    }

    const uint32_t applied = world.applyBlockEditsBatch(reverseEdits, nullptr);
    m_redoStack.push_back(std::move(tx));
    return applied;
}

uint32_t EditHistory::redo(World& world) {
    if (m_hasActive) {
        commitTransaction();
    }
    if (m_redoStack.empty()) {
        return 0;
    }

    VoxelEditTransaction tx = std::move(m_redoStack.back());
    m_redoStack.pop_back();

    std::vector<VoxelBlockEdit> forwardEdits;
    forwardEdits.reserve(tx.entries.size());
    for (const auto& e : tx.entries) {
        forwardEdits.push_back(VoxelBlockEdit{ e.pos, e.newId });
    }

    const uint32_t applied = world.applyBlockEditsBatch(forwardEdits, nullptr);
    m_undoStack.push_back(std::move(tx));
    return applied;
}

void EditHistory::clear() {
    m_undoStack.clear();
    m_redoStack.clear();
    m_totalEntries = 0;
    cancelTransaction();
}

const std::string& EditHistory::nextUndoLabel() const noexcept {
    return m_undoStack.empty() ? kEmptyLabel : m_undoStack.back().label;
}

const std::string& EditHistory::nextRedoLabel() const noexcept {
    return m_redoStack.empty() ? kEmptyLabel : m_redoStack.back().label;
}

void EditHistory::enforceLimits() {
    while (m_undoStack.size() > MAX_TRANSACTIONS ||
           (m_totalEntries > MAX_TOTAL_ENTRIES && m_undoStack.size() > 1)) {
        m_totalEntries -= m_undoStack.front().entries.size();
        m_undoStack.pop_front();
    }
}

} // namespace voxel
