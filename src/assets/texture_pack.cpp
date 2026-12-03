#include "assets/texture_pack.h"
#include "assets/mc_block_catalog.h"
#include "assets/mini_json.h"
#include "assets/pack_archive.h"
#include "core/log.h"
#include "io/world_codec.h"

#define STB_IMAGE_IMPLEMENTATION
#pragma warning(push, 0)
#include <stb_image.h>
#pragma warning(pop)

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <optional>
#include <unordered_map>

namespace voxel {

namespace {

constexpr const char* ENGINE_BLOCK_PREFIX = "textures/blocks/";
constexpr const char* MC_BLOCK_PREFIX     = "assets/minecraft/textures/block/";

using RgbaColor   = CatalogRgba;
using FaceTexSpec = CatalogFaceSpec;
using BlockSpec   = CatalogBlockSpec;

const char* blockPrefixForFormat(ResourcePackFormat fmt) noexcept {
    return (fmt == ResourcePackFormat::EngineNativeV1) ? ENGINE_BLOCK_PREFIX : MC_BLOCK_PREFIX;
}

bool parseHexColor(std::string_view hex, RgbaColor& outColor, bool& outHasAlpha) {
    if (!hex.empty() && hex.front() == '#') {
        hex.remove_prefix(1);
    }
    if (hex.size() != 6 && hex.size() != 8) {
        return false;
    }
    auto hexByte = [&](size_t pos, uint8_t& out) -> bool {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
            return -1;
        };
        const int hi = nibble(hex[pos]);
        const int lo = nibble(hex[pos + 1]);
        if (hi < 0 || lo < 0) return false;
        out = static_cast<uint8_t>((hi << 4) | lo);
        return true;
    };

    if (!hexByte(0, outColor.r) || !hexByte(2, outColor.g) || !hexByte(4, outColor.b)) {
        return false;
    }
    if (hex.size() == 8) {
        if (!hexByte(6, outColor.a)) return false;
        outHasAlpha = true;
    } else {
        outColor.a  = 255;
        outHasAlpha = false;
    }
    return true;
}

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::vector<uint8_t> makeMissingTile(uint32_t tileSize) {
    std::vector<uint8_t> px(static_cast<size_t>(tileSize) * tileSize * 4u, 255u);
    const uint32_t cell = std::max<uint32_t>(1u, tileSize / 4u);
    for (uint32_t y = 0; y < tileSize; ++y) {
        for (uint32_t x = 0; x < tileSize; ++x) {
            const bool   magenta = (((x / cell) + (y / cell)) & 1u) == 0u;
            const size_t idx     = (static_cast<size_t>(y) * tileSize + x) * 4u;
            px[idx + 0] = magenta ? 245 : 22;
            px[idx + 1] = magenta ? 30  : 22;
            px[idx + 2] = magenta ? 235 : 22;
            px[idx + 3] = 255;
        }
    }
    return px;
}

void resampleTileRgba(const uint8_t*       src,
                      uint32_t             srcW,
                      uint32_t             srcH,
                      uint32_t             dstSize,
                      TextureFilterMode    filter,
                      std::vector<uint8_t>& outDst) {
    outDst.resize(static_cast<size_t>(dstSize) * dstSize * 4u);
    if (srcW == dstSize && srcH == dstSize) {
        std::memcpy(outDst.data(), src, outDst.size());
        return;
    }

    const bool useBilinear = (filter == TextureFilterMode::Linear) || (srcW > dstSize) || (srcH > dstSize);
    if (!useBilinear) {
        for (uint32_t dy = 0; dy < dstSize; ++dy) {
            const uint32_t sy = (dy * srcH) / dstSize;
            for (uint32_t dx = 0; dx < dstSize; ++dx) {
                const uint32_t sx     = (dx * srcW) / dstSize;
                const size_t   srcIdx = (static_cast<size_t>(sy) * srcW + sx) * 4u;
                const size_t   dstIdx = (static_cast<size_t>(dy) * dstSize + dx) * 4u;
                outDst[dstIdx + 0] = src[srcIdx + 0];
                outDst[dstIdx + 1] = src[srcIdx + 1];
                outDst[dstIdx + 2] = src[srcIdx + 2];
                outDst[dstIdx + 3] = src[srcIdx + 3];
            }
        }
        return;
    }

    // Smooth bilinear resampling for stylized linear packs or downscaling
    const float scaleX = static_cast<float>(srcW) / static_cast<float>(dstSize);
    const float scaleY = static_cast<float>(srcH) / static_cast<float>(dstSize);
    for (uint32_t dy = 0; dy < dstSize; ++dy) {
        const float fy = (static_cast<float>(dy) + 0.5f) * scaleY - 0.5f;
        const int   y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, static_cast<int>(srcH) - 1);
        const int   y1 = std::clamp(y0 + 1, 0, static_cast<int>(srcH) - 1);
        const float ty = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);

        for (uint32_t dx = 0; dx < dstSize; ++dx) {
            const float fx = (static_cast<float>(dx) + 0.5f) * scaleX - 0.5f;
            const int   x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, static_cast<int>(srcW) - 1);
            const int   x1 = std::clamp(x0 + 1, 0, static_cast<int>(srcW) - 1);
            const float tx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);

            const size_t i00 = (static_cast<size_t>(y0) * srcW + static_cast<size_t>(x0)) * 4u;
            const size_t i10 = (static_cast<size_t>(y0) * srcW + static_cast<size_t>(x1)) * 4u;
            const size_t i01 = (static_cast<size_t>(y1) * srcW + static_cast<size_t>(x0)) * 4u;
            const size_t i11 = (static_cast<size_t>(y1) * srcW + static_cast<size_t>(x1)) * 4u;

            const size_t dstIdx = (static_cast<size_t>(dy) * dstSize + dx) * 4u;
            for (int c = 0; c < 4; ++c) {
                const float top = static_cast<float>(src[i00 + c]) * (1.0f - tx) +
                                  static_cast<float>(src[i10 + c]) * tx;
                const float bot = static_cast<float>(src[i01 + c]) * (1.0f - tx) +
                                  static_cast<float>(src[i11 + c]) * tx;
                const float val = top * (1.0f - ty) + bot * ty;
                outDst[dstIdx + c] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(val)), 0, 255));
            }
        }
    }
}

bool decodeTileFromArchive(const IPackArchive&   archive,
                           ResourcePackFormat    format,
                           const std::string&    pngName,
                           uint32_t              tileSize,
                           TextureFilterMode     filter,
                           std::vector<uint8_t>& outTile) {
    if (pngName.empty() || !archive.isOpen()) return false;

    std::vector<uint8_t> compressed;
    const std::string    fullPath = std::string(blockPrefixForFormat(format)) + pngName;
    if (!archive.readFile(fullPath, compressed)) {
        return false;
    }

    int      w = 0, h = 0, channels = 0;
    stbi_uc* decoded = stbi_load_from_memory(
        compressed.data(), static_cast<int>(compressed.size()), &w, &h, &channels, 4);
    if (!decoded || w <= 0 || h <= 0) {
        log::warn("Failed to decode PNG: %s", fullPath.c_str());
        if (decoded) stbi_image_free(decoded);
        return false;
    }

    // Animated vertical strips (e.g. water_still.png 16x256, lava_still.png 32x640) -> top frame
    int srcHeight = h;
    if (h > w && (h % w) == 0) {
        srcHeight = w;
    }

    resampleTileRgba(decoded, static_cast<uint32_t>(w), static_cast<uint32_t>(srcHeight),
                     tileSize, filter, outTile);

    stbi_image_free(decoded);
    return true;
}

void applyTint(std::vector<uint8_t>& tile, RgbaColor tint, bool overrideAlpha) {
    for (size_t i = 0; i < tile.size(); i += 4) {
        tile[i + 0] = static_cast<uint8_t>((static_cast<uint32_t>(tile[i + 0]) * tint.r) / 255u);
        tile[i + 1] = static_cast<uint8_t>((static_cast<uint32_t>(tile[i + 1]) * tint.g) / 255u);
        tile[i + 2] = static_cast<uint8_t>((static_cast<uint32_t>(tile[i + 2]) * tint.b) / 255u);
        if (overrideAlpha) {
            tile[i + 3] = tint.a;
        }
    }
}

std::vector<uint8_t> compositeOverlay(const std::vector<uint8_t>& base, const std::vector<uint8_t>& overlay) {
    std::vector<uint8_t> out = base;
    const size_t         n   = std::min(base.size(), overlay.size());
    for (size_t i = 0; i < n; i += 4) {
        const uint32_t a    = overlay[i + 3];
        const uint32_t invA = 255u - a;
        out[i + 0] = static_cast<uint8_t>((overlay[i + 0] * a + base[i + 0] * invA) / 255u);
        out[i + 1] = static_cast<uint8_t>((overlay[i + 1] * a + base[i + 1] * invA) / 255u);
        out[i + 2] = static_cast<uint8_t>((overlay[i + 2] * a + base[i + 2] * invA) / 255u);
        out[i + 3] = 255;
    }
    return out;
}

bool resolveEffectiveMcTint(const IPackArchive* archive, ResourcePackFormat format, PackTintMode mode) {
    if (mode == PackTintMode::McGrayscale) return true;
    if (mode == PackTintMode::None)        return false;
    // PackTintMode::Auto: inspect whether grass_block_side_overlay.png exists in the archive
    if (!archive || !archive->isOpen()) return (format == ResourcePackFormat::MinecraftLegacy);
    return archive->hasFile(std::string(blockPrefixForFormat(format)) + "grass_block_side_overlay.png");
}

class LayerBuilder {
public:
    LayerBuilder(const PackArchiveLoadDesc& desc,
                 uint32_t                   tileSize,
                 bool                       primaryUseMcTint,
                 bool                       fallbackUseMcTint,
                 TexturePackData&           out)
        : m_desc(desc),
          m_tileSize(tileSize),
          m_primaryUseMcTint(primaryUseMcTint),
          m_fallbackUseMcTint(fallbackUseMcTint),
          m_out(out) {
        m_out.tileSize   = tileSize;
        m_out.filter     = desc.filter;
        m_out.layerCount = 0;
        m_out.layerNames.clear();
        m_out.layerIsAlphaTest.clear();
        m_out.pixels.clear();
        appendLayer("missing", makeMissingTile(tileSize), false);
    }

    uint16_t buildFaceLayer(const FaceTexSpec& spec) {
        if (spec.png.empty()) return 0;

        // Decode base texture through 3-tier fallback chain: Primary -> Fallback -> Missing
        std::vector<uint8_t> baseTile;
        bool                 fromPrimary = false;
        bool                 loaded      = false;

        if (m_desc.primaryArchive && m_desc.primaryArchive->isOpen()) {
            loaded = decodeTileFromArchive(*m_desc.primaryArchive, m_desc.primaryFormat,
                                           spec.png, m_tileSize, m_desc.filter, baseTile);
            fromPrimary = loaded;
        }
        if (!loaded && m_desc.fallbackArchive && m_desc.fallbackArchive->isOpen()) {
            loaded = decodeTileFromArchive(*m_desc.fallbackArchive, m_desc.fallbackFormat,
                                           spec.png, m_tileSize, m_desc.filter, baseTile);
            fromPrimary = false;
        }
        if (!loaded) {
            return 0;
        }

        const bool tierUsesMcTint = fromPrimary ? m_primaryUseMcTint : m_fallbackUseMcTint;
        const bool shouldTint     = spec.explicitTint || (spec.mcDefaultTint && tierUsesMcTint);

        // Compute cache key so identical layers are shared cleanly
        std::string cacheKey;
        cacheKey.reserve(96);
        cacheKey.append(fromPrimary ? "P|" : "F|");
        cacheKey.append(spec.png);
        cacheKey.push_back('|');
        cacheKey.append(spec.overlayPng);
        cacheKey.push_back('|');
        cacheKey.push_back(shouldTint ? '1' : '0');
        if (shouldTint) {
            char tintBuf[32];
            std::snprintf(tintBuf, sizeof(tintBuf), ":%02x%02x%02x%02x:%d",
                          spec.tint.r, spec.tint.g, spec.tint.b, spec.tint.a,
                          spec.overrideAlpha ? 1 : 0);
            cacheKey.append(tintBuf);
        }
        cacheKey.append(spec.isAlphaTest ? "|A" : "|O");

        if (auto it = m_cache.find(cacheKey); it != m_cache.end()) {
            return it->second;
        }

        std::string label = spec.png;
        if (!spec.overlayPng.empty()) {
            // Try loading overlay from the same archive tier first (never mix a stylized base with an MC overlay!)
            const IPackArchive* tierArchive = fromPrimary ? m_desc.primaryArchive : m_desc.fallbackArchive;
            const ResourcePackFormat tierFmt = fromPrimary ? m_desc.primaryFormat : m_desc.fallbackFormat;
            std::vector<uint8_t> overlayTile;
            const bool hasOverlay = tierArchive && tierArchive->isOpen() &&
                                    decodeTileFromArchive(*tierArchive, tierFmt,
                                                          spec.overlayPng, m_tileSize, m_desc.filter, overlayTile);
            if (hasOverlay) {
                if (shouldTint) {
                    applyTint(overlayTile, spec.tint, false);
                }
                baseTile = compositeOverlay(baseTile, overlayTile);
                label += " (composited)";
            }
        } else if (shouldTint) {
            applyTint(baseTile, spec.tint, spec.overrideAlpha);
            label += spec.overrideAlpha ? " (tinted+alpha)" : " (tinted)";
        }

        const uint16_t idx = appendLayer(label, baseTile, spec.isAlphaTest);
        m_cache.emplace(std::move(cacheKey), idx);
        return idx;
    }

private:
    uint16_t appendLayer(const std::string& name, const std::vector<uint8_t>& tile, bool isAlphaTest) {
        const uint16_t idx = static_cast<uint16_t>(m_out.layerCount);
        m_out.layerCount++;
        m_out.layerNames.push_back(name);
        m_out.layerIsAlphaTest.push_back(isAlphaTest ? 1 : 0);
        m_out.pixels.insert(m_out.pixels.end(), tile.begin(), tile.end());
        return idx;
    }

    const PackArchiveLoadDesc&               m_desc;
    uint32_t                                 m_tileSize         = 16;
    bool                                     m_primaryUseMcTint = false;
    bool                                     m_fallbackUseMcTint = true;
    TexturePackData&                         m_out;
    std::unordered_map<std::string, uint16_t> m_cache;
};

FaceTexSpec simpleFace(const char* png, bool alphaTest = false) {
    FaceTexSpec f{};
    f.png         = png;
    f.isAlphaTest = alphaTest;
    return f;
}

FaceTexSpec mcTintedFace(const char* png, RgbaColor tint, bool overrideAlpha = false, bool alphaTest = false) {
    FaceTexSpec f{};
    f.png           = png;
    f.mcDefaultTint = true;
    f.tint          = tint;
    f.overrideAlpha = overrideAlpha;
    f.isAlphaTest   = alphaTest;
    return f;
}

FaceTexSpec mcOverlayFace(const char* basePng, const char* overlayPng, RgbaColor overlayTint) {
    FaceTexSpec f{};
    f.png           = basePng;
    f.overlayPng    = overlayPng;
    f.mcDefaultTint = true;
    f.tint          = overlayTint;
    return f;
}

std::array<FaceTexSpec, 6> allFaces(const FaceTexSpec& f) {
    return { f, f, f, f, f, f };
}

std::array<FaceTexSpec, 6> topBottomSides(const FaceTexSpec& top, const FaceTexSpec& bottom, const FaceTexSpec& side) {
    return { side, side, top, bottom, side, side };
}

std::array<FaceTexSpec, 6> frontTopBottomSide(const FaceTexSpec& front,
                                              const FaceTexSpec& top,
                                              const FaceTexSpec& bottom,
                                              const FaceTexSpec& side) {
    // FaceDir: +X, -X, +Y, -Y, +Z (front), -Z
    return { side, side, top, bottom, front, side };
}

BlockSpec makeCubeSpec(BlockId id, const char* name, const char* nsId,
                       std::array<FaceTexSpec, 6> faces, uint8_t emission = 0) {
    BlockSpec s{};
    s.id           = id;
    s.name         = name;
    s.namespacedId = nsId;
    s.renderLayer  = BlockRenderLayer::Opaque;
    s.shape        = BlockShape::Cube;
    s.isSolid      = true;
    s.castsAO      = true;
    s.selectable   = true;
    s.cullSameType = false;
    s.emission     = emission;
    s.faces        = std::move(faces);
    return s;
}

BlockSpec makeLeavesSpec(BlockId id, const char* name, const char* nsId, const char* png, RgbaColor tint) {
    BlockSpec s{};
    s.id           = id;
    s.name         = name;
    s.namespacedId = nsId;
    s.renderLayer  = BlockRenderLayer::AlphaTest;
    s.shape        = BlockShape::Cube;
    s.isSolid      = false;
    s.castsAO      = true;
    s.selectable   = true;
    s.cullSameType = false;
    s.faces        = allFaces(mcTintedFace(png, tint, false, true));
    return s;
}

BlockSpec makeCrossSpec(BlockId id, const char* name, const char* nsId, const FaceTexSpec& f, uint8_t emission = 0) {
    BlockSpec s{};
    s.id           = id;
    s.name         = name;
    s.namespacedId = nsId;
    s.renderLayer  = BlockRenderLayer::AlphaTest;
    s.shape        = BlockShape::CrossQuad;
    s.isSolid      = false;
    s.castsAO      = false;
    s.selectable   = true;
    s.cullSameType = false;
    s.emission     = emission;
    s.faces        = allFaces(f);
    return s;
}

std::vector<BlockSpec> buildDefaultBlockSpecs() {
    constexpr RgbaColor GRASS_TINT       = { 130, 210,  95, 255 };
    constexpr RgbaColor OAK_LEAVES_TINT  = { 112, 200,  74, 255 };
    constexpr RgbaColor BIRCH_TINT       = { 134, 204,  96, 255 };
    constexpr RgbaColor SPRUCE_TINT      = {  84, 152,  90, 255 };
    constexpr RgbaColor JUNGLE_TINT      = {  88, 212,  66, 255 };
    constexpr RgbaColor ACACIA_TINT      = { 164, 188,  72, 255 };
    constexpr RgbaColor DARK_OAK_TINT    = {  86, 166,  58, 255 };
    constexpr RgbaColor WATER_TINT       = {  95, 175, 255, 178 };
    constexpr RgbaColor ICE_TINT         = { 195, 232, 255, 205 };

    std::vector<BlockSpec> specs;
    specs.reserve(Block::Count);

    const FaceTexSpec fDirt = simpleFace("dirt.png");
    const FaceTexSpec fSnow = simpleFace("snow.png");
    const FaceTexSpec fOakPlanks = simpleFace("oak_planks.png");

    // Base terrain
    specs.push_back(makeCubeSpec(Block::Bedrock,   "Bedrock",    "engine:bedrock",          allFaces(simpleFace("bedrock.png"))));
    specs.push_back(makeCubeSpec(Block::Stone,     "Stone",      "engine:stone",            allFaces(simpleFace("stone.png"))));
    specs.push_back(makeCubeSpec(Block::Dirt,      "Dirt",       "engine:dirt",             allFaces(fDirt)));
    specs.push_back(makeCubeSpec(Block::Grass,     "Grass",      "engine:grass_block",
                                 topBottomSides(mcTintedFace("grass_block_top.png", GRASS_TINT),
                                                fDirt,
                                                mcOverlayFace("grass_block_side.png", "grass_block_side_overlay.png", GRASS_TINT))));
    specs.push_back(makeCubeSpec(Block::SnowGrass, "Snow Grass", "engine:grass_block_snow",
                                 topBottomSides(fSnow, fDirt, simpleFace("grass_block_snow.png"))));
    specs.push_back(makeCubeSpec(Block::Podzol,    "Podzol",     "engine:podzol",
                                 topBottomSides(simpleFace("podzol_top.png"), fDirt, simpleFace("podzol_side.png"))));
    specs.push_back(makeCubeSpec(Block::Mycelium,  "Mycelium",   "engine:mycelium",
                                 topBottomSides(simpleFace("mycelium_top.png"), fDirt, simpleFace("mycelium_side.png"))));
    specs.push_back(makeCubeSpec(Block::Sand,      "Sand",       "engine:sand",             allFaces(simpleFace("sand.png"))));
    specs.push_back(makeCubeSpec(Block::RedSand,   "Red Sand",   "engine:red_sand",         allFaces(simpleFace("red_sand.png"))));
    specs.push_back(makeCubeSpec(Block::Gravel,    "Gravel",     "engine:gravel",           allFaces(simpleFace("gravel.png"))));

    // Rocks & geology
    specs.push_back(makeCubeSpec(Block::Deepslate,        "Deepslate",         "engine:deepslate",         allFaces(simpleFace("deepslate.png"))));
    specs.push_back(makeCubeSpec(Block::CobbledDeepslate, "Cobbled Deepslate", "engine:cobbled_deepslate", allFaces(simpleFace("cobbled_deepslate.png"))));
    specs.push_back(makeCubeSpec(Block::Granite,          "Granite",           "engine:granite",           allFaces(simpleFace("granite.png"))));
    specs.push_back(makeCubeSpec(Block::Diorite,          "Diorite",           "engine:diorite",           allFaces(simpleFace("diorite.png"))));
    specs.push_back(makeCubeSpec(Block::Andesite,         "Andesite",          "engine:andesite",          allFaces(simpleFace("andesite.png"))));
    specs.push_back(makeCubeSpec(Block::Tuff,             "Tuff",              "engine:tuff",              allFaces(simpleFace("tuff.png"))));
    specs.push_back(makeCubeSpec(Block::Calcite,          "Calcite",           "engine:calcite",           allFaces(simpleFace("calcite.png"))));
    specs.push_back(makeCubeSpec(Block::Clay,             "Clay",              "engine:clay",              allFaces(simpleFace("clay.png"))));
    specs.push_back(makeCubeSpec(Block::Mud,              "Mud",               "engine:mud",               allFaces(simpleFace("mud.png"))));
    specs.push_back(makeCubeSpec(Block::MossBlock,        "Moss Block",        "engine:moss_block",        allFaces(simpleFace("moss_block.png"))));

    // Snow, ice & fluids
    specs.push_back(makeCubeSpec(Block::Snow,      "Snow",       "engine:snow_block", allFaces(fSnow)));
    specs.push_back(makeCubeSpec(Block::PackedIce, "Packed Ice", "engine:packed_ice", allFaces(simpleFace("packed_ice.png"))));
    {
        BlockSpec ice{};
        ice.id           = Block::Ice;
        ice.name         = "Ice";
        ice.namespacedId = "engine:ice";
        ice.renderLayer  = BlockRenderLayer::Transparent;
        ice.shape        = BlockShape::Cube;
        ice.isSolid      = false;
        ice.castsAO      = false;
        ice.selectable   = true;
        ice.cullSameType = true;
        ice.faces        = allFaces(mcTintedFace("ice.png", ICE_TINT, true, false));
        specs.push_back(std::move(ice));
    }
    {
        BlockSpec water{};
        water.id           = Block::Water;
        water.name         = "Water";
        water.namespacedId = "engine:water";
        water.renderLayer  = BlockRenderLayer::Transparent;
        water.shape        = BlockShape::Cube;
        water.isSolid      = false;
        water.castsAO      = false;
        water.selectable   = false;
        water.cullSameType = true;
        water.faces        = allFaces(mcTintedFace("water_still.png", WATER_TINT, true, false));
        specs.push_back(std::move(water));
    }
    {
        BlockSpec lava = makeCubeSpec(Block::Lava, "Lava", "engine:lava", allFaces(simpleFace("lava_still.png")), 15);
        lava.selectable   = false;
        lava.castsAO      = false;
        lava.cullSameType = true;
        specs.push_back(std::move(lava));
    }

    // Ores
    specs.push_back(makeCubeSpec(Block::CoalOre,              "Coal Ore",               "engine:coal_ore",               allFaces(simpleFace("coal_ore.png"))));
    specs.push_back(makeCubeSpec(Block::IronOre,              "Iron Ore",               "engine:iron_ore",               allFaces(simpleFace("iron_ore.png"))));
    specs.push_back(makeCubeSpec(Block::CopperOre,            "Copper Ore",             "engine:copper_ore",             allFaces(simpleFace("copper_ore.png"))));
    specs.push_back(makeCubeSpec(Block::GoldOre,              "Gold Ore",               "engine:gold_ore",               allFaces(simpleFace("gold_ore.png"))));
    specs.push_back(makeCubeSpec(Block::RedstoneOre,          "Redstone Ore",           "engine:redstone_ore",           allFaces(simpleFace("redstone_ore.png"))));
    specs.push_back(makeCubeSpec(Block::LapisOre,             "Lapis Ore",              "engine:lapis_ore",              allFaces(simpleFace("lapis_ore.png"))));
    specs.push_back(makeCubeSpec(Block::DiamondOre,           "Diamond Ore",            "engine:diamond_ore",            allFaces(simpleFace("diamond_ore.png"))));
    specs.push_back(makeCubeSpec(Block::EmeraldOre,           "Emerald Ore",            "engine:emerald_ore",            allFaces(simpleFace("emerald_ore.png"))));
    specs.push_back(makeCubeSpec(Block::DeepslateCoalOre,     "Deepslate Coal Ore",     "engine:deepslate_coal_ore",     allFaces(simpleFace("deepslate_coal_ore.png"))));
    specs.push_back(makeCubeSpec(Block::DeepslateIronOre,     "Deepslate Iron Ore",     "engine:deepslate_iron_ore",     allFaces(simpleFace("deepslate_iron_ore.png"))));
    specs.push_back(makeCubeSpec(Block::DeepslateCopperOre,   "Deepslate Copper Ore",   "engine:deepslate_copper_ore",   allFaces(simpleFace("deepslate_copper_ore.png"))));
    specs.push_back(makeCubeSpec(Block::DeepslateGoldOre,     "Deepslate Gold Ore",     "engine:deepslate_gold_ore",     allFaces(simpleFace("deepslate_gold_ore.png"))));
    specs.push_back(makeCubeSpec(Block::DeepslateRedstoneOre, "Deepslate Redstone Ore", "engine:deepslate_redstone_ore", allFaces(simpleFace("deepslate_redstone_ore.png"))));
    specs.push_back(makeCubeSpec(Block::DeepslateLapisOre,    "Deepslate Lapis Ore",    "engine:deepslate_lapis_ore",    allFaces(simpleFace("deepslate_lapis_ore.png"))));
    specs.push_back(makeCubeSpec(Block::DeepslateDiamondOre,  "Deepslate Diamond Ore",  "engine:deepslate_diamond_ore",  allFaces(simpleFace("deepslate_diamond_ore.png"))));
    specs.push_back(makeCubeSpec(Block::DeepslateEmeraldOre,  "Deepslate Emerald Ore",  "engine:deepslate_emerald_ore",  allFaces(simpleFace("deepslate_emerald_ore.png"))));

    // Woods (6 species)
    specs.push_back(makeCubeSpec(Block::OakLog,        "Oak Log",         "engine:oak_log",
                                 topBottomSides(simpleFace("oak_log_top.png"), simpleFace("oak_log_top.png"), simpleFace("oak_log.png"))));
    specs.push_back(makeLeavesSpec(Block::OakLeaves,   "Oak Leaves",      "engine:oak_leaves",     "oak_leaves.png", OAK_LEAVES_TINT));
    specs.push_back(makeCubeSpec(Block::OakPlanks,     "Oak Planks",      "engine:oak_planks",     allFaces(fOakPlanks)));

    specs.push_back(makeCubeSpec(Block::BirchLog,      "Birch Log",       "engine:birch_log",
                                 topBottomSides(simpleFace("birch_log_top.png"), simpleFace("birch_log_top.png"), simpleFace("birch_log.png"))));
    specs.push_back(makeLeavesSpec(Block::BirchLeaves, "Birch Leaves",    "engine:birch_leaves",   "birch_leaves.png", BIRCH_TINT));
    specs.push_back(makeCubeSpec(Block::BirchPlanks,   "Birch Planks",    "engine:birch_planks",   allFaces(simpleFace("birch_planks.png"))));

    specs.push_back(makeCubeSpec(Block::SpruceLog,     "Spruce Log",      "engine:spruce_log",
                                 topBottomSides(simpleFace("spruce_log_top.png"), simpleFace("spruce_log_top.png"), simpleFace("spruce_log.png"))));
    specs.push_back(makeLeavesSpec(Block::SpruceLeaves,"Spruce Leaves",   "engine:spruce_leaves",  "spruce_leaves.png", SPRUCE_TINT));
    specs.push_back(makeCubeSpec(Block::SprucePlanks,  "Spruce Planks",   "engine:spruce_planks",  allFaces(simpleFace("spruce_planks.png"))));

    specs.push_back(makeCubeSpec(Block::JungleLog,     "Jungle Log",      "engine:jungle_log",
                                 topBottomSides(simpleFace("jungle_log_top.png"), simpleFace("jungle_log_top.png"), simpleFace("jungle_log.png"))));
    specs.push_back(makeLeavesSpec(Block::JungleLeaves,"Jungle Leaves",   "engine:jungle_leaves",  "jungle_leaves.png", JUNGLE_TINT));
    specs.push_back(makeCubeSpec(Block::JunglePlanks,  "Jungle Planks",   "engine:jungle_planks",  allFaces(simpleFace("jungle_planks.png"))));

    specs.push_back(makeCubeSpec(Block::AcaciaLog,     "Acacia Log",      "engine:acacia_log",
                                 topBottomSides(simpleFace("acacia_log_top.png"), simpleFace("acacia_log_top.png"), simpleFace("acacia_log.png"))));
    specs.push_back(makeLeavesSpec(Block::AcaciaLeaves,"Acacia Leaves",   "engine:acacia_leaves",  "acacia_leaves.png", ACACIA_TINT));
    specs.push_back(makeCubeSpec(Block::AcaciaPlanks,  "Acacia Planks",   "engine:acacia_planks",  allFaces(simpleFace("acacia_planks.png"))));

    specs.push_back(makeCubeSpec(Block::DarkOakLog,    "Dark Oak Log",    "engine:dark_oak_log",
                                 topBottomSides(simpleFace("dark_oak_log_top.png"), simpleFace("dark_oak_log_top.png"), simpleFace("dark_oak_log.png"))));
    specs.push_back(makeLeavesSpec(Block::DarkOakLeaves,"Dark Oak Leaves","engine:dark_oak_leaves","dark_oak_leaves.png", DARK_OAK_TINT));
    specs.push_back(makeCubeSpec(Block::DarkOakPlanks, "Dark Oak Planks", "engine:dark_oak_planks",allFaces(simpleFace("dark_oak_planks.png"))));

    // Building & functional
    specs.push_back(makeCubeSpec(Block::Cobblestone,   "Cobblestone",    "engine:cobblestone",    allFaces(simpleFace("cobblestone.png"))));
    specs.push_back(makeCubeSpec(Block::StoneBricks,   "Stone Bricks",   "engine:stone_bricks",   allFaces(simpleFace("stone_bricks.png"))));
    specs.push_back(makeCubeSpec(Block::Bricks,        "Bricks",         "engine:bricks",         allFaces(simpleFace("bricks.png"))));
    specs.push_back(makeCubeSpec(Block::Sandstone,     "Sandstone",      "engine:sandstone",
                                 topBottomSides(simpleFace("sandstone_top.png"), simpleFace("sandstone_bottom.png"), simpleFace("sandstone.png"))));
    specs.push_back(makeCubeSpec(Block::Terracotta,    "Terracotta",     "engine:terracotta",     allFaces(simpleFace("terracotta.png"))));
    specs.push_back(makeCubeSpec(Block::Obsidian,      "Obsidian",       "engine:obsidian",       allFaces(simpleFace("obsidian.png"))));
    specs.push_back(makeCubeSpec(Block::Netherrack,    "Netherrack",     "engine:netherrack",     allFaces(simpleFace("netherrack.png"))));
    {
        BlockSpec glass{};
        glass.id           = Block::Glass;
        glass.name         = "Glass";
        glass.namespacedId = "engine:glass";
        glass.renderLayer  = BlockRenderLayer::AlphaTest;
        glass.shape        = BlockShape::Cube;
        glass.isSolid      = false;
        glass.castsAO      = false;
        glass.selectable   = true;
        glass.cullSameType = true;
        glass.faces        = allFaces(simpleFace("glass.png", true));
        specs.push_back(std::move(glass));
    }
    specs.push_back(makeCubeSpec(Block::Glowstone,     "Glowstone",      "engine:glowstone",      allFaces(simpleFace("glowstone.png")), 15));
    specs.push_back(makeCubeSpec(Block::Bookshelf,     "Bookshelf",      "engine:bookshelf",
                                 topBottomSides(fOakPlanks, fOakPlanks, simpleFace("bookshelf.png"))));
    specs.push_back(makeCubeSpec(Block::CraftingTable, "Crafting Table", "engine:crafting_table",
                                 frontTopBottomSide(simpleFace("crafting_table_front.png"),
                                                    simpleFace("crafting_table_top.png"),
                                                    fOakPlanks,
                                                    simpleFace("crafting_table_side.png"))));
    specs.push_back(makeCubeSpec(Block::Furnace,       "Furnace",        "engine:furnace",
                                 frontTopBottomSide(simpleFace("furnace_front.png"),
                                                    simpleFace("furnace_top.png"),
                                                    simpleFace("furnace_top.png"),
                                                    simpleFace("furnace_side.png"))));
    specs.push_back(makeCubeSpec(Block::TNT,           "TNT",            "engine:tnt",
                                 topBottomSides(simpleFace("tnt_top.png"), simpleFace("tnt_bottom.png"), simpleFace("tnt_side.png"))));
    specs.push_back(makeCubeSpec(Block::Cactus,        "Cactus",         "engine:cactus",
                                 topBottomSides(simpleFace("cactus_top.png"), simpleFace("cactus_bottom.png"), simpleFace("cactus_side.png"))));

    // CrossQuad flora & 3D Torch
    specs.push_back(makeCrossSpec(Block::ShortGrass, "Short Grass", "engine:short_grass", mcTintedFace("short_grass.png", GRASS_TINT, false, true)));
    specs.push_back(makeCrossSpec(Block::Poppy,      "Poppy",       "engine:poppy",       simpleFace("poppy.png", true)));
    specs.push_back(makeCrossSpec(Block::Dandelion,  "Dandelion",   "engine:dandelion",   simpleFace("dandelion.png", true)));
    specs.push_back(makeCrossSpec(Block::BlueOrchid, "Blue Orchid", "engine:blue_orchid", simpleFace("blue_orchid.png", true)));
    specs.push_back(makeCrossSpec(Block::OxeyeDaisy, "Oxeye Daisy", "engine:oxeye_daisy", simpleFace("oxeye_daisy.png", true)));
    specs.push_back(makeCrossSpec(Block::SugarCane,  "Sugar Cane",  "engine:sugar_cane",  mcTintedFace("sugar_cane.png", GRASS_TINT, false, true)));
    {
        BlockSpec torch = makeCrossSpec(Block::Torch, "Torch", "engine:torch", simpleFace("torch.png", true), 15);
        torch.shape     = BlockShape::Torch;
        torch.stateKind = BlockStateKind::Torch;
        specs.push_back(std::move(torch));
    }

    // Mark all 6 wood logs as Axis-rotatable (Y / X / Z)
    for (BlockSpec& s : specs) {
        if (s.id == Block::OakLog || s.id == Block::BirchLog || s.id == Block::SpruceLog ||
            s.id == Block::JungleLog || s.id == Block::AcaciaLog || s.id == Block::DarkOakLog) {
            s.stateKind = BlockStateKind::Axis;
        }
    }

    // Phase B0: First architectural stateful Stairs & Slabs (reusing Quadral textures)
    auto makeStairsSpec = [](BlockId id, const char* name, const char* ns, const FaceTexSpec& tex) {
        BlockSpec s{};
        s.id           = id;
        s.name         = name;
        s.namespacedId = ns;
        s.renderLayer  = BlockRenderLayer::Opaque;
        s.shape        = BlockShape::Stairs;
        s.stateKind    = BlockStateKind::Stairs;
        s.isSolid      = false;
        s.castsAO      = false;
        s.selectable   = true;
        s.faces        = allFaces(tex);
        return s;
    };
    auto makeSlabSpec = [](BlockId id, const char* name, const char* ns, const FaceTexSpec& tex) {
        BlockSpec s{};
        s.id           = id;
        s.name         = name;
        s.namespacedId = ns;
        s.renderLayer  = BlockRenderLayer::Opaque;
        s.shape        = BlockShape::Slab;
        s.stateKind    = BlockStateKind::Slab;
        s.isSolid      = false;
        s.castsAO      = false;
        s.selectable   = true;
        s.faces        = allFaces(tex);
        return s;
    };

    specs.push_back(makeStairsSpec(Block::OakStairs,         "Oak Stairs",         "engine:oak_stairs",         fOakPlanks));
    specs.push_back(makeSlabSpec(  Block::OakSlab,           "Oak Slab",           "engine:oak_slab",           fOakPlanks));
    specs.push_back(makeStairsSpec(Block::SpruceStairs,      "Spruce Stairs",      "engine:spruce_stairs",      simpleFace("spruce_planks.png")));
    specs.push_back(makeSlabSpec(  Block::SpruceSlab,        "Spruce Slab",        "engine:spruce_slab",        simpleFace("spruce_planks.png")));
    specs.push_back(makeStairsSpec(Block::CobblestoneStairs, "Cobblestone Stairs", "engine:cobblestone_stairs", simpleFace("cobblestone.png")));
    specs.push_back(makeSlabSpec(  Block::CobblestoneSlab,   "Cobblestone Slab",   "engine:cobblestone_slab",   simpleFace("cobblestone.png")));
    specs.push_back(makeStairsSpec(Block::StoneBrickStairs,  "Stone Brick Stairs", "engine:stone_brick_stairs", simpleFace("stone_bricks.png")));
    specs.push_back(makeSlabSpec(  Block::StoneBrickSlab,    "Stone Brick Slab",   "engine:stone_brick_slab",   simpleFace("stone_bricks.png")));

    // Phase B1: Connected Fences, Walls, Panes, Interactive FenceGates/Trapdoors, Lanterns, Chain, Ladder & Carpets
    auto makeNonCubeSpec = [](BlockId id, const char* name, const char* ns,
                              BlockShape shape, BlockStateKind stateKind, BlockRenderLayer layer,
                              std::array<FaceTexSpec, 6> faces, uint8_t emission = 0) {
        BlockSpec s{};
        s.id           = id;
        s.name         = name;
        s.namespacedId = ns;
        s.renderLayer  = layer;
        s.shape        = shape;
        s.stateKind    = stateKind;
        s.isSolid      = false;
        s.castsAO      = false;
        s.selectable   = true;
        s.emission     = emission;
        s.faces        = std::move(faces);
        return s;
    };

    specs.push_back(makeNonCubeSpec(Block::OakFence,        "Oak Fence",         "engine:oak_fence",
                                    BlockShape::Fence, BlockStateKind::None, BlockRenderLayer::Opaque,
                                    allFaces(fOakPlanks)));
    specs.push_back(makeNonCubeSpec(Block::SpruceFence,     "Spruce Fence",      "engine:spruce_fence",
                                    BlockShape::Fence, BlockStateKind::None, BlockRenderLayer::Opaque,
                                    allFaces(simpleFace("spruce_planks.png"))));
    specs.push_back(makeNonCubeSpec(Block::CobblestoneWall, "Cobblestone Wall",  "engine:cobblestone_wall",
                                    BlockShape::Wall, BlockStateKind::None, BlockRenderLayer::Opaque,
                                    allFaces(simpleFace("cobblestone.png"))));
    specs.push_back(makeNonCubeSpec(Block::StoneBrickWall,  "Stone Brick Wall",  "engine:stone_brick_wall",
                                    BlockShape::Wall, BlockStateKind::None, BlockRenderLayer::Opaque,
                                    allFaces(simpleFace("stone_bricks.png"))));
    specs.push_back(makeNonCubeSpec(Block::GlassPane,       "Glass Pane",        "engine:glass_pane",
                                    BlockShape::Pane, BlockStateKind::None, BlockRenderLayer::AlphaTest,
                                    topBottomSides(simpleFace("glass_pane_top.png", true),
                                                   simpleFace("glass_pane_top.png", true),
                                                   simpleFace("glass.png", true))));
    specs.push_back(makeNonCubeSpec(Block::IronBars,        "Iron Bars",         "engine:iron_bars",
                                    BlockShape::Pane, BlockStateKind::None, BlockRenderLayer::AlphaTest,
                                    allFaces(simpleFace("iron_bars.png", true))));
    specs.push_back(makeNonCubeSpec(Block::OakFenceGate,    "Oak Fence Gate",    "engine:oak_fence_gate",
                                    BlockShape::FenceGate, BlockStateKind::FenceGate, BlockRenderLayer::Opaque,
                                    allFaces(fOakPlanks)));
    specs.push_back(makeNonCubeSpec(Block::SpruceFenceGate, "Spruce Fence Gate", "engine:spruce_fence_gate",
                                    BlockShape::FenceGate, BlockStateKind::FenceGate, BlockRenderLayer::Opaque,
                                    allFaces(simpleFace("spruce_planks.png"))));
    specs.push_back(makeNonCubeSpec(Block::OakTrapdoor,     "Oak Trapdoor",      "engine:oak_trapdoor",
                                    BlockShape::Trapdoor, BlockStateKind::Trapdoor, BlockRenderLayer::AlphaTest,
                                    allFaces(simpleFace("oak_trapdoor.png", true))));
    specs.push_back(makeNonCubeSpec(Block::SpruceTrapdoor,  "Spruce Trapdoor",   "engine:spruce_trapdoor",
                                    BlockShape::Trapdoor, BlockStateKind::Trapdoor, BlockRenderLayer::AlphaTest,
                                    allFaces(simpleFace("spruce_trapdoor.png", true))));
    specs.push_back(makeNonCubeSpec(Block::Lantern,         "Lantern",           "engine:lantern",
                                    BlockShape::Lantern, BlockStateKind::Lantern, BlockRenderLayer::AlphaTest,
                                    allFaces(simpleFace("lantern.png", true)), 15));
    specs.push_back(makeNonCubeSpec(Block::SoulLantern,     "Soul Lantern",      "engine:soul_lantern",
                                    BlockShape::Lantern, BlockStateKind::Lantern, BlockRenderLayer::AlphaTest,
                                    allFaces(simpleFace("soul_lantern.png", true)), 10));
    specs.push_back(makeNonCubeSpec(Block::Chain,           "Chain",             "engine:chain",
                                    BlockShape::Chain, BlockStateKind::Axis, BlockRenderLayer::AlphaTest,
                                    allFaces(simpleFace("chain.png", true))));
    specs.push_back(makeNonCubeSpec(Block::Ladder,          "Ladder",            "engine:ladder",
                                    BlockShape::Ladder, BlockStateKind::Ladder, BlockRenderLayer::AlphaTest,
                                    allFaces(simpleFace("ladder.png", true))));
    specs.push_back(makeNonCubeSpec(Block::WhiteCarpet,     "White Carpet",      "engine:white_carpet",
                                    BlockShape::Carpet, BlockStateKind::None, BlockRenderLayer::Opaque,
                                    allFaces(simpleFace("white_wool.png"))));
    specs.push_back(makeNonCubeSpec(Block::RedCarpet,       "Red Carpet",        "engine:red_carpet",
                                    BlockShape::Carpet, BlockStateKind::None, BlockRenderLayer::Opaque,
                                    allFaces(simpleFace("red_wool.png"))));

    // Assign Creative Inventory catalog groups for the fixed canonical blocks (0..104)
    for (BlockSpec& s : specs) {
        if (s.id <= Block::Gravel || (s.id >= Block::Snow && s.id <= Block::Lava) ||
            s.id == Block::Clay || s.id == Block::Mud || s.id == Block::MossBlock) {
            s.catalogGroup = BlockCatalogGroup::Terrain;
        } else if ((s.id >= Block::Deepslate && s.id <= Block::Calcite) ||
                   (s.id >= Block::CoalOre && s.id <= Block::DeepslateEmeraldOre)) {
            s.catalogGroup = BlockCatalogGroup::GeologyOres;
        } else if ((s.id >= Block::OakLog && s.id <= Block::DarkOakPlanks) ||
                   s.id == Block::Cactus ||
                   (s.id >= Block::ShortGrass && s.id <= Block::SugarCane)) {
            s.catalogGroup = BlockCatalogGroup::WoodFlora;
        } else if (s.id >= Block::OakStairs && s.id <= Block::StoneBrickSlab) {
            s.catalogGroup = BlockCatalogGroup::StairsSlabs;
        } else if (s.id >= Block::OakFence && s.id <= Block::SpruceTrapdoor) {
            s.catalogGroup = BlockCatalogGroup::FencesWalls;
        } else if (s.id == Block::WhiteCarpet || s.id == Block::RedCarpet) {
            s.catalogGroup = BlockCatalogGroup::Colors;
        } else if (s.id == Block::Torch || s.id == Block::Glowstone ||
                   (s.id >= Block::Bookshelf && s.id <= Block::TNT) ||
                   (s.id >= Block::Lantern && s.id <= Block::Ladder)) {
            s.catalogGroup = BlockCatalogGroup::LightingDecor;
        } else {
            s.catalogGroup = BlockCatalogGroup::Building;
        }
    }

    // Phase B2: Append full data-driven Minecraft material family catalog (~350+ additional blocks)
    appendMcCatalogBlockSpecs(specs);

    return specs;
}

void applyBlocksJsonOverrides(const IPackArchive& archive, std::vector<BlockSpec>& specs) {
    std::string text;
    if (!archive.readTextFile("blocks.json", text)) {
        return;
    }

    JsonValue   root;
    std::string err;
    if (!parseJson(text, root, &err) || !root.isObject()) {
        log::warn("blocks.json parse error: %s", err.c_str());
        return;
    }

    const JsonValue* blocksNode = root.find("blocks");
    if (!blocksNode || !blocksNode->isObject()) {
        return;
    }

    // Map canonical "engine:*" and "minecraft:*" -> index into specs
    std::unordered_map<std::string, size_t> nameToIdx;
    for (size_t i = 0; i < specs.size(); ++i) {
        nameToIdx[specs[i].namespacedId] = i;
        if (specs[i].namespacedId.starts_with("engine:")) {
            nameToIdx["minecraft:" + specs[i].namespacedId.substr(7)] = i;
            nameToIdx[specs[i].namespacedId.substr(7)]                = i;
        }
    }

    auto setFacePng = [](FaceTexSpec& f, const std::string& png) {
        f.png = png;
        f.overlayPng.clear();
    };

    auto applyTintString = [](FaceTexSpec& f, const std::string& hex) {
        RgbaColor c{};
        bool      hasAlpha = false;
        if (parseHexColor(hex, c, hasAlpha)) {
            f.explicitTint  = true;
            f.tint          = c;
            f.overrideAlpha = hasAlpha;
        }
    };

    constexpr size_t kPosX = static_cast<size_t>(FaceDir::PosX);
    constexpr size_t kNegX = static_cast<size_t>(FaceDir::NegX);
    constexpr size_t kPosY = static_cast<size_t>(FaceDir::PosY);
    constexpr size_t kNegY = static_cast<size_t>(FaceDir::NegY);
    constexpr size_t kPosZ = static_cast<size_t>(FaceDir::PosZ);
    constexpr size_t kNegZ = static_cast<size_t>(FaceDir::NegZ);
    const std::array<size_t, 4> kSides = { kPosX, kNegX, kPosZ, kNegZ };

    uint32_t appliedCount = 0;
    for (const auto& [blockKey, entry] : blocksNode->asObject()) {
        if (!entry.isObject()) continue;
        auto it = nameToIdx.find(blockKey);
        if (it == nameToIdx.end()) continue;

        BlockSpec& spec = specs[it->second];

        // Optional renderLayer override
        if (const JsonValue* rl = entry.find("renderLayer"); rl && rl->isString()) {
            const std::string s = toLowerAscii(rl->asString());
            if (s == "opaque") {
                spec.renderLayer = BlockRenderLayer::Opaque;
                spec.isSolid     = true;
            } else if (s == "alpha_test" || s == "alphatest" || s == "cutout") {
                spec.renderLayer = BlockRenderLayer::AlphaTest;
                spec.isSolid     = false;
            } else if (s == "transparent" || s == "translucent") {
                spec.renderLayer = BlockRenderLayer::Transparent;
                spec.isSolid     = false;
            }
            const bool isAlpha = (spec.renderLayer == BlockRenderLayer::AlphaTest);
            for (auto& f : spec.faces) f.isAlphaTest = isAlpha;
        }

        // Optional emission override
        if (const JsonValue* em = entry.find("emission"); em && em->isNumber()) {
            spec.emission = static_cast<uint8_t>(std::clamp<int64_t>(em->asInt(), 0, 15));
        }

        // Texture assignments (general -> specific)
        if (const JsonValue* v = entry.find("all"); v && v->isString()) {
            for (auto& f : spec.faces) setFacePng(f, v->asString());
        }
        if (const JsonValue* v = entry.find("side"); v && v->isString()) {
            for (size_t s : kSides) setFacePng(spec.faces[s], v->asString());
        }
        if (const JsonValue* v = entry.find("top"); v && v->isString()) {
            setFacePng(spec.faces[kPosY], v->asString());
        }
        if (const JsonValue* v = entry.find("bottom"); v && v->isString()) {
            setFacePng(spec.faces[kNegY], v->asString());
        }
        if (const JsonValue* v = entry.find("front"); v && v->isString()) {
            setFacePng(spec.faces[kPosZ], v->asString());
        }

        const std::pair<const char*, size_t> explicitFaces[6] = {
            { "pos_x", kPosX }, { "neg_x", kNegX },
            { "pos_y", kPosY }, { "neg_y", kNegY },
            { "pos_z", kPosZ }, { "neg_z", kNegZ }
        };
        for (const auto& [fkey, fidx] : explicitFaces) {
            if (const JsonValue* v = entry.find(fkey); v && v->isString()) {
                setFacePng(spec.faces[fidx], v->asString());
            }
        }

        // Optional side overlay (e.g. grass_block_side_overlay.png)
        if (const JsonValue* v = entry.find("sideOverlay"); v && v->isString()) {
            for (size_t s : kSides) {
                spec.faces[s].overlayPng = v->asString();
            }
        }

        // Optional explicit tints (#RRGGBB or #RRGGBBAA)
        if (const JsonValue* v = entry.find("tint"); v && v->isString()) {
            for (auto& f : spec.faces) applyTintString(f, v->asString());
        }
        if (const JsonValue* v = entry.find("sideTint"); v && v->isString()) {
            for (size_t s : kSides) applyTintString(spec.faces[s], v->asString());
        }
        if (const JsonValue* v = entry.find("sideOverlayTint"); v && v->isString()) {
            for (size_t s : kSides) applyTintString(spec.faces[s], v->asString());
        }
        if (const JsonValue* v = entry.find("topTint"); v && v->isString()) {
            applyTintString(spec.faces[kPosY], v->asString());
        }
        if (const JsonValue* v = entry.find("bottomTint"); v && v->isString()) {
            applyTintString(spec.faces[kNegY], v->asString());
        }
        if (const JsonValue* v = entry.find("frontTint"); v && v->isString()) {
            applyTintString(spec.faces[kPosZ], v->asString());
        }

        const std::pair<const char*, size_t> explicitTints[6] = {
            { "pos_xTint", kPosX }, { "neg_xTint", kNegX },
            { "pos_yTint", kPosY }, { "neg_yTint", kNegY },
            { "pos_zTint", kPosZ }, { "neg_zTint", kNegZ }
        };
        for (const auto& [tkey, fidx] : explicitTints) {
            if (const JsonValue* v = entry.find(tkey); v && v->isString()) {
                applyTintString(spec.faces[fidx], v->asString());
            }
        }

        ++appliedCount;
    }

    if (appliedCount > 0) {
        log::info("Applied %u block override(s) from blocks.json", appliedCount);
    }
}

uint32_t probePngWidth(const IPackArchive& archive, std::string_view relPath) {
    std::vector<uint8_t> bytes;
    if (!archive.readFile(relPath, bytes) || bytes.empty()) return 0;
    int w = 0, h = 0, ch = 0;
    if (!stbi_info_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &ch) || w <= 0) {
        return 0;
    }
    return static_cast<uint32_t>(w);
}

} // namespace

uint32_t normalizePackTileSize(uint32_t rawWidth) noexcept {
    if (rawWidth == 0)  return 16u;
    if (rawWidth <= 24) return 16u;
    if (rawWidth <= 48) return 32u;
    if (rawWidth <= 96) return 64u;
    return 128u;
}

uint32_t detectArchiveBlockTileSize(const IPackArchive& archive, ResourcePackFormat format) {
    if (!archive.isOpen()) return 0;
    const std::string prefix = blockPrefixForFormat(format);

    // Fast path: probe common representative blocks first
    static constexpr const char* kProbeCandidates[] = {
        "stone.png", "dirt.png", "grass_block_top.png", "bedrock.png", "oak_planks.png", "sand.png"
    };
    for (const char* name : kProbeCandidates) {
        const uint32_t w = probePngWidth(archive, prefix + name);
        if (w > 0) return normalizePackTileSize(w);
    }

    // Fallback: inspect first PNG inside the block textures folder
    for (const std::string& f : archive.listFiles(prefix)) {
        if (f.size() > 4 && toLowerAscii(f.substr(f.size() - 4)) == ".png") {
            const uint32_t w = probePngWidth(archive, f);
            if (w > 0) return normalizePackTileSize(w);
        }
    }
    return 0;
}

bool loadTexturePackFromArchives(const PackArchiveLoadDesc& desc,
                                 BlockRegistry&             outRegistry,
                                 TexturePackData&           outTextures) {
    // Reset registry cleanly so runtime resource-pack switches never retain stale state-variant texture layers!
    outRegistry = BlockRegistry{};

    // Determine target tileSize (requested -> primary auto-detect -> fallback auto-detect -> 16)
    uint32_t tileSize = (desc.requestedTileSize > 0) ? normalizePackTileSize(desc.requestedTileSize) : 0u;
    if (tileSize == 0 && desc.primaryArchive && desc.primaryArchive->isOpen()) {
        tileSize = detectArchiveBlockTileSize(*desc.primaryArchive, desc.primaryFormat);
    }
    if (tileSize == 0 && desc.fallbackArchive && desc.fallbackArchive->isOpen()) {
        tileSize = detectArchiveBlockTileSize(*desc.fallbackArchive, desc.fallbackFormat);
    }
    if (tileSize == 0) {
        tileSize = 16u;
    }

    const bool primaryMcTint  = resolveEffectiveMcTint(desc.primaryArchive, desc.primaryFormat, desc.primaryTintMode);
    const bool fallbackMcTint = resolveEffectiveMcTint(desc.fallbackArchive, desc.fallbackFormat, desc.fallbackTintMode);

    std::vector<BlockSpec> specs = buildDefaultBlockSpecs();
    if (desc.primaryArchive && desc.primaryArchive->isOpen() &&
        desc.primaryFormat == ResourcePackFormat::EngineNativeV1 &&
        desc.primaryArchive->hasFile("blocks.json")) {
        applyBlocksJsonOverrides(*desc.primaryArchive, specs);
    }

    LayerBuilder builder(desc, tileSize, primaryMcTint, fallbackMcTint, outTextures);

    for (const BlockSpec& s : specs) {
        BlockDef def{};
        def.id           = s.id;
        def.baseStateId  = s.id;
        def.name         = s.name;
        def.namespacedId = s.namespacedId;
        def.renderLayer  = s.renderLayer;
        def.shape        = s.shape;
        def.stateKind    = s.stateKind;
        def.catalogGroup = s.catalogGroup;
        def.isSolid      = s.isSolid;
        def.castsAO      = s.castsAO;
        def.selectable   = s.selectable;
        def.cullSameType = s.cullSameType;
        def.emission     = s.emission;
        for (size_t f = 0; f < 6; ++f) {
            def.faceLayers[f] = builder.buildFaceLayer(s.faces[f]);
        }
        outRegistry.registerBlock(std::move(def));
    }

    // Phase B0: Expand flattened BlockState variants from registered base specs
    for (const BlockSpec& s : specs) {
        if (s.stateKind == BlockStateKind::None) continue;
        const BlockDef baseDef = outRegistry.get(s.id);

        if (s.stateKind == BlockStateKind::Axis) {
            if (baseDef.shape == BlockShape::Cube) {
                const uint16_t endLayer  = baseDef.faceLayers[static_cast<size_t>(FaceDir::PosY)];
                const uint16_t barkLayer = baseDef.faceLayers[static_cast<size_t>(FaceDir::PosX)];

                // axis = X: end-grain on +X/-X, bark running along X on +Y/-Y/+Z/-Z (rotated 90 deg CW)
                BlockDef axX       = baseDef;
                axX.stateString.clear();
                axX.state.axis     = BlockAxis::X;
                axX.faceLayers     = { endLayer, endLayer, barkLayer, barkLayer, barkLayer, barkLayer };
                axX.faceUvRot      = { 0, 0, 1, 1, 1, 1 };
                outRegistry.registerStateVariant(s.id, std::move(axX));

                // axis = Z: end-grain on +Z/-Z, bark running along Z on +X/-X (rotated 90 deg CW) & +Y/-Y
                BlockDef axZ       = baseDef;
                axZ.stateString.clear();
                axZ.state.axis     = BlockAxis::Z;
                axZ.faceLayers     = { barkLayer, barkLayer, barkLayer, barkLayer, endLayer, endLayer };
                axZ.faceUvRot      = { 1, 1, 0, 0, 0, 0 };
                outRegistry.registerStateVariant(s.id, std::move(axZ));
            } else {
                // Non-cube Axis blocks (e.g. Chain): BlockModel rotates geometry directly from state.axis
                for (BlockAxis ax : { BlockAxis::X, BlockAxis::Z }) {
                    BlockDef axDef   = baseDef;
                    axDef.stateString.clear();
                    axDef.state.axis = ax;
                    outRegistry.registerStateVariant(s.id, std::move(axDef));
                }
            }
        } else if (s.stateKind == BlockStateKind::Torch) {
            for (HorizontalFacing f : { HorizontalFacing::North, HorizontalFacing::East,
                                        HorizontalFacing::South, HorizontalFacing::West }) {
                BlockDef wt          = baseDef;
                wt.stateString.clear();
                wt.state.wallMounted = true;
                wt.state.facing      = f;
                const BlockId wid    = outRegistry.registerStateVariant(s.id, std::move(wt));
                const std::string fStr = BlockRegistry::facingName(f);
                outRegistry.registerAlias("engine:wall_torch[facing=" + fStr + "]", wid);
                outRegistry.registerAlias("minecraft:wall_torch[facing=" + fStr + "]", wid);
            }
        } else if (s.stateKind == BlockStateKind::Slab) {
            BlockDef topDef          = baseDef;
            topDef.stateString.clear();
            topDef.state.slabType    = SlabType::Top;
            outRegistry.registerStateVariant(s.id, std::move(topDef));

            BlockDef dblDef          = baseDef;
            dblDef.stateString.clear();
            dblDef.state.slabType    = SlabType::Double;
            dblDef.shape             = BlockShape::Cube;
            dblDef.isSolid           = true;
            dblDef.castsAO           = true;
            outRegistry.registerStateVariant(s.id, std::move(dblDef));
        } else if (s.stateKind == BlockStateKind::Stairs) {
            for (BlockHalf h : { BlockHalf::Bottom, BlockHalf::Top }) {
                for (HorizontalFacing f : { HorizontalFacing::North, HorizontalFacing::East,
                                            HorizontalFacing::South, HorizontalFacing::West }) {
                    if (h == BlockHalf::Bottom && f == HorizontalFacing::North) continue; // Default state already registered
                    BlockDef st        = baseDef;
                    st.stateString.clear();
                    st.state.facing    = f;
                    st.state.half      = h;
                    outRegistry.registerStateVariant(s.id, std::move(st));
                }
            }
        } else if (s.stateKind == BlockStateKind::FenceGate) {
            for (bool open : { false, true }) {
                for (HorizontalFacing f : { HorizontalFacing::North, HorizontalFacing::East,
                                            HorizontalFacing::South, HorizontalFacing::West }) {
                    if (!open && f == HorizontalFacing::North) continue;
                    BlockDef fg        = baseDef;
                    fg.stateString.clear();
                    fg.state.facing    = f;
                    fg.state.open      = open;
                    outRegistry.registerStateVariant(s.id, std::move(fg));
                }
            }
        } else if (s.stateKind == BlockStateKind::Trapdoor) {
            for (bool open : { false, true }) {
                for (BlockHalf h : { BlockHalf::Bottom, BlockHalf::Top }) {
                    for (HorizontalFacing f : { HorizontalFacing::North, HorizontalFacing::East,
                                                HorizontalFacing::South, HorizontalFacing::West }) {
                        if (!open && h == BlockHalf::Bottom && f == HorizontalFacing::North) continue;
                        BlockDef td        = baseDef;
                        td.stateString.clear();
                        td.state.facing    = f;
                        td.state.half      = h;
                        td.state.open      = open;
                        outRegistry.registerStateVariant(s.id, std::move(td));
                    }
                }
            }
        } else if (s.stateKind == BlockStateKind::Lantern) {
            BlockDef hang        = baseDef;
            hang.stateString.clear();
            hang.state.hanging   = true;
            outRegistry.registerStateVariant(s.id, std::move(hang));
        } else if (s.stateKind == BlockStateKind::Ladder) {
            for (HorizontalFacing f : { HorizontalFacing::East, HorizontalFacing::South, HorizontalFacing::West }) {
                BlockDef ld        = baseDef;
                ld.stateString.clear();
                ld.state.facing    = f;
                outRegistry.registerStateVariant(s.id, std::move(ld));
            }
        }
    }

    // Aliases for engine & Minecraft 1.20.1 compatibility
    outRegistry.registerAlias("engine:grass", Block::ShortGrass);
    outRegistry.registerAlias("minecraft:grass", Block::ShortGrass);
    outRegistry.registerAlias("minecraft:tall_grass", Block::ShortGrass);
    outRegistry.registerAlias("minecraft:fern", Block::ShortGrass);
    outRegistry.registerAlias("minecraft:snow", Block::Snow);

    const bool anyLoaded = (desc.primaryArchive && desc.primaryArchive->isOpen()) ||
                           (desc.fallbackArchive && desc.fallbackArchive->isOpen());

    log::info("Loaded texture pack: %u layers (%ux%u, filter=%s, format=%s), %zu block states (%zu base types)",
              outTextures.layerCount, outTextures.tileSize, outTextures.tileSize,
              (outTextures.filter == TextureFilterMode::Linear) ? "linear" : "nearest",
              (desc.primaryFormat == ResourcePackFormat::EngineNativeV1) ? "EngineV1" : "MC",
              outRegistry.count(), specs.size() + 1u);
    return anyLoaded;
}

bool loadQuadralTexturePack(const std::string& zipPath,
                            BlockRegistry&     outRegistry,
                            TexturePackData&   outTextures) {
    std::unique_ptr<IPackArchive> archive;
    if (!zipPath.empty()) {
        archive = openPackArchive(pathFromUtf8(zipPath));
    }
    if (!archive) {
        log::warn("Proceeding with fallback missing-texture tiles");
    }

    PackArchiveLoadDesc desc{};
    desc.primaryArchive    = archive.get();
    desc.primaryFormat     = ResourcePackFormat::MinecraftLegacy;
    desc.primaryTintMode   = PackTintMode::McGrayscale;
    desc.requestedTileSize = 16;
    desc.filter            = TextureFilterMode::Nearest;

    return loadTexturePackFromArchives(desc, outRegistry, outTextures);
}

std::vector<BlockTextureExportEntry> getCanonicalBlockTextureExports() {
    const std::vector<BlockSpec> specs = buildDefaultBlockSpecs();
    std::vector<BlockTextureExportEntry> out;
    std::unordered_map<std::string, bool> seen;
    seen.reserve(128);

    for (const BlockSpec& s : specs) {
        for (size_t f = 0; f < 6; ++f) {
            const std::string& png = s.faces[f].png;
            if (png.empty()) continue;
            if (seen.emplace(png, true).second) {
                BlockTextureExportEntry entry{};
                entry.pngFileName = png;
                entry.blockId     = s.id;
                entry.faceDir     = static_cast<FaceDir>(f);
                out.push_back(std::move(entry));
            }
        }
    }
    return out;
}

} // namespace voxel
