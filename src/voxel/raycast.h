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
    glm::vec3  hitPoint   = { 0.0f, 0.0f, 0.0f }; // Exact world-space impact position
    glm::vec3  hitFrac    = { 0.5f, 0.5f, 0.5f }; // Local [0..1] impact position inside blockPos
    glm::vec3  boxMin     = { 0.0f, 0.0f, 0.0f }; // Local AABB min of hit shape
    glm::vec3  boxMax     = { 1.0f, 1.0f, 1.0f }; // Local AABB max of hit shape
};

using BlockQueryFn = std::function<BlockId(const glm::ivec3&)>;

// 3D Amanatides & Woo fast voxel traversal (DDA) with exact sub-voxel Box-Element hitbox intersection.
RaycastHit raycastVoxelDDA(const glm::vec3&     origin,
                           const glm::vec3&     direction,
                           float                maxDistance,
                           const BlockQueryFn&  getBlock,
                           const BlockRegistry& registry,
                           bool                 includeFluids = false);

} // namespace voxel
