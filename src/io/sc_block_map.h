#pragma once

#include "assets/block_registry.h"

#include <array>
#include <cstdint>
#include <string>

namespace voxel {

// Survivalcraft 2.4 Terrain cell bit-field constants (Terrain.cs)
constexpr uint32_t SC_MAX_BLOCK_ID  = 1024u;
constexpr uint32_t SC_CONTENTS_MASK = 0x000003FFu; // bits [0..9]   block contents ID (0..1023)
constexpr uint32_t SC_LIGHT_MASK    = 0x00003C00u; // bits [10..13] light level (reused as RLE count on disk)
constexpr uint32_t SC_LIGHT_SHIFT   = 10u;
constexpr uint32_t SC_DATA_MASK     = 0xFFFFC000u; // bits [14..31] 18-bit block data
constexpr uint32_t SC_DATA_SHIFT    = 14u;

// Key Survivalcraft 2.4 vanilla block IDs used by codec/export logic
namespace ScBlock {
constexpr uint16_t Air        = 0;
constexpr uint16_t Bedrock    = 1;
constexpr uint16_t Dirt       = 2;
constexpr uint16_t Granite    = 3;
constexpr uint16_t Sandstone  = 4;
constexpr uint16_t Cobble     = 5;
constexpr uint16_t Gravel     = 6;
constexpr uint16_t Sand       = 7;
constexpr uint16_t Grass      = 8;
constexpr uint16_t OakWood    = 9;
constexpr uint16_t BirchWood  = 10;
constexpr uint16_t SpruceWood = 11;
constexpr uint16_t OakLeaves  = 12;
constexpr uint16_t BirchLeaves  = 13;
constexpr uint16_t SpruceLeaves = 14;
constexpr uint16_t Glass      = 15;
constexpr uint16_t CoalOre    = 16;
constexpr uint16_t WickerLamp = 17;
constexpr uint16_t Water      = 18;
constexpr uint16_t TallGrass  = 19;
constexpr uint16_t RedFlower  = 20;
constexpr uint16_t Planks     = 21;
constexpr uint16_t PurpleFlower = 24;
constexpr uint16_t WhiteFlower  = 25;
constexpr uint16_t StoneBrick = 26;
constexpr uint16_t CraftingTable = 27;
constexpr uint16_t DryBush    = 28;
constexpr uint16_t Torch      = 31;
constexpr uint16_t IronOre    = 39;
constexpr uint16_t CopperOre  = 41;
constexpr uint16_t Snow       = 61;
constexpr uint16_t Ice        = 62;
constexpr uint16_t Furnace    = 64;
constexpr uint16_t Limestone  = 66;
constexpr uint16_t Basalt     = 67;
constexpr uint16_t Marble     = 68;
constexpr uint16_t Clay       = 72;
constexpr uint16_t Bricks     = 73;
constexpr uint16_t Magma      = 92;
constexpr uint16_t SaltpeterOre = 100;
constexpr uint16_t SulphurOre   = 101;
constexpr uint16_t MediumKeg    = 106;
constexpr uint16_t DiamondOre   = 112;
constexpr uint16_t Cactus       = 127;
constexpr uint16_t GermaniumOre = 148;
constexpr uint16_t MimosaWood   = 255;
constexpr uint16_t MimosaLeaves = 256;
constexpr uint16_t PoplarWood   = 262;
constexpr uint16_t PoplarLeaves = 263;
} // namespace ScBlock

[[nodiscard]] constexpr uint16_t scExtractContents(uint32_t cell) noexcept {
    return static_cast<uint16_t>(cell & SC_CONTENTS_MASK);
}

[[nodiscard]] constexpr uint8_t scExtractLight(uint32_t cell) noexcept {
    return static_cast<uint8_t>((cell >> SC_LIGHT_SHIFT) & 0xFu);
}

[[nodiscard]] constexpr uint32_t scExtractData(uint32_t cell) noexcept {
    return cell >> SC_DATA_SHIFT;
}

[[nodiscard]] constexpr uint32_t scClearLight(uint32_t cell) noexcept {
    return cell & ~SC_LIGHT_MASK;
}

[[nodiscard]] constexpr uint32_t scMakeCellValue(uint16_t contents,
                                                 uint8_t  light = 0,
                                                 uint32_t data  = 0) noexcept {
    return (static_cast<uint32_t>(contents) & SC_CONTENTS_MASK)
         | ((static_cast<uint32_t>(light) & 0xFu) << SC_LIGHT_SHIFT)
         | (data << SC_DATA_SHIFT);
}

[[nodiscard]] constexpr bool scIsFluidContents(uint16_t contents) noexcept {
    return contents == ScBlock::Water || contents == ScBlock::Magma;
}

[[nodiscard]] constexpr uint32_t scMakeFluidData(uint32_t level, bool isTop) noexcept {
    return (level & 0xFu) | (isTop ? 0x10u : 0u);
}

struct ScExportBlock {
    uint16_t contents    = ScBlock::Air;
    uint32_t defaultData = 0;
};

// O(1) bidirectional block mapper between Survivalcraft 2.4 (contents 0..1023)
// and Voxel Engine BlockId (0..Block::Count-1).
class ScBlockMap {
public:
    ScBlockMap();

    // Import: Survivalcraft 32-bit cell value -> engine BlockId.
    // Sets *outMapped = true if the SC block ID is explicitly recognized/mapped.
    [[nodiscard]] BlockId fromScCell(uint32_t scCellValue, bool* outMapped = nullptr) const noexcept {
        return fromScContents(scExtractContents(scCellValue), outMapped);
    }

    [[nodiscard]] BlockId fromScContents(uint16_t scContents, bool* outMapped = nullptr) const noexcept {
        if (scContents >= SC_MAX_BLOCK_ID) {
            if (outMapped) *outMapped = false;
            return Block::Stone;
        }
        if (outMapped) *outMapped = m_scMapped[scContents];
        return m_scToEngine[scContents];
    }

    // Export: engine BlockId + neighbor directly above -> Survivalcraft 32-bit cell value (light=0).
    // Automatically computes FluidBlock IsTop (0x10), TorchBlock floor mount (4), and WoodBlock vertical trunk (0).
    [[nodiscard]] uint32_t toScCell(BlockId engineId, BlockId aboveEngineId = Block::Air) const noexcept {
        const ScExportBlock ex = toScExportBlock(engineId);
        uint32_t data = ex.defaultData;
        if (ex.contents == ScBlock::Water) {
            data = scMakeFluidData(0, aboveEngineId != Block::Water);
        } else if (ex.contents == ScBlock::Magma) {
            data = scMakeFluidData(0, aboveEngineId != Block::Lava);
        }
        return scMakeCellValue(ex.contents, 0, data);
    }

    [[nodiscard]] ScExportBlock toScExportBlock(BlockId engineId) const noexcept {
        if (engineId >= Block::Count) {
            return { ScBlock::Granite, 0 };
        }
        return m_engineToSc[engineId];
    }

    // Human-readable name for diagnostics and unmapped Top-N reporting (e.g. "sc:67 (BasaltBlock)")
    [[nodiscard]] const char* scBlockName(uint16_t scContents) const noexcept {
        if (scContents < SC_MAX_BLOCK_ID && m_scNames[scContents] != nullptr) {
            return m_scNames[scContents];
        }
        return nullptr;
    }

    [[nodiscard]] std::string formatScBlockId(uint16_t scContents) const;

private:
    void setImport(uint16_t scId, const char* scName, BlockId engineId);
    void setExport(BlockId engineId, uint16_t scId, uint32_t defaultData = 0);

    std::array<BlockId, SC_MAX_BLOCK_ID>       m_scToEngine{};
    std::array<bool, SC_MAX_BLOCK_ID>          m_scMapped{};
    std::array<const char*, SC_MAX_BLOCK_ID>   m_scNames{};
    std::array<ScExportBlock, Block::Count>    m_engineToSc{};
};

} // namespace voxel
