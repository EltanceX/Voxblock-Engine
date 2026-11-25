#include "assets/block_registry.h"

namespace voxel {

BlockRegistry::BlockRegistry() {
    m_blocks.resize(Block::Count);
    m_blocks[Block::Air] = BlockDef{
        Block::Air, "Air", BlockRenderLayer::None, false, false, { 0, 0, 0, 0, 0, 0 }
    };
}

void BlockRegistry::registerBlock(BlockDef def) {
    if (def.id >= m_blocks.size()) {
        m_blocks.resize(static_cast<size_t>(def.id) + 1);
    }
    m_blocks[def.id] = std::move(def);
}

} // namespace voxel
