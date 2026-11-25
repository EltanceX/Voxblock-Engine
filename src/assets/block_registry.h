#pragma once

#include "core/types.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace voxel {

namespace Block {
constexpr BlockId Air         = 0;
constexpr BlockId Bedrock     = 1;
constexpr BlockId Stone       = 2;
constexpr BlockId Dirt        = 3;
constexpr BlockId Grass       = 4;
constexpr BlockId SnowGrass   = 5;
constexpr BlockId Sand        = 6;
constexpr BlockId Gravel      = 7;
constexpr BlockId Clay        = 8;
constexpr BlockId Snow        = 9;
constexpr BlockId Water       = 10;
constexpr BlockId OakLog      = 11;
constexpr BlockId OakLeaves   = 12;
constexpr BlockId Cobblestone = 13;
constexpr BlockId OakPlanks   = 14;
constexpr BlockId CoalOre     = 15;
constexpr BlockId IronOre     = 16;
constexpr BlockId Count       = 17;
} // namespace Block

enum class BlockRenderLayer : uint8_t {
    None = 0,
    Opaque,
    AlphaTest,
    Transparent
};

struct BlockDef {
    BlockId                     id          = Block::Air;
    std::string                 name;
    BlockRenderLayer            renderLayer = BlockRenderLayer::None;
    bool                        isSolid     = false;
    bool                        castsAO     = false;
    std::array<uint16_t, 6>     faceLayers{}; // indexed by FaceDir
};

class BlockRegistry {
public:
    BlockRegistry();

    void registerBlock(BlockDef def);

    const BlockDef& get(BlockId id) const {
        return (id < m_blocks.size()) ? m_blocks[id] : m_blocks[Block::Air];
    }

    size_t count() const { return m_blocks.size(); }

    bool shouldRenderFace(BlockId selfId, BlockId neighborId) const {
        if (selfId == Block::Air) return false;
        const BlockDef& self     = get(selfId);
        const BlockDef& neighbor = get(neighborId);

        switch (self.renderLayer) {
            case BlockRenderLayer::None:
                return false;
            case BlockRenderLayer::Opaque:
                return !neighbor.isSolid;
            case BlockRenderLayer::AlphaTest:
                return !neighbor.isSolid;
            case BlockRenderLayer::Transparent:
                return (neighborId != selfId) && !neighbor.isSolid;
        }
        return false;
    }

    uint16_t faceTextureLayer(BlockId id, FaceDir dir) const {
        return get(id).faceLayers[static_cast<size_t>(dir)];
    }

private:
    std::vector<BlockDef> m_blocks;
};

} // namespace voxel
