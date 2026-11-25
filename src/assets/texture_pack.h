#pragma once

#include "assets/block_registry.h"

#include <cstdint>
#include <string>
#include <vector>

namespace voxel {

struct TexturePackData {
    uint32_t                 tileSize   = 16;
    uint32_t                 layerCount = 0;
    std::vector<std::string> layerNames;
    std::vector<uint8_t>     layerIsAlphaTest; // 1 = preserve alpha coverage in mipmaps
    std::vector<uint8_t>     pixels;           // layerCount * tileSize * tileSize * 4 (RGBA8)
};

// Loads v1 core blocks from a Minecraft resource pack ZIP (e.g. Quadral 1.21.4)
// Always produces a valid fallback pack even if the ZIP cannot be opened.
bool loadQuadralTexturePack(const std::string& zipPath,
                            BlockRegistry&     outRegistry,
                            TexturePackData&   outTextures);

} // namespace voxel
