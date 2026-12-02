#pragma once

#include "assets/block_registry.h"
#include "core/types.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace voxel {

class VoxelSelection;
class World;

enum class MaskBlockMode : uint8_t {
    Any = 0,
    AirOnly,
    SolidOnly,
    Whitelist,
    Blacklist
};

enum class MaskSurfaceFilter : uint8_t {
    Any = 0,
    SurfaceOnly,  // Exposed to at least one non-solid 6-neighbor
    InteriorOnly  // All 6-neighbors are solid
};

// Global Axiom-style voxel filter shared across all Edit-mode tools (strictly Vulkan/GLFW agnostic).
struct BlockMask {
    bool              enabled             = false;
    bool              invertAll           = false;
    MaskBlockMode     blockMode           = MaskBlockMode::Any;
    std::vector<BlockId> blockList;
    MaskSurfaceFilter surfaceFilter       = MaskSurfaceFilter::Any;

    bool              enableYRange        = false;
    int               minY                = -64;
    int               maxY                = 319;

    bool              enableSlopeRange    = false;
    float             minSlopeDeg         = 0.0f;   // 0 = flat floor, 90 = vertical cliff, 180 = ceiling
    float             maxSlopeDeg         = 45.0f;

    bool              enableNeighbor      = false;
    BlockId           requiredNeighbor    = Block::Air;
    bool              invertNeighbor      = false;

    bool              restrictToSelection = false;  // Hook for Phase A1 VoxelSelection

    static const char* blockModeName(MaskBlockMode mode) noexcept;
    static const char* surfaceFilterName(MaskSurfaceFilter filter) noexcept;
    static float       slopeDegFromNormal(const glm::vec3& normal) noexcept;

    bool isActive() const noexcept;
    void reset() noexcept;

    bool containsBlock(BlockId id) const noexcept;
    bool addBlock(BlockId id);
    bool removeBlock(BlockId id) noexcept;
    void clearBlocks() noexcept { blockList.clear(); }

    // Evaluates whether a voxel at `pos` (currently holding `currentBlock`) passes all enabled rules.
    // `optSlopeDeg`: pass precomputed surface slope angle in degrees (0..180), or < 0 to auto-estimate if needed.
    // `optExposedSurface`: pass 0 (interior), 1 (exposed surface), or -1 to query 6-neighbors from `world` if needed.
    // `optSelection`: optional active VoxelSelection (checked when `restrictToSelection` is enabled).
    bool matches(const glm::ivec3&     pos,
                 BlockId               currentBlock,
                 float                 optSlopeDeg,
                 int                   optExposedSurface,
                 const BlockRegistry&  registry,
                 const World&          world,
                 const VoxelSelection* optSelection = nullptr) const;

    std::string summary(const BlockRegistry& registry) const;
};

} // namespace voxel
