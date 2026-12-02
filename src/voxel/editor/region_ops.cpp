#include "voxel/editor/region_ops.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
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

bool isWorldSolid(const glm::ivec3& p, const BlockRegistry& registry, const World& world) {
    const BlockId id = world.getBlock(p);
    return id != Block::Air && registry.get(id).isSolid;
}

bool isDeepInteriorSolid(const glm::ivec3&    p,
                         int                  shellThickness,
                         const BlockRegistry& registry,
                         const World&         world) {
    if (!isWorldSolid(p, registry, world)) return false;
    for (int d = 1; d <= shellThickness; ++d) {
        if (!isWorldSolid({ p.x + d, p.y, p.z }, registry, world) ||
            !isWorldSolid({ p.x - d, p.y, p.z }, registry, world) ||
            !isWorldSolid({ p.x, p.y + d, p.z }, registry, world) ||
            !isWorldSolid({ p.x, p.y - d, p.z }, registry, world) ||
            !isWorldSolid({ p.x, p.y, p.z + d }, registry, world) ||
            !isWorldSolid({ p.x, p.y, p.z - d }, registry, world)) {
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
                                  EditHistory&          history) {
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

    const BlockId fallbackMat = (activeHotbarBlock != Block::Air && activeHotbarBlock < registry.count() &&
                                 registry.get(activeHotbarBlock).renderLayer != BlockRenderLayer::None)
        ? activeHotbarBlock
        : Block::Stone;
    const int thickness = std::clamp(params.thickness, 1, 6);
    const int depth     = std::clamp(params.overlayDepth, 1, 5);
    const bool needSlope = (mask.enabled && mask.enableSlopeRange) ||
                           (palette.mode == PaletteSampleMode::SlopeGradient);

    std::vector<VoxelBlockEdit> edits;
    edits.reserve(static_cast<size_t>(std::min<uint64_t>(count, 65536ull)));

    auto inWorldY = [&](int y) noexcept { return y >= minWorldY && y <= maxWorldY; };

    switch (kind) {
        case RegionOpKind::Fill: {
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (!inWorldY(p.y)) return;
                const BlockId cur = world.getBlock(p);
                if (!mask.matches(p, cur, -1.0f, -1, registry, world, &selection)) return;
                const float   slope = needSlope ? 0.0f : 0.0f;
                const BlockId mat   = palette.sample(p, slope, activeHotbarBlock, fallbackMat, registry);
                if (cur != mat) {
                    edits.push_back(VoxelBlockEdit{ p, mat });
                }
            });
            break;
        }

        case RegionOpKind::Replace: {
            const bool useMaskOnly = params.replaceUseMaskOnly && mask.isActive();
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (!inWorldY(p.y)) return;
                const BlockId cur = world.getBlock(p);
                if (!useMaskOnly && cur != params.replaceSourceBlock) return;
                if (!mask.matches(p, cur, -1.0f, -1, registry, world, &selection)) return;
                const BlockId mat = palette.sample(p, 0.0f, activeHotbarBlock, fallbackMat, registry);
                if (cur != mat) {
                    edits.push_back(VoxelBlockEdit{ p, mat });
                }
            });
            break;
        }

        case RegionOpKind::Delete: {
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (!inWorldY(p.y)) return;
                const BlockId cur = world.getBlock(p);
                if (cur == Block::Air) return;
                if (!mask.matches(p, cur, -1.0f, -1, registry, world, &selection)) return;
                edits.push_back(VoxelBlockEdit{ p, Block::Air });
            });
            break;
        }

        case RegionOpKind::Walls: {
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (!inWorldY(p.y)) return;
                if (!isBoundaryXZ(selection, p, thickness)) return;
                const BlockId cur = world.getBlock(p);
                if (!mask.matches(p, cur, 90.0f, -1, registry, world, &selection)) return;
                const BlockId mat = palette.sample(p, 90.0f, activeHotbarBlock, fallbackMat, registry);
                if (cur != mat) {
                    edits.push_back(VoxelBlockEdit{ p, mat });
                }
            });
            break;
        }

        case RegionOpKind::Outline: {
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (!inWorldY(p.y)) return;
                if (!isBoundary3D(selection, p, thickness)) return;
                const BlockId cur = world.getBlock(p);
                const float   slope = (p.y == selection.maxPos().y) ? 0.0f : 90.0f;
                if (!mask.matches(p, cur, slope, -1, registry, world, &selection)) return;
                const BlockId mat = palette.sample(p, slope, activeHotbarBlock, fallbackMat, registry);
                if (cur != mat) {
                    edits.push_back(VoxelBlockEdit{ p, mat });
                }
            });
            break;
        }

        case RegionOpKind::Hollow: {
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (!inWorldY(p.y)) return;
                const BlockId cur = world.getBlock(p);
                if (cur == Block::Air) return;
                if (!isDeepInteriorSolid(p, thickness, registry, world)) return;
                if (!mask.matches(p, cur, -1.0f, 0, registry, world, &selection)) return;
                edits.push_back(VoxelBlockEdit{ p, Block::Air });
            });
            break;
        }

        case RegionOpKind::Overlay: {
            selection.forEachVoxel([&](const glm::ivec3& p) {
                if (!inWorldY(p.y)) return;
                if (!isWorldSolid(p, registry, world)) return;
                // Must have non-solid directly above to qualify as an exposed top surface
                if (isWorldSolid({ p.x, p.y + 1, p.z }, registry, world)) return;

                for (int d = 1; d <= depth; ++d) {
                    const glm::ivec3 dst{ p.x, p.y + d, p.z };
                    if (!inWorldY(dst.y)) break;
                    const BlockId cur = world.getBlock(dst);
                    if (cur != Block::Air && registry.get(cur).isSolid) break;
                    if (!mask.matches(dst, cur, 0.0f, 1, registry, world, &selection)) continue;
                    const BlockId mat = palette.sample(dst, 0.0f, activeHotbarBlock, fallbackMat, registry);
                    if (cur != mat) {
                        edits.push_back(VoxelBlockEdit{ dst, mat });
                    }
                }
            });
            break;
        }

        case RegionOpKind::Smooth: {
            const glm::ivec3 lo    = selection.minPos();
            const glm::ivec3 hi    = selection.maxPos();
            const glm::ivec3 sz    = (hi - lo) + glm::ivec3(1);
            const uint64_t   boxVol = static_cast<uint64_t>(sz.x) * sz.y * sz.z;
            if (boxVol > MAX_REGION_OP_VOXELS) {
                res.message = "Selection bounding box too large for 3D Smooth";
                return res;
            }

            const int dimX = sz.x + 2;
            const int dimY = sz.y + 2;
            const int dimZ = sz.z + 2;
            const size_t totalN = static_cast<size_t>(dimX) * dimY * dimZ;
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
                        const BlockId id = world.getBlock({ origin.x + gx, wy, wz });
                        const size_t  i  = gidx(gx, gy, gz);
                        blocksA[i]       = id;
                        solidA[i]        = (id != Block::Air && registry.get(id).isSolid) ? 1u : 0u;
                    }
                }
            }

            const int iters = std::clamp(params.smoothIterations, 1, 5);
            for (int iter = 0; iter < iters; ++iter) {
                solidB  = solidA;
                blocksB = blocksA;

                for (int gy = 1; gy < dimY - 1; ++gy) {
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
                            // Total weight = 60; hysteresis around 30 preserves flat planes while rounding jagged corners
                            if (solidA[i] == 0u && weightedSolid >= 34) {
                                solidB[i]  = 1u;
                                blocksB[i] = majoritySolidNeighbor(blocksA, solidA, dimX, dimY, dimZ, gx, gy, gz, fallbackMat);
                            } else if (solidA[i] != 0u && weightedSolid <= 26) {
                                solidB[i]  = 0u;
                                blocksB[i] = Block::Air;
                            }
                        }
                    }
                }

                solidA.swap(solidB);
                blocksA.swap(blocksB);
            }

            for (int gy = 1; gy < dimY - 1; ++gy) {
                const int wy = origin.y + gy;
                if (!inWorldY(wy)) continue;
                for (int gz = 1; gz < dimZ - 1; ++gz) {
                    const int wz = origin.z + gz;
                    for (int gx = 1; gx < dimX - 1; ++gx) {
                        const int        wx = origin.x + gx;
                        const glm::ivec3 wp{ wx, wy, wz };
                        if (!selection.contains(wp)) continue;
                        const BlockId cur    = world.getBlock(wp);
                        const BlockId target = blocksA[gidx(gx, gy, gz)];
                        if (cur == target) continue;
                        if (!mask.matches(wp, cur, -1.0f, -1, registry, world, &selection)) continue;
                        edits.push_back(VoxelBlockEdit{ wp, target });
                    }
                }
            }
            break;
        }
    }

    if (edits.empty()) {
        res.ok      = true;
        res.message = std::string(opName(kind)) + ": 0 voxel(s) changed";
        return res;
    }

    std::vector<VoxelBlockUndoEntry> undoEntries;
    const uint32_t modified = world.applyBlockEditsBatch(edits, &undoEntries);
    if (modified > 0 && !undoEntries.empty()) {
        std::string txLabel = std::string("Region ") + opName(kind);
        if (mask.isActive()) txLabel += " [Mask]";
        history.pushEdits(std::move(txLabel), undoEntries);
    }

    char msg[128];
    std::snprintf(msg, sizeof(msg), "%s: %u voxel(s) modified", opName(kind), modified);
    res.ok             = true;
    res.modifiedVoxels = modified;
    res.message        = msg;
    return res;
}

} // namespace voxel
