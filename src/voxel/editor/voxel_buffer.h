#pragma once

#include "assets/block_registry.h"
#include "core/types.h"
#include "voxel/edit_history.h"
#include "voxel/editor/block_mask.h"
#include "voxel/editor/voxel_selection.h"
#include "voxel/world.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace voxel {

class SymmetryState;

// Vertex payload for Vulkan Pass 4.2 Holographic Ghost Voxel Preview (strictly Vulkan-agnostic layout).
struct GhostVoxelVertex {
    glm::vec3 pos{};
    glm::vec3 normal{};
    glm::vec2 uv{};
    uint32_t  texLayer = 0u;
    uint32_t  flags    = 0u; // bit0 = alphaTest, bit1 = emissive
};
static_assert(sizeof(GhostVoxelVertex) == 40);

struct GhostVoxelMesh {
    std::vector<GhostVoxelVertex> vertices; // Triangle list (3 vertices per triangle)
    uint64_t                      sourceRevision = 0;

    bool empty() const noexcept { return vertices.empty(); }
};

// Compact 3D voxel clipboard / blueprint / preview buffer (strictly Vulkan & GLFW agnostic).
// Stores local [0..size) voxel IDs plus a per-voxel presence mask so sparse selections
// (e.g. Magic Select spheres/trees) preserve exact shape without overwriting bounding-box corners.
class VoxelBuffer {
public:
    static constexpr uint64_t MAX_VOLUME_VOXELS = 512'000ull;

    VoxelBuffer() = default;

    bool       empty() const noexcept { return m_nonEmptyCount == 0u || m_size.x <= 0 || m_size.y <= 0 || m_size.z <= 0; }
    glm::ivec3 size() const noexcept { return m_size; }
    uint32_t   presentCount() const noexcept { return m_presentCount; }
    uint32_t   nonAirCount() const noexcept { return m_nonEmptyCount; }
    uint64_t   revision() const noexcept { return m_revision; }

    void clear() noexcept;
    bool allocate(const glm::ivec3& dimensions);

    bool    inBounds(const glm::ivec3& localPos) const noexcept;
    bool    isPresent(const glm::ivec3& localPos) const noexcept;
    BlockId getVoxel(const glm::ivec3& localPos) const noexcept;
    void    setVoxel(const glm::ivec3& localPos, BlockId id, bool present = true) noexcept;

    // Captures voxels from `world` matching `selection` into local [0..size) coordinates.
    bool captureFromWorld(const World&          world,
                          const VoxelSelection& selection,
                          const BlockRegistry&  registry,
                          bool                  ignoreAir = false);

    // Tightens bounding box around present non-Air voxels (useful before saving blueprints).
    void cropToNonAir();

    // Lossless 90-degree clockwise rotations around +Y (optionally rotating BlockStates via registry).
    void rotateY90(int quarterTurnsCW = 1, const BlockRegistry* optRegistry = nullptr);

    // Mirrors along axis (0 = X, 1 = Y, 2 = Z), optionally mirroring BlockStates via registry.
    void flipAxis(int axis, const BlockRegistry* optRegistry = nullptr);

    // Stamps the buffer (optionally stacked `stackCount` times by `stackStep`) atomically into World + EditHistory.
    uint32_t commitToWorld(World&                world,
                           const glm::ivec3&     origin,
                           bool                  ignoreAir,
                           const BlockMask*      mask,
                           const BlockRegistry&  registry,
                           EditHistory&          history,
                           const std::string&    txLabel      = "Paste",
                           int                   stackCount   = 1,
                           const glm::ivec3&     stackStep    = { 0, 0, 0 },
                           const VoxelSelection* optSelection = nullptr,
                           const SymmetryState*  optSymmetry  = nullptr) const;

    // Builds an exposed-face culled local-space triangle mesh for Pass 4.2 Ghost Preview.
    GhostVoxelMesh buildGhostMesh(const BlockRegistry& registry, uint32_t maxQuads = 21845u) const;

    const std::vector<BlockId>& rawVoxels() const noexcept { return m_voxels; }
    const std::vector<uint8_t>& rawPresent() const noexcept { return m_present; }

private:
    size_t flatIndex(int x, int y, int z) const noexcept {
        return static_cast<size_t>((y * m_size.z + z) * m_size.x + x);
    }
    void recountStats() noexcept;

    glm::ivec3           m_size{ 0, 0, 0 };
    std::vector<BlockId> m_voxels;
    std::vector<uint8_t> m_present;
    uint32_t             m_presentCount  = 0;
    uint32_t             m_nonEmptyCount = 0;
    uint64_t             m_revision      = 1;
};

} // namespace voxel
