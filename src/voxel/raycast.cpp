#include "voxel/raycast.h"
#include "assets/block_registry.h"
#include "voxel/block_model.h"

#include <glm/common.hpp>
#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace voxel {

namespace {

bool intersectRayAabb(const glm::vec3& origin,
                      const glm::vec3& dir,
                      const glm::vec3& bMin,
                      const glm::vec3& bMax,
                      float            maxDist,
                      float&           outT,
                      glm::ivec3&      outNormal) noexcept {
    float tNear = -std::numeric_limits<float>::infinity();
    float tFar  = maxDist;
    int   hitAxis = -1;
    int   hitSign = 0;

    for (int a = 0; a < 3; ++a) {
        if (std::abs(dir[a]) < 1e-8f) {
            if (origin[a] < bMin[a] || origin[a] > bMax[a]) {
                return false;
            }
            continue;
        }
        const float invD = 1.0f / dir[a];
        float t0 = (bMin[a] - origin[a]) * invD;
        float t1 = (bMax[a] - origin[a]) * invD;
        int   nSign = -1;
        if (t0 > t1) {
            std::swap(t0, t1);
            nSign = 1;
        }
        if (t0 > tNear) {
            tNear   = t0;
            hitAxis = a;
            hitSign = nSign;
        }
        if (t1 < tFar) {
            tFar = t1;
        }
        if (tNear > tFar || tFar < 0.0f) {
            return false;
        }
    }

    if (tNear < 0.0f || tNear > maxDist) {
        return false;
    }

    outT      = tNear;
    outNormal = { 0, 0, 0 };
    if (hitAxis >= 0) {
        outNormal[hitAxis] = hitSign;
    }
    return true;
}

BlockModelNeighbors queryNeighbors(const glm::ivec3& p, const BlockQueryFn& getBlock) {
    BlockModelNeighbors nb{};
    nb.north = getBlock({ p.x, p.y, p.z - 1 });
    nb.east  = getBlock({ p.x + 1, p.y, p.z });
    nb.south = getBlock({ p.x, p.y, p.z + 1 });
    nb.west  = getBlock({ p.x - 1, p.y, p.z });
    nb.up    = getBlock({ p.x, p.y + 1, p.z });
    nb.down  = getBlock({ p.x, p.y - 1, p.z });
    return nb;
}

bool testSubVoxelHit(const glm::vec3&       origin,
                     const glm::vec3&       dir,
                     float                  maxDistance,
                     const glm::ivec3&      voxel,
                     BlockId                id,
                     const BlockDef&        def,
                     const BlockQueryFn&    getBlock,
                     const BlockRegistry&   registry,
                     std::vector<ModelBox>& scratchBoxes,
                     RaycastHit&            outResult) {
    BlockModelContext        ctx{};
    const BlockModelContext* ctxPtr = nullptr;
    if (BlockModel::needsNeighborContext(def.shape)) {
        const BlockModelNeighbors nb = queryNeighbors(voxel, getBlock);
        ctx    = BlockModel::computeContext(def, nb, registry);
        ctxPtr = &ctx;
    }

    BlockModel::buildSelectionBoxes(def, scratchBoxes, ctxPtr);
    if (scratchBoxes.empty()) {
        return false;
    }

    const glm::vec3 vBase(voxel);
    float           bestT = maxDistance + 1.0f;
    glm::ivec3      bestN{ 0, 0, 0 };
    bool            anyHit = false;
    glm::vec3       unionMin{ 1.0f };
    glm::vec3       unionMax{ 0.0f };

    for (const ModelBox& b : scratchBoxes) {
        unionMin = glm::min(unionMin, b.min);
        unionMax = glm::max(unionMax, b.max);

        float      tHit = 0.0f;
        glm::ivec3 nHit{ 0, 0, 0 };
        if (intersectRayAabb(origin, dir, vBase + b.min, vBase + b.max, maxDistance, tHit, nHit)) {
            if (tHit < bestT) {
                bestT  = tHit;
                bestN  = nHit;
                anyHit = true;
            }
        }
    }

    if (!anyHit) {
        return false;
    }

    outResult.hit        = true;
    outResult.blockPos   = voxel;
    outResult.faceNormal = bestN;
    outResult.blockId    = id;
    outResult.distance   = bestT;
    outResult.hitPoint   = origin + dir * bestT;
    outResult.hitFrac    = glm::clamp(outResult.hitPoint - vBase, glm::vec3(0.0f), glm::vec3(1.0f));
    outResult.boxMin     = unionMin;
    outResult.boxMax     = unionMax;
    return true;
}

} // namespace

RaycastHit raycastVoxelDDA(const glm::vec3&     origin,
                           const glm::vec3&     direction,
                           float                maxDistance,
                           const BlockQueryFn&  getBlock,
                           const BlockRegistry& registry,
                           bool                 includeFluids) {
    RaycastHit result{};
    const float dirLen = glm::length(direction);
    if (dirLen < 1e-6f || maxDistance <= 0.0f || !getBlock) {
        return result;
    }

    const glm::vec3 dir = direction / dirLen;

    glm::ivec3 voxel(
        static_cast<int>(std::floor(origin.x)),
        static_cast<int>(std::floor(origin.y)),
        static_cast<int>(std::floor(origin.z)));

    const glm::ivec3 step(
        dir.x > 0.0f ? 1 : (dir.x < 0.0f ? -1 : 0),
        dir.y > 0.0f ? 1 : (dir.y < 0.0f ? -1 : 0),
        dir.z > 0.0f ? 1 : (dir.z < 0.0f ? -1 : 0));

    constexpr float INF = std::numeric_limits<float>::infinity();

    auto initAxis = [&](float o, float d, int v, int s, float& tMax, float& tDelta) {
        if (s > 0) {
            tDelta = 1.0f / d;
            tMax   = (static_cast<float>(v + 1) - o) * tDelta;
        } else if (s < 0) {
            tDelta = -1.0f / d;
            tMax   = (o - static_cast<float>(v)) * tDelta;
        } else {
            tDelta = INF;
            tMax   = INF;
        }
    };

    glm::vec3 tMax{};
    glm::vec3 tDelta{};
    initAxis(origin.x, dir.x, voxel.x, step.x, tMax.x, tDelta.x);
    initAxis(origin.y, dir.y, voxel.y, step.y, tMax.y, tDelta.y);
    initAxis(origin.z, dir.z, voxel.z, step.z, tMax.z, tDelta.z);

    auto isHitBlock = [&](BlockId id) -> bool {
        if (id == Block::Air) return false;
        const BlockDef& def = registry.get(id);
        return def.selectable || includeFluids;
    };

    std::vector<ModelBox> scratchBoxes;
    scratchBoxes.reserve(8);

    // Check starting voxel if it is a sub-voxel block whose solid part lies ahead of the camera eye
    {
        const BlockId startId = getBlock(voxel);
        if (isHitBlock(startId)) {
            const BlockDef& startDef = registry.get(startId);
            if (startDef.shape != BlockShape::Cube) {
                if (testSubVoxelHit(origin, dir, maxDistance, voxel, startId, startDef,
                                    getBlock, registry, scratchBoxes, result) &&
                    result.distance > 1e-4f) {
                    return result;
                }
                result = {};
            }
        }
    }

    float      t          = 0.0f;
    glm::ivec3 lastNormal = { 0, 0, 0 };

    while (t <= maxDistance) {
        if (tMax.x < tMax.y) {
            if (tMax.x < tMax.z) {
                t          = tMax.x;
                tMax.x    += tDelta.x;
                voxel.x   += step.x;
                lastNormal = { -step.x, 0, 0 };
            } else {
                t          = tMax.z;
                tMax.z    += tDelta.z;
                voxel.z   += step.z;
                lastNormal = { 0, 0, -step.z };
            }
        } else {
            if (tMax.y < tMax.z) {
                t          = tMax.y;
                tMax.y    += tDelta.y;
                voxel.y   += step.y;
                lastNormal = { 0, -step.y, 0 };
            } else {
                t          = tMax.z;
                tMax.z    += tDelta.z;
                voxel.z   += step.z;
                lastNormal = { 0, 0, -step.z };
            }
        }

        if (t > maxDistance) {
            break;
        }

        const BlockId id = getBlock(voxel);
        if (!isHitBlock(id)) {
            continue;
        }

        const BlockDef& def = registry.get(id);
        if (def.shape == BlockShape::Cube) {
            result.hit        = true;
            result.blockPos   = voxel;
            result.faceNormal = lastNormal;
            result.blockId    = id;
            result.distance   = t;
            result.hitPoint   = origin + dir * t;
            result.hitFrac    = glm::clamp(result.hitPoint - glm::vec3(voxel), glm::vec3(0.0f), glm::vec3(1.0f));
            result.boxMin     = { 0.0f, 0.0f, 0.0f };
            result.boxMax     = { 1.0f, 1.0f, 1.0f };
            return result;
        }

        // Exact sub-voxel AABB intersection; if the ray passes through the empty air of a slab/stair/torch/fence,
        // continue DDA traversal to hit blocks behind it!
        if (testSubVoxelHit(origin, dir, maxDistance, voxel, id, def,
                            getBlock, registry, scratchBoxes, result)) {
            if (result.faceNormal == glm::ivec3(0, 0, 0)) {
                result.faceNormal = lastNormal;
            }
            return result;
        }
    }

    return result;
}

} // namespace voxel
