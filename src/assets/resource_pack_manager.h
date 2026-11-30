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

struct TemplatePackExportOptions {
    std::string       packId;
    std::string       displayName;
    std::string       author       = "Voxel Engine Artist";
    std::string       description  = "Editable Engine Pack v1 template exported from Voxel Engine";
    uint32_t          tileSize     = 32; // 16 / 32 / 64 / 128
    TextureFilterMode filter       = TextureFilterMode::Nearest;
};

struct TemplatePackExportResult {
    bool                  success             = false;
    uint32_t              exportedBlockPngs   = 0;
    uint32_t              exportedItemPngs    = 0;
    std::filesystem::path outputDir;
    std::string           errorMessage;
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

    // Exports all currently loaded canonical block textures + 2D item icons as an editable
    // Engine Pack v1 directory (pack.json, blocks.json, pack_icon.png, textures/blocks/*.png, textures/items/*.png).
    static TemplatePackExportResult exportTemplatePack(const std::filesystem::path&     dstDir,
                                                       const TexturePackData&           sourceTextures,
                                                       const BlockRegistry&             sourceRegistry,
                                                       const ItemRegistry&              sourceItems,
                                                       const TemplatePackExportOptions& options);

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
