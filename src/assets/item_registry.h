#pragma once

#include "assets/block_registry.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace voxel {

using ItemId = uint16_t;

namespace Item {
constexpr ItemId None = 0;
} // namespace Item

enum class ItemKind : uint8_t {
    None = 0,
    Block,    // Cube blocks bake as 3D isometric models; CrossQuad blocks bake as 2D icons
    Tool,     // 2D tools/brushes (pickaxe, shovel, axe, sword, brush, bucket, etc.)
    Material  // 2D materials/consumables (coal, ingots, diamond, stick, apple, etc.)
};

enum class ItemCategory : uint8_t {
    Terrain = 0,
    GeologyOres,
    WoodFlora,
    Building,
    ToolsItems,
    Count
};

struct ItemDef {
    ItemId       id              = Item::None;
    ItemKind     kind            = ItemKind::None;
    ItemCategory category        = ItemCategory::Terrain;
    BlockId      blockId         = Block::Air; // Valid only when kind == ItemKind::Block
    std::string  name;
    std::string  namespacedId;
    std::string  iconTexturePath; // ZIP path for 2D items (e.g. "assets/minecraft/textures/item/brush.png")
    uint16_t     atlasSlot       = 0;
};

// Unified registry for both placeable blocks (1..80) and 2D tools/materials.
// Hotbar & Creative Inventory operate uniformly on ItemId.
class ItemRegistry {
public:
    static constexpr uint32_t ITEM_ICON_SRC_SIZE = 16;

    ItemRegistry();

    void buildFromBlocksAndPack(const BlockRegistry& blocks, const std::string& resourcePackZipPath);

    const ItemDef& get(ItemId id) const noexcept {
        return (id < m_items.size()) ? m_items[id] : m_items[Item::None];
    }

    ItemId itemForBlock(BlockId blockId) const noexcept {
        return (blockId < m_blockToItem.size()) ? m_blockToItem[blockId] : Item::None;
    }

    std::optional<ItemId> findByNamespace(std::string_view namespacedId) const;

    size_t count() const noexcept { return m_items.size(); }
    uint32_t loaded2DIconCount() const noexcept { return m_loaded2DIconCount; }

    // Returns 16x16 RGBA8 pixel data (1024 bytes) for non-block 2D items, or nullptr if not present.
    const std::vector<uint8_t>* iconPixels2D(ItemId id) const noexcept;

    static const char* categoryName(ItemCategory cat) noexcept;

private:
    ItemId registerItem(ItemDef def);

    std::vector<ItemDef>                       m_items;
    std::vector<ItemId>                        m_blockToItem;
    std::unordered_map<std::string, ItemId>    m_idByNamespace;
    std::unordered_map<ItemId, std::vector<uint8_t>> m_itemIconPixels;
    uint32_t                                   m_loaded2DIconCount = 0;
};

} // namespace voxel
