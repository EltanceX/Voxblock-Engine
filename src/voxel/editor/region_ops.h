#pragma once

#include "assets/block_registry.h"
#include "voxel/edit_history.h"
#include "voxel/editor/block_mask.h"
#include "voxel/editor/block_palette.h"
#include "voxel/editor/voxel_selection.h"
#include "voxel/world.h"

#include <cstdint>
#include <string>

namespace voxel {

enum class RegionOpKind : uint8_t {
    Fill = 0,
    Replace,
    Delete,
    Walls,
    Outline,
    Hollow,
    Overlay,
    Smooth
};

struct RegionOpParams {
    BlockId replaceSourceBlock = Block::Stone;
    bool    replaceUseMaskOnly = false; // If true and Global Mask active, replace anything matching Global Mask
    int     thickness          = 1;     // 1..6 (Walls, Outline, Hollow)
    int     overlayDepth       = 1;     // 1..5 (Overlay layers placed atop exposed solid)
    int     smoothIterations   = 2;     // 1..5 (3D Gaussian smooth passes)
};

struct RegionOpResult {
    bool        ok             = false;
    uint32_t    modifiedVoxels = 0;
    std::string message;
};

class RegionOps {
public:
    static constexpr uint64_t MAX_REGION_OP_VOXELS = 500'000ull;

    static const char* opName(RegionOpKind kind) noexcept;

    // Executes a single atomic selection operation via World::applyBlockEditsBatch() + EditHistory.
    static RegionOpResult execute(RegionOpKind          kind,
                                  const RegionOpParams& params,
                                  const VoxelSelection& selection,
                                  BlockId               activeHotbarBlock,
                                  const BlockMask&      mask,
                                  const BlockPalette&   palette,
                                  const BlockRegistry&  registry,
                                  World&                world,
                                  EditHistory&          history);
};

} // namespace voxel
