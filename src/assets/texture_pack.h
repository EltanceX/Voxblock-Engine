#pragma once

#include "assets/block_registry.h"

#include <cstdint>
#include <string>
#include <vector>

namespace voxel {

class IPackArchive;

enum class ResourcePackFormat : uint8_t {
    EngineNativeV1 = 0, // pack.json + textures/blocks|items/
    MinecraftLegacy     // pack.mcmeta + assets/minecraft/textures/block|item/
};

enum class TextureFilterMode : uint8_t {
    Nearest = 0, // Crisp pixel-art magnification
    Linear  = 1  // Smooth stylized / hand-painted magnification
};

enum class PackTintMode : uint8_t {
    None        = 0, // Direct stylized colors (EngineNativeV1 default)
    McGrayscale = 1, // Multiply grayscale foliage/water & composite grass side overlay (MC default)
    Auto        = 2  // Use McGrayscale if grass_block_side_overlay.png exists, else None
};

struct TexturePackData {
    uint32_t                 tileSize   = 16;
    TextureFilterMode        filter     = TextureFilterMode::Nearest;
    uint32_t                 layerCount = 0;
    std::vector<std::string> layerNames;
    std::vector<uint8_t>     layerIsAlphaTest; // 1 = preserve alpha coverage in mipmaps
    std::vector<uint8_t>     pixels;           // layerCount * tileSize * tileSize * 4 (RGBA8)
};

struct PackArchiveLoadDesc {
    const IPackArchive* primaryArchive    = nullptr;
    ResourcePackFormat  primaryFormat     = ResourcePackFormat::EngineNativeV1;
    PackTintMode        primaryTintMode   = PackTintMode::None;

    const IPackArchive* fallbackArchive   = nullptr;
    ResourcePackFormat  fallbackFormat    = ResourcePackFormat::MinecraftLegacy;
    PackTintMode        fallbackTintMode  = PackTintMode::McGrayscale;

    uint32_t            requestedTileSize = 0; // 0 = auto-detect (snapped to 16/32/64/128)
    TextureFilterMode   filter            = TextureFilterMode::Nearest;
};

// Snaps an arbitrary width to the nearest supported texture array tile size: 16, 32, 64, or 128.
uint32_t normalizePackTileSize(uint32_t rawWidth) noexcept;

// Probes the natural block texture tile size (16/32/64/128) from an archive without full PNG decode.
uint32_t detectArchiveBlockTileSize(const IPackArchive& archive, ResourcePackFormat format);

// Loads all 81 built-in engine:* blocks from a primary IPackArchive (Engine Pack v1 or MC Legacy),
// with optional fallback archive and procedural missing-tile fallback.
// Guarantees BlockId (0..80) indices remain strictly stable across pack switches.
bool loadTexturePackFromArchives(const PackArchiveLoadDesc& desc,
                                 BlockRegistry&             outRegistry,
                                 TexturePackData&           outTextures);

// Legacy convenience entry point: loads a Minecraft resource pack ZIP (e.g. Quadral 1.21.4).
// Always produces a valid fallback pack even if the ZIP cannot be opened.
bool loadQuadralTexturePack(const std::string& zipPath,
                            BlockRegistry&     outRegistry,
                            TexturePackData&   outTextures);

struct BlockTextureExportEntry {
    std::string pngFileName; // e.g. "stone.png", "grass_block_top.png"
    BlockId     blockId = Block::Air;
    FaceDir     faceDir = FaceDir::PosY;
};

// Returns every unique canonical block texture PNG name mapped to its source (BlockId, FaceDir),
// used by ResourcePackManager::exportTemplatePack() to export editable Engine Pack v1 templates.
std::vector<BlockTextureExportEntry> getCanonicalBlockTextureExports();

} // namespace voxel
