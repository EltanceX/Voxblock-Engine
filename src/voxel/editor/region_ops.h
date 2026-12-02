#pragma once

#include "assets/block_registry.h"
#include "voxel/edit_history.h"
#include "voxel/editor/block_mask.h"
#include "voxel/editor/block_palette.h"
#include "voxel/editor/symmetry.h"
#include "voxel/editor/voxel_selection.h"
#include "voxel/world.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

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
    bool    autoAsyncLargeOps  = true;  // Phase A4: offload selections >= ASYNC_THRESHOLD_VOXELS to ThreadPool
};

struct RegionOpResult {
    bool        ok             = false;
    bool        queuedAsync    = false;
    uint32_t    modifiedVoxels = 0;
    std::string message;
};

// Phase A4: Lock-free progress + result carrier for background large-selection RegionOps.
struct AsyncRegionOpJob {
    RegionOpKind                 kind = RegionOpKind::Fill;
    std::string                  label;
    uint64_t                     totalVoxels = 0;
    std::atomic<float>           progress{ 0.0f };
    std::atomic<bool>            cancelRequested{ false };
    std::atomic<bool>            finished{ false };

    // Written exclusively by the worker thread BEFORE `finished.store(true, release)`.
    // Read exclusively by the main thread AFTER `finished.load(acquire) == true`.
    bool                         cancelled = false;
    bool                         ok        = false;
    std::string                  errorMsg;
    std::vector<VoxelBlockEdit>  readyEdits;
};

class RegionOps {
public:
    static constexpr uint64_t MAX_REGION_OP_VOXELS   = 2'000'000ull;
    static constexpr uint64_t ASYNC_THRESHOLD_VOXELS = 100'000ull;

    static const char* opName(RegionOpKind kind) noexcept;

    // Executes a single atomic selection operation synchronously on the main thread.
    static RegionOpResult execute(RegionOpKind          kind,
                                  const RegionOpParams& params,
                                  const VoxelSelection& selection,
                                  BlockId               activeHotbarBlock,
                                  const BlockMask&      mask,
                                  const BlockPalette&   palette,
                                  const BlockRegistry&  registry,
                                  World&                world,
                                  EditHistory&          history,
                                  const SymmetryState*  optSymmetry = nullptr);

    // Phase A4: Snapshots affected CoW chunks on main thread and computes edits on PriorityThreadPool.
    static std::shared_ptr<AsyncRegionOpJob> startAsync(RegionOpKind          kind,
                                                        const RegionOpParams& params,
                                                        const VoxelSelection& selection,
                                                        BlockId               activeHotbarBlock,
                                                        const BlockMask&      mask,
                                                        const BlockPalette&   palette,
                                                        const BlockRegistry&  registry,
                                                        World&                world,
                                                        const SymmetryState*  optSymmetry = nullptr);

    // Phase A4: Commits a finished AsyncRegionOpJob atomically on the main thread into World + EditHistory.
    static RegionOpResult finishAsync(AsyncRegionOpJob& job,
                                      World&            world,
                                      EditHistory&      history);
};

} // namespace voxel
