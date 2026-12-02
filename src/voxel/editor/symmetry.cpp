#include "voxel/editor/symmetry.h"

#include <glm/common.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace voxel {

SymmetryState::SymmetryState() {
    m_gizmo.setMode(GizmoMode::MoveOnly);
}

const char* SymmetryState::modeName(SymmetryMode mode) noexcept {
    switch (mode) {
        case SymmetryMode::Off:      return "Off";
        case SymmetryMode::MirrorX:  return "Mirror X (2x)";
        case SymmetryMode::MirrorZ:  return "Mirror Z (2x)";
        case SymmetryMode::MirrorXZ: return "Mirror XZ (4x)";
        case SymmetryMode::Radial4x: return "Radial 90 deg (4x)";
    }
    return "Off";
}

const char* SymmetryState::shortModeBadge(SymmetryMode mode) noexcept {
    switch (mode) {
        case SymmetryMode::Off:      return "";
        case SymmetryMode::MirrorX:  return "SYM:X";
        case SymmetryMode::MirrorZ:  return "SYM:Z";
        case SymmetryMode::MirrorXZ: return "SYM:XZ";
        case SymmetryMode::Radial4x: return "SYM:R4";
    }
    return "";
}

int SymmetryState::multiplier() const noexcept {
    switch (mode) {
        case SymmetryMode::Off:      return 1;
        case SymmetryMode::MirrorX:  return 2;
        case SymmetryMode::MirrorZ:  return 2;
        case SymmetryMode::MirrorXZ: return 4;
        case SymmetryMode::Radial4x: return 4;
    }
    return 1;
}

glm::vec3 SymmetryState::pivotWorld() const noexcept {
    const float offset = halfBlockCenter ? 1.0f : 0.5f;
    return {
        static_cast<float>(origin.x) + offset,
        static_cast<float>(origin.y) + 0.5f,
        static_cast<float>(origin.z) + offset
    };
}

int SymmetryState::expandPosition(const glm::ivec3& pos, std::array<glm::ivec3, 4>& outPositions) const noexcept {
    int count = 0;
    auto pushUnique = [&](const glm::ivec3& p) noexcept {
        for (int i = 0; i < count; ++i) {
            if (outPositions[static_cast<size_t>(i)] == p) return;
        }
        outPositions[static_cast<size_t>(count++)] = p;
    };

    pushUnique(pos);
    if (mode == SymmetryMode::Off) {
        return count;
    }

    const int px2 = halfBlockCenter ? (2 * origin.x + 1) : (2 * origin.x);
    const int pz2 = halfBlockCenter ? (2 * origin.z + 1) : (2 * origin.z);
    const int mx  = px2 - pos.x;
    const int mz  = pz2 - pos.z;

    switch (mode) {
        case SymmetryMode::Off:
            break;
        case SymmetryMode::MirrorX:
            pushUnique({ mx, pos.y, pos.z });
            break;
        case SymmetryMode::MirrorZ:
            pushUnique({ pos.x, pos.y, mz });
            break;
        case SymmetryMode::MirrorXZ:
            pushUnique({ mx, pos.y, pos.z });
            pushUnique({ pos.x, pos.y, mz });
            pushUnique({ mx, pos.y, mz });
            break;
        case SymmetryMode::Radial4x: {
            const int dx2 = 2 * pos.x - px2;
            const int dz2 = 2 * pos.z - pz2;
            // Exact integer parity: (px2 +/- dz2) and (pz2 +/- dx2) are always even!
            const int x90  = (px2 - dz2) / 2;
            const int z90  = (pz2 + dx2) / 2;
            const int x270 = (px2 + dz2) / 2;
            const int z270 = (pz2 - dx2) / 2;
            pushUnique({ x90, pos.y, z90 });
            pushUnique({ mx, pos.y, mz });
            pushUnique({ x270, pos.y, z270 });
            break;
        }
    }
    return count;
}

void SymmetryState::expandEdits(std::span<const VoxelBlockEdit> src,
                                std::vector<VoxelBlockEdit>&    outExpanded,
                                const BlockRegistry*            optRegistry) const {
    outExpanded.clear();
    if (src.empty()) return;

    if (!isActive()) {
        outExpanded.assign(src.begin(), src.end());
        return;
    }

    outExpanded.reserve(src.size() * static_cast<size_t>(multiplier()));
    std::unordered_map<glm::ivec3, size_t, ChunkCoordHash> posToIdx;
    posToIdx.reserve(src.size() * static_cast<size_t>(multiplier()));

    const int px2 = halfBlockCenter ? (2 * origin.x + 1) : (2 * origin.x);
    const int pz2 = halfBlockCenter ? (2 * origin.z + 1) : (2 * origin.z);

    auto emit = [&](const glm::ivec3& p, BlockId bid) {
        auto [it, inserted] = posToIdx.emplace(p, outExpanded.size());
        if (inserted) {
            outExpanded.push_back(VoxelBlockEdit{ p, bid });
        } else {
            outExpanded[it->second].newId = bid;
        }
    };

    for (const VoxelBlockEdit& e : src) {
        const glm::ivec3& pos = e.pos;
        const int         mx  = px2 - pos.x;
        const int         mz  = pz2 - pos.z;

        emit(pos, e.newId);
        switch (mode) {
            case SymmetryMode::Off:
                break;
            case SymmetryMode::MirrorX: {
                const BlockId mId = optRegistry ? optRegistry->mirrorState(e.newId, 0) : e.newId;
                emit({ mx, pos.y, pos.z }, mId);
                break;
            }
            case SymmetryMode::MirrorZ: {
                const BlockId mId = optRegistry ? optRegistry->mirrorState(e.newId, 2) : e.newId;
                emit({ pos.x, pos.y, mz }, mId);
                break;
            }
            case SymmetryMode::MirrorXZ: {
                const BlockId mX  = optRegistry ? optRegistry->mirrorState(e.newId, 0) : e.newId;
                const BlockId mZ  = optRegistry ? optRegistry->mirrorState(e.newId, 2) : e.newId;
                const BlockId mXZ = optRegistry ? optRegistry->mirrorState(mX, 2) : e.newId;
                emit({ mx, pos.y, pos.z }, mX);
                emit({ pos.x, pos.y, mz }, mZ);
                emit({ mx, pos.y, mz }, mXZ);
                break;
            }
            case SymmetryMode::Radial4x: {
                const int dx2  = 2 * pos.x - px2;
                const int dz2  = 2 * pos.z - pz2;
                const int x90  = (px2 - dz2) / 2;
                const int z90  = (pz2 + dx2) / 2;
                const int x270 = (px2 + dz2) / 2;
                const int z270 = (pz2 - dx2) / 2;
                const BlockId r90  = optRegistry ? optRegistry->rotateStateY90(e.newId, 1) : e.newId;
                const BlockId r180 = optRegistry ? optRegistry->rotateStateY90(e.newId, 2) : e.newId;
                const BlockId r270 = optRegistry ? optRegistry->rotateStateY90(e.newId, 3) : e.newId;
                emit({ x90, pos.y, z90 }, r90);
                emit({ mx, pos.y, mz }, r180);
                emit({ x270, pos.y, z270 }, r270);
                break;
            }
        }
    }
}

uint32_t SymmetryState::applyEdits(World&                            world,
                                   std::span<const VoxelBlockEdit>   edits,
                                   std::vector<VoxelBlockUndoEntry>* outUndoEntries,
                                   const BlockRegistry*              optRegistry) const {
    if (edits.empty()) return 0;
    if (!isActive()) {
        return world.applyBlockEditsBatch(edits, outUndoEntries);
    }
    std::vector<VoxelBlockEdit> expanded;
    expandEdits(edits, expanded, optRegistry);
    return world.applyBlockEditsBatch(expanded, outUndoEntries);
}

uint32_t SymmetryState::applyEditsOptional(const SymmetryState*              symmetry,
                                           World&                            world,
                                           std::span<const VoxelBlockEdit>   edits,
                                           std::vector<VoxelBlockUndoEntry>* outUndoEntries,
                                           const BlockRegistry*              optRegistry) {
    if (symmetry && symmetry->isActive()) {
        return symmetry->applyEdits(world, edits, outUndoEntries, optRegistry);
    }
    return world.applyBlockEditsBatch(edits, outUndoEntries);
}

bool SymmetryState::updateGizmo(const glm::vec3& cameraPos,
                                const glm::vec3& rayOrigin,
                                const glm::vec3& rayDir,
                                bool             lmbDown,
                                bool             lmbPressed,
                                bool             allowStartDrag) {
    if (!isActive() || !editOriginGizmo) {
        m_gizmo.reset();
        return false;
    }

    const glm::vec3 p    = pivotWorld();
    const glm::vec3 bMin = p - glm::vec3(0.5f);
    const glm::vec3 bMax = p + glm::vec3(0.5f);

    const GizmoDragDelta drag = m_gizmo.update(
        bMin, bMax, false, cameraPos, rayOrigin, rayDir, lmbDown, lmbPressed, allowStartDrag);

    if (drag.handle != GizmoHandle::None && drag.intDelta != 0 && TransformGizmo3D::isMoveHandle(drag.handle)) {
        const glm::ivec3 step = glm::ivec3(glm::round(TransformGizmo3D::handleAxis(drag.handle))) * drag.intDelta;
        origin += step;
        return true;
    }
    return m_gizmo.isDragging() || (lmbPressed && m_gizmo.hoveredHandle() != GizmoHandle::None);
}

void SymmetryState::appendPreviewLines(DebugLineBatch& outLines, const glm::vec3& cameraPos) const {
    if (!isActive()) return;

    const glm::vec3 p   = pivotWorld();
    const float     ext = std::clamp(planeExtent, 6.0f, 64.0f);
    const float     yH  = std::clamp(ext * 0.65f, 6.0f, 36.0f);
    constexpr float kStep = 4.0f;

    if (showReferencePlanes) {
        const bool drawXPlane = (mode == SymmetryMode::MirrorX || mode == SymmetryMode::MirrorXZ);
        const bool drawZPlane = (mode == SymmetryMode::MirrorZ || mode == SymmetryMode::MirrorXZ);

        // X Mirror Plane (normal along X, lies on x = p.x) -> Magenta grid
        if (drawXPlane) {
            const glm::vec4 colMain{ 0.96f, 0.28f, 0.78f, 0.80f };
            const glm::vec4 colGrid{ 0.96f, 0.28f, 0.78f, 0.34f };
            // Outer border
            outLines.addLine({ p.x, p.y - yH, p.z - ext }, { p.x, p.y - yH, p.z + ext }, colMain);
            outLines.addLine({ p.x, p.y + yH, p.z - ext }, { p.x, p.y + yH, p.z + ext }, colMain);
            outLines.addLine({ p.x, p.y - yH, p.z - ext }, { p.x, p.y + yH, p.z - ext }, colMain);
            outLines.addLine({ p.x, p.y - yH, p.z + ext }, { p.x, p.y + yH, p.z + ext }, colMain);

            for (float z = -ext + kStep; z < ext; z += kStep) {
                outLines.addLine({ p.x, p.y - yH, p.z + z }, { p.x, p.y + yH, p.z + z }, colGrid);
            }
            for (float y = -yH + kStep; y < yH; y += kStep) {
                outLines.addLine({ p.x, p.y + y, p.z - ext }, { p.x, p.y + y, p.z + ext }, colGrid);
            }
        }

        // Z Mirror Plane (normal along Z, lies on z = p.z) -> Cyan grid
        if (drawZPlane) {
            const glm::vec4 colMain{ 0.22f, 0.88f, 0.98f, 0.80f };
            const glm::vec4 colGrid{ 0.22f, 0.88f, 0.98f, 0.34f };
            outLines.addLine({ p.x - ext, p.y - yH, p.z }, { p.x + ext, p.y - yH, p.z }, colMain);
            outLines.addLine({ p.x - ext, p.y + yH, p.z }, { p.x + ext, p.y + yH, p.z }, colMain);
            outLines.addLine({ p.x - ext, p.y - yH, p.z }, { p.x - ext, p.y + yH, p.z }, colMain);
            outLines.addLine({ p.x + ext, p.y - yH, p.z }, { p.x + ext, p.y + yH, p.z }, colMain);

            for (float x = -ext + kStep; x < ext; x += kStep) {
                outLines.addLine({ p.x + x, p.y - yH, p.z }, { p.x + x, p.y + yH, p.z }, colGrid);
            }
            for (float y = -yH + kStep; y < yH; y += kStep) {
                outLines.addLine({ p.x - ext, p.y + y, p.z }, { p.x + ext, p.y + y, p.z }, colGrid);
            }
        }

        // Radial 4x vertical rotation axis + 4 golden quadrant rays
        if (mode == SymmetryMode::Radial4x) {
            const glm::vec4 colAxis{ 1.00f, 0.84f, 0.24f, 0.95f };
            const glm::vec4 colRay{ 1.00f, 0.72f, 0.20f, 0.55f };
            outLines.addLine({ p.x, p.y - yH, p.z }, { p.x, p.y + yH, p.z }, colAxis);
            outLines.addLine({ p.x - ext, p.y, p.z }, { p.x + ext, p.y, p.z }, colRay);
            outLines.addLine({ p.x, p.y, p.z - ext }, { p.x, p.y, p.z + ext }, colRay);
            // Reference circle around axis
            constexpr int kSegs = 48;
            const float   twoPi = 6.28318530718f;
            const float   rad   = ext * 0.5f;
            glm::vec3     prev  = { p.x + rad, p.y, p.z };
            for (int i = 1; i <= kSegs; ++i) {
                const float     a = twoPi * static_cast<float>(i) / static_cast<float>(kSegs);
                const glm::vec3 q = { p.x + std::cos(a) * rad, p.y, p.z + std::sin(a) * rad };
                outLines.addLine(prev, q, colRay);
                prev = q;
            }
        }
    }

    // Always draw crisp always-on-top center axis marker, plus full draggable 3D Gizmo if editOriginGizmo is ON
    if (editOriginGizmo) {
        m_gizmo.appendLines(p - glm::vec3(0.5f), p + glm::vec3(0.5f), false, cameraPos, outLines);
    } else {
        const DebugLineBatch::OverlayScope overlayScope(outLines);
        const glm::vec4                    pivCol{ 1.0f, 0.42f, 0.88f, 0.95f };
        outLines.addBox(p - glm::vec3(0.35f), p + glm::vec3(0.35f), pivCol);
        outLines.addLine({ p.x, p.y - 2.0f, p.z }, { p.x, p.y + 2.0f, p.z }, pivCol);
    }
}

} // namespace voxel
