#include "assets/item_registry.h"
#include "assets/pack_archive.h"
#include "core/log.h"
#include "io/world_codec.h"

#pragma warning(push, 0)
#include <stb_image.h>
#pragma warning(pop)

#include <algorithm>
#include <cmath>
#include <cstring>

namespace voxel {

namespace {

ItemCategory categoryFromCatalogGroup(BlockCatalogGroup grp) noexcept {
    switch (grp) {
        case BlockCatalogGroup::Terrain:       return ItemCategory::Terrain;
        case BlockCatalogGroup::GeologyOres:   return ItemCategory::GeologyOres;
        case BlockCatalogGroup::WoodFlora:     return ItemCategory::WoodFlora;
        case BlockCatalogGroup::Building:      return ItemCategory::Building;
        case BlockCatalogGroup::StairsSlabs:   return ItemCategory::StairsSlabs;
        case BlockCatalogGroup::FencesWalls:   return ItemCategory::FencesWalls;
        case BlockCatalogGroup::Colors:        return ItemCategory::Colors;
        case BlockCatalogGroup::LightingDecor: return ItemCategory::LightingDecor;
    }
    return ItemCategory::Building;
}

bool decodeItemIconFromArchive(const IPackArchive&   archive,
                               std::string_view      relPath,
                               uint32_t              requestedSize,
                               std::vector<uint8_t>& outRgba,
                               uint32_t&             outSize) {
    if (!archive.isOpen()) return false;
    std::vector<uint8_t> compressed;
    if (!archive.readFile(relPath, compressed)) {
        return false;
    }

    int w = 0, h = 0, ch = 0;
    stbi_uc* decoded = stbi_load_from_memory(
        compressed.data(), static_cast<int>(compressed.size()), &w, &h, &ch, 4);
    if (!decoded || w <= 0 || h <= 0) {
        if (decoded) stbi_image_free(decoded);
        return false;
    }

    // Animated vertical strips -> take top square frame
    int srcH = h;
    if (h > w && (h % w) == 0) {
        srcH = w;
    }

    const uint32_t N = (requestedSize > 0)
        ? normalizePackTileSize(requestedSize)
        : normalizePackTileSize(static_cast<uint32_t>(w));
    outSize = N;
    outRgba.resize(static_cast<size_t>(N) * N * 4u);

    if (static_cast<uint32_t>(w) == N && static_cast<uint32_t>(srcH) == N) {
        std::memcpy(outRgba.data(), decoded, outRgba.size());
    } else {
        for (uint32_t dy = 0; dy < N; ++dy) {
            const uint32_t sy = (dy * static_cast<uint32_t>(srcH)) / N;
            for (uint32_t dx = 0; dx < N; ++dx) {
                const uint32_t sx = (dx * static_cast<uint32_t>(w)) / N;
                const size_t si   = (static_cast<size_t>(sy) * static_cast<size_t>(w) + sx) * 4u;
                const size_t di   = (static_cast<size_t>(dy) * N + dx) * 4u;
                outRgba[di + 0] = decoded[si + 0];
                outRgba[di + 1] = decoded[si + 1];
                outRgba[di + 2] = decoded[si + 2];
                outRgba[di + 3] = decoded[si + 3];
            }
        }
    }

    stbi_image_free(decoded);
    return true;
}

bool tryLoadItemIconFromTier(const IPackArchive*   archive,
                             ResourcePackFormat    format,
                             const char*           engineFile,
                             const char*           mcFile,
                             uint32_t              requestedSize,
                             std::vector<uint8_t>& outRgba,
                             uint32_t&             outSize) {
    if (!archive || !archive->isOpen()) return false;

    if (format == ResourcePackFormat::EngineNativeV1) {
        if (decodeItemIconFromArchive(*archive, std::string("textures/items/") + engineFile,
                                      requestedSize, outRgba, outSize)) {
            return true;
        }
        if (std::strcmp(engineFile, mcFile) != 0) {
            if (decodeItemIconFromArchive(*archive, std::string("textures/items/") + mcFile,
                                          requestedSize, outRgba, outSize)) {
                return true;
            }
        }
        return false;
    }

    // MinecraftLegacy
    if (decodeItemIconFromArchive(*archive, std::string("assets/minecraft/textures/item/") + mcFile,
                                  requestedSize, outRgba, outSize)) {
        return true;
    }
    if (std::strcmp(engineFile, mcFile) != 0) {
        if (decodeItemIconFromArchive(*archive, std::string("assets/minecraft/textures/item/") + engineFile,
                                      requestedSize, outRgba, outSize)) {
            return true;
        }
    }
    return false;
}

// Magenta/black missing-texture checkerboard 16x16 icon used when no resource pack is loaded.
std::vector<uint8_t> makeMissingItemIcon16() {
    constexpr uint32_t N = ItemRegistry::ITEM_ICON_SRC_SIZE;
    std::vector<uint8_t> px(static_cast<size_t>(N) * N * 4u, 255u);
    for (uint32_t y = 0; y < N; ++y) {
        for (uint32_t x = 0; x < N; ++x) {
            const bool   magenta = (((x / 4u) + (y / 4u)) & 1u) == 0u;
            const size_t i       = (static_cast<size_t>(y) * N + x) * 4u;
            px[i + 0] = magenta ? 245 : 22;
            px[i + 1] = magenta ? 30  : 22;
            px[i + 2] = magenta ? 235 : 22;
            px[i + 3] = 255;
        }
    }
    return px;
}

// Clean procedural 16x16 fallback 2D icon when a pack is active but an individual item entry is absent.
std::vector<uint8_t> makeFallbackItemIcon16(uint8_t r, uint8_t g, uint8_t b, bool diagonalTool) {
    constexpr uint32_t N = ItemRegistry::ITEM_ICON_SRC_SIZE;
    std::vector<uint8_t> px(static_cast<size_t>(N) * N * 4u, 0u);

    auto plot = [&](int x, int y, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca = 255) {
        if (x < 0 || y < 0 || x >= static_cast<int>(N) || y >= static_cast<int>(N)) return;
        const size_t i = (static_cast<size_t>(y) * N + static_cast<size_t>(x)) * 4u;
        px[i + 0] = cr;
        px[i + 1] = cg;
        px[i + 2] = cb;
        px[i + 3] = ca;
    };

    if (diagonalTool) {
        // Wooden handle from bottom-left to center
        for (int t = 2; t <= 10; ++t) {
            plot(t, 15 - t, 145, 96, 52);
            plot(t + 1, 15 - t, 112, 72, 38);
        }
        // Colored head at top-right
        for (int y = 2; y <= 7; ++y) {
            for (int x = 8; x <= 13; ++x) {
                if ((x - 10) + (5 - y) <= 3 && (x + y >= 11)) {
                    plot(x, y, r, g, b);
                }
            }
        }
    } else {
        // Gem / rounded material icon
        for (int y = 3; y <= 12; ++y) {
            for (int x = 3; x <= 12; ++x) {
                const float dx = static_cast<float>(x) - 7.5f;
                const float dy = static_cast<float>(y) - 7.5f;
                const float d  = std::sqrt(dx * dx + dy * dy);
                if (d <= 4.8f) {
                    const float shade = (dx + dy < 0.0f) ? 1.12f : 0.86f;
                    const uint8_t cr = static_cast<uint8_t>(std::clamp(static_cast<int>(r * shade), 0, 255));
                    const uint8_t cg = static_cast<uint8_t>(std::clamp(static_cast<int>(g * shade), 0, 255));
                    const uint8_t cb = static_cast<uint8_t>(std::clamp(static_cast<int>(b * shade), 0, 255));
                    plot(x, y, cr, cg, cb);
                }
            }
        }
    }
    return px;
}

} // namespace

ItemRegistry::ItemRegistry() {
    ItemDef empty{};
    empty.id           = Item::None;
    empty.kind         = ItemKind::None;
    empty.category     = ItemCategory::Terrain;
    empty.blockId      = Block::Air;
    empty.name         = "Empty";
    empty.namespacedId = "engine:air";
    empty.atlasSlot    = 0;
    m_items.push_back(std::move(empty));
    m_idByNamespace["engine:air"]    = Item::None;
    m_idByNamespace["minecraft:air"] = Item::None;
}

ItemId ItemRegistry::registerItem(ItemDef def) {
    const ItemId newId = static_cast<ItemId>(m_items.size());
    def.id             = newId;
    def.atlasSlot      = newId;
    if (!def.namespacedId.empty()) {
        m_idByNamespace[def.namespacedId] = newId;
        // Auto-register read-only minecraft:<key> alias for backward compatibility
        constexpr std::string_view kEnginePrefix = "engine:";
        if (def.namespacedId.starts_with(kEnginePrefix)) {
            std::string mcAlias;
            mcAlias.reserve(10u + (def.namespacedId.size() - kEnginePrefix.size()));
            mcAlias.append("minecraft:");
            mcAlias.append(def.namespacedId.data() + kEnginePrefix.size(),
                           def.namespacedId.size() - kEnginePrefix.size());
            m_idByNamespace[std::move(mcAlias)] = newId;
        }
    }
    m_items.push_back(std::move(def));
    return newId;
}

void ItemRegistry::buildFromBlocksAndArchives(const BlockRegistry& blocks,
                                              const IPackArchive*  primaryArchive,
                                              ResourcePackFormat   primaryFormat,
                                              const IPackArchive*  fallbackArchive,
                                              ResourcePackFormat   fallbackFormat,
                                              uint32_t             targetIconSize) {
    m_items.clear();
    m_blockToItem.clear();
    m_idByNamespace.clear();
    m_itemIconPixels.clear();
    m_itemIconSizes.clear();
    m_loaded2DIconCount = 0;

    // Slot 0: None / Air
    {
        ItemDef empty{};
        empty.id           = Item::None;
        empty.kind         = ItemKind::None;
        empty.category     = ItemCategory::Terrain;
        empty.blockId      = Block::Air;
        empty.name         = "Empty";
        empty.namespacedId = "engine:air";
        empty.atlasSlot    = 0;
        m_items.push_back(std::move(empty));
        m_idByNamespace["engine:air"]    = Item::None;
        m_idByNamespace["minecraft:air"] = Item::None;
    }

    // 1. Register only default states as inventory items; map all state variants back to their base item (for Pick Block)
    m_blockToItem.assign(blocks.count(), Item::None);
    for (BlockId bid = 1; bid < blocks.count(); ++bid) {
        const BlockDef& bdef = blocks.get(bid);
        if (!bdef.isDefaultState() || bdef.renderLayer == BlockRenderLayer::None) continue;
        ItemDef idef{};
        idef.kind         = ItemKind::Block;
        idef.category     = categoryFromCatalogGroup(bdef.catalogGroup);
        idef.blockId      = bid;
        idef.name         = bdef.name;
        idef.namespacedId = bdef.namespacedId;
        const ItemId iid  = registerItem(std::move(idef));
        m_blockToItem[bid] = iid;
    }
    for (BlockId bid = 1; bid < blocks.count(); ++bid) {
        if (m_blockToItem[bid] == Item::None) {
            const BlockId baseId = blocks.baseState(bid);
            if (baseId < m_blockToItem.size()) {
                m_blockToItem[bid] = m_blockToItem[baseId];
            }
        }
    }

    // 2. Register classic 2D Tools & Materials
    struct Builtin2DItemSpec {
        ItemKind    kind;
        const char* name;
        const char* namespacedId;
        const char* engineFile;
        const char* mcFile;
        uint8_t     fbR;
        uint8_t     fbG;
        uint8_t     fbB;
        bool        diagonalTool;
    };

    const Builtin2DItemSpec specs[] = {
        { ItemKind::Tool,     "Terrain Brush",   "engine:brush",           "brush.png",           "brush.png",           215, 165,  88, true  },
        { ItemKind::Tool,     "Diamond Pickaxe", "engine:diamond_pickaxe", "diamond_pickaxe.png", "diamond_pickaxe.png",  64, 224, 224, true  },
        { ItemKind::Tool,     "Diamond Shovel",  "engine:diamond_shovel",  "diamond_shovel.png",  "diamond_shovel.png",   64, 224, 224, true  },
        { ItemKind::Tool,     "Diamond Axe",     "engine:diamond_axe",     "diamond_axe.png",     "diamond_axe.png",      64, 224, 224, true  },
        { ItemKind::Tool,     "Diamond Sword",   "engine:diamond_sword",   "diamond_sword.png",   "diamond_sword.png",    64, 224, 224, true  },
        { ItemKind::Tool,     "Bucket",          "engine:bucket",          "bucket.png",          "bucket.png",          190, 195, 205, false },
        { ItemKind::Tool,     "Water Bucket",    "engine:water_bucket",    "water_bucket.png",    "water_bucket.png",     60, 145, 235, false },
        { ItemKind::Tool,     "Lava Bucket",     "engine:lava_bucket",     "lava_bucket.png",     "lava_bucket.png",     245, 115,  30, false },
        { ItemKind::Tool,     "Compass",         "engine:compass",         "compass.png",         "compass_00.png",      210,  60,  60, false },
        { ItemKind::Tool,     "Flint & Steel",   "engine:flint_and_steel", "flint_and_steel.png", "flint_and_steel.png", 175, 180, 190, true  },
        { ItemKind::Material, "Coal",            "engine:coal",            "coal.png",            "coal.png",             48,  48,  54, false },
        { ItemKind::Material, "Iron Ingot",      "engine:iron_ingot",      "iron_ingot.png",      "iron_ingot.png",      215, 218, 222, false },
        { ItemKind::Material, "Gold Ingot",      "engine:gold_ingot",      "gold_ingot.png",      "gold_ingot.png",      245, 205,  60, false },
        { ItemKind::Material, "Diamond",         "engine:diamond",         "diamond.png",         "diamond.png",          75, 235, 235, false },
        { ItemKind::Material, "Stick",           "engine:stick",           "stick.png",           "stick.png",           150, 104,  54, true  },
        { ItemKind::Material, "Apple",           "engine:apple",           "apple.png",           "apple.png",           225,  48,  48, false },
    };

    for (const auto& s : specs) {
        ItemDef idef{};
        idef.kind            = s.kind;
        idef.category        = ItemCategory::ToolsItems;
        idef.blockId         = Block::Air;
        idef.name            = s.name;
        idef.namespacedId    = s.namespacedId;
        idef.iconTexturePath = s.engineFile;
        const ItemId iid     = registerItem(std::move(idef));

        std::vector<uint8_t> rgba;
        uint32_t             iconSize = ITEM_ICON_SRC_SIZE;
        bool                 loaded   = tryLoadItemIconFromTier(
            primaryArchive, primaryFormat, s.engineFile, s.mcFile, targetIconSize, rgba, iconSize);
        if (!loaded) {
            loaded = tryLoadItemIconFromTier(
                fallbackArchive, fallbackFormat, s.engineFile, s.mcFile, targetIconSize, rgba, iconSize);
        }

        const bool anyPackOpen = (primaryArchive && primaryArchive->isOpen()) ||
                                 (fallbackArchive && fallbackArchive->isOpen());
        if (loaded) {
            ++m_loaded2DIconCount;
        } else if (!anyPackOpen) {
            rgba     = makeMissingItemIcon16();
            iconSize = ITEM_ICON_SRC_SIZE;
        } else {
            rgba     = makeFallbackItemIcon16(s.fbR, s.fbG, s.fbB, s.diagonalTool);
            iconSize = ITEM_ICON_SRC_SIZE;
        }
        m_itemIconPixels.emplace(iid, std::move(rgba));
        m_itemIconSizes.emplace(iid, iconSize);
    }

    const size_t blockItemCount = (m_items.size() > 1 + std::size(specs))
                                      ? (m_items.size() - 1 - std::size(specs))
                                      : 0u;
    log::info("ItemRegistry built: %zu total items (%zu blocks + %u/%zu 2D pack icons)",
              m_items.size() - 1,
              blockItemCount,
              m_loaded2DIconCount,
              std::size(specs));
}

void ItemRegistry::buildFromBlocksAndPack(const BlockRegistry& blocks, const std::string& resourcePackPath) {
    std::unique_ptr<IPackArchive> archive;
    ResourcePackFormat            format = ResourcePackFormat::MinecraftLegacy;
    if (!resourcePackPath.empty()) {
        archive = openPackArchive(pathFromUtf8(resourcePackPath));
        if (archive && archive->hasFile("pack.json")) {
            format = ResourcePackFormat::EngineNativeV1;
        }
    }
    buildFromBlocksAndArchives(blocks, archive.get(), format, nullptr, ResourcePackFormat::MinecraftLegacy, 0);
}

std::optional<ItemId> ItemRegistry::findByNamespace(std::string_view namespacedId) const {
    auto it = m_idByNamespace.find(std::string(namespacedId));
    if (it != m_idByNamespace.end()) {
        return it->second;
    }
    return std::nullopt;
}

const std::vector<uint8_t>* ItemRegistry::iconPixels2D(ItemId id) const noexcept {
    auto it = m_itemIconPixels.find(id);
    return (it != m_itemIconPixels.end()) ? &it->second : nullptr;
}

uint32_t ItemRegistry::iconSize2D(ItemId id) const noexcept {
    auto it = m_itemIconSizes.find(id);
    return (it != m_itemIconSizes.end()) ? it->second : ITEM_ICON_SRC_SIZE;
}

const char* ItemRegistry::categoryName(ItemCategory cat) noexcept {
    switch (cat) {
        case ItemCategory::Terrain:       return "Terrain";
        case ItemCategory::GeologyOres:   return "Ores & Stone";
        case ItemCategory::WoodFlora:     return "Wood & Flora";
        case ItemCategory::Building:      return "Building";
        case ItemCategory::StairsSlabs:   return "Stairs & Slabs";
        case ItemCategory::FencesWalls:   return "Fences & Walls";
        case ItemCategory::Colors:        return "Colors";
        case ItemCategory::LightingDecor: return "Light & Decor";
        case ItemCategory::ToolsItems:    return "Tools & Items";
        case ItemCategory::Count:         return "All";
    }
    return "All";
}

} // namespace voxel
