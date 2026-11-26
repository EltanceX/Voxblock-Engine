#include "assets/texture_pack.h"
#include "assets/zip_reader.h"
#include "core/log.h"

#define STB_IMAGE_IMPLEMENTATION
#pragma warning(push, 0)
#include <stb_image.h>
#pragma warning(pop)

#include <algorithm>
#include <array>
#include <cstring>

namespace voxel {

namespace {

constexpr uint32_t    TILE_SIZE        = 16;
constexpr const char* BLOCK_TEX_PREFIX = "assets/minecraft/textures/block/";

struct RgbaColor {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;
};

using TilePixels = std::array<uint8_t, TILE_SIZE * TILE_SIZE * 4>;

TilePixels makeMissingTile() {
    TilePixels px{};
    for (uint32_t y = 0; y < TILE_SIZE; ++y) {
        for (uint32_t x = 0; x < TILE_SIZE; ++x) {
            const bool   magenta = (((x / 4) + (y / 4)) & 1) == 0;
            const size_t idx     = (static_cast<size_t>(y) * TILE_SIZE + x) * 4;
            px[idx + 0] = magenta ? 245 : 22;
            px[idx + 1] = magenta ? 30  : 22;
            px[idx + 2] = magenta ? 235 : 22;
            px[idx + 3] = 255;
        }
    }
    return px;
}

bool decodeTileFromZip(const ZipReader& zip, const std::string& pngName, TilePixels& outTile) {
    std::vector<uint8_t> compressed;
    const std::string    fullPath = std::string(BLOCK_TEX_PREFIX) + pngName;
    if (!zip.extractFile(fullPath, compressed)) {
        log::warn("Texture not found in ZIP: %s", fullPath.c_str());
        return false;
    }

    int      w = 0, h = 0, channels = 0;
    stbi_uc* decoded = stbi_load_from_memory(
        compressed.data(), static_cast<int>(compressed.size()), &w, &h, &channels, 4);
    if (!decoded || w <= 0 || h <= 0) {
        log::warn("Failed to decode PNG: %s", pngName.c_str());
        if (decoded) stbi_image_free(decoded);
        return false;
    }

    // Minecraft animated vertical strips (e.g. water_still.png 16x256, lava_still.png 16x320) -> top frame
    int srcHeight = h;
    if (h > w && (h % w) == 0) {
        srcHeight = w;
    }

    for (uint32_t dy = 0; dy < TILE_SIZE; ++dy) {
        const uint32_t sy = (dy * static_cast<uint32_t>(srcHeight)) / TILE_SIZE;
        for (uint32_t dx = 0; dx < TILE_SIZE; ++dx) {
            const uint32_t sx     = (dx * static_cast<uint32_t>(w)) / TILE_SIZE;
            const size_t   srcIdx = (static_cast<size_t>(sy) * static_cast<size_t>(w) + sx) * 4;
            const size_t   dstIdx = (static_cast<size_t>(dy) * TILE_SIZE + dx) * 4;
            outTile[dstIdx + 0]   = decoded[srcIdx + 0];
            outTile[dstIdx + 1]   = decoded[srcIdx + 1];
            outTile[dstIdx + 2]   = decoded[srcIdx + 2];
            outTile[dstIdx + 3]   = decoded[srcIdx + 3];
        }
    }

    stbi_image_free(decoded);
    return true;
}

void applyTint(TilePixels& tile, RgbaColor tint, bool overrideAlpha = false) {
    for (size_t i = 0; i < tile.size(); i += 4) {
        tile[i + 0] = static_cast<uint8_t>((static_cast<uint32_t>(tile[i + 0]) * tint.r) / 255u);
        tile[i + 1] = static_cast<uint8_t>((static_cast<uint32_t>(tile[i + 1]) * tint.g) / 255u);
        tile[i + 2] = static_cast<uint8_t>((static_cast<uint32_t>(tile[i + 2]) * tint.b) / 255u);
        if (overrideAlpha) {
            tile[i + 3] = tint.a;
        }
    }
}

TilePixels compositeOverlay(const TilePixels& base, const TilePixels& overlay) {
    TilePixels out = base;
    for (size_t i = 0; i < out.size(); i += 4) {
        const uint32_t a    = overlay[i + 3];
        const uint32_t invA = 255u - a;
        out[i + 0] = static_cast<uint8_t>((overlay[i + 0] * a + base[i + 0] * invA) / 255u);
        out[i + 1] = static_cast<uint8_t>((overlay[i + 1] * a + base[i + 1] * invA) / 255u);
        out[i + 2] = static_cast<uint8_t>((overlay[i + 2] * a + base[i + 2] * invA) / 255u);
        out[i + 3] = 255;
    }
    return out;
}

class LayerBuilder {
public:
    LayerBuilder(const ZipReader& zip, TexturePackData& out)
        : m_zip(zip), m_out(out) {
        m_out.tileSize   = TILE_SIZE;
        m_out.layerCount = 0;
        m_out.layerNames.clear();
        m_out.layerIsAlphaTest.clear();
        m_out.pixels.clear();
        appendLayer("missing", makeMissingTile(), false);
    }

    uint16_t addSimple(const std::string& pngName, bool isAlphaTest = false) {
        TilePixels tile{};
        if (!decodeTileFromZip(m_zip, pngName, tile)) {
            return 0;
        }
        return appendLayer(pngName, tile, isAlphaTest);
    }

    uint16_t addTinted(const std::string& pngName,
                       RgbaColor          tint,
                       bool               overrideAlpha,
                       bool               isAlphaTest,
                       const std::string& label) {
        TilePixels tile{};
        if (!decodeTileFromZip(m_zip, pngName, tile)) {
            return 0;
        }
        applyTint(tile, tint, overrideAlpha);
        return appendLayer(label, tile, isAlphaTest);
    }

    uint16_t addComposited(const std::string& basePng,
                           const std::string& overlayPng,
                           RgbaColor          overlayTint,
                           const std::string& label) {
        TilePixels base{};
        TilePixels overlay{};
        const bool hasBase    = decodeTileFromZip(m_zip, basePng, base);
        const bool hasOverlay = decodeTileFromZip(m_zip, overlayPng, overlay);
        if (!hasBase) {
            return 0;
        }
        if (hasOverlay) {
            applyTint(overlay, overlayTint, false);
            return appendLayer(label, compositeOverlay(base, overlay), false);
        }
        return appendLayer(label, base, false);
    }

private:
    uint16_t appendLayer(const std::string& name, const TilePixels& tile, bool isAlphaTest) {
        const uint16_t idx = static_cast<uint16_t>(m_out.layerCount);
        m_out.layerCount++;
        m_out.layerNames.push_back(name);
        m_out.layerIsAlphaTest.push_back(isAlphaTest ? 1 : 0);
        m_out.pixels.insert(m_out.pixels.end(), tile.begin(), tile.end());
        return idx;
    }

    const ZipReader& m_zip;
    TexturePackData& m_out;
};

std::array<uint16_t, 6> allFaces(uint16_t layer) {
    return { layer, layer, layer, layer, layer, layer };
}

std::array<uint16_t, 6> topBottomSides(uint16_t top, uint16_t bottom, uint16_t side) {
    return { side, side, top, bottom, side, side };
}

std::array<uint16_t, 6> frontTopBottomSide(uint16_t front, uint16_t top, uint16_t bottom, uint16_t side) {
    // FaceDir: +X, -X, +Y, -Y, +Z (front), -Z
    return { side, side, top, bottom, front, side };
}

BlockDef makeCube(BlockId                 id,
                  std::string             name,
                  std::string             nsId,
                  std::array<uint16_t, 6> faces,
                  uint8_t                 emission = 0) {
    BlockDef d{};
    d.id           = id;
    d.name         = std::move(name);
    d.namespacedId = std::move(nsId);
    d.renderLayer  = BlockRenderLayer::Opaque;
    d.shape        = BlockShape::Cube;
    d.isSolid      = true;
    d.castsAO      = true;
    d.selectable   = true;
    d.cullSameType = false;
    d.emission     = emission;
    d.faceLayers   = faces;
    return d;
}

BlockDef makeLeaves(BlockId id, std::string name, std::string nsId, uint16_t layer) {
    BlockDef d{};
    d.id           = id;
    d.name         = std::move(name);
    d.namespacedId = std::move(nsId);
    d.renderLayer  = BlockRenderLayer::AlphaTest;
    d.shape        = BlockShape::Cube;
    d.isSolid      = false;
    d.castsAO      = true;
    d.selectable   = true;
    d.cullSameType = false;
    d.faceLayers   = allFaces(layer);
    return d;
}

BlockDef makeCross(BlockId id, std::string name, std::string nsId, uint16_t layer, uint8_t emission = 0) {
    BlockDef d{};
    d.id           = id;
    d.name         = std::move(name);
    d.namespacedId = std::move(nsId);
    d.renderLayer  = BlockRenderLayer::AlphaTest;
    d.shape        = BlockShape::CrossQuad;
    d.isSolid      = false;
    d.castsAO      = false;
    d.selectable   = true;
    d.cullSameType = false;
    d.emission     = emission;
    d.faceLayers   = allFaces(layer);
    return d;
}

} // namespace

bool loadQuadralTexturePack(const std::string& zipPath,
                            BlockRegistry&     outRegistry,
                            TexturePackData&   outTextures) {
    ZipReader zip;
    const bool opened = zip.open(zipPath);
    if (!opened) {
        log::warn("Proceeding with fallback missing-texture tiles");
    }

    // Biome tint colors calibrated for Quadral 1.21.4 neutral-gray foliage/water textures
    constexpr RgbaColor GRASS_TINT       = { 130, 210,  95, 255 };
    constexpr RgbaColor OAK_LEAVES_TINT  = { 112, 200,  74, 255 };
    constexpr RgbaColor BIRCH_TINT       = { 134, 204,  96, 255 };
    constexpr RgbaColor SPRUCE_TINT      = {  84, 152,  90, 255 };
    constexpr RgbaColor JUNGLE_TINT      = {  88, 212,  66, 255 };
    constexpr RgbaColor ACACIA_TINT      = { 164, 188,  72, 255 };
    constexpr RgbaColor DARK_OAK_TINT    = {  86, 166,  58, 255 };
    constexpr RgbaColor WATER_TINT       = {  95, 175, 255, 178 };
    constexpr RgbaColor ICE_TINT         = { 195, 232, 255, 205 };

    LayerBuilder b(zip, outTextures);

    // Base terrain textures
    const uint16_t tBedrock      = b.addSimple("bedrock.png");
    const uint16_t tStone        = b.addSimple("stone.png");
    const uint16_t tDirt         = b.addSimple("dirt.png");
    const uint16_t tGrassTop     = b.addTinted("grass_block_top.png", GRASS_TINT, false, false, "grass_block_top (tinted)");
    const uint16_t tGrassSide    = b.addComposited("grass_block_side.png", "grass_block_side_overlay.png", GRASS_TINT, "grass_block_side (composited)");
    const uint16_t tSnow         = b.addSimple("snow.png");
    const uint16_t tSnowSide     = b.addSimple("grass_block_snow.png");
    const uint16_t tPodzolTop    = b.addSimple("podzol_top.png");
    const uint16_t tPodzolSide   = b.addSimple("podzol_side.png");
    const uint16_t tMyceliumTop  = b.addSimple("mycelium_top.png");
    const uint16_t tMyceliumSide = b.addSimple("mycelium_side.png");
    const uint16_t tSand         = b.addSimple("sand.png");
    const uint16_t tRedSand      = b.addSimple("red_sand.png");
    const uint16_t tGravel       = b.addSimple("gravel.png");

    // Rocks & geology
    const uint16_t tDeepslate    = b.addSimple("deepslate.png");
    const uint16_t tCobbleDeep   = b.addSimple("cobbled_deepslate.png");
    const uint16_t tGranite      = b.addSimple("granite.png");
    const uint16_t tDiorite      = b.addSimple("diorite.png");
    const uint16_t tAndesite     = b.addSimple("andesite.png");
    const uint16_t tTuff         = b.addSimple("tuff.png");
    const uint16_t tCalcite      = b.addSimple("calcite.png");
    const uint16_t tClay         = b.addSimple("clay.png");
    const uint16_t tMud          = b.addSimple("mud.png");
    const uint16_t tMoss         = b.addSimple("moss_block.png");

    // Ice & fluids
    const uint16_t tIce          = b.addTinted("ice.png", ICE_TINT, true, false, "ice (translucent)");
    const uint16_t tPackedIce    = b.addSimple("packed_ice.png");
    const uint16_t tWater        = b.addTinted("water_still.png", WATER_TINT, true, false, "water_still (frame0 tinted)");
    const uint16_t tLava         = b.addSimple("lava_still.png");

    // Ores
    const uint16_t tCoalOre      = b.addSimple("coal_ore.png");
    const uint16_t tIronOre      = b.addSimple("iron_ore.png");
    const uint16_t tCopperOre    = b.addSimple("copper_ore.png");
    const uint16_t tGoldOre      = b.addSimple("gold_ore.png");
    const uint16_t tRedstoneOre  = b.addSimple("redstone_ore.png");
    const uint16_t tLapisOre     = b.addSimple("lapis_ore.png");
    const uint16_t tDiamondOre   = b.addSimple("diamond_ore.png");
    const uint16_t tEmeraldOre   = b.addSimple("emerald_ore.png");
    const uint16_t tDCoalOre     = b.addSimple("deepslate_coal_ore.png");
    const uint16_t tDIronOre     = b.addSimple("deepslate_iron_ore.png");
    const uint16_t tDCopperOre   = b.addSimple("deepslate_copper_ore.png");
    const uint16_t tDGoldOre     = b.addSimple("deepslate_gold_ore.png");
    const uint16_t tDRedstoneOre = b.addSimple("deepslate_redstone_ore.png");
    const uint16_t tDLapisOre    = b.addSimple("deepslate_lapis_ore.png");
    const uint16_t tDDiamondOre  = b.addSimple("deepslate_diamond_ore.png");
    const uint16_t tDEmeraldOre  = b.addSimple("deepslate_emerald_ore.png");

    // Woods (6 species)
    const uint16_t tOakLog       = b.addSimple("oak_log.png");
    const uint16_t tOakLogTop    = b.addSimple("oak_log_top.png");
    const uint16_t tOakLeaves    = b.addTinted("oak_leaves.png", OAK_LEAVES_TINT, false, true, "oak_leaves (tinted)");
    const uint16_t tOakPlanks    = b.addSimple("oak_planks.png");

    const uint16_t tBirchLog     = b.addSimple("birch_log.png");
    const uint16_t tBirchLogTop  = b.addSimple("birch_log_top.png");
    const uint16_t tBirchLeaves  = b.addTinted("birch_leaves.png", BIRCH_TINT, false, true, "birch_leaves (tinted)");
    const uint16_t tBirchPlanks  = b.addSimple("birch_planks.png");

    const uint16_t tSpruceLog    = b.addSimple("spruce_log.png");
    const uint16_t tSpruceLogTop = b.addSimple("spruce_log_top.png");
    const uint16_t tSpruceLeaves = b.addTinted("spruce_leaves.png", SPRUCE_TINT, false, true, "spruce_leaves (tinted)");
    const uint16_t tSprucePlanks = b.addSimple("spruce_planks.png");

    const uint16_t tJungleLog    = b.addSimple("jungle_log.png");
    const uint16_t tJungleLogTop = b.addSimple("jungle_log_top.png");
    const uint16_t tJungleLeaves = b.addTinted("jungle_leaves.png", JUNGLE_TINT, false, true, "jungle_leaves (tinted)");
    const uint16_t tJunglePlanks = b.addSimple("jungle_planks.png");

    const uint16_t tAcaciaLog    = b.addSimple("acacia_log.png");
    const uint16_t tAcaciaLogTop = b.addSimple("acacia_log_top.png");
    const uint16_t tAcaciaLeaves = b.addTinted("acacia_leaves.png", ACACIA_TINT, false, true, "acacia_leaves (tinted)");
    const uint16_t tAcaciaPlanks = b.addSimple("acacia_planks.png");

    const uint16_t tDarkOakLog    = b.addSimple("dark_oak_log.png");
    const uint16_t tDarkOakLogTop = b.addSimple("dark_oak_log_top.png");
    const uint16_t tDarkOakLeaves = b.addTinted("dark_oak_leaves.png", DARK_OAK_TINT, false, true, "dark_oak_leaves (tinted)");
    const uint16_t tDarkOakPlanks = b.addSimple("dark_oak_planks.png");

    // Building & functional
    const uint16_t tCobble       = b.addSimple("cobblestone.png");
    const uint16_t tStoneBricks  = b.addSimple("stone_bricks.png");
    const uint16_t tBricks       = b.addSimple("bricks.png");
    const uint16_t tSandstone    = b.addSimple("sandstone.png");
    const uint16_t tSandstoneTop = b.addSimple("sandstone_top.png");
    const uint16_t tSandstoneBot = b.addSimple("sandstone_bottom.png");
    const uint16_t tTerracotta   = b.addSimple("terracotta.png");
    const uint16_t tObsidian     = b.addSimple("obsidian.png");
    const uint16_t tNetherrack   = b.addSimple("netherrack.png");
    const uint16_t tGlass        = b.addSimple("glass.png", true);
    const uint16_t tGlowstone    = b.addSimple("glowstone.png");
    const uint16_t tBookshelf    = b.addSimple("bookshelf.png");
    const uint16_t tCraftTop     = b.addSimple("crafting_table_top.png");
    const uint16_t tCraftFront   = b.addSimple("crafting_table_front.png");
    const uint16_t tCraftSide    = b.addSimple("crafting_table_side.png");
    const uint16_t tFurnaceFront = b.addSimple("furnace_front.png");
    const uint16_t tFurnaceSide  = b.addSimple("furnace_side.png");
    const uint16_t tFurnaceTop   = b.addSimple("furnace_top.png");
    const uint16_t tTntSide      = b.addSimple("tnt_side.png");
    const uint16_t tTntTop       = b.addSimple("tnt_top.png");
    const uint16_t tTntBottom    = b.addSimple("tnt_bottom.png");
    const uint16_t tCactusSide   = b.addSimple("cactus_side.png");
    const uint16_t tCactusTop    = b.addSimple("cactus_top.png");
    const uint16_t tCactusBot    = b.addSimple("cactus_bottom.png");

    // CrossQuad vegetation & lights
    const uint16_t tShortGrass   = b.addTinted("short_grass.png", GRASS_TINT, false, true, "short_grass (tinted)");
    const uint16_t tPoppy        = b.addSimple("poppy.png", true);
    const uint16_t tDandelion    = b.addSimple("dandelion.png", true);
    const uint16_t tBlueOrchid   = b.addSimple("blue_orchid.png", true);
    const uint16_t tOxeyeDaisy   = b.addSimple("oxeye_daisy.png", true);
    const uint16_t tSugarCane    = b.addTinted("sugar_cane.png", GRASS_TINT, false, true, "sugar_cane (tinted)");
    const uint16_t tTorch        = b.addSimple("torch.png", true);

    // Register base terrain
    outRegistry.registerBlock(makeCube(Block::Bedrock,   "Bedrock",    "minecraft:bedrock",        allFaces(tBedrock)));
    outRegistry.registerBlock(makeCube(Block::Stone,     "Stone",      "minecraft:stone",          allFaces(tStone)));
    outRegistry.registerBlock(makeCube(Block::Dirt,      "Dirt",       "minecraft:dirt",           allFaces(tDirt)));
    outRegistry.registerBlock(makeCube(Block::Grass,     "Grass",      "minecraft:grass_block",    topBottomSides(tGrassTop, tDirt, tGrassSide)));
    outRegistry.registerBlock(makeCube(Block::SnowGrass, "Snow Grass", "minecraft:grass_block_snow", topBottomSides(tSnow, tDirt, tSnowSide)));
    outRegistry.registerBlock(makeCube(Block::Podzol,    "Podzol",     "minecraft:podzol",         topBottomSides(tPodzolTop, tDirt, tPodzolSide)));
    outRegistry.registerBlock(makeCube(Block::Mycelium,  "Mycelium",   "minecraft:mycelium",       topBottomSides(tMyceliumTop, tDirt, tMyceliumSide)));
    outRegistry.registerBlock(makeCube(Block::Sand,      "Sand",       "minecraft:sand",           allFaces(tSand)));
    outRegistry.registerBlock(makeCube(Block::RedSand,   "Red Sand",   "minecraft:red_sand",       allFaces(tRedSand)));
    outRegistry.registerBlock(makeCube(Block::Gravel,    "Gravel",     "minecraft:gravel",         allFaces(tGravel)));

    // Rocks & geology
    outRegistry.registerBlock(makeCube(Block::Deepslate,        "Deepslate",         "minecraft:deepslate",         allFaces(tDeepslate)));
    outRegistry.registerBlock(makeCube(Block::CobbledDeepslate, "Cobbled Deepslate", "minecraft:cobbled_deepslate", allFaces(tCobbleDeep)));
    outRegistry.registerBlock(makeCube(Block::Granite,          "Granite",           "minecraft:granite",           allFaces(tGranite)));
    outRegistry.registerBlock(makeCube(Block::Diorite,          "Diorite",           "minecraft:diorite",           allFaces(tDiorite)));
    outRegistry.registerBlock(makeCube(Block::Andesite,         "Andesite",          "minecraft:andesite",          allFaces(tAndesite)));
    outRegistry.registerBlock(makeCube(Block::Tuff,             "Tuff",              "minecraft:tuff",              allFaces(tTuff)));
    outRegistry.registerBlock(makeCube(Block::Calcite,          "Calcite",           "minecraft:calcite",           allFaces(tCalcite)));
    outRegistry.registerBlock(makeCube(Block::Clay,             "Clay",              "minecraft:clay",              allFaces(tClay)));
    outRegistry.registerBlock(makeCube(Block::Mud,              "Mud",               "minecraft:mud",               allFaces(tMud)));
    outRegistry.registerBlock(makeCube(Block::MossBlock,        "Moss Block",        "minecraft:moss_block",        allFaces(tMoss)));

    // Snow, ice & fluids
    outRegistry.registerBlock(makeCube(Block::Snow,      "Snow",       "minecraft:snow_block", allFaces(tSnow)));
    outRegistry.registerBlock(makeCube(Block::PackedIce, "Packed Ice", "minecraft:packed_ice", allFaces(tPackedIce)));
    {
        BlockDef ice{};
        ice.id           = Block::Ice;
        ice.name         = "Ice";
        ice.namespacedId = "minecraft:ice";
        ice.renderLayer  = BlockRenderLayer::Transparent;
        ice.shape        = BlockShape::Cube;
        ice.isSolid      = false;
        ice.castsAO      = false;
        ice.selectable   = true;
        ice.cullSameType = true;
        ice.faceLayers   = allFaces(tIce);
        outRegistry.registerBlock(ice);
    }
    {
        BlockDef water{};
        water.id           = Block::Water;
        water.name         = "Water";
        water.namespacedId = "minecraft:water";
        water.renderLayer  = BlockRenderLayer::Transparent;
        water.shape        = BlockShape::Cube;
        water.isSolid      = false;
        water.castsAO      = false;
        water.selectable   = false;
        water.cullSameType = true;
        water.faceLayers   = allFaces(tWater);
        outRegistry.registerBlock(water);
    }
    {
        BlockDef lava = makeCube(Block::Lava, "Lava", "minecraft:lava", allFaces(tLava), 15);
        lava.selectable   = false;
        lava.castsAO      = false;
        lava.cullSameType = true;
        outRegistry.registerBlock(lava);
    }

    // Ores
    outRegistry.registerBlock(makeCube(Block::CoalOre,              "Coal Ore",               "minecraft:coal_ore",               allFaces(tCoalOre)));
    outRegistry.registerBlock(makeCube(Block::IronOre,              "Iron Ore",               "minecraft:iron_ore",               allFaces(tIronOre)));
    outRegistry.registerBlock(makeCube(Block::CopperOre,            "Copper Ore",             "minecraft:copper_ore",             allFaces(tCopperOre)));
    outRegistry.registerBlock(makeCube(Block::GoldOre,              "Gold Ore",               "minecraft:gold_ore",               allFaces(tGoldOre)));
    outRegistry.registerBlock(makeCube(Block::RedstoneOre,          "Redstone Ore",           "minecraft:redstone_ore",           allFaces(tRedstoneOre)));
    outRegistry.registerBlock(makeCube(Block::LapisOre,             "Lapis Ore",              "minecraft:lapis_ore",              allFaces(tLapisOre)));
    outRegistry.registerBlock(makeCube(Block::DiamondOre,           "Diamond Ore",            "minecraft:diamond_ore",            allFaces(tDiamondOre)));
    outRegistry.registerBlock(makeCube(Block::EmeraldOre,           "Emerald Ore",            "minecraft:emerald_ore",            allFaces(tEmeraldOre)));
    outRegistry.registerBlock(makeCube(Block::DeepslateCoalOre,     "Deepslate Coal Ore",     "minecraft:deepslate_coal_ore",     allFaces(tDCoalOre)));
    outRegistry.registerBlock(makeCube(Block::DeepslateIronOre,     "Deepslate Iron Ore",     "minecraft:deepslate_iron_ore",     allFaces(tDIronOre)));
    outRegistry.registerBlock(makeCube(Block::DeepslateCopperOre,   "Deepslate Copper Ore",   "minecraft:deepslate_copper_ore",   allFaces(tDCopperOre)));
    outRegistry.registerBlock(makeCube(Block::DeepslateGoldOre,     "Deepslate Gold Ore",     "minecraft:deepslate_gold_ore",     allFaces(tDGoldOre)));
    outRegistry.registerBlock(makeCube(Block::DeepslateRedstoneOre, "Deepslate Redstone Ore", "minecraft:deepslate_redstone_ore", allFaces(tDRedstoneOre)));
    outRegistry.registerBlock(makeCube(Block::DeepslateLapisOre,    "Deepslate Lapis Ore",    "minecraft:deepslate_lapis_ore",    allFaces(tDLapisOre)));
    outRegistry.registerBlock(makeCube(Block::DeepslateDiamondOre,  "Deepslate Diamond Ore",  "minecraft:deepslate_diamond_ore",  allFaces(tDDiamondOre)));
    outRegistry.registerBlock(makeCube(Block::DeepslateEmeraldOre,  "Deepslate Emerald Ore",  "minecraft:deepslate_emerald_ore",  allFaces(tDEmeraldOre)));

    // Woods
    outRegistry.registerBlock(makeCube(Block::OakLog,        "Oak Log",         "minecraft:oak_log",        topBottomSides(tOakLogTop, tOakLogTop, tOakLog)));
    outRegistry.registerBlock(makeLeaves(Block::OakLeaves,   "Oak Leaves",      "minecraft:oak_leaves",     tOakLeaves));
    outRegistry.registerBlock(makeCube(Block::OakPlanks,     "Oak Planks",      "minecraft:oak_planks",     allFaces(tOakPlanks)));
    outRegistry.registerBlock(makeCube(Block::BirchLog,      "Birch Log",       "minecraft:birch_log",      topBottomSides(tBirchLogTop, tBirchLogTop, tBirchLog)));
    outRegistry.registerBlock(makeLeaves(Block::BirchLeaves, "Birch Leaves",    "minecraft:birch_leaves",   tBirchLeaves));
    outRegistry.registerBlock(makeCube(Block::BirchPlanks,   "Birch Planks",    "minecraft:birch_planks",   allFaces(tBirchPlanks)));
    outRegistry.registerBlock(makeCube(Block::SpruceLog,     "Spruce Log",      "minecraft:spruce_log",     topBottomSides(tSpruceLogTop, tSpruceLogTop, tSpruceLog)));
    outRegistry.registerBlock(makeLeaves(Block::SpruceLeaves,"Spruce Leaves",   "minecraft:spruce_leaves",  tSpruceLeaves));
    outRegistry.registerBlock(makeCube(Block::SprucePlanks,  "Spruce Planks",   "minecraft:spruce_planks",  allFaces(tSprucePlanks)));
    outRegistry.registerBlock(makeCube(Block::JungleLog,     "Jungle Log",      "minecraft:jungle_log",     topBottomSides(tJungleLogTop, tJungleLogTop, tJungleLog)));
    outRegistry.registerBlock(makeLeaves(Block::JungleLeaves,"Jungle Leaves",   "minecraft:jungle_leaves",  tJungleLeaves));
    outRegistry.registerBlock(makeCube(Block::JunglePlanks,  "Jungle Planks",   "minecraft:jungle_planks",  allFaces(tJunglePlanks)));
    outRegistry.registerBlock(makeCube(Block::AcaciaLog,     "Acacia Log",      "minecraft:acacia_log",     topBottomSides(tAcaciaLogTop, tAcaciaLogTop, tAcaciaLog)));
    outRegistry.registerBlock(makeLeaves(Block::AcaciaLeaves,"Acacia Leaves",   "minecraft:acacia_leaves",  tAcaciaLeaves));
    outRegistry.registerBlock(makeCube(Block::AcaciaPlanks,  "Acacia Planks",   "minecraft:acacia_planks",  allFaces(tAcaciaPlanks)));
    outRegistry.registerBlock(makeCube(Block::DarkOakLog,    "Dark Oak Log",    "minecraft:dark_oak_log",   topBottomSides(tDarkOakLogTop, tDarkOakLogTop, tDarkOakLog)));
    outRegistry.registerBlock(makeLeaves(Block::DarkOakLeaves,"Dark Oak Leaves","minecraft:dark_oak_leaves",tDarkOakLeaves));
    outRegistry.registerBlock(makeCube(Block::DarkOakPlanks, "Dark Oak Planks", "minecraft:dark_oak_planks",allFaces(tDarkOakPlanks)));

    // Building & functional
    outRegistry.registerBlock(makeCube(Block::Cobblestone,   "Cobblestone",    "minecraft:cobblestone",    allFaces(tCobble)));
    outRegistry.registerBlock(makeCube(Block::StoneBricks,   "Stone Bricks",   "minecraft:stone_bricks",   allFaces(tStoneBricks)));
    outRegistry.registerBlock(makeCube(Block::Bricks,        "Bricks",         "minecraft:bricks",         allFaces(tBricks)));
    outRegistry.registerBlock(makeCube(Block::Sandstone,     "Sandstone",      "minecraft:sandstone",      topBottomSides(tSandstoneTop, tSandstoneBot, tSandstone)));
    outRegistry.registerBlock(makeCube(Block::Terracotta,    "Terracotta",     "minecraft:terracotta",     allFaces(tTerracotta)));
    outRegistry.registerBlock(makeCube(Block::Obsidian,      "Obsidian",       "minecraft:obsidian",       allFaces(tObsidian)));
    outRegistry.registerBlock(makeCube(Block::Netherrack,    "Netherrack",     "minecraft:netherrack",     allFaces(tNetherrack)));
    {
        BlockDef glass{};
        glass.id           = Block::Glass;
        glass.name         = "Glass";
        glass.namespacedId = "minecraft:glass";
        glass.renderLayer  = BlockRenderLayer::AlphaTest;
        glass.shape        = BlockShape::Cube;
        glass.isSolid      = false;
        glass.castsAO      = false;
        glass.selectable   = true;
        glass.cullSameType = true;
        glass.faceLayers   = allFaces(tGlass);
        outRegistry.registerBlock(glass);
    }
    outRegistry.registerBlock(makeCube(Block::Glowstone,     "Glowstone",      "minecraft:glowstone",      allFaces(tGlowstone), 15));
    outRegistry.registerBlock(makeCube(Block::Bookshelf,     "Bookshelf",      "minecraft:bookshelf",      topBottomSides(tOakPlanks, tOakPlanks, tBookshelf)));
    outRegistry.registerBlock(makeCube(Block::CraftingTable, "Crafting Table", "minecraft:crafting_table", frontTopBottomSide(tCraftFront, tCraftTop, tOakPlanks, tCraftSide)));
    outRegistry.registerBlock(makeCube(Block::Furnace,       "Furnace",        "minecraft:furnace",        frontTopBottomSide(tFurnaceFront, tFurnaceTop, tFurnaceTop, tFurnaceSide)));
    outRegistry.registerBlock(makeCube(Block::TNT,           "TNT",            "minecraft:tnt",            topBottomSides(tTntTop, tTntBottom, tTntSide)));
    outRegistry.registerBlock(makeCube(Block::Cactus,        "Cactus",         "minecraft:cactus",         topBottomSides(tCactusTop, tCactusBot, tCactusSide)));

    // CrossQuad flora & lights
    outRegistry.registerBlock(makeCross(Block::ShortGrass, "Short Grass", "minecraft:short_grass", tShortGrass));
    outRegistry.registerBlock(makeCross(Block::Poppy,      "Poppy",       "minecraft:poppy",       tPoppy));
    outRegistry.registerBlock(makeCross(Block::Dandelion,  "Dandelion",   "minecraft:dandelion",   tDandelion));
    outRegistry.registerBlock(makeCross(Block::BlueOrchid, "Blue Orchid", "minecraft:blue_orchid", tBlueOrchid));
    outRegistry.registerBlock(makeCross(Block::OxeyeDaisy, "Oxeye Daisy", "minecraft:oxeye_daisy", tOxeyeDaisy));
    outRegistry.registerBlock(makeCross(Block::SugarCane,  "Sugar Cane",  "minecraft:sugar_cane",  tSugarCane));
    outRegistry.registerBlock(makeCross(Block::Torch,      "Torch",       "minecraft:torch",       tTorch, 15));

    // Aliases for Minecraft 1.20.1 compatibility (M8 readiness)
    outRegistry.registerAlias("minecraft:grass", Block::ShortGrass);
    outRegistry.registerAlias("minecraft:tall_grass", Block::ShortGrass);
    outRegistry.registerAlias("minecraft:fern", Block::ShortGrass);
    outRegistry.registerAlias("minecraft:snow", Block::Snow);

    log::info("Loaded Quadral texture pack: %u layers (%ux%u), %zu block types",
              outTextures.layerCount, outTextures.tileSize, outTextures.tileSize, outRegistry.count());
    return opened;
}

} // namespace voxel
