#pragma once

#include "assets/block_registry.h"
#include "assets/item_registry.h"
#include "assets/texture_pack.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace voxel {

struct ResourcePackInfo {
    std::string           id;
    std::string           name;
    std::string           author;
    std::string           version          = "1.0.0";
    std::string           description;
    ResourcePackFormat    format           = ResourcePackFormat::EngineNativeV1;
    uint32_t              tileSize         = 16;
    uint32_t              declaredTileSize = 0; // 0 = auto-detect
    TextureFilterMode     filter           = TextureFilterMode::Nearest;
    PackTintMode          tintMode         = PackTintMode::None;
    std::string           fallbackPack;
    std::filesystem::path path;
    bool                  isDirectory      = false;
};

class ResourcePackManager {
public:
    // Inspects a single directory or .zip/.vxpack file and extracts metadata if it is a valid
    // Engine Pack v1 (pack.json) or Minecraft resource pack (pack.mcmeta / assets/minecraft/textures/block/).
    static bool inspectPack(const std::filesystem::path& packPath, ResourcePackInfo& outInfo);

    // Scans packsRootDir (directories + .zip/.vxpack files) and any extra external paths,
    // deduplicating identical canonical targets.
    static std::vector<ResourcePackInfo> scanPacks(
        const std::filesystem::path&              packsRootDir,
        const std::vector<std::filesystem::path>& extraPaths = {});

    // Loads a resource pack (Engine Pack v1 or MC Legacy) with 3-tier fallback
    // (Active Pack -> Fallback Pack -> Procedural Missing/Icon Fallback).
    // Preserves BlockId (0..80) and ItemId (0..96) stability for runtime hot-swapping.
    static bool loadPack(const std::filesystem::path& packPath,
                         const std::filesystem::path& defaultFallbackPath,
                         const std::filesystem::path& packsRootDir,
                         BlockRegistry&               outRegistry,
                         TexturePackData&             outTextures,
                         ItemRegistry&                outItemRegistry,
                         ResourcePackInfo&            outActiveInfo);

    static const char* formatBadge(ResourcePackFormat fmt) noexcept {
        return (fmt == ResourcePackFormat::EngineNativeV1) ? "Engine v1" : "MC";
    }

    static const char* filterName(TextureFilterMode filter) noexcept {
        return (filter == TextureFilterMode::Linear) ? "linear" : "nearest";
    }

    static const char* tintModeName(PackTintMode mode) noexcept {
        switch (mode) {
            case PackTintMode::None:        return "none";
            case PackTintMode::McGrayscale: return "mc_grayscale";
            case PackTintMode::Auto:        return "auto";
        }
        return "none";
    }
};

} // namespace voxel
