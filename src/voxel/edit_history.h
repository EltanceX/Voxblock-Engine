#pragma once

#include "voxel/world.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace voxel {

struct VoxelEditTransaction {
    std::string                      label;
    std::vector<VoxelBlockUndoEntry> entries;
};

// Multi-step Undo/Redo transaction stack for both Play-mode block edits and Edit-mode Landscape brush strokes.
// Strictly Vulkan-agnostic. Coalesces repeated edits to the same voxel within a single active stroke so
// the original pre-stroke oldId and final post-stroke newId are preserved cleanly with minimal memory.
class EditHistory {
public:
    static constexpr size_t MAX_TRANSACTIONS  = 80u;
    static constexpr size_t MAX_TOTAL_ENTRIES = 2'000'000u;

    EditHistory() = default;

    // Incremental stroke API (for Edit-mode drag strokes)
    void beginTransaction(std::string label);
    void recordEdits(std::span<const VoxelBlockUndoEntry> edits);
    bool commitTransaction();
    void cancelTransaction();
    bool hasActiveTransaction() const noexcept { return m_hasActive; }

    // One-shot helpers (for Play-mode single-block edits or atomic batches)
    void pushSingleEdit(std::string label, const glm::ivec3& pos, BlockId oldId, BlockId newId);
    void pushEdits(std::string label, std::span<const VoxelBlockUndoEntry> edits);

    // Undo / Redo execution via World::applyBlockEditsBatch (returns modified voxel count)
    uint32_t undo(World& world);
    uint32_t redo(World& world);

    void clear();

    bool   canUndo() const noexcept { return !m_undoStack.empty(); }
    bool   canRedo() const noexcept { return !m_redoStack.empty(); }
    size_t undoCount() const noexcept { return m_undoStack.size(); }
    size_t redoCount() const noexcept { return m_redoStack.size(); }
    size_t totalStoredEntries() const noexcept { return m_totalEntries; }
    size_t estimatedMemoryBytes() const noexcept {
        return m_totalEntries * sizeof(VoxelBlockUndoEntry);
    }

    const std::string& nextUndoLabel() const noexcept;
    const std::string& nextRedoLabel() const noexcept;

private:
    void enforceLimits();

    std::deque<VoxelEditTransaction> m_undoStack;
    std::deque<VoxelEditTransaction> m_redoStack;
    size_t                           m_totalEntries = 0;

    bool                                           m_hasActive = false;
    VoxelEditTransaction                           m_activeTx{};
    std::unordered_map<glm::ivec3, size_t, ChunkCoordHash> m_activePosToIndex;
};

} // namespace voxel
