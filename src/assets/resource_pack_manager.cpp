#include "assets/resource_pack_manager.h"
#include "assets/mini_json.h"
#include "assets/pack_archive.h"
#include "core/log.h"
#include "io/world_codec.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#pragma warning(push, 0)
#include <stb_image_write.h>
#pragma warning(pop)

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <unordered_set>

namespace voxel {

namespace {

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

// Strips Minecraft formatting codes (UTF-8 section sign \xC2\xA7 followed by 1 char) from pack.mcmeta descriptions.
std::string stripMcColorCodes(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (static_cast<uint8_t>(raw[i]) == 0xC2u &&
            (i + 1) < raw.size() &&
            static_cast<uint8_t>(raw[i + 1]) == 0xA7u) {
            i += 2; // Skip section sign + formatting code char
            continue;
        }
        if (raw[i] == '\r') continue;
        out.push_back(raw[i]);
    }
    return out;
}

std::string canonicalKey(const std::filesystem::path& p) {
    std::error_code ec;
    const std::filesystem::path norm = std::filesystem::weakly_canonical(p, ec);
    std::string utf8 = pathToUtf8(ec ? p : norm);
#ifdef _WIN32
    utf8 = toLowerAscii(utf8);
#endif
    return utf8;
}

bool sameCanonicalPath(const std::filesystem::path& a, const std::filesystem::path& b) {
    if (a.empty() || b.empty()) return false;
    return canonicalKey(a) == canonicalKey(b);
}

std::string defaultIdFromPath(const std::filesystem::path& p) {
    std::string stem = pathToUtf8(p.stem());
    if (stem.empty()) {
        stem = pathToUtf8(p.filename());
    }
    return stem.empty() ? "unnamed_pack" : stem;
}

TextureFilterMode parseFilterMode(std::string_view s) noexcept {
    const std::string low = toLowerAscii(s);
    return (low == "linear" || low == "smooth") ? TextureFilterMode::Linear : TextureFilterMode::Nearest;
}

PackTintMode parseTintMode(std::string_view s, PackTintMode fallback) noexcept {
    if (s.empty()) return fallback;
    const std::string low = toLowerAscii(s);
    if (low == "none" || low == "direct")             return PackTintMode::None;
    if (low == "mc_grayscale" || low == "grayscale")  return PackTintMode::McGrayscale;
    if (low == "auto")                                return PackTintMode::Auto;
    return fallback;
}

bool inspectOpenArchive(const IPackArchive& archive, ResourcePackInfo& outInfo) {
    outInfo = ResourcePackInfo{};
    outInfo.path        = archive.rootPath();
    outInfo.isDirectory = archive.isDirectory();

    const std::string fallbackId = defaultIdFromPath(archive.rootPath());

    // 1. Engine Pack v1 (pack.json)
    if (archive.hasFile("pack.json")) {
        std::string text;
        if (!archive.readTextFile("pack.json", text)) {
            return false;
        }
        JsonValue   root;
        std::string err;
        if (!parseJson(text, root, &err) || !root.isObject()) {
            log::warn("Invalid pack.json in '%s': %s", pathToUtf8(archive.rootPath()).c_str(), err.c_str());
            return false;
        }

        const int64_t fmtVer = root.getInt("format", 1);
        if (fmtVer != 1) {
            log::warn("Pack '%s' declares unsupported format=%lld (expected 1); loading best-effort",
                      pathToUtf8(archive.rootPath()).c_str(), static_cast<long long>(fmtVer));
        }

        outInfo.format           = ResourcePackFormat::EngineNativeV1;
        outInfo.id               = root.getString("id", fallbackId);
        outInfo.name             = root.getString("name", outInfo.id);
        outInfo.author           = root.getString("author", "");
        outInfo.version          = root.getString("version", "1.0.0");
        outInfo.description      = root.getString("description", "");
        outInfo.declaredTileSize = static_cast<uint32_t>(std::max<int64_t>(0, root.getInt("tileSize", 0)));
        outInfo.filter           = parseFilterMode(root.getString("filter", "nearest"));
        outInfo.tintMode         = parseTintMode(root.getString("tintMode", "none"), PackTintMode::None);
        outInfo.fallbackPack     = root.getString("fallbackPack", "");

        if (outInfo.declaredTileSize > 0) {
            outInfo.tileSize = normalizePackTileSize(outInfo.declaredTileSize);
        } else {
            const uint32_t detected = detectArchiveBlockTileSize(archive, ResourcePackFormat::EngineNativeV1);
            outInfo.tileSize = (detected > 0) ? detected : 16u;
        }
        return true;
    }

    // 2. Minecraft Legacy resource pack (pack.mcmeta or assets/minecraft/textures/block/)
    const bool hasMcMeta = archive.hasFile("pack.mcmeta");
    const bool hasMcBlocks = !archive.listFiles("assets/minecraft/textures/block").empty();
    if (!hasMcMeta && !hasMcBlocks) {
        return false;
    }

    outInfo.format           = ResourcePackFormat::MinecraftLegacy;
    outInfo.id               = fallbackId;
    outInfo.name             = fallbackId;
    outInfo.author           = "Minecraft Resource Pack";
    outInfo.version          = "";
    outInfo.filter           = TextureFilterMode::Nearest;
    outInfo.tintMode         = PackTintMode::McGrayscale;
    outInfo.declaredTileSize = 0;

    if (hasMcMeta) {
        std::string mcMetaText;
        JsonValue   mcRoot;
        if (archive.readTextFile("pack.mcmeta", mcMetaText) && parseJson(mcMetaText, mcRoot) && mcRoot.isObject()) {
            if (const JsonValue* packObj = mcRoot.find("pack"); packObj && packObj->isObject()) {
                if (const JsonValue* descNode = packObj->find("description")) {
                    if (descNode->isString()) {
                        outInfo.description = stripMcColorCodes(descNode->asString());
                    } else if (descNode->isObject()) {
                        outInfo.description = stripMcColorCodes(descNode->getString("text", ""));
                    }
                }
                const int64_t packFmt = packObj->getInt("pack_format", 0);
                if (packFmt > 0) {
                    outInfo.version = "mc-fmt-" + std::to_string(packFmt);
                }
            }
        }
    }

    const uint32_t detected = detectArchiveBlockTileSize(archive, ResourcePackFormat::MinecraftLegacy);
    outInfo.tileSize = (detected > 0) ? detected : 16u;
    return true;
}

std::filesystem::path resolveFallbackPath(const std::string&           declaredFallback,
                                          const std::filesystem::path& defaultFallbackPath,
                                          const std::filesystem::path& packsRootDir) {
    if (!declaredFallback.empty()) {
        const std::filesystem::path direct = pathFromUtf8(declaredFallback);
        std::error_code ec;
        if (direct.is_absolute() && std::filesystem::exists(direct, ec)) {
            return direct;
        }
        if (!packsRootDir.empty()) {
            const std::filesystem::path rel = packsRootDir / direct;
            if (std::filesystem::exists(rel, ec)) return rel;

            const std::filesystem::path relZip = packsRootDir / pathFromUtf8(declaredFallback + ".zip");
            if (std::filesystem::exists(relZip, ec)) return relZip;

            const std::filesystem::path relVx = packsRootDir / pathFromUtf8(declaredFallback + ".vxpack");
            if (std::filesystem::exists(relVx, ec)) return relVx;

            // Search packsRootDir by pack id
            const auto scanned = ResourcePackManager::scanPacks(packsRootDir);
            for (const auto& info : scanned) {
                if (info.id == declaredFallback) {
                    return info.path;
                }
            }
        }
        log::warn("Declared fallbackPack '%s' not found; using default fallback", declaredFallback.c_str());
    }
    return defaultFallbackPath;
}

} // namespace

bool ResourcePackManager::inspectPack(const std::filesystem::path& packPath, ResourcePackInfo& outInfo) {
    auto archive = openPackArchive(packPath);
    if (!archive) return false;
    return inspectOpenArchive(*archive, outInfo);
}

std::vector<ResourcePackInfo> ResourcePackManager::scanPacks(
    const std::filesystem::path&              packsRootDir,
    const std::vector<std::filesystem::path>& extraPaths) {
    std::vector<ResourcePackInfo>    results;
    std::unordered_set<std::string>  seenKeys;

    auto tryAdd = [&](const std::filesystem::path& candidate) {
        if (candidate.empty()) return;
        std::error_code ec;
        if (!std::filesystem::exists(candidate, ec)) return;
        const std::string key = canonicalKey(candidate);
        if (!seenKeys.insert(key).second) return;

        ResourcePackInfo info;
        if (inspectPack(candidate, info)) {
            results.push_back(std::move(info));
        }
    };

    // 1. Scan packsRootDir entries (directories + .zip/.vxpack files)
    std::error_code ec;
    if (!packsRootDir.empty() && std::filesystem::is_directory(packsRootDir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(packsRootDir, ec)) {
            if (ec) break;
            std::error_code tec;
            if (entry.is_directory(tec)) {
                tryAdd(entry.path());
            } else if (entry.is_regular_file(tec)) {
                const std::string ext = toLowerAscii(pathToUtf8(entry.path().extension()));
                if (ext == ".zip" || ext == ".vxpack") {
                    tryAdd(entry.path());
                }
            }
        }
    }

    // 2. Add extra external paths (e.g. CLI --pack or default Quadral ZIP outside packs/)
    for (const auto& p : extraPaths) {
        tryAdd(p);
    }

    // Sort: Engine Pack v1 first, then alphabetical by display name
    std::sort(results.begin(), results.end(), [](const ResourcePackInfo& a, const ResourcePackInfo& b) {
        if (a.format != b.format) {
            return static_cast<uint8_t>(a.format) < static_cast<uint8_t>(b.format);
        }
        return toLowerAscii(a.name) < toLowerAscii(b.name);
    });

    return results;
}

bool ResourcePackManager::loadPack(const std::filesystem::path& packPath,
                                   const std::filesystem::path& defaultFallbackPath,
                                   const std::filesystem::path& packsRootDir,
                                   BlockRegistry&               outRegistry,
                                   TexturePackData&             outTextures,
                                   ItemRegistry&                outItemRegistry,
                                   ResourcePackInfo&            outActiveInfo) {
    outActiveInfo = ResourcePackInfo{};

    std::unique_ptr<IPackArchive> primaryArchive;
    bool primaryValid = false;
    if (!packPath.empty()) {
        primaryArchive = openPackArchive(packPath);
        if (primaryArchive) {
            primaryValid = inspectOpenArchive(*primaryArchive, outActiveInfo);
            if (!primaryValid) {
                log::warn("Path '%s' is not a recognized Engine Pack v1 or MC pack; falling back",
                          pathToUtf8(packPath).c_str());
                primaryArchive.reset();
            }
        }
    }

    const std::filesystem::path resolvedFallback =
        resolveFallbackPath(outActiveInfo.fallbackPack, defaultFallbackPath, packsRootDir);

    std::unique_ptr<IPackArchive> fallbackArchive;
    ResourcePackInfo              fallbackInfo{};
    if (!resolvedFallback.empty() && !sameCanonicalPath(packPath, resolvedFallback)) {
        fallbackArchive = openPackArchive(resolvedFallback);
        if (fallbackArchive) {
            if (!inspectOpenArchive(*fallbackArchive, fallbackInfo)) {
                fallbackArchive.reset();
            }
        }
    }

    // If primary failed to open/parse, promote fallback info for reporting
    if (!primaryValid && fallbackArchive) {
        outActiveInfo = fallbackInfo;
    }

    PackArchiveLoadDesc desc{};
    if (primaryValid && primaryArchive) {
        desc.primaryArchive    = primaryArchive.get();
        desc.primaryFormat     = outActiveInfo.format;
        desc.primaryTintMode   = outActiveInfo.tintMode;
        desc.requestedTileSize = outActiveInfo.declaredTileSize;
        desc.filter            = outActiveInfo.filter;
    } else {
        desc.primaryArchive    = nullptr;
        desc.primaryFormat     = ResourcePackFormat::MinecraftLegacy;
        desc.primaryTintMode   = PackTintMode::McGrayscale;
        desc.requestedTileSize = 0;
        desc.filter            = TextureFilterMode::Nearest;
    }

    if (fallbackArchive) {
        desc.fallbackArchive  = fallbackArchive.get();
        desc.fallbackFormat   = fallbackInfo.format;
        desc.fallbackTintMode = fallbackInfo.tintMode;
    }

    const bool ok = loadTexturePackFromArchives(desc, outRegistry, outTextures);

    outActiveInfo.tileSize = outTextures.tileSize;
    outActiveInfo.filter   = outTextures.filter;

    outItemRegistry.buildFromBlocksAndArchives(
        outRegistry,
        desc.primaryArchive,
        desc.primaryFormat,
        desc.fallbackArchive,
        desc.fallbackFormat,
        0);

    return ok;
}

namespace {

std::string sanitizePackId(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u)) {
            out.push_back(static_cast<char>(std::tolower(u)));
        } else if (c == '_' || c == '-' || c == ' ') {
            if (!out.empty() && out.back() != '_') {
                out.push_back('_');
            }
        }
    }
    while (!out.empty() && out.back() == '_') {
        out.pop_back();
    }
    return out.empty() ? "custom_pack" : out;
}

std::string escapeJsonString(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\n': out.append("\\n");  break;
            case '\r': out.append("\\r");  break;
            case '\t': out.append("\\t");  break;
            default:   out.push_back(c);   break;
        }
    }
    return out;
}

std::vector<uint8_t> resampleRgbaSquare(const uint8_t*    src,
                                        uint32_t          srcSize,
                                        uint32_t          dstSize,
                                        TextureFilterMode filter) {
    std::vector<uint8_t> dst(static_cast<size_t>(dstSize) * dstSize * 4u, 0u);
    if (!src || srcSize == 0 || dstSize == 0) return dst;
    if (srcSize == dstSize) {
        std::memcpy(dst.data(), src, dst.size());
        return dst;
    }

    const bool useBilinear = (filter == TextureFilterMode::Linear) || (srcSize > dstSize);
    if (!useBilinear) {
        for (uint32_t dy = 0; dy < dstSize; ++dy) {
            const uint32_t sy = (dy * srcSize) / dstSize;
            for (uint32_t dx = 0; dx < dstSize; ++dx) {
                const uint32_t sx     = (dx * srcSize) / dstSize;
                const size_t   srcIdx = (static_cast<size_t>(sy) * srcSize + sx) * 4u;
                const size_t   dstIdx = (static_cast<size_t>(dy) * dstSize + dx) * 4u;
                dst[dstIdx + 0] = src[srcIdx + 0];
                dst[dstIdx + 1] = src[srcIdx + 1];
                dst[dstIdx + 2] = src[srcIdx + 2];
                dst[dstIdx + 3] = src[srcIdx + 3];
            }
        }
        return dst;
    }

    const float scale = static_cast<float>(srcSize) / static_cast<float>(dstSize);
    for (uint32_t dy = 0; dy < dstSize; ++dy) {
        const float fy = (static_cast<float>(dy) + 0.5f) * scale - 0.5f;
        const int   y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, static_cast<int>(srcSize) - 1);
        const int   y1 = std::clamp(y0 + 1, 0, static_cast<int>(srcSize) - 1);
        const float ty = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);

        for (uint32_t dx = 0; dx < dstSize; ++dx) {
            const float fx = (static_cast<float>(dx) + 0.5f) * scale - 0.5f;
            const int   x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, static_cast<int>(srcSize) - 1);
            const int   x1 = std::clamp(x0 + 1, 0, static_cast<int>(srcSize) - 1);
            const float tx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);

            const size_t i00 = (static_cast<size_t>(y0) * srcSize + static_cast<size_t>(x0)) * 4u;
            const size_t i10 = (static_cast<size_t>(y0) * srcSize + static_cast<size_t>(x1)) * 4u;
            const size_t i01 = (static_cast<size_t>(y1) * srcSize + static_cast<size_t>(x0)) * 4u;
            const size_t i11 = (static_cast<size_t>(y1) * srcSize + static_cast<size_t>(x1)) * 4u;

            const size_t dstIdx = (static_cast<size_t>(dy) * dstSize + dx) * 4u;
            for (int c = 0; c < 4; ++c) {
                const float top = static_cast<float>(src[i00 + c]) * (1.0f - tx) +
                                  static_cast<float>(src[i10 + c]) * tx;
                const float bot = static_cast<float>(src[i01 + c]) * (1.0f - tx) +
                                  static_cast<float>(src[i11 + c]) * tx;
                const float val = top * (1.0f - ty) + bot * ty;
                dst[dstIdx + c] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(val)), 0, 255));
            }
        }
    }
    return dst;
}

bool writePngRgbaFile(const std::filesystem::path& path, const uint8_t* rgba, uint32_t dim) {
    struct WriteCtx {
        std::ofstream stream;
        bool          ok = true;
    };
    WriteCtx ctx{};
    ctx.stream.open(path, std::ios::binary | std::ios::trunc);
    if (!ctx.stream.is_open()) {
        return false;
    }
    auto cb = [](void* context, void* data, int size) {
        auto* c = static_cast<WriteCtx*>(context);
        if (!c->ok || size <= 0) return;
        c->stream.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        if (!c->stream.good()) c->ok = false;
    };
    const int res = stbi_write_png_to_func(
        cb, &ctx, static_cast<int>(dim), static_cast<int>(dim), 4, rgba, static_cast<int>(dim * 4u));
    ctx.stream.flush();
    return (res != 0) && ctx.ok && ctx.stream.good();
}

bool writeUtf8TextFile(const std::filesystem::path& path, std::string_view content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    return out.good();
}

} // namespace

TemplatePackExportResult ResourcePackManager::exportTemplatePack(
    const std::filesystem::path&     dstDir,
    const TexturePackData&           sourceTextures,
    const BlockRegistry&             sourceRegistry,
    const ItemRegistry&              sourceItems,
    const TemplatePackExportOptions& options) {
    TemplatePackExportResult result{};
    result.outputDir = dstDir;

    if (dstDir.empty()) {
        result.errorMessage = "Destination directory is empty";
        return result;
    }
    if (sourceTextures.tileSize == 0 || sourceTextures.layerCount == 0) {
        result.errorMessage = "Source TexturePackData is empty";
        return result;
    }

    const uint32_t    targetSize  = normalizePackTileSize(options.tileSize > 0 ? options.tileSize : sourceTextures.tileSize);
    const std::string packId      = sanitizePackId(options.packId.empty() ? pathToUtf8(dstDir.filename()) : options.packId);
    const std::string displayName = options.displayName.empty() ? packId : options.displayName;

    std::error_code ec;
    const std::filesystem::path blocksDir = dstDir / "textures" / "blocks";
    const std::filesystem::path itemsDir  = dstDir / "textures" / "items";
    std::filesystem::create_directories(blocksDir, ec);
    if (ec) {
        result.errorMessage = "Failed to create textures/blocks directory";
        return result;
    }
    std::filesystem::create_directories(itemsDir, ec);
    if (ec) {
        result.errorMessage = "Failed to create textures/items directory";
        return result;
    }

    // 1. Write pack.json (Engine Pack v1)
    {
        std::string json;
        json.reserve(512);
        json += "{\n";
        json += "  \"format\": 1,\n";
        json += "  \"id\": \"" + escapeJsonString(packId) + "\",\n";
        json += "  \"name\": \"" + escapeJsonString(displayName) + "\",\n";
        json += "  \"author\": \"" + escapeJsonString(options.author) + "\",\n";
        json += "  \"version\": \"1.0.0\",\n";
        json += "  \"description\": \"" + escapeJsonString(options.description) + "\",\n";
        json += "  \"tileSize\": " + std::to_string(targetSize) + ",\n";
        json += "  \"filter\": \"" + std::string(filterName(options.filter)) + "\",\n";
        json += "  \"tintMode\": \"none\",\n";
        json += "  \"fallbackPack\": \"\"\n";
        json += "}\n";

        if (!writeUtf8TextFile(dstDir / "pack.json", json)) {
            result.errorMessage = "Failed to write pack.json";
            return result;
        }
    }

    // 2. Write commented sample blocks.json (no active overrides by default so exported PNGs render 1:1)
    {
        const char* sampleBlocksJson =
            "// Optional per-block face, tint, renderLayer, and emission overrides for Engine Pack v1.\n"
            "// All 81 built-in engine:* blocks already auto-match textures/blocks/<name>.png by convention.\n"
            "// Uncomment and customize any entries you want to override:\n"
            "{\n"
            "  \"blocks\": {\n"
            "    // \"engine:grass_block\": {\n"
            "    //   \"top\": \"grass_block_top.png\",\n"
            "    //   \"bottom\": \"dirt.png\",\n"
            "    //   \"side\": \"grass_block_side.png\"\n"
            "    // },\n"
            "    // \"engine:water\": {\n"
            "    //   \"all\": \"water_still.png\",\n"
            "    //   \"tint\": \"#60B8FFB8\"\n"
            "    // },\n"
            "    // \"engine:glowstone\": {\n"
            "    //   \"all\": \"glowstone.png\",\n"
            "    //   \"emission\": 15\n"
            "    // }\n"
            "  }\n"
            "}\n";
        if (!writeUtf8TextFile(dstDir / "blocks.json", sampleBlocksJson)) {
            result.errorMessage = "Failed to write blocks.json";
            return result;
        }
    }

    // 3. Export all canonical block textures (textures/blocks/*.png)
    const size_t srcTileStride = static_cast<size_t>(sourceTextures.tileSize) * sourceTextures.tileSize * 4u;
    const auto   exports       = getCanonicalBlockTextureExports();
    for (const BlockTextureExportEntry& entry : exports) {
        const uint16_t layerIdx = sourceRegistry.faceTextureLayer(entry.blockId, entry.faceDir);
        const size_t   offset   = static_cast<size_t>(layerIdx) * srcTileStride;
        if (offset + srcTileStride > sourceTextures.pixels.size()) {
            continue;
        }
        const std::vector<uint8_t> outPx = resampleRgbaSquare(
            sourceTextures.pixels.data() + offset, sourceTextures.tileSize, targetSize, options.filter);
        if (writePngRgbaFile(blocksDir / pathFromUtf8(entry.pngFileName), outPx.data(), targetSize)) {
            ++result.exportedBlockPngs;
        }
    }

    // 4. Export pack_icon.png (64x64 preview from grass_block_side)
    {
        const uint16_t iconLayer = sourceRegistry.faceTextureLayer(Block::Grass, FaceDir::PosX);
        const size_t   offset    = static_cast<size_t>(iconLayer) * srcTileStride;
        if (offset + srcTileStride <= sourceTextures.pixels.size()) {
            const std::vector<uint8_t> iconPx = resampleRgbaSquare(
                sourceTextures.pixels.data() + offset, sourceTextures.tileSize, 64u, options.filter);
            writePngRgbaFile(dstDir / "pack_icon.png", iconPx.data(), 64u);
        }
    }

    // 5. Export all 2D tool & material item icons (textures/items/*.png)
    for (ItemId iid = 1; iid < sourceItems.count(); ++iid) {
        const ItemDef& def = sourceItems.get(iid);
        if (def.kind != ItemKind::Tool && def.kind != ItemKind::Material) continue;
        if (def.iconTexturePath.empty()) continue;

        const auto* px = sourceItems.iconPixels2D(iid);
        if (!px || px->empty()) continue;
        const uint32_t srcIconSize = sourceItems.iconSize2D(iid);
        if (px->size() < static_cast<size_t>(srcIconSize) * srcIconSize * 4u) continue;

        const std::vector<uint8_t> outPx = resampleRgbaSquare(
            px->data(), srcIconSize, targetSize, options.filter);
        if (writePngRgbaFile(itemsDir / pathFromUtf8(def.iconTexturePath), outPx.data(), targetSize)) {
            ++result.exportedItemPngs;
        }
    }

    result.success = (result.exportedBlockPngs > 0);
    if (!result.success) {
        result.errorMessage = "No block textures were exported";
    } else {
        log::info("Exported Engine Pack v1 template '%s' (%ux%u, %s) -> %s (%u block PNGs, %u item PNGs)",
                  displayName.c_str(), targetSize, targetSize, filterName(options.filter),
                  pathToUtf8(dstDir).c_str(), result.exportedBlockPngs, result.exportedItemPngs);
    }
    return result;
}

} // namespace voxel
