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

constexpr uint32_t TILE_SIZE = 16;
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
            const bool magenta = (((x / 4) + (y / 4)) & 1) == 0;
            const size_t idx   = (static_cast<size_t>(y) * TILE_SIZE + x) * 4;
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
    const std::string fullPath = std::string(BLOCK_TEX_PREFIX) + pngName;
    if (!zip.extractFile(fullPath, compressed)) {
        log::warn("Texture not found in ZIP: %s", fullPath.c_str());
        return false;
    }

    int w = 0;
    int h = 0;
    int channels = 0;
    stbi_uc* decoded = stbi_load_from_memory(
        compressed.data(), static_cast<int>(compressed.size()), &w, &h, &channels, 4);
    if (!decoded || w <= 0 || h <= 0) {
        log::warn("Failed to decode PNG: %s", pngName.c_str());
        if (decoded) stbi_image_free(decoded);
        return false;
    }

    // Handle Minecraft animated vertical strips (e.g. water_still.png 16x256 -> top 16x16 frame)
    int srcHeight = h;
    if (h > w && (h % w) == 0) {
        srcHeight = w;
    }

    // Nearest-neighbor copy/resample to TILE_SIZE x TILE_SIZE
    for (uint32_t dy = 0; dy < TILE_SIZE; ++dy) {
        const uint32_t sy = (dy * static_cast<uint32_t>(srcHeight)) / TILE_SIZE;
        for (uint32_t dx = 0; dx < TILE_SIZE; ++dx) {
            const uint32_t sx = (dx * static_cast<uint32_t>(w)) / TILE_SIZE;
            const size_t srcIdx = (static_cast<size_t>(sy) * static_cast<size_t>(w) + sx) * 4;
            const size_t dstIdx = (static_cast<size_t>(dy) * TILE_SIZE + dx) * 4;
            outTile[dstIdx + 0] = decoded[srcIdx + 0];
            outTile[dstIdx + 1] = decoded[srcIdx + 1];
            outTile[dstIdx + 2] = decoded[srcIdx + 2];
            outTile[dstIdx + 3] = decoded[srcIdx + 3];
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
        m_out.tileSize = TILE_SIZE;
        m_out.layerCount = 0;
        m_out.layerNames.clear();
        m_out.layerIsAlphaTest.clear();
        m_out.pixels.clear();

        // Layer 0: Missing texture checkerboard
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

} // namespace

bool loadQuadralTexturePack(const std::string& zipPath,
                            BlockRegistry&     outRegistry,
                            TexturePackData&   outTextures) {
    ZipReader zip;
    const bool opened = zip.open(zipPath);
    if (!opened) {
        log::warn("Proceeding with fallback missing-texture tiles");
    }

    // Tuned biome tints calibrated against Quadral 1.21.4 neutral-gray textures
    constexpr RgbaColor GRASS_TINT  = { 130, 210, 95,  255 };
    constexpr RgbaColor LEAVES_TINT = { 112, 200, 74,  255 };
    constexpr RgbaColor WATER_TINT  = { 95,  175, 255, 178 };

    LayerBuilder builder(zip, outTextures);

    const uint16_t texBedrock    = builder.addSimple("bedrock.png");
    const uint16_t texStone      = builder.addSimple("stone.png");
    const uint16_t texDirt       = builder.addSimple("dirt.png");
    const uint16_t texGrassTop   = builder.addTinted("grass_block_top.png", GRASS_TINT, false, false, "grass_block_top (tinted)");
    const uint16_t texGrassSide  = builder.addComposited("grass_block_side.png", "grass_block_side_overlay.png", GRASS_TINT, "grass_block_side (composited)");
    const uint16_t texSnow       = builder.addSimple("snow.png");
    const uint16_t texSnowSide   = builder.addSimple("grass_block_snow.png");
    const uint16_t texSand       = builder.addSimple("sand.png");
    const uint16_t texGravel     = builder.addSimple("gravel.png");
    const uint16_t texClay       = builder.addSimple("clay.png");
    const uint16_t texWater      = builder.addTinted("water_still.png", WATER_TINT, true, false, "water_still (frame0 tinted)");
    const uint16_t texOakLogSide = builder.addSimple("oak_log.png");
    const uint16_t texOakLogTop  = builder.addSimple("oak_log_top.png");
    const uint16_t texOakLeaves  = builder.addTinted("oak_leaves.png", LEAVES_TINT, false, true, "oak_leaves (tinted)");
    const uint16_t texCobble     = builder.addSimple("cobblestone.png");
    const uint16_t texOakPlanks  = builder.addSimple("oak_planks.png");
    const uint16_t texCoalOre    = builder.addSimple("coal_ore.png");
    const uint16_t texIronOre    = builder.addSimple("iron_ore.png");

    outRegistry.registerBlock({ Block::Bedrock,     "Bedrock",     BlockRenderLayer::Opaque,      true,  true,  allFaces(texBedrock) });
    outRegistry.registerBlock({ Block::Stone,       "Stone",       BlockRenderLayer::Opaque,      true,  true,  allFaces(texStone) });
    outRegistry.registerBlock({ Block::Dirt,        "Dirt",        BlockRenderLayer::Opaque,      true,  true,  allFaces(texDirt) });
    outRegistry.registerBlock({ Block::Grass,       "Grass",       BlockRenderLayer::Opaque,      true,  true,  topBottomSides(texGrassTop, texDirt, texGrassSide) });
    outRegistry.registerBlock({ Block::SnowGrass,   "SnowGrass",   BlockRenderLayer::Opaque,      true,  true,  topBottomSides(texSnow, texDirt, texSnowSide) });
    outRegistry.registerBlock({ Block::Sand,        "Sand",        BlockRenderLayer::Opaque,      true,  true,  allFaces(texSand) });
    outRegistry.registerBlock({ Block::Gravel,      "Gravel",      BlockRenderLayer::Opaque,      true,  true,  allFaces(texGravel) });
    outRegistry.registerBlock({ Block::Clay,        "Clay",        BlockRenderLayer::Opaque,      true,  true,  allFaces(texClay) });
    outRegistry.registerBlock({ Block::Snow,        "Snow",        BlockRenderLayer::Opaque,      true,  true,  allFaces(texSnow) });
    outRegistry.registerBlock({ Block::Water,       "Water",       BlockRenderLayer::Transparent, false, false, allFaces(texWater) });
    outRegistry.registerBlock({ Block::OakLog,      "OakLog",      BlockRenderLayer::Opaque,      true,  true,  topBottomSides(texOakLogTop, texOakLogTop, texOakLogSide) });
    outRegistry.registerBlock({ Block::OakLeaves,   "OakLeaves",   BlockRenderLayer::AlphaTest,   false, true,  allFaces(texOakLeaves) });
    outRegistry.registerBlock({ Block::Cobblestone, "Cobblestone", BlockRenderLayer::Opaque,      true,  true,  allFaces(texCobble) });
    outRegistry.registerBlock({ Block::OakPlanks,   "OakPlanks",   BlockRenderLayer::Opaque,      true,  true,  allFaces(texOakPlanks) });
    outRegistry.registerBlock({ Block::CoalOre,     "CoalOre",     BlockRenderLayer::Opaque,      true,  true,  allFaces(texCoalOre) });
    outRegistry.registerBlock({ Block::IronOre,     "IronOre",     BlockRenderLayer::Opaque,      true,  true,  allFaces(texIronOre) });

    log::info("Loaded Quadral texture pack: %u layers (%ux%u), %zu block types",
              outTextures.layerCount, outTextures.tileSize, outTextures.tileSize, outRegistry.count());
    return opened;
}

} // namespace voxel
