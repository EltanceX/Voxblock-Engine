#pragma once

#include "core/types.h"

#include <glm/vec3.hpp>

#include <functional>

namespace voxel {

class BlockRegistry;

struct RaycastHit {
    bool       hit        = false;
    glm::ivec3 blockPos   = { 0, 0, 0 };
    glm::ivec3 faceNormal = { 0, 0, 0 };
    BlockId    blockId    = 0;
    float      distance   = 0.0f;
};

using BlockQueryFn = std::function<BlockId(const glm::ivec3&)>;

// 3D Amanatides & Woo fast voxel traversal (DDA)
RaycastHit raycastVoxelDDA(const glm::vec3&     origin,
                           const glm::vec3&     direction,
                           float                maxDistance,
                           const BlockQueryFn&  getBlock,
                           const BlockRegistry& registry,
                           bool                 includeFluids = false);

} // namespace voxel
