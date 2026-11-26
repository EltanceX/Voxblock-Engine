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

constexpr BlockId Count              = 81;
} // namespace Block

enum class BlockRenderLayer : uint8_t {
    None = 0,
    Opaque,
    AlphaTest,
    Transparent
};

enum class BlockShape : uint8_t {
    Cube = 0,
    CrossQuad
};

struct BlockDef {
    BlockId                 id           = Block::Air;
    std::string             name;
    std::string             namespacedId; // e.g. "minecraft:stone"
    BlockRenderLayer        renderLayer  = BlockRenderLayer::None;
    BlockShape              shape        = BlockShape::Cube;
    bool                    isSolid      = false; // Culls adjacent solid faces
    bool                    castsAO      = false; // Contributes to vertex AO
    bool                    selectable   = true;  // Hit by default DDA raycast
    bool                    cullSameType = false; // True for Water, Ice, Lava, Glass
    uint8_t                 emission     = 0;     // >0 renders fullbright emissive
    std::array<uint16_t, 6> faceLayers{};         // indexed by FaceDir
};

class BlockRegistry {
public:
    BlockRegistry();

    void registerBlock(BlockDef def);
    void registerAlias(const std::string& namespacedId, BlockId id);

    const BlockDef& get(BlockId id) const {
        return (id < m_blocks.size()) ? m_blocks[id] : m_blocks[Block::Air];
    }

    std::optional<BlockId> findByNamespace(std::string_view namespacedId) const;
    size_t                 count() const { return m_blocks.size(); }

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

private:
    std::vector<BlockDef>                      m_blocks;
    std::unordered_map<std::string, BlockId>   m_idByNamespace;
};

} // namespace voxel
