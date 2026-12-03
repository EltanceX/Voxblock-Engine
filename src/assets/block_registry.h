#pragma once

#include "core/types.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace voxel {

namespace Block {
// Base terrain
constexpr BlockId Air                = 0;
constexpr BlockId Bedrock            = 1;
constexpr BlockId Stone              = 2;
constexpr BlockId Dirt               = 3;
constexpr BlockId Grass              = 4;
constexpr BlockId SnowGrass          = 5;
constexpr BlockId Podzol             = 6;
constexpr BlockId Mycelium           = 7;
constexpr BlockId Sand               = 8;
constexpr BlockId RedSand            = 9;
constexpr BlockId Gravel             = 10;

// Rocks & geology
constexpr BlockId Deepslate          = 11;
constexpr BlockId CobbledDeepslate   = 12;
constexpr BlockId Granite            = 13;
constexpr BlockId Diorite            = 14;
constexpr BlockId Andesite           = 15;
constexpr BlockId Tuff               = 16;
constexpr BlockId Calcite            = 17;
constexpr BlockId Clay               = 18;
constexpr BlockId Mud                = 19;
constexpr BlockId MossBlock          = 20;

// Snow, ice & fluids
constexpr BlockId Snow               = 21;
constexpr BlockId Ice                = 22;
constexpr BlockId PackedIce          = 23;
constexpr BlockId Water              = 24;
constexpr BlockId Lava               = 25;

// Ores (stone & deepslate)
constexpr BlockId CoalOre            = 26;
constexpr BlockId IronOre            = 27;
constexpr BlockId CopperOre          = 28;
constexpr BlockId GoldOre            = 29;
constexpr BlockId RedstoneOre        = 30;
constexpr BlockId LapisOre           = 31;
constexpr BlockId DiamondOre         = 32;
constexpr BlockId EmeraldOre         = 33;
constexpr BlockId DeepslateCoalOre   = 34;
constexpr BlockId DeepslateIronOre   = 35;
constexpr BlockId DeepslateCopperOre = 36;
constexpr BlockId DeepslateGoldOre   = 37;
constexpr BlockId DeepslateRedstoneOre = 38;
constexpr BlockId DeepslateLapisOre  = 39;
constexpr BlockId DeepslateDiamondOre = 40;
constexpr BlockId DeepslateEmeraldOre = 41;

// Wood logs, leaves & planks (6 species)
constexpr BlockId OakLog             = 42;
constexpr BlockId OakLeaves          = 43;
constexpr BlockId OakPlanks          = 44;
constexpr BlockId BirchLog           = 45;
constexpr BlockId BirchLeaves        = 46;
constexpr BlockId BirchPlanks        = 47;
constexpr BlockId SpruceLog          = 48;
constexpr BlockId SpruceLeaves       = 49;
constexpr BlockId SprucePlanks       = 50;
constexpr BlockId JungleLog          = 51;
constexpr BlockId JungleLeaves       = 52;
constexpr BlockId JunglePlanks       = 53;
constexpr BlockId AcaciaLog          = 54;
constexpr BlockId AcaciaLeaves       = 55;
constexpr BlockId AcaciaPlanks       = 56;
constexpr BlockId DarkOakLog         = 57;
constexpr BlockId DarkOakLeaves      = 58;
constexpr BlockId DarkOakPlanks      = 59;

// Building & functional
constexpr BlockId Cobblestone        = 60;
constexpr BlockId StoneBricks        = 61;
constexpr BlockId Bricks             = 62;
constexpr BlockId Sandstone          = 63;
constexpr BlockId Terracotta         = 64;
constexpr BlockId Obsidian           = 65;
constexpr BlockId Netherrack         = 66;
constexpr BlockId Glass              = 67;
constexpr BlockId Glowstone          = 68;
constexpr BlockId Bookshelf          = 69;
constexpr BlockId CraftingTable      = 70;
constexpr BlockId Furnace            = 71;
constexpr BlockId TNT                = 72;
constexpr BlockId Cactus             = 73;

// CrossQuad flora & lights
constexpr BlockId ShortGrass         = 74;
constexpr BlockId Poppy              = 75;
constexpr BlockId Dandelion          = 76;
constexpr BlockId BlueOrchid         = 77;
constexpr BlockId OxeyeDaisy         = 78;
constexpr BlockId SugarCane          = 79;
constexpr BlockId Torch              = 80;

// Phase B0: First batch of architectural stateful blocks (Stairs & Slabs)
constexpr BlockId OakStairs          = 81;
constexpr BlockId OakSlab            = 82;
constexpr BlockId SpruceStairs       = 83;
constexpr BlockId SpruceSlab         = 84;
constexpr BlockId CobblestoneStairs  = 85;
constexpr BlockId CobblestoneSlab    = 86;
constexpr BlockId StoneBrickStairs   = 87;
constexpr BlockId StoneBrickSlab     = 88;

// Phase B1: Connected architectural blocks, interactive doors/gates & lighting decor
constexpr BlockId OakFence           = 89;
constexpr BlockId SpruceFence        = 90;
constexpr BlockId CobblestoneWall    = 91;
constexpr BlockId StoneBrickWall     = 92;
constexpr BlockId GlassPane          = 93;
constexpr BlockId IronBars           = 94;
constexpr BlockId OakFenceGate       = 95;
constexpr BlockId SpruceFenceGate    = 96;
constexpr BlockId OakTrapdoor        = 97;
constexpr BlockId SpruceTrapdoor     = 98;
constexpr BlockId Lantern            = 99;
constexpr BlockId SoulLantern        = 100;
constexpr BlockId Chain              = 101;
constexpr BlockId Ladder             = 102;
constexpr BlockId WhiteCarpet        = 103;
constexpr BlockId RedCarpet          = 104;

// Number of fixed canonical base IDs; dynamic BlockState variants and Phase B2 catalog entries allocate >= Count.
constexpr BlockId Count              = 105;
} // namespace Block

enum class BlockRenderLayer : uint8_t {
    None = 0,
    Opaque,
    AlphaTest,
    Transparent
};

enum class BlockCatalogGroup : uint8_t {
    Terrain = 0,
    GeologyOres,
    WoodFlora,
    Building,
    StairsSlabs,
    FencesWalls,
    Colors,
    LightingDecor
};

enum class BlockShape : uint8_t {
    Cube = 0,
    CrossQuad,
    Slab,
    Stairs,
    Torch,
    Fence,
    Wall,
    Pane,
    FenceGate,
    Trapdoor,
    Lantern,
    Chain,
    Ladder,
    Carpet
};

enum class BlockStateKind : uint8_t {
    None = 0,
    Axis,      // Logs / pillars / chains: axis = y | x | z
    Torch,     // Torch: standing OR wall_torch with facing = north | east | south | west
    Slab,      // Slab: type = bottom | top | double
    Stairs,    // Stairs: facing = north | east | south | west, half = bottom | top
    FenceGate, // FenceGate: facing = north | east | south | west, open = false | true
    Trapdoor,  // Trapdoor: facing = north | east | south | west, half = bottom | top, open = false | true
    Lantern,   // Lantern: hanging = false | true
    Ladder     // Ladder: facing = north | east | south | west
};

enum class BlockAxis : uint8_t {
    Y = 0,
    X = 1,
    Z = 2
};

enum class HorizontalFacing : uint8_t {
    North = 0, // -Z
    East  = 1, // +X
    South = 2, // +Z
    West  = 3  // -X
};

enum class BlockHalf : uint8_t {
    Bottom = 0,
    Top    = 1
};

enum class SlabType : uint8_t {
    Bottom = 0,
    Top    = 1,
    Double = 2
};

enum class StairShape : uint8_t {
    Straight   = 0,
    InnerLeft  = 1,
    InnerRight = 2,
    OuterLeft  = 3,
    OuterRight = 4
};

struct BlockStateProps {
    BlockAxis        axis        = BlockAxis::Y;
    HorizontalFacing facing      = HorizontalFacing::North;
    BlockHalf        half        = BlockHalf::Bottom;
    SlabType         slabType    = SlabType::Bottom;
    StairShape       stairShape  = StairShape::Straight;
    bool             wallMounted = false;
    bool             open        = false;
    bool             hanging     = false;
};

struct BlockDef {
    BlockId                 id           = Block::Air;
    BlockId                 baseStateId  = Block::Air; // Default state ID of this block family
    std::string             name;
    std::string             namespacedId; // Base family ID, e.g. "engine:oak_stairs"
    std::string             stateString;  // Canonical state string, e.g. "engine:oak_stairs[facing=east,half=top]"
    BlockRenderLayer        renderLayer  = BlockRenderLayer::None;
    BlockShape              shape        = BlockShape::Cube;
    BlockStateKind          stateKind    = BlockStateKind::None;
    BlockCatalogGroup       catalogGroup = BlockCatalogGroup::Building;
    BlockStateProps         state{};
    bool                    isSolid      = false; // Culls adjacent solid full-cube faces
    bool                    castsAO      = false; // Contributes to vertex AO
    bool                    selectable   = true;  // Hit by default DDA raycast
    bool                    cullSameType = false; // True for Water, Ice, Lava, Glass
    uint8_t                 emission     = 0;     // >0 renders fullbright emissive
    std::array<uint16_t, 6> faceLayers{};         // indexed by FaceDir
    std::array<uint8_t, 6>  faceUvRot{};          // Quarter turns CW (0..3) per FaceDir for rotated full cubes

    bool isDefaultState() const noexcept { return id == baseStateId; }
};

// Flattened BlockState registry (Phase B0): stores both default block types and state variants
// inside the existing uint16_t BlockId space (0..65535) with zero per-chunk RAM overhead.
class BlockRegistry {
public:
    BlockRegistry();

    void    registerBlock(BlockDef def);
    BlockId registerStateVariant(BlockId baseId, BlockDef variantDef);
    void    registerAlias(const std::string& namespacedId, BlockId id);

    const BlockDef& get(BlockId id) const {
        return (id < m_blocks.size()) ? m_blocks[id] : m_blocks[Block::Air];
    }

    BlockId baseState(BlockId id) const noexcept {
        return (id < m_blocks.size()) ? m_blocks[id].baseStateId : Block::Air;
    }

    bool isDefaultState(BlockId id) const noexcept {
        return (id < m_blocks.size()) && m_blocks[id].isDefaultState();
    }

    // Finds a registered variant of `baseId` matching `desired` properties (or returns `baseId` if none).
    BlockId findStateVariant(BlockId baseId, const BlockStateProps& desired) const noexcept;

    // Lossless 90-degree CW rotation around +Y for any stateful block (facing / axis).
    BlockId rotateStateY90(BlockId id, int quarterTurnsCW = 1) const noexcept;

    // Lossless mirror across axis (0 = X, 1 = Y, 2 = Z) for any stateful block (facing / half / slabType / stairShape).
    BlockId mirrorState(BlockId id, int mirrorAxis) const noexcept;

    // Canonical state serialization & order-independent parsing (e.g. "engine:oak_stairs[facing=east,half=top]").
    std::string            formatStateString(BlockId id) const;
    std::optional<BlockId> findByStateString(std::string_view stateStr) const;
    std::optional<BlockId> findByNamespace(std::string_view namespacedId) const;

    const std::vector<BlockId>& stateFamily(BlockId baseId) const noexcept;
    size_t                      count() const noexcept { return m_blocks.size(); }

    bool shouldRenderFace(BlockId selfId, BlockId neighborId) const {
        if (selfId == Block::Air) return false;
        const BlockDef& self = get(selfId);
        if (self.shape != BlockShape::Cube) return false;

        const BlockDef& neighbor = get(neighborId);
        if (self.cullSameType && neighborId == selfId) {
            return false;
        }

        switch (self.renderLayer) {
            case BlockRenderLayer::None:
                return false;
            case BlockRenderLayer::Opaque:
            case BlockRenderLayer::AlphaTest:
                return !neighbor.isSolid;
            case BlockRenderLayer::Transparent:
                return (neighborId != selfId) && !neighbor.isSolid;
        }
        return false;
    }

    uint16_t faceTextureLayer(BlockId id, FaceDir dir) const {
        return get(id).faceLayers[static_cast<size_t>(dir)];
    }

    static const char* axisName(BlockAxis axis) noexcept;
    static const char* facingName(HorizontalFacing facing) noexcept;
    static const char* halfName(BlockHalf half) noexcept;
    static const char* slabTypeName(SlabType type) noexcept;

private:
    static std::string buildCanonicalPropsSuffix(BlockStateKind kind, const BlockStateProps& props);
    static bool        propsMatchForKind(BlockStateKind kind, const BlockStateProps& a, const BlockStateProps& b) noexcept;
    void               indexNamespaceAndAliases(const std::string& key, BlockId id);

    std::vector<BlockDef>                           m_blocks;
    std::unordered_map<std::string, BlockId>        m_idByNamespace;
    std::unordered_map<BlockId, std::vector<BlockId>> m_stateFamilies;
};

} // namespace voxel
