#include "voxel/raycast.h"
#include "assets/block_registry.h"

#include <glm/geometric.hpp>

#include <cmath>
#include <limits>

namespace voxel {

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

    // Check starting voxel (if camera is inside a selectable block, skip to avoid self-hit)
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
        if (isHitBlock(id)) {
            result.hit        = true;
            result.blockPos   = voxel;
            result.faceNormal = lastNormal;
            result.blockId    = id;
            result.distance   = t;
            return result;
        }
    }

    return result;
}

} // namespace voxel
