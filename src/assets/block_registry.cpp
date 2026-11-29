#include "assets/block_registry.h"

namespace voxel {

BlockRegistry::BlockRegistry() {
    m_blocks.resize(Block::Count);
    BlockDef air{};
    air.id           = Block::Air;
    air.name         = "Air";
    air.namespacedId = "engine:air";
    air.renderLayer  = BlockRenderLayer::None;
    air.shape        = BlockShape::Cube;
    air.isSolid      = false;
    air.castsAO      = false;
    air.selectable   = false;
    air.cullSameType = false;
    air.emission     = 0;
    m_blocks[Block::Air] = air;
    m_idByNamespace[air.namespacedId]     = Block::Air;
    m_idByNamespace["minecraft:air"]      = Block::Air;
    m_idByNamespace["minecraft:cave_air"] = Block::Air;
    m_idByNamespace["minecraft:void_air"] = Block::Air;
}

void BlockRegistry::registerBlock(BlockDef def) {
    if (def.id >= m_blocks.size()) {
        m_blocks.resize(static_cast<size_t>(def.id) + 1);
    }
    if (!def.namespacedId.empty()) {
        m_idByNamespace[def.namespacedId] = def.id;
        // Auto-register read-only minecraft:<key> compatibility alias for legacy .vxr saves & MC import
        constexpr std::string_view kEnginePrefix = "engine:";
        if (def.namespacedId.starts_with(kEnginePrefix)) {
            std::string mcAlias;
            mcAlias.reserve(10u + (def.namespacedId.size() - kEnginePrefix.size()));
            mcAlias.append("minecraft:");
            mcAlias.append(def.namespacedId.data() + kEnginePrefix.size(),
                           def.namespacedId.size() - kEnginePrefix.size());
            m_idByNamespace[std::move(mcAlias)] = def.id;
        }
    }
    m_blocks[def.id] = std::move(def);
}

void BlockRegistry::registerAlias(const std::string& namespacedId, BlockId id) {
    m_idByNamespace[namespacedId] = id;
}

std::optional<BlockId> BlockRegistry::findByNamespace(std::string_view namespacedId) const {
    auto it = m_idByNamespace.find(std::string(namespacedId));
    if (it != m_idByNamespace.end()) {
        return it->second;
    }
    return std::nullopt;
}

} // namespace voxel
