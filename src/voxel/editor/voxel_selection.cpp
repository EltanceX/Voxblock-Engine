#include "voxel/editor/voxel_selection.h"

#include <glm/common.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace voxel {

glm::ivec3 VoxelSelection::worldToCell(const glm::ivec3& pos) noexcept {
    return {
        floorDiv(pos.x, CELL_SIZE),
        floorDiv(pos.y, CELL_SIZE),
        floorDiv(pos.z, CELL_SIZE)
    };
}

int VoxelSelection::localBitIndex(const glm::ivec3& pos) noexcept {
    const int lx = floorMod(pos.x, CELL_SIZE);
    const int ly = floorMod(pos.y, CELL_SIZE);
    const int lz = floorMod(pos.z, CELL_SIZE);
    return (ly << 8) | (lz << 4) | lx;
}

glm::ivec3 VoxelSelection::size() const noexcept {
    if (m_mode == SelectionMode::Empty) return { 0, 0, 0 };
    return (m_max - m_min) + glm::ivec3(1);
}

glm::vec3 VoxelSelection::centerWorld() const noexcept {
    if (m_mode == SelectionMode::Empty) return { 0.0f, 0.0f, 0.0f };
    return (glm::vec3(m_min) + glm::vec3(m_max + glm::ivec3(1))) * 0.5f;
}

uint64_t VoxelSelection::voxelCount() const noexcept {
    if (m_mode == SelectionMode::Empty) return 0ull;
    if (m_mode == SelectionMode::Box) {
        const glm::ivec3 s = size();
        if (s.x <= 0 || s.y <= 0 || s.z <= 0) return 0ull;
        return static_cast<uint64_t>(s.x) * static_cast<uint64_t>(s.y) * static_cast<uint64_t>(s.z);
    }
    return m_sparseCount;
}

void VoxelSelection::clear() noexcept {
    m_mode        = SelectionMode::Empty;
    m_min         = { 0, 0, 0 };
    m_max         = { 0, 0, 0 };
    m_sparseCount = 0;
    m_cells.clear();
}

void VoxelSelection::setBox(const glm::ivec3& a, const glm::ivec3& b) noexcept {
    m_cells.clear();
    m_sparseCount = 0;
    m_min         = glm::min(a, b);
    m_max         = glm::max(a, b);
    m_mode        = SelectionMode::Box;
}

bool VoxelSelection::convertBoxToSparse() {
    if (m_mode == SelectionMode::Sparse) return true;
    if (m_mode == SelectionMode::Empty) {
        m_mode = SelectionMode::Sparse;
        return true;
    }
    if (voxelCount() > MAX_SPARSE_VOXELS) {
        return false;
    }

    const glm::ivec3 lo = m_min;
    const glm::ivec3 hi = m_max;
    m_cells.clear();
    m_sparseCount = 0;
    m_mode        = SelectionMode::Sparse;
    for (int y = lo.y; y <= hi.y; ++y) {
        for (int z = lo.z; z <= hi.z; ++z) {
            for (int x = lo.x; x <= hi.x; ++x) {
                setSparseBit({ x, y, z }, true);
            }
        }
    }
    m_min = lo;
    m_max = hi;
    return true;
}

bool VoxelSelection::setSparseBit(const glm::ivec3& pos, bool value) {
    const glm::ivec3 cellCoord = worldToCell(pos);
    const int        idx       = localBitIndex(pos);
    const size_t     wordIdx   = static_cast<size_t>(idx >> 6);
    const uint64_t   mask      = 1ull << (idx & 63);

    if (value) {
        auto& cell = m_cells[cellCoord];
        if ((cell.bits[wordIdx] & mask) != 0ull) {
            return false;
        }
        if (m_sparseCount >= MAX_SPARSE_VOXELS) {
            return false;
        }
        cell.bits[wordIdx] |= mask;
        cell.count++;
        m_sparseCount++;
        return true;
    }

    auto it = m_cells.find(cellCoord);
    if (it == m_cells.end()) return false;
    if ((it->second.bits[wordIdx] & mask) == 0ull) return false;
    it->second.bits[wordIdx] &= ~mask;
    it->second.count--;
    m_sparseCount--;
    if (it->second.count == 0) {
        m_cells.erase(it);
    }
    return true;
}

void VoxelSelection::recomputeSparseBounds() {
    if (m_sparseCount == 0 || m_cells.empty()) {
        clear();
        return;
    }

    glm::ivec3 lo(std::numeric_limits<int>::max());
    glm::ivec3 hi(std::numeric_limits<int>::min());
    forEachVoxel([&](const glm::ivec3& p) {
        lo = glm::min(lo, p);
        hi = glm::max(hi, p);
    });
    m_min  = lo;
    m_max  = hi;
    m_mode = SelectionMode::Sparse;
}

bool VoxelSelection::applyBox(const glm::ivec3& a, const glm::ivec3& b, SelectionCombineMode combine) {
    const glm::ivec3 lo = glm::min(a, b);
    const glm::ivec3 hi = glm::max(a, b);

    if (combine == SelectionCombineMode::Replace || m_mode == SelectionMode::Empty) {
        if (combine == SelectionCombineMode::Subtract) {
            return true;
        }
        setBox(lo, hi);
        return true;
    }

    const uint64_t boxVol = static_cast<uint64_t>(hi.x - lo.x + 1)
                          * static_cast<uint64_t>(hi.y - lo.y + 1)
                          * static_cast<uint64_t>(hi.z - lo.z + 1);
    if (boxVol > MAX_SPARSE_VOXELS) {
        return false;
    }
    if (!convertBoxToSparse()) {
        return false;
    }

    const bool add = (combine == SelectionCombineMode::Union);
    for (int y = lo.y; y <= hi.y; ++y) {
        for (int z = lo.z; z <= hi.z; ++z) {
            for (int x = lo.x; x <= hi.x; ++x) {
                setSparseBit({ x, y, z }, add);
            }
        }
    }
    recomputeSparseBounds();
    return true;
}

bool VoxelSelection::applyVoxelList(const std::vector<glm::ivec3>& voxels, SelectionCombineMode combine) {
    if (voxels.empty()) {
        if (combine == SelectionCombineMode::Replace) {
            clear();
        }
        return true;
    }

    if (combine == SelectionCombineMode::Replace) {
        clear();
        m_mode = SelectionMode::Sparse;
    } else if (m_mode == SelectionMode::Empty) {
        if (combine == SelectionCombineMode::Subtract) return true;
        m_mode = SelectionMode::Sparse;
    } else if (!convertBoxToSparse()) {
        return false;
    }

    const bool add = (combine != SelectionCombineMode::Subtract);
    for (const glm::ivec3& p : voxels) {
        setSparseBit(p, add);
    }
    recomputeSparseBounds();
    return true;
}

bool VoxelSelection::contains(const glm::ivec3& pos) const noexcept {
    if (m_mode == SelectionMode::Empty) return false;
    if (pos.x < m_min.x || pos.x > m_max.x ||
        pos.y < m_min.y || pos.y > m_max.y ||
        pos.z < m_min.z || pos.z > m_max.z) {
        return false;
    }
    if (m_mode == SelectionMode::Box) {
        return true;
    }
    const auto it = m_cells.find(worldToCell(pos));
    if (it == m_cells.end()) return false;
    const int      idx     = localBitIndex(pos);
    const size_t   wordIdx = static_cast<size_t>(idx >> 6);
    const uint64_t mask    = 1ull << (idx & 63);
    return (it->second.bits[wordIdx] & mask) != 0ull;
}

void VoxelSelection::translate(const glm::ivec3& delta) {
    if (m_mode == SelectionMode::Empty || delta == glm::ivec3(0)) return;
    if (m_mode == SelectionMode::Box) {
        m_min += delta;
        m_max += delta;
        return;
    }

    std::vector<glm::ivec3> moved;
    moved.reserve(static_cast<size_t>(m_sparseCount));
    forEachVoxel([&](const glm::ivec3& p) {
        moved.push_back(p + delta);
    });
    applyVoxelList(moved, SelectionCombineMode::Replace);
}

bool VoxelSelection::resizeBoxFace(FaceDir face, int delta) noexcept {
    if (m_mode != SelectionMode::Box || delta == 0) return false;
    switch (face) {
        case FaceDir::PosX: m_max.x = std::max(m_min.x, m_max.x + delta); return true;
        case FaceDir::NegX: m_min.x = std::min(m_max.x, m_min.x - delta); return true;
        case FaceDir::PosY: m_max.y = std::max(m_min.y, m_max.y + delta); return true;
        case FaceDir::NegY: m_min.y = std::min(m_max.y, m_min.y - delta); return true;
        case FaceDir::PosZ: m_max.z = std::max(m_min.z, m_max.z + delta); return true;
        case FaceDir::NegZ: m_min.z = std::min(m_max.z, m_min.z - delta); return true;
    }
    return false;
}

void VoxelSelection::expandBox(int delta) noexcept {
    if (m_mode != SelectionMode::Box || delta == 0) return;
    if (delta > 0) {
        m_min -= glm::ivec3(delta);
        m_max += glm::ivec3(delta);
    } else {
        const int shrink = -delta;
        for (int axis = 0; axis < 3; ++axis) {
            const int mid   = (m_min[axis] + m_max[axis]) / 2;
            const int newLo = m_min[axis] + shrink;
            const int newHi = m_max[axis] - shrink;
            if (newLo <= newHi) {
                m_min[axis] = newLo;
                m_max[axis] = newHi;
            } else {
                m_min[axis] = mid;
                m_max[axis] = mid;
            }
        }
    }
}

void VoxelSelection::appendPreviewLines(DebugLineBatch& outLines, bool isActiveTool) const {
    if (empty()) return;

    constexpr float eps = 0.015f;
    const glm::vec3 lo  = glm::vec3(m_min) - glm::vec3(eps);
    const glm::vec3 hi  = glm::vec3(m_max + glm::ivec3(1)) + glm::vec3(eps);

    if (m_mode == SelectionMode::Box) {
        const glm::vec4 mainCol = isActiveTool
            ? glm::vec4{ 0.22f, 0.88f, 1.00f, 0.98f }
            : glm::vec4{ 0.22f, 0.82f, 0.98f, 0.65f };
        const glm::vec4 gridCol = isActiveTool
            ? glm::vec4{ 0.22f, 0.86f, 1.00f, 0.30f }
            : glm::vec4{ 0.22f, 0.82f, 0.98f, 0.16f };

        outLines.addBox(lo, hi, mainCol);

        // Adaptive face grid lines (keeps line count sleek regardless of box dimensions)
        const glm::ivec3 s      = size();
        const int        maxDim = std::max({ s.x, s.y, s.z });
        int              step   = 1;
        if (maxDim > 96)      step = 16;
        else if (maxDim > 48) step = 8;
        else if (maxDim > 24) step = 4;
        else if (maxDim > 12) step = 2;

        // Vertical lines along X on NegZ and PosZ faces, and along Z on NegX and PosX faces
        for (int x = m_min.x + step; x <= m_max.x; x += step) {
            const float fx = static_cast<float>(x);
            outLines.addLine({ fx, lo.y, lo.z }, { fx, hi.y, lo.z }, gridCol);
            outLines.addLine({ fx, lo.y, hi.z }, { fx, hi.y, hi.z }, gridCol);
            outLines.addLine({ fx, lo.y, lo.z }, { fx, lo.y, hi.z }, gridCol);
            outLines.addLine({ fx, hi.y, lo.z }, { fx, hi.y, hi.z }, gridCol);
        }
        for (int z = m_min.z + step; z <= m_max.z; z += step) {
            const float fz = static_cast<float>(z);
            outLines.addLine({ lo.x, lo.y, fz }, { lo.x, hi.y, fz }, gridCol);
            outLines.addLine({ hi.x, lo.y, fz }, { hi.x, hi.y, fz }, gridCol);
            outLines.addLine({ lo.x, lo.y, fz }, { hi.x, lo.y, fz }, gridCol);
            outLines.addLine({ lo.x, hi.y, fz }, { hi.x, hi.y, fz }, gridCol);
        }
        for (int y = m_min.y + step; y <= m_max.y; y += step) {
            const float fy = static_cast<float>(y);
            outLines.addLine({ lo.x, fy, lo.z }, { hi.x, fy, lo.z }, gridCol);
            outLines.addLine({ lo.x, fy, hi.z }, { hi.x, fy, hi.z }, gridCol);
            outLines.addLine({ lo.x, fy, lo.z }, { lo.x, fy, hi.z }, gridCol);
            outLines.addLine({ hi.x, fy, lo.z }, { hi.x, fy, hi.z }, gridCol);
        }
        return;
    }

    // Sparse selection preview: crisp magenta/violet outer AABB + exposed voxel silhouette edges (budget-capped)
    const glm::vec4 boxCol = isActiveTool
        ? glm::vec4{ 0.78f, 0.45f, 1.00f, 0.75f }
        : glm::vec4{ 0.78f, 0.45f, 1.00f, 0.40f };
    const glm::vec4 edgeCol = isActiveTool
        ? glm::vec4{ 0.88f, 0.56f, 1.00f, 0.92f }
        : glm::vec4{ 0.84f, 0.52f, 1.00f, 0.55f };

    outLines.addBox(lo, hi, boxCol);

    // Emit exposed face contours for sparse voxels while respecting debug-line vertex budget
    constexpr size_t kMaxSparseSegments = 18000u;
    size_t           emittedSegments    = 0u;
    const uint64_t   stride             = (m_sparseCount > 8000ull)
        ? std::max<uint64_t>(1ull, m_sparseCount / 4000ull)
        : 1ull;
    uint64_t         seen               = 0ull;

    forEachVoxel([&](const glm::ivec3& p) {
        if (emittedSegments >= kMaxSparseSegments) return;
        const bool sampleThis = ((seen++ % stride) == 0ull);
        if (!sampleThis) return;

        const bool nPx = contains({ p.x + 1, p.y, p.z });
        const bool nNx = contains({ p.x - 1, p.y, p.z });
        const bool nPy = contains({ p.x, p.y + 1, p.z });
        const bool nNy = contains({ p.x, p.y - 1, p.z });
        const bool nPz = contains({ p.x, p.y, p.z + 1 });
        const bool nNz = contains({ p.x, p.y, p.z - 1 });
        if (nPx && nNx && nPy && nNy && nPz && nNz) return; // Interior voxel

        const float x0 = static_cast<float>(p.x) - 0.008f;
        const float y0 = static_cast<float>(p.y) - 0.008f;
        const float z0 = static_cast<float>(p.z) - 0.008f;
        const float x1 = static_cast<float>(p.x + 1) + 0.008f;
        const float y1 = static_cast<float>(p.y + 1) + 0.008f;
        const float z1 = static_cast<float>(p.z + 1) + 0.008f;

        auto emitQuadOutline = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const glm::vec3& d) {
            outLines.addLine(a, b, edgeCol);
            outLines.addLine(b, c, edgeCol);
            outLines.addLine(c, d, edgeCol);
            outLines.addLine(d, a, edgeCol);
            emittedSegments += 4u;
        };

        if (!nPy) emitQuadOutline({ x0, y1, z0 }, { x1, y1, z0 }, { x1, y1, z1 }, { x0, y1, z1 });
        if (!nNy) emitQuadOutline({ x0, y0, z0 }, { x1, y0, z0 }, { x1, y0, z1 }, { x0, y0, z1 });
        if (!nPx) emitQuadOutline({ x1, y0, z0 }, { x1, y1, z0 }, { x1, y1, z1 }, { x1, y0, z1 });
        if (!nNx) emitQuadOutline({ x0, y0, z0 }, { x0, y1, z0 }, { x0, y1, z1 }, { x0, y0, z1 });
        if (!nPz) emitQuadOutline({ x0, y0, z1 }, { x1, y0, z1 }, { x1, y1, z1 }, { x0, y1, z1 });
        if (!nNz) emitQuadOutline({ x0, y0, z0 }, { x1, y0, z0 }, { x1, y1, z0 }, { x0, y1, z0 });
    });
}

} // namespace voxel
