#pragma once

#include "assets/block_registry.h"
#include "core/types.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <cstdint>
#include <vector>

namespace voxel {

// Single local-space quad emitted by BlockModel (strictly Vulkan & GLFW agnostic).
// Shared across ChunkMesher (16B PackedVoxelVertex), GhostVoxelMesh, HeldItemMesh, and IconAtlas.
struct ModelQuad {
    glm::vec3 pos[4]{};       // Block-local corners (CCW outward winding, unit block [0..1]^3)
    glm::vec3 normal{ 0.0f, 1.0f, 0.0f };
    FaceDir   shadeDir = FaceDir::PosY;
    glm::vec2 uv[4]{};        // Tile UV coords (0..1, V=0 image top, V=1 image bottom)
    uint16_t  texLayer = 0;
    uint32_t  flags    = 0;   // VERTEX_FLAG_ALPHA_TEST / WATER / EMISSIVE
    bool      cullable = false;
    FaceDir   cullFace = FaceDir::PosY;
};

// Unified 1/16-voxel Minecraft Box-Element geometry builder (Phase B0).
class BlockModel {
public:
    static uint32_t vertexFlagsForBlock(const BlockDef& def) noexcept;

    // Builds all local-space quads for `def` (handles Cube, CrossQuad, Slab, Stairs, Torch/WallTorch).
    static void buildQuads(const BlockDef& def, std::vector<ModelQuad>& outQuads);
};

} // namespace voxel
