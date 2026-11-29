#include "assets/resource_pack_manager.h"
#include "assets/mini_json.h"
#include "assets/pack_archive.h"
#include "core/log.h"
#include "io/world_codec.h"

#include <algorithm>
#include <cctype>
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

} // namespace voxel
