#pragma once

#include "core/debug_lines.h"
#include "core/types.h"

#include <glm/vec3.hpp>

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace voxel {

enum class SelectionMode : uint8_t {
    Empty = 0,
    Box,    // O(1) inclusive AABB [m_min, m_max]
    Sparse  // Chunked 16x16x16 bitset (512B per active cell) for Magic Select & Boolean ops
};

enum class SelectionCombineMode : uint8_t {
    Replace = 0,
    Union,
    Subtract
};

// General-purpose 3D voxel selection (strictly Vulkan & GLFW agnostic).
// Uses an O(1) AABB fast path for Box Select and automatically promotes to a compact
// 16x16x16 chunked bitset for arbitrary Magic Select and Boolean Union/Subtract regions.
class VoxelSelection {
public:
    static constexpr int      CELL_SIZE         = 16;
    static constexpr uint64_t MAX_SPARSE_VOXELS = 500'000ull;

    struct SelectionCell16 {
        std::array<uint64_t, 64> bits{};  // 4096 bits = 16x16x16 voxels
        uint16_t                 count = 0;
    };

    VoxelSelection() = default;

    bool          empty() const noexcept { return m_mode == SelectionMode::Empty || voxelCount() == 0ull; }
    SelectionMode mode() const noexcept { return m_mode; }
    bool          isBox() const noexcept { return m_mode == SelectionMode::Box; }
    bool          isSparse() const noexcept { return m_mode == SelectionMode::Sparse; }

    glm::ivec3 minPos() const noexcept { return m_min; }
    glm::ivec3 maxPos() const noexcept { return m_max; }
    glm::ivec3 size() const noexcept;
    glm::vec3  centerWorld() const noexcept;
    uint64_t   voxelCount() const noexcept;

    void clear() noexcept;

    // Directly sets an inclusive AABB selection [a, b]
    void setBox(const glm::ivec3& a, const glm::ivec3& b) noexcept;

    // Combines an inclusive AABB [a, b] using Replace / Union / Subtract
    bool applyBox(const glm::ivec3& a, const glm::ivec3& b, SelectionCombineMode combine);

    // Combines an arbitrary list of voxel coordinates (used by Magic Select flood fill)
    bool applyVoxelList(const std::vector<glm::ivec3>& voxels, SelectionCombineMode combine);

    bool contains(const glm::ivec3& pos) const noexcept;

    // Transforms
    void translate(const glm::ivec3& delta);
    bool resizeBoxFace(FaceDir face, int delta) noexcept;
    void expandBox(int delta) noexcept;

    // Emits crisp 3D wireframe bounds + adaptive grid (Box) or outer boundary highlights (Sparse)
    void appendPreviewLines(DebugLineBatch& outLines, bool isActiveTool = true) const;

    // Iterates every selected integer voxel coordinate (zero std::function overhead)
    template <typename Fn>
    void forEachVoxel(Fn&& fn) const {
        if (m_mode == SelectionMode::Empty) return;
        if (m_mode == SelectionMode::Box) {
            for (int y = m_min.y; y <= m_max.y; ++y) {
                for (int z = m_min.z; z <= m_max.z; ++z) {
                    for (int x = m_min.x; x <= m_max.x; ++x) {
                        fn(glm::ivec3{ x, y, z });
                    }
                }
            }
            return;
        }
        for (const auto& [cellCoord, cell] : m_cells) {
            if (cell.count == 0) continue;
            const int baseX = cellCoord.x * CELL_SIZE;
            const int baseY = cellCoord.y * CELL_SIZE;
            const int baseZ = cellCoord.z * CELL_SIZE;
            for (int w = 0; w < 64; ++w) {
                uint64_t word = cell.bits[static_cast<size_t>(w)];
                if (word == 0ull) continue;
                const int baseIdx = w * 64;
                for (int b = 0; b < 64; ++b) {
                    if ((word & (1ull << b)) == 0ull) continue;
                    const int idx = baseIdx + b;
                    const int lx  = idx & 15;
                    const int lz  = (idx >> 4) & 15;
                    const int ly  = (idx >> 8) & 15;
                    fn(glm::ivec3{ baseX + lx, baseY + ly, baseZ + lz });
                }
            }
        }
    }

private:
    static glm::ivec3 worldToCell(const glm::ivec3& pos) noexcept;
    static int        localBitIndex(const glm::ivec3& pos) noexcept;

    bool convertBoxToSparse();
    bool setSparseBit(const glm::ivec3& pos, bool value);
    void recomputeSparseBounds();

    SelectionMode m_mode = SelectionMode::Empty;
    glm::ivec3    m_min{ 0, 0, 0 };
    glm::ivec3    m_max{ 0, 0, 0 };
    uint64_t      m_sparseCount = 0;

    std::unordered_map<glm::ivec3, SelectionCell16, ChunkCoordHash> m_cells;
};

} // namespace voxel
