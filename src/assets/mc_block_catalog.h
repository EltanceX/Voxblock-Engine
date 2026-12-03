#pragma once

#include "assets/block_registry.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace voxel {

struct CatalogRgba {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;
};

struct CatalogFaceSpec {
    std::string png;
    std::string overlayPng;
    bool        mcDefaultTint = false;
    bool        explicitTint  = false;
    bool        overrideAlpha = false;
    bool        isAlphaTest   = false;
    CatalogRgba tint{};
};

struct CatalogBlockSpec {
    BlockId                        id           = Block::Air; // 0 => auto-assigned sequentially >= Block::Count
    std::string                    name;
    std::string                    namespacedId;
    BlockRenderLayer               renderLayer  = BlockRenderLayer::Opaque;
    BlockShape                     shape        = BlockShape::Cube;
    BlockStateKind                 stateKind    = BlockStateKind::None;
    BlockCatalogGroup              catalogGroup = BlockCatalogGroup::Building;
    bool                           isSolid      = true;
    bool                           castsAO      = true;
    bool                           selectable   = true;
    bool                           cullSameType = false;
    uint8_t                        emission     = 0;
    std::array<CatalogFaceSpec, 6> faces{};
};

// Phase B2: Data-driven Minecraft Material Family Catalog Generator (350+ additional blocks).
// Generates Wood/Stem families, Stone/Masonry/Deepslate/Tuff/Copper/Nether/Quartz/Prismarine families,
// 16-color decorative families (Wool/Carpet/Concrete/Powder/Terracotta/Glazed/StainedGlass/Panes),
// and Metals/Gems/Lighting/Decor blocks, binding directly to standard Minecraft / Quadral PNG textures.
// Automatically skips any namespacedId already present in `ioSpecs` and assigns sequential BlockIds >= Block::Count.
void appendMcCatalogBlockSpecs(std::vector<CatalogBlockSpec>& ioSpecs);

} // namespace voxel
