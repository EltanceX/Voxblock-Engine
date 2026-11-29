#include "assets/item_registry.h"
#include "assets/zip_reader.h"
#include "core/log.h"

#pragma warning(push, 0)
#include <stb_image.h>
#pragma warning(pop)

#include <algorithm>
#include <cmath>

namespace voxel {

namespace {

ItemCategory classifyBlockCategory(BlockId id) noexcept {
    if (id <= Block::Gravel || (id >= Block::Snow && id <= Block::Lava) ||
        id == Block::Clay || id == Block::Mud || id == Block::MossBlock) {
        return ItemCategory::Terrain;
    }
    if ((id >= Block::Deepslate && id <= Block::Calcite) ||
        (id >= Block::CoalOre && id <= Block::DeepslateEmeraldOre)) {
        return ItemCategory::GeologyOres;
    }
    if ((id >= Block::OakLog && id <= Block::DarkOakPlanks) ||
        id == Block::Cactus ||
        (id >= Block::ShortGrass && id <= Block::SugarCane)) {
        return ItemCategory::WoodFlora;
    }
    return ItemCategory::Building;
}

bool decodeItemIcon16FromZip(const ZipReader& zip, const std::string& zipPath, std::vector<uint8_t>& outRgba16) {
    std::vector<uint8_t> compressed;
    if (!zip.extractFile(zipPath, compressed)) {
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

    constexpr uint32_t N = ItemRegistry::ITEM_ICON_SRC_SIZE;
    outRgba16.resize(static_cast<size_t>(N) * N * 4u);
    for (uint32_t dy = 0; dy < N; ++dy) {
        const uint32_t sy = (dy * static_cast<uint32_t>(srcH)) / N;
        for (uint32_t dx = 0; dx < N; ++dx) {
            const uint32_t sx = (dx * static_cast<uint32_t>(w)) / N;
            const size_t si   = (static_cast<size_t>(sy) * static_cast<size_t>(w) + sx) * 4u;
            const size_t di   = (static_cast<size_t>(dy) * N + dx) * 4u;
            outRgba16[di + 0] = decoded[si + 0];
            outRgba16[di + 1] = decoded[si + 1];
            outRgba16[di + 2] = decoded[si + 2];
            outRgba16[di + 3] = decoded[si + 3];
        }
    }

    stbi_image_free(decoded);
    return true;
}

// Clean procedural 16x16 fallback 2D icon when ZIP is unavailable or an entry is absent.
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

void ItemRegistry::buildFromBlocksAndPack(const BlockRegistry& blocks, const std::string& resourcePackZipPath) {
    m_items.clear();
    m_blockToItem.clear();
    m_idByNamespace.clear();
    m_itemIconPixels.clear();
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

    // 1. Auto-register all placeable blocks from BlockRegistry (1..count-1)
    m_blockToItem.assign(blocks.count(), Item::None);
    for (BlockId bid = 1; bid < blocks.count(); ++bid) {
        const BlockDef& bdef = blocks.get(bid);
        ItemDef idef{};
        idef.kind         = ItemKind::Block;
        idef.category     = classifyBlockCategory(bid);
        idef.blockId      = bid;
        idef.name         = bdef.name;
        idef.namespacedId = bdef.namespacedId;
        const ItemId iid  = registerItem(std::move(idef));
        m_blockToItem[bid] = iid;
    }

    // 2. Register classic 2D Tools & Materials (icons loaded from Quadral ZIP textures/item/*.png)
    struct Builtin2DItemSpec {
        ItemKind    kind;
        const char* name;
        const char* namespacedId;
        const char* zipPngPath;
        uint8_t     fbR;
        uint8_t     fbG;
        uint8_t     fbB;
        bool        diagonalTool;
    };

    const Builtin2DItemSpec specs[] = {
        { ItemKind::Tool,     "Terrain Brush",   "engine:brush",           "assets/minecraft/textures/item/brush.png",           215, 165,  88, true  },
        { ItemKind::Tool,     "Diamond Pickaxe", "engine:diamond_pickaxe", "assets/minecraft/textures/item/diamond_pickaxe.png",  64, 224, 224, true  },
        { ItemKind::Tool,     "Diamond Shovel",  "engine:diamond_shovel",  "assets/minecraft/textures/item/diamond_shovel.png",   64, 224, 224, true  },
        { ItemKind::Tool,     "Diamond Axe",     "engine:diamond_axe",     "assets/minecraft/textures/item/diamond_axe.png",      64, 224, 224, true  },
        { ItemKind::Tool,     "Diamond Sword",   "engine:diamond_sword",   "assets/minecraft/textures/item/diamond_sword.png",    64, 224, 224, true  },
        { ItemKind::Tool,     "Bucket",          "engine:bucket",          "assets/minecraft/textures/item/bucket.png",          190, 195, 205, false },
        { ItemKind::Tool,     "Water Bucket",    "engine:water_bucket",    "assets/minecraft/textures/item/water_bucket.png",     60, 145, 235, false },
        { ItemKind::Tool,     "Lava Bucket",     "engine:lava_bucket",     "assets/minecraft/textures/item/lava_bucket.png",     245, 115,  30, false },
        { ItemKind::Tool,     "Compass",         "engine:compass",         "assets/minecraft/textures/item/compass_00.png",      210,  60,  60, false },
        { ItemKind::Tool,     "Flint & Steel",   "engine:flint_and_steel", "assets/minecraft/textures/item/flint_and_steel.png", 175, 180, 190, true  },
        { ItemKind::Material, "Coal",            "engine:coal",            "assets/minecraft/textures/item/coal.png",             48,  48,  54, false },
        { ItemKind::Material, "Iron Ingot",      "engine:iron_ingot",      "assets/minecraft/textures/item/iron_ingot.png",      215, 218, 222, false },
        { ItemKind::Material, "Gold Ingot",      "engine:gold_ingot",      "assets/minecraft/textures/item/gold_ingot.png",      245, 205,  60, false },
        { ItemKind::Material, "Diamond",         "engine:diamond",         "assets/minecraft/textures/item/diamond.png",          75, 235, 235, false },
        { ItemKind::Material, "Stick",           "engine:stick",           "assets/minecraft/textures/item/stick.png",           150, 104,  54, true  },
        { ItemKind::Material, "Apple",           "engine:apple",           "assets/minecraft/textures/item/apple.png",           225,  48,  48, false },
    };

    ZipReader zip;
    const bool zipOpened = !resourcePackZipPath.empty() && zip.open(resourcePackZipPath);

    for (const auto& s : specs) {
        ItemDef idef{};
        idef.kind            = s.kind;
        idef.category        = ItemCategory::ToolsItems;
        idef.blockId         = Block::Air;
        idef.name            = s.name;
        idef.namespacedId    = s.namespacedId;
        idef.iconTexturePath = s.zipPngPath;
        const ItemId iid     = registerItem(std::move(idef));

        std::vector<uint8_t> rgba16;
        if (zipOpened && decodeItemIcon16FromZip(zip, s.zipPngPath, rgba16)) {
            ++m_loaded2DIconCount;
        } else {
            rgba16 = makeFallbackItemIcon16(s.fbR, s.fbG, s.fbB, s.diagonalTool);
        }
        m_itemIconPixels.emplace(iid, std::move(rgba16));
    }

    log::info("ItemRegistry built: %zu total items (%zu blocks + %u/%zu 2D pack icons)",
              m_items.size() - 1,
              blocks.count() > 0 ? blocks.count() - 1 : 0,
              m_loaded2DIconCount,
              std::size(specs));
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

const char* ItemRegistry::categoryName(ItemCategory cat) noexcept {
    switch (cat) {
        case ItemCategory::Terrain:     return "Terrain";
        case ItemCategory::GeologyOres: return "Geology & Ores";
        case ItemCategory::WoodFlora:   return "Wood & Flora";
        case ItemCategory::Building:    return "Building";
        case ItemCategory::ToolsItems:  return "Tools & Items";
        case ItemCategory::Count:       return "All";
    }
    return "All";
}

} // namespace voxel
