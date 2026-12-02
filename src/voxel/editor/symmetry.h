#pragma once

#include "assets/block_registry.h"
#include "core/debug_lines.h"
#include "voxel/editor/transform_gizmo.h"
#include "voxel/world.h"

#include <glm/vec3.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace voxel {

enum class SymmetryMode : uint8_t {
    Off = 0,
    MirrorX,  // 2x mirror across X = pivotX
    MirrorZ,  // 2x mirror across Z = pivotZ
    MirrorXZ, // 4x mirror across both X and Z planes
    Radial4x  // 4x 90-degree rotational symmetry around vertical Y axis
};

// Phase A4: Global Axiom-style symmetry & mirror plane system (strictly Vulkan & GLFW agnostic).
// Applied centrally at edit-batch commit time so every brush, Shape, Spline, Paste, Extrude, and RegionOp
// automatically mirrors/rotates with exact integer voxel parity (odd or even block centering).
class SymmetryState {
public:
    SymmetryState();

    static const char* modeName(SymmetryMode mode) noexcept;
    static const char* shortModeBadge(SymmetryMode mode) noexcept;

    SymmetryMode mode                = SymmetryMode::Off;
    glm::ivec3   origin{ 0, 64, 0 };
    bool         halfBlockCenter     = false; // false = odd center on block (ox, oz); true = even center on edge (ox+0.5, oz+0.5)
    bool         showReferencePlanes = true;
    bool         editOriginGizmo     = false; // Enables live 3D draggable Gizmo at the symmetry pivot
    float        planeExtent         = 24.0f; // Half-size of visual mirror plane grid in blocks

    bool isActive() const noexcept { return mode != SymmetryMode::Off; }
    int  multiplier() const noexcept;

    glm::vec3 pivotWorld() const noexcept;

    // Expands a single integer voxel coordinate into 1..4 deduplicated symmetric coordinates.
    int expandPosition(const glm::ivec3& pos, std::array<glm::ivec3, 4>& outPositions) const noexcept;

    // Expands and deduplicates a batch of VoxelBlockEdits across active symmetry planes/axes
    // (automatically mirroring/rotating BlockStates when optRegistry is provided).
    void expandEdits(std::span<const VoxelBlockEdit> src,
                     std::vector<VoxelBlockEdit>&    outExpanded,
                     const BlockRegistry*            optRegistry = nullptr) const;

    // Applies edits to World, automatically expanding across symmetry if active (zero cost when Off).
    uint32_t applyEdits(World&                            world,
                        std::span<const VoxelBlockEdit>   edits,
                        std::vector<VoxelBlockUndoEntry>* outUndoEntries = nullptr,
                        const BlockRegistry*              optRegistry    = nullptr) const;

    static uint32_t applyEditsOptional(const SymmetryState*              symmetry,
                                       World&                            world,
                                       std::span<const VoxelBlockEdit>   edits,
                                       std::vector<VoxelBlockUndoEntry>* outUndoEntries = nullptr,
                                       const BlockRegistry*              optRegistry    = nullptr);

    // Updates optional 3D Gizmo for dragging the symmetry origin directly in the viewport.
    // Returns true if the symmetry Gizmo consumed mouse interaction this frame.
    bool updateGizmo(const glm::vec3& cameraPos,
                     const glm::vec3& rayOrigin,
                     const glm::vec3& rayDir,
                     bool             lmbDown,
                     bool             lmbPressed,
                     bool             allowStartDrag);

    bool isGizmoDragging() const noexcept { return m_gizmo.isDragging(); }
    bool isGizmoHoveredOrDragging() const noexcept { return editOriginGizmo && isActive() && m_gizmo.isHoveredOrDragging(); }
    void resetGizmo() noexcept { m_gizmo.reset(); }

    void appendPreviewLines(DebugLineBatch& outLines, const glm::vec3& cameraPos) const;

private:
    TransformGizmo3D m_gizmo;
};

} // namespace voxel
