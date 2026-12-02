#pragma once

#include "assets/block_registry.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <cstdint>
#include <vector>

namespace voxel {

struct ModelQuad {
    glm::vec3 pos[4]{};              // Local [0..1] voxel space (wall torch may embed slightly < 0 or > 1)
    glm::vec2 uv[4]{};               // Final [0..1] tile UVs (cropped / rotated)
    glm::vec3 normal{ 0, 1, 0 };     // Outward geometric normal
    FaceDir   shadeDir = FaceDir::PosY; // Canonical directional shade face
    uint16_t  texLayer = 0;          // Texture2DArray slice index
    uint32_t  flags    = 0;          // VERTEX_FLAG_* bitmask
    bool      cullable = false;      // True if quad lies flush on an outer unit-cube boundary
    FaceDir   cullFace = FaceDir::PosY;
};

struct ModelBox {
    glm::vec3 min{ 0.0f, 0.0f, 0.0f }; // Local voxel space [0..1] (Fence/Wall collision may reach y=1.5)
    glm::vec3 max{ 1.0f, 1.0f, 1.0f };
};

// Direct 6-neighbor IDs for dynamic Stair corner & Fence/Wall/Pane connection evaluation.
struct BlockModelNeighbors {
    BlockId north = Block::Air; // -Z
    BlockId east  = Block::Air; // +X
    BlockId south = Block::Air; // +Z
    BlockId west  = Block::Air; // -X
    BlockId up    = Block::Air; // +Y
    BlockId down  = Block::Air; // -Y
};

struct BlockModelContext {
    static constexpr uint8_t CONNECT_NORTH = 1u << 0;
    static constexpr uint8_t CONNECT_EAST  = 1u << 1;
    static constexpr uint8_t CONNECT_SOUTH = 1u << 2;
    static constexpr uint8_t CONNECT_WEST  = 1u << 3;

    uint8_t    connectMask = 0u;
    bool       wallUp      = true;
    bool       wallTall    = false;
    StairShape stairShape  = StairShape::Straight;
};

// Unified Minecraft-style 1/16 Box-Element geometry & hitbox builder (strictly Vulkan & GLFW agnostic).
// Shared as a single source of truth across ChunkMesher, VoxelBuffer::buildGhostMesh,
// HeldItemMesh, IconAtlas, raycastVoxelDDA, and PlayerController.
class BlockModel {
public:
    static uint32_t vertexFlagsForBlock(const BlockDef& def) noexcept;

    // True for shapes rendered via 3D isometric model in IconAtlas & HeldItemMesh (vs 2D sprite).
    static bool usesIsometricModelIcon(BlockShape shape) noexcept;

    // True for shapes whose geometry/hitbox depends on adjacent blocks (Stairs, Fence, Wall, Pane).
    static bool needsNeighborContext(BlockShape shape) noexcept;

    // Computes dynamic Stair corner shape & Fence/Wall/Pane connection bits from direct neighbors.
    static BlockModelContext computeContext(const BlockDef&            def,
                                            const BlockModelNeighbors& nb,
                                            const BlockRegistry&       registry) noexcept;

    // Appends all quads for `def` in local [0..1] voxel coordinates.
    // Pass `optCtx == nullptr` for standalone item/hand/icon previews.
    static void buildQuads(const BlockDef&          def,
                           std::vector<ModelQuad>&  outQuads,
                           const BlockModelContext* optCtx = nullptr);

    // Sub-voxel selection / raycast AABBs in local voxel space [0..1].
    static void buildSelectionBoxes(const BlockDef&          def,
                                    std::vector<ModelBox>&   outBoxes,
                                    const BlockModelContext* optCtx = nullptr);

    // Sub-voxel physics collision AABBs in local voxel space (Fence/Wall reach y=1.5; open gates & torches empty).
    static void buildCollisionBoxes(const BlockDef&          def,
                                    std::vector<ModelBox>&   outBoxes,
                                    const BlockModelContext* optCtx = nullptr);
};

} // namespace voxel
