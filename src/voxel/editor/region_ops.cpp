#include "voxel/editor/region_ops.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_map>
#include <vector>

namespace voxel {

namespace {

void getWorldYBounds(const World& world, int& outMinY, int& outMaxY) noexcept {
    if (world.isDemoMode()) {
        outMinY = 0;
        outMaxY = CHUNK_SIZE - 1;
    } else {
        const auto& p = world.generator().params();
        outMinY       = p.minChunkY * CHUNK_SIZE;
        outMaxY       = (p.maxChunkY + 1) * CHUNK_SIZE - 1;
    }
}

struct ChunkSnapshotView {
    std::unordered_map<ChunkCoord, std::shared_ptr<const ChunkVoxelData>, ChunkCoordHash> chunks;
    int minWorldY = 0;
    int maxWorldY = 319;

    BlockId getBlock(const glm::ivec3& wp) const noexcept {
        if (wp.y < minWorldY || wp.y > maxWorldY) return Block::Air;
        const ChunkCoord cc = worldToChunkCoord(wp);
        auto             it = chunks.find(cc);
        if (it == chunks.end() || !it->second) return Block::Air;
        const glm::ivec3 l = worldToLocalCoord(wp);
        return it->second->get(l.x, l.y, l.z);
    }
};

template <typename GetBlockFn>
bool maskMatchesGeneric(const BlockMask&      mask,
                        const glm::ivec3&     pos,
                        BlockId               currentBlock,
                        float                 optSlopeDeg,
                        int                   optExposedSurface,
                        const BlockRegistry&  registry,
                        const GetBlockFn&     getBlock,
                        const VoxelSelection* optSelection) {
    if (!mask.enabled) return true;

    bool pass = true;

    if (mask.restrictToSelection && optSelection && !optSelection->empty()) {
        if (!optSelection->contains(pos)) pass = false;
    }

    if (pass) {
        switch (mask.blockMode) {
            case MaskBlockMode::Any:
                break;
            case MaskBlockMode::AirOnly:
                pass = (currentBlock == Block::Air);
                break;
            case MaskBlockMode::SolidOnly:
                pass = (currentBlock != Block::Air && registry.get(currentBlock).isSolid);
                break;
            case MaskBlockMode::Whitelist:
                pass = mask.containsBlock(currentBlock);
                break;
            case MaskBlockMode::Blacklist:
                pass = !mask.containsBlock(currentBlock);
                break;
        }
    }

    if (pass && mask.enableYRange) {
        pass = (pos.y >= mask.minY && pos.y <= mask.maxY);
    }

    if (pass && mask.surfaceFilter != MaskSurfaceFilter::Any) {
        bool exposed = false;
        if (optExposedSurface >= 0) {
            exposed = (optExposedSurface != 0);
        } else {
            static constexpr int kDirs[6][3] = {
                { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }
            };
            for (const auto& d : kDirs) {
                const BlockId nb = getBlock({ pos.x + d[0], pos.y + d[1], pos.z + d[2] });
                if (!registry.get(nb).isSolid) {
                    exposed = true;
                    break;
                }
            }
        }
        pass = (mask.surfaceFilter == MaskSurfaceFilter::SurfaceOnly) ? exposed : !exposed;
    }

    if (pass && mask.enableSlopeRange) {
        float slope = optSlopeDeg;
        if (slope < 0.0f) {
            glm::vec3 grad{ 0.0f };
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0 && dz == 0) continue;
                        const BlockId nb = getBlock({ pos.x + dx, pos.y + dy, pos.z + dz });
                        if (registry.get(nb).isSolid) {
                            grad -= glm::vec3(static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz));
                        }
                    }
                }
            }
            slope = (glm::dot(grad, grad) > 1e-4f) ? BlockMask::slopeDegFromNormal(glm::normalize(grad)) : 0.0f;
        }
        pass = (slope >= mask.minSlopeDeg && slope <= mask.maxSlopeDeg);
    }

    if (pass && mask.enableNeighbor) {
        static constexpr int kDirs[6][3] = {
            { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }
        };
        bool hasReq = false;
        for (const auto& d : kDirs) {
            if (getBlock({ pos.x + d[0], pos.y + d[1], pos.z + d[2] }) == mask.requiredNeighbor) {
                hasReq = true;
                break;
            }
        }
        pass = mask.invertNeighbor ? !hasReq : hasReq;
    }

    return mask.invertAll ? !pass : pass;
}

bool isBoundaryXZ(const VoxelSelection& sel, const glm::ivec3& p, int thickness) noexcept {
    if (sel.isBox()) {
        const glm::ivec3 lo = sel.minPos();
        const glm::ivec3 hi = sel.maxPos();
        return (p.x < lo.x + thickness) || (p.x > hi.x - thickness) ||
               (p.z < lo.z + thickness) || (p.z > hi.z - thickness);
    }
    for (int d = 1; d <= thickness; ++d) {
        if (!sel.contains({ p.x + d, p.y, p.z }) || !sel.contains({ p.x - d, p.y, p.z }) ||
            !sel.contains({ p.x, p.y, p.z + d }) || !sel.contains({ p.x, p.y, p.z - d })) {
            return true;
        }
    }
    return false;
}

bool isBoundary3D(const VoxelSelection& sel, const glm::ivec3& p, int thickness) noexcept {
    if (sel.isBox()) {
        const glm::ivec3 lo = sel.minPos();
        const glm::ivec3 hi = sel.maxPos();
        return (p.x < lo.x + thickness) || (p.x > hi.x - thickness) ||
               (p.y < lo.y + thickness) || (p.y > hi.y - thickness) ||
               (p.z < lo.z + thickness) || (p.z > hi.z - thickness);
    }
    for (int d = 1; d <= thickness; ++d) {
        if (!sel.contains({ p.x + d, p.y, p.z }) || !sel.contains({ p.x - d, p.y, p.z }) ||
            !sel.contains({ p.x, p.y + d, p.z }) || !sel.contains({ p.x, p.y - d, p.z }) ||
            !sel.contains({ p.x, p.y, p.z + d }) || !sel.contains({ p.x, p.y, p.z - d })) {
            return true;
        }
    }
    return false;
}

template <typename GetBlockFn>
bool isSolidAt(const glm::ivec3& p, const BlockRegistry& registry, const GetBlockFn& getBlock) {
    const BlockId id = getBlock(p);
    return id != Block::Air && registry.get(id).isSolid;
}

template <typename GetBlockFn>
bool isDeepInteriorSolidGeneric(const glm::ivec3&    p,
                                int                  shellThickness,
                                const BlockRegistry& registry,
                                const GetBlockFn&    getBlock) {
    if (!isSolidAt(p, registry, getBlock)) return false;
    for (int d = 1; d <= shellThickness; ++d) {
        if (!isSolidAt({ p.x + d, p.y, p.z }, registry, getBlock) ||
            !isSolidAt({ p.x - d, p.y, p.z }, registry, getBlock) ||
            !isSolidAt({ p.x, p.y + d, p.z }, registry, getBlock) ||
            !isSolidAt({ p.x, p.y - d, p.z }, registry, getBlock) ||
            !isSolidAt({ p.x, p.y, p.z + d }, registry, getBlock) ||
            !isSolidAt({ p.x, p.y, p.z - d }, registry, getBlock)) {
            return false;
        }
    }
    return true;
}

BlockId majoritySolidNeighbor(const std::vector<BlockId>& blockGrid,
                              const std::vector<uint8_t>& solidGrid,
                              int                         dimX,
                              int                         dimY,
                              int                         dimZ,
                              int                         gx,
                              int                         gy,
                              int                         gz,
                              BlockId                     fallback) noexcept {
    static constexpr int kDirs[6][3] = {
        { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }
    };
    BlockId cands[6]{};
    int     counts[6]{};
    int     num = 0;

    for (const auto& d : kDirs) {
        const int nx = gx + d[0];
        const int ny = gy + d[1];
        const int nz = gz + d[2];
        if (nx < 0 || ny < 0 || nz < 0 || nx >= dimX || ny >= dimY || nz >= dimZ) continue;
        const size_t idx = static_cast<size_t>((ny * dimZ + nz) * dimX + nx);
        if (!solidGrid[idx]) continue;
        const BlockId id = blockGrid[idx];
        int found = -1;
        for (int k = 0; k < num; ++k) {
            if (cands[k] == id) {
                found = k;
                break;
            }
        }
        if (found >= 0) {
            counts[found]++;
        } else if (num < 6) {
            cands[num]  = id;
            counts[num] = 1;
            num++;
        }
    }
    if (num == 0) return fallback;
    int best = 0;
    for (int k = 1; k < num; ++k) {
        if (counts[k] > counts[best]) best = k;
    }
    return cands[best];
}

// Unified sync/async compute kernel shared identically by RegionOps::execute() and RegionOps::startAsync().
template <typename GetBlockFn>
bool computeRegionOpEdits(RegionOpKind                 kind,
                          const RegionOpParams&        params,
                          const VoxelSelection&        selection,
                          BlockId                      activeHotbarBlock,
                          const BlockMask&             mask,
                          const BlockPalette&          palette,
                          const BlockRegistry&         registry,
                          int                          minWorldY,
                          int                          maxWorldY,
                          const GetBlockFn&            getBlock,
                          std::vector<VoxelBlockEdit>& outEdits,
                          std::string&                 outError,
                          std::atomic<float>*          optProgress,
                          const std::atomic<bool>*     optCancel) {
    const uint64_t count = selection.voxelCount();
    const BlockId fallbackMat = (activeHotbarBlock != Block::Air && activeHotbarBlock < registry.count() &&
                                 registry.get(activeHotbarBlock).renderLayer != BlockRenderLayer::None)
        ? activeHotbarBlock
        : Block::Stone;
    const int thickness = std::clamp(params.thickness, 1, 6);
    const int depth     = std::clamp(params.overlayDepth, 1, 5);

    outEdits.clear();
    outEdits.reserve(static_cast<size_t>(std::min<uint64_t>(count, 131072ull)));

    auto inWorldY = [&](int y) noexcept { return y >= minWorldY && y <= maxWorldY; };
    uint64_t processed = 0;
    bool     cancelled = false;
    auto tickProgress = [&]() noexcept -> bool {
        ++processed;
        if ((processed & 4095ull) == 0ull) {
            if (optCancel && optCancel->load(std::memory_order_relaxed)) {
                cancelled = true;
                return false;
            }
            if (optProgress && count > 0) {
                const float pct = std::min(0.95f, static_cast<float>(processed) / static_cast<float>(count));
                optProgress->store(pct, std::memory_order_relaxed);
            }
        }
        return !cancelled;
    };

    switch (kind) {
        case RegionOpKind::Fill: {
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (cancelled || !tickProgress() || !inWorldY(p.y)) return;
                const BlockId cur = getBlock(p);
                if (!maskMatchesGeneric(mask, p, cur, -1.0f, -1, registry, getBlock, &selection)) return;
                const BlockId mat = palette.sample(p, 0.0f, activeHotbarBlock, fallbackMat, registry);
                if (cur != mat) {
                    outEdits.push_back(VoxelBlockEdit{ p, mat });
                }
            });
            break;
        }

        case RegionOpKind::Replace: {
            const bool useMaskOnly = params.replaceUseMaskOnly && mask.isActive();
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (cancelled || !tickProgress() || !inWorldY(p.y)) return;
                const BlockId cur = getBlock(p);
                if (!useMaskOnly && cur != params.replaceSourceBlock) return;
                if (!maskMatchesGeneric(mask, p, cur, -1.0f, -1, registry, getBlock, &selection)) return;
                const BlockId mat = palette.sample(p, 0.0f, activeHotbarBlock, fallbackMat, registry);
                if (cur != mat) {
                    outEdits.push_back(VoxelBlockEdit{ p, mat });
                }
            });
            break;
        }

        case RegionOpKind::Delete: {
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (cancelled || !tickProgress() || !inWorldY(p.y)) return;
                const BlockId cur = getBlock(p);
                if (cur == Block::Air) return;
                if (!maskMatchesGeneric(mask, p, cur, -1.0f, -1, registry, getBlock, &selection)) return;
                outEdits.push_back(VoxelBlockEdit{ p, Block::Air });
            });
            break;
        }

        case RegionOpKind::Walls: {
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (cancelled || !tickProgress() || !inWorldY(p.y)) return;
                if (!isBoundaryXZ(selection, p, thickness)) return;
                const BlockId cur = getBlock(p);
                if (!maskMatchesGeneric(mask, p, cur, 90.0f, -1, registry, getBlock, &selection)) return;
                const BlockId mat = palette.sample(p, 90.0f, activeHotbarBlock, fallbackMat, registry);
                if (cur != mat) {
                    outEdits.push_back(VoxelBlockEdit{ p, mat });
                }
            });
            break;
        }

        case RegionOpKind::Outline: {
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (cancelled || !tickProgress() || !inWorldY(p.y)) return;
                if (!isBoundary3D(selection, p, thickness)) return;
                const BlockId cur   = getBlock(p);
                const float   slope = (p.y == selection.maxPos().y) ? 0.0f : 90.0f;
                if (!maskMatchesGeneric(mask, p, cur, slope, -1, registry, getBlock, &selection)) return;
                const BlockId mat = palette.sample(p, slope, activeHotbarBlock, fallbackMat, registry);
                if (cur != mat) {
                    outEdits.push_back(VoxelBlockEdit{ p, mat });
                }
            });
            break;
        }

        case RegionOpKind::Hollow: {
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (cancelled || !tickProgress() || !inWorldY(p.y)) return;
                const BlockId cur = getBlock(p);
                if (cur == Block::Air) return;
                if (!isDeepInteriorSolidGeneric(p, thickness, registry, getBlock)) return;
                if (!maskMatchesGeneric(mask, p, cur, -1.0f, 0, registry, getBlock, &selection)) return;
                outEdits.push_back(VoxelBlockEdit{ p, Block::Air });
            });
            break;
        }

        case RegionOpKind::Overlay: {
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (cancelled || !tickProgress() || !inWorldY(p.y)) return;
                if (!isSolidAt(p, registry, getBlock)) return;
                if (isSolidAt({ p.x, p.y + 1, p.z }, registry, getBlock)) return;

                for (int d = 1; d <= depth; ++d) {
                    const glm::ivec3 dst{ p.x, p.y + d, p.z };
                    if (!inWorldY(dst.y)) break;
                    const BlockId cur = getBlock(dst);
                    if (cur != Block::Air && registry.get(cur).isSolid) break;
                    if (!maskMatchesGeneric(mask, dst, cur, 0.0f, 1, registry, getBlock, &selection)) continue;
                    const BlockId mat = palette.sample(dst, 0.0f, activeHotbarBlock, fallbackMat, registry);
                    if (cur != mat) {
                        outEdits.push_back(VoxelBlockEdit{ dst, mat });
                    }
                }
            });
            break;
        }

        case RegionOpKind::Smooth: {
            const glm::ivec3 lo     = selection.minPos();
            const glm::ivec3 hi     = selection.maxPos();
            const glm::ivec3 sz     = (hi - lo) + glm::ivec3(1);
            const uint64_t   boxVol = static_cast<uint64_t>(sz.x) * static_cast<uint64_t>(sz.y) * static_cast<uint64_t>(sz.z);
            if (boxVol > RegionOps::MAX_REGION_OP_VOXELS) {
                outError = "Selection bounding box too large for 3D Smooth";
                return false;
            }

            const int        dimX   = sz.x + 2;
            const int        dimY   = sz.y + 2;
            const int        dimZ   = sz.z + 2;
            const size_t     totalN = static_cast<size_t>(dimX) * dimY * dimZ;
            const glm::ivec3 origin = lo - glm::ivec3(1);

            std::vector<uint8_t> solidA(totalN, 0u);
            std::vector<uint8_t> solidB(totalN, 0u);
            std::vector<BlockId> blocksA(totalN, Block::Air);
            std::vector<BlockId> blocksB(totalN, Block::Air);

            auto gidx = [&](int gx, int gy, int gz) -> size_t {
                return static_cast<size_t>((gy * dimZ + gz) * dimX + gx);
            };

            for (int gy = 0; gy < dimY; ++gy) {
                const int wy = origin.y + gy;
                if (!inWorldY(wy)) continue;
                for (int gz = 0; gz < dimZ; ++gz) {
                    const int wz = origin.z + gz;
                    for (int gx = 0; gx < dimX; ++gx) {
                        const BlockId id = getBlock({ origin.x + gx, wy, wz });
                        const size_t  i  = gidx(gx, gy, gz);
                        blocksA[i]       = id;
                        solidA[i]        = (id != Block::Air && registry.get(id).isSolid) ? 1u : 0u;
                    }
                }
            }

            const int iters = std::clamp(params.smoothIterations, 1, 5);
            for (int iter = 0; iter < iters && !cancelled; ++iter) {
                solidB  = solidA;
                blocksB = blocksA;

                for (int gy = 1; gy < dimY - 1 && !cancelled; ++gy) {
                    if (optCancel && optCancel->load(std::memory_order_relaxed)) {
                        cancelled = true;
                        break;
                    }
                    const int wy = origin.y + gy;
                    if (!inWorldY(wy)) continue;
                    for (int gz = 1; gz < dimZ - 1; ++gz) {
                        const int wz = origin.z + gz;
                        for (int gx = 1; gx < dimX - 1; ++gx) {
                            const int        wx = origin.x + gx;
                            const glm::ivec3 wp{ wx, wy, wz };
                            if (!selection.contains(wp)) continue;

                            int weightedSolid = 0;
                            for (int ky = -1; ky <= 1; ++ky) {
                                for (int kz = -1; kz <= 1; ++kz) {
                                    for (int kx = -1; kx <= 1; ++kx) {
                                        if (!solidA[gidx(gx + kx, gy + ky, gz + kz)]) continue;
                                        const int m = std::abs(kx) + std::abs(ky) + std::abs(kz);
                                        weightedSolid += (m <= 1) ? 4 : (m == 2 ? 2 : 1);
                                    }
                                }
                            }
                            if (weightedSolid == 0 || weightedSolid == 60) continue;

                            const size_t i = gidx(gx, gy, gz);
                            if (solidA[i] == 0u && weightedSolid >= 34) {
                                solidB[i]  = 1u;
                                blocksB[i] = majoritySolidNeighbor(blocksA, solidA, dimX, dimY, dimZ, gx, gy, gz, fallbackMat);
                            } else if (solidA[i] != 0u && weightedSolid <= 26) {
                                solidB[i]  = 0u;
                                blocksB[i] = Block::Air;
                            }
                        }
                    }
                    if (optProgress) {
                        const float p = (static_cast<float>(iter) + static_cast<float>(gy) / static_cast<float>(dimY)) /
                                        static_cast<float>(iters);
                        optProgress->store(std::min(0.92f, p * 0.90f), std::memory_order_relaxed);
                    }
                }

                solidA.swap(solidB);
                blocksA.swap(blocksB);
            }

            if (!cancelled) {
                for (int gy = 1; gy < dimY - 1; ++gy) {
                    const int wy = origin.y + gy;
                    if (!inWorldY(wy)) continue;
                    for (int gz = 1; gz < dimZ - 1; ++gz) {
                        const int wz = origin.z + gz;
                        for (int gx = 1; gx < dimX - 1; ++gx) {
                            const int        wx = origin.x + gx;
                            const glm::ivec3 wp{ wx, wy, wz };
                            if (!selection.contains(wp)) continue;
                            const BlockId cur    = getBlock(wp);
                            const BlockId target = blocksA[gidx(gx, gy, gz)];
                            if (cur == target) continue;
                            if (!maskMatchesGeneric(mask, wp, cur, -1.0f, -1, registry, getBlock, &selection)) continue;
                            outEdits.push_back(VoxelBlockEdit{ wp, target });
                        }
                    }
                }
            }
            break;
        }
    }

    if (cancelled) {
        outEdits.clear();
        return false;
    }
    return true;
}

} // namespace

const char* RegionOps::opName(RegionOpKind kind) noexcept {
    switch (kind) {
        case RegionOpKind::Fill:    return "Fill";
        case RegionOpKind::Replace: return "Replace";
        case RegionOpKind::Delete:  return "Delete";
        case RegionOpKind::Walls:   return "Walls";
        case RegionOpKind::Outline: return "Outline";
        case RegionOpKind::Hollow:  return "Hollow";
        case RegionOpKind::Overlay: return "Overlay";
        case RegionOpKind::Smooth:  return "Smooth";
    }
    return "Fill";
}

RegionOpResult RegionOps::execute(RegionOpKind          kind,
                                  const RegionOpParams& params,
                                  const VoxelSelection& selection,
                                  BlockId               activeHotbarBlock,
                                  const BlockMask&      mask,
                                  const BlockPalette&   palette,
                                  const BlockRegistry&  registry,
                                  World&                world,
                                  EditHistory&          history,
                                  const SymmetryState*  optSymmetry) {
    RegionOpResult res{};
    if (selection.empty()) {
        res.message = "No active selection";
        return res;
    }

    const uint64_t count = selection.voxelCount();
    if (count > MAX_REGION_OP_VOXELS) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Selection too large (%llu > %llu limit)",
                      static_cast<unsigned long long>(count),
                      static_cast<unsigned long long>(MAX_REGION_OP_VOXELS));
        res.message = buf;
        return res;
    }

    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    std::vector<VoxelBlockEdit> edits;
    std::string                 errMsg;
    auto                        getBlock = [&world](const glm::ivec3& p) { return world.getBlock(p); };
    if (!computeRegionOpEdits(kind, params, selection, activeHotbarBlock, mask, palette, registry,
                              minWorldY, maxWorldY, getBlock, edits, errMsg, nullptr, nullptr)) {
        res.message = errMsg.empty() ? "RegionOp aborted" : errMsg;
        return res;
    }

    if (edits.empty()) {
        res.ok      = true;
        res.message = std::string(opName(kind)) + ": 0 voxel(s) changed";
        return res;
    }

    std::vector<VoxelBlockUndoEntry> undoEntries;
    const uint32_t modified = SymmetryState::applyEditsOptional(optSymmetry, world, edits, &undoEntries, &registry);
    if (modified > 0 && !undoEntries.empty()) {
        std::string txLabel = std::string("Region ") + opName(kind);
        if (mask.isActive()) txLabel += " [Mask]";
        if (optSymmetry && optSymmetry->isActive()) txLabel += " [Sym]";
        history.pushEdits(std::move(txLabel), undoEntries);
    }

    char msg[128];
    std::snprintf(msg, sizeof(msg), "%s: %u voxel(s) modified", opName(kind), modified);
    res.ok             = true;
    res.modifiedVoxels = modified;
    res.message        = msg;
    return res;
}

std::shared_ptr<AsyncRegionOpJob> RegionOps::startAsync(RegionOpKind          kind,
                                                        const RegionOpParams& params,
                                                        const VoxelSelection& selection,
                                                        BlockId               activeHotbarBlock,
                                                        const BlockMask&      mask,
                                                        const BlockPalette&   palette,
                                                        const BlockRegistry&  registry,
                                                        World&                world,
                                                        const SymmetryState*  optSymmetry) {
    auto job         = std::make_shared<AsyncRegionOpJob>();
    job->kind        = kind;
    job->totalVoxels = selection.voxelCount();
    job->label       = std::string("Region ") + opName(kind);
    if (mask.isActive()) job->label += " [Mask]";
    if (optSymmetry && optSymmetry->isActive()) job->label += " [Sym]";

    if (selection.empty() || job->totalVoxels > MAX_REGION_OP_VOXELS) {
        job->ok       = false;
        job->errorMsg = selection.empty() ? "No active selection" : "Selection exceeds 2,000,000 voxel limit";
        job->progress.store(1.0f, std::memory_order_relaxed);
        job->finished.store(true, std::memory_order_release);
        return job;
    }

    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    // Zero-copy CoW chunk snapshot covering selection + 1-chunk neighbor padding for Smooth/Hollow/Mask
    const glm::ivec3 padMin = selection.minPos() - glm::ivec3(2);
    const glm::ivec3 padMax = selection.maxPos() + glm::ivec3(2 + std::clamp(params.overlayDepth, 1, 5));
    const ChunkCoord cMin   = worldToChunkCoord(padMin) - ChunkCoord{ 1, 1, 1 };
    const ChunkCoord cMax   = worldToChunkCoord(padMax) + ChunkCoord{ 1, 1, 1 };

    auto snapView       = std::make_shared<ChunkSnapshotView>();
    snapView->chunks    = world.snapshotChunksInBounds(cMin, cMax);
    snapView->minWorldY = minWorldY;
    snapView->maxWorldY = maxWorldY;

    // Copy value snapshots for lock-free worker execution
    const VoxelSelection selCopy = selection;
    const BlockMask      mskCopy = mask;
    const BlockPalette   palCopy = palette;
    const RegionOpParams prmCopy = params;
    const SymmetryState  symCopy = optSymmetry ? *optSymmetry : SymmetryState{};
    const BlockRegistry* regPtr  = &registry;

    world.enqueueBackgroundTask(50000, [job, snapView, kind, prmCopy, selCopy, activeHotbarBlock, mskCopy, palCopy, symCopy, regPtr]() {
        std::vector<VoxelBlockEdit> rawEdits;
        std::string                 errMsg;
        auto                        getBlock = [&snapView](const glm::ivec3& p) noexcept {
            return snapView->getBlock(p);
        };

        const bool ok = computeRegionOpEdits(kind, prmCopy, selCopy, activeHotbarBlock, mskCopy, palCopy, *regPtr,
                                             snapView->minWorldY, snapView->maxWorldY, getBlock,
                                             rawEdits, errMsg, &job->progress, &job->cancelRequested);

        if (job->cancelRequested.load(std::memory_order_relaxed)) {
            job->cancelled = true;
            job->ok        = false;
            job->errorMsg  = "Cancelled";
            job->readyEdits.clear();
        } else if (!ok) {
            job->ok       = false;
            job->errorMsg = errMsg.empty() ? "Async RegionOp failed" : errMsg;
            job->readyEdits.clear();
        } else {
            if (symCopy.isActive() && !rawEdits.empty()) {
                symCopy.expandEdits(rawEdits, job->readyEdits, regPtr);
            } else {
                job->readyEdits = std::move(rawEdits);
            }
            job->ok = true;
        }

        job->progress.store(1.0f, std::memory_order_relaxed);
        job->finished.store(true, std::memory_order_release);
    });

    return job;
}

RegionOpResult RegionOps::finishAsync(AsyncRegionOpJob& job,
                                      World&            world,
                                      EditHistory&      history) {
    RegionOpResult res{};
    if (!job.finished.load(std::memory_order_acquire)) {
        res.queuedAsync = true;
        res.message     = "Async job still running";
        return res;
    }

    if (job.cancelled) {
        res.ok      = false;
        res.message = std::string(opName(job.kind)) + " cancelled";
        return res;
    }

    if (!job.ok) {
        res.ok      = false;
        res.message = job.errorMsg.empty() ? "Async operation failed" : job.errorMsg;
        return res;
    }

    if (job.readyEdits.empty()) {
        res.ok      = true;
        res.message = std::string(opName(job.kind)) + " (async): 0 voxel(s) changed";
        return res;
    }

    std::vector<VoxelBlockUndoEntry> undoEntries;
    const uint32_t modified = world.applyBlockEditsBatch(job.readyEdits, &undoEntries);
    if (modified > 0 && !undoEntries.empty()) {
        history.pushEdits(job.label, undoEntries);
    }

    char msg[128];
    std::snprintf(msg, sizeof(msg), "%s (async): %u voxel(s) modified", opName(job.kind), modified);
    res.ok             = true;
    res.modifiedVoxels = modified;
    res.message        = msg;
    return res;
}

} // namespace voxel
