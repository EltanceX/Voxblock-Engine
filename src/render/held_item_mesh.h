#pragma once

#include "assets/block_registry.h"
#include "assets/item_registry.h"
#include "assets/texture_pack.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <cstdint>
#include <vector>

namespace voxel {

enum class HeldItemPoseKind : uint8_t {
    None = 0,
    CubeBlock,  // 3D solid/translucent/cutout cube block
    Tool2D,     // 1-pixel-thick extruded tool (pickaxe, brush, sword, bucket, etc.)
    FlatItem2D  // 1-pixel-thick extruded material or CrossQuad flora/torch
};

struct HeldItemVertex {
    glm::vec3 pos{};
    glm::vec3 normal{};
    glm::vec2 uv{};
    glm::vec4 color{ 1.0f, 1.0f, 1.0f, 1.0f };
    uint32_t  texLayer = 0xFFFFFFFFu; // Texture2DArray layer for cubes, or 0xFFFFFFFFu for vertex-colored sprites
    uint32_t  flags    = 0u;          // bit0 = alphaTest, bit1 = emissive
};

struct HeldItemMesh {
    std::vector<HeldItemVertex> vertices; // Triangle list (3 vertices per triangle)
    HeldItemPoseKind            poseKind       = HeldItemPoseKind::None;
    bool                        isTransparent  = false;
    uint32_t                    extrudedGridN  = 0; // Pixel grid dimension for 2D extruded models (0 for cubes)
    float                       extrudedThick  = 0.0f; // 1.0f / extrudedGridN (1 pixel thickness)

    bool empty() const noexcept { return vertices.empty() || poseKind == HeldItemPoseKind::None; }
};

// Builds a first-person held item mesh:
// - Cube blocks -> 6-face textured 3D cube centered in [-0.5, +0.5]^3
// - 2D items (Tool / Material) & CrossQuad blocks (Torch, Flora) -> 1-pixel-thick 3D extruded voxelized sprite
HeldItemMesh buildHeldItemMesh(ItemId                 itemId,
                               const ItemRegistry&    items,
                               const BlockRegistry&   blocks,
                               const TexturePackData& packData);

} // namespace voxel
