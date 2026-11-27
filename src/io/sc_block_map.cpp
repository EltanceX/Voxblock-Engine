#include "io/sc_block_map.h"

#include <cstdio>

namespace voxel {

ScBlockMap::ScBlockMap() {
    m_scToEngine.fill(Block::Stone);
    m_scMapped.fill(false);
    m_scNames.fill(nullptr);
    m_engineToSc.fill({ ScBlock::Granite, 0 });

    // =========================================================================
    // 1. Survivalcraft 2.4 -> Engine import table (verified from Survivalcraft/Block/*.cs)
    // =========================================================================

    // Base terrain & geology
    setImport(0,   "AirBlock",                    Block::Air);
    setImport(1,   "BedrockBlock",                Block::Bedrock);
    setImport(2,   "DirtBlock",                   Block::Dirt);
    setImport(3,   "GraniteBlock",                Block::Stone);
    setImport(4,   "SandstoneBlock",              Block::Sandstone);
    setImport(5,   "CobblestoneBlock",            Block::Cobblestone);
    setImport(6,   "GravelBlock",                 Block::Gravel);
    setImport(7,   "SandBlock",                   Block::Sand);
    setImport(8,   "GrassBlock",                  Block::Grass);
    setImport(61,  "SnowBlock",                   Block::Snow);
    setImport(62,  "IceBlock",                    Block::Ice);
    setImport(66,  "LimestoneBlock",              Block::Diorite);
    setImport(67,  "BasaltBlock",                 Block::Deepslate);
    setImport(68,  "MarbleBlock",                 Block::Calcite);
    setImport(72,  "ClayBlock",                   Block::Clay);
    setImport(168, "SoilBlock",                   Block::Dirt);

    // Fluids
    setImport(18,  "WaterBlock",                  Block::Water);
    setImport(92,  "MagmaBlock",                  Block::Lava);

    // Ores & mineral blocks
    setImport(16,  "CoalOreBlock",                Block::CoalOre);
    setImport(39,  "IronOreBlock",                Block::IronOre);
    setImport(41,  "CopperOreBlock",              Block::CopperOre);
    setImport(46,  "IronBlock",                   Block::Diorite);
    setImport(47,  "CopperBlock",                 Block::Terracotta);
    setImport(71,  "MalachiteBlock",              Block::CopperOre);
    setImport(100, "SaltpeterOreBlock",           Block::LapisOre);
    setImport(101, "SulphurOreBlock",             Block::GoldOre);
    setImport(112, "DiamondOreBlock",             Block::DiamondOre);
    setImport(126, "DiamondBlock",                Block::PackedIce);
    setImport(148, "GermaniumOreBlock",           Block::RedstoneOre);
    setImport(150, "CoalBlock",                   Block::Obsidian);
    setImport(167, "MagnetBlock",                 Block::CobbledDeepslate);

    // Wood logs & leaves (5 Survivalcraft tree species)
    setImport(9,   "OakWoodBlock",                Block::OakLog);
    setImport(10,  "BirchWoodBlock",              Block::BirchLog);
    setImport(11,  "SpruceWoodBlock",             Block::SpruceLog);
    setImport(12,  "OakLeavesBlock",              Block::OakLeaves);
    setImport(13,  "BirchLeavesBlock",            Block::BirchLeaves);
    setImport(14,  "SpruceLeavesBlock",           Block::SpruceLeaves);
    setImport(225, "TallSpruceLeavesBlock",       Block::SpruceLeaves);
    setImport(255, "MimosaWoodBlock",             Block::AcaciaLog);
    setImport(256, "MimosaLeavesBlock",           Block::AcaciaLeaves);
    setImport(262, "PoplarWoodBlock",             Block::BirchLog);
    setImport(263, "PoplarLeavesBlock",           Block::BirchLeaves);

    // Building, lighting & functional blocks
    setImport(15,  "GlassBlock",                  Block::Glass);
    setImport(17,  "WickerLampBlock",             Block::Glowstone);
    setImport(21,  "PlanksBlock",                 Block::OakPlanks);
    setImport(26,  "StoneBrickBlock",             Block::StoneBricks);
    setImport(27,  "CraftingTableBlock",          Block::CraftingTable);
    setImport(31,  "TorchBlock",                  Block::Torch);
    setImport(44,  "FramedGlassBlock",            Block::Glass);
    setImport(45,  "ChestBlock",                  Block::OakPlanks);
    setImport(60,  "WindowBlock",                 Block::Glass);
    setImport(64,  "FurnaceBlock",                Block::Furnace);
    setImport(73,  "BricksBlock",                 Block::Bricks);
    setImport(104, "FireBlock",                   Block::Torch);
    setImport(105, "SmallGunpowderKegBlock",      Block::TNT);
    setImport(106, "MediumGunpowderKegBlock",     Block::TNT);
    setImport(107, "LargeGunpowderKegBlock",      Block::TNT);
    setImport(131, "PumpkinBlock",                Block::Terracotta);
    setImport(132, "JackOLanternBlock",           Block::Glowstone);
    setImport(139, "LightbulbBlock",              Block::Glowstone);
    setImport(206, "CanvasBlock",                 Block::Calcite);
    setImport(209, "CampfireBlock",               Block::Torch);
    setImport(216, "DispenserBlock",              Block::Furnace);
    setImport(234, "SmallIncendiaryKegBlock",     Block::TNT);
    setImport(235, "MediumIncendiaryKegBlock",    Block::TNT);
    setImport(236, "LargeIncendiaryKegBlock",     Block::TNT);
    setImport(237, "PistonBlock",                 Block::Cobblestone);
    setImport(238, "PistonHeadBlock",             Block::OakPlanks);

    // Flora & surface scatter
    setImport(19,  "TallGrassBlock",              Block::ShortGrass);
    setImport(20,  "RedFlowerBlock",              Block::Poppy);
    setImport(24,  "PurpleFlowerBlock",           Block::BlueOrchid);
    setImport(25,  "WhiteFlowerBlock",            Block::OxeyeDaisy);
    setImport(28,  "DryBushBlock",                Block::ShortGrass);
    setImport(63,  "ChristmasTreeBlock",          Block::SpruceLeaves);
    setImport(99,  "LargeDryBushBlock",           Block::ShortGrass);
    setImport(119, "SaplingBlock",                Block::ShortGrass);
    setImport(127, "CactusBlock",                 Block::Cactus);
    setImport(174, "RyeBlock",                    Block::ShortGrass);
    setImport(197, "IvyBlock",                    Block::OakLeaves);
    setImport(204, "CottonBlock",                 Block::OxeyeDaisy);
    setImport(244, "RottenPumpkinBlock",          Block::MossBlock);
    setImport(258, "CairnBlock",                  Block::Cobblestone);
    setImport(261, "FallenLeavesBlock",           Block::ShortGrass);

    // Architectural non-full blocks (approximated visually on import; preserved losslessly by Patch diff)
    setImport(48,  "CobblestoneStairsBlock",      Block::Cobblestone);
    setImport(49,  "WoodenStairsBlock",           Block::OakPlanks);
    setImport(50,  "StoneBrickStairsBlock",       Block::StoneBricks);
    setImport(51,  "SandstoneStairsBlock",        Block::Sandstone);
    setImport(52,  "SandstoneSlabBlock",          Block::Sandstone);
    setImport(53,  "CobblestoneSlabBlock",        Block::Cobblestone);
    setImport(54,  "StoneBrickSlabBlock",         Block::StoneBricks);
    setImport(55,  "WoodenSlabBlock",             Block::OakPlanks);
    setImport(56,  "WoodenDoorBlock",             Block::OakPlanks);
    setImport(57,  "IronDoorBlock",               Block::Diorite);
    setImport(58,  "CellDoorBlock",               Block::Glass);
    setImport(59,  "WoodenLadderBlock",           Block::Air);
    setImport(69,  "MarbleStairsBlock",           Block::Calcite);
    setImport(70,  "MarbleSlabBlock",             Block::Calcite);
    setImport(75,  "BrickSlabBlock",              Block::Bricks);
    setImport(76,  "BrickStairsBlock",            Block::Bricks);
    setImport(83,  "WoodenTrapdoorBlock",         Block::OakPlanks);
    setImport(84,  "CellTrapdoorBlock",           Block::Glass);
    setImport(86,  "SpikedPlankBlock",            Block::OakPlanks);
    setImport(87,  "GrassTrapBlock",              Block::Grass);
    setImport(94,  "WoodenFenceBlock",            Block::OakPlanks);
    setImport(95,  "BasaltSlabBlock",             Block::Deepslate);
    setImport(96,  "BasaltStairsBlock",           Block::Deepslate);
    setImport(97,  "WoodenPostedSignBlock",       Block::Air);
    setImport(98,  "WoodenAttachedSignBlock",     Block::Air);
    setImport(136, "StoneSlabBlock",              Block::Stone);
    setImport(153, "WireThroughPlanksBlock",      Block::OakPlanks);
    setImport(154, "WireThroughStoneBlock",       Block::Stone);
    setImport(155, "WireThroughSemiconductorBlock", Block::Andesite);
    setImport(163, "BasaltFenceBlock",            Block::Deepslate);
    setImport(164, "BrickFenceBlock",             Block::Bricks);
    setImport(166, "WoodenFenceGateBlock",        Block::OakPlanks);
    setImport(189, "GravestoneBlock",             Block::Stone);
    setImport(190, "TreasureGeneratorBlock",      Block::Stone);
    setImport(193, "IronFenceBlock",              Block::Andesite);
    setImport(194, "IronFenceGateBlock",          Block::Andesite);
    setImport(202, "StoneFenceBlock",             Block::Cobblestone);
    setImport(208, "CarpetBlock",                 Block::Air);
    setImport(210, "IronPostedSignBlock",         Block::Air);
    setImport(211, "IronAttachedSignBlock",       Block::Air);
    setImport(213, "IronLadderBlock",             Block::Air);
    setImport(217, "StoneStairsBlock",            Block::Stone);
    setImport(223, "WireThroughBricksBlock",      Block::Bricks);
    setImport(227, "FurnitureBlock",              Block::OakPlanks);
    setImport(231, "SemiconductorBlock",          Block::Andesite);
    setImport(243, "WireThroughCobblestoneBlock", Block::Cobblestone);
    setImport(259, "DirtSlabBlock",               Block::Dirt);
    setImport(260, "DirtStairsBlock",             Block::Dirt);

    // Small surface electronics / wiring -> Air on import (preserved losslessly by Patch diff)
    setImport(133, "WireBlock",                   Block::Air);
    setImport(134, "NandGateBlock",               Block::Air);
    setImport(135, "NorGateBlock",                Block::Air);
    setImport(137, "AndGateBlock",                Block::Air);
    setImport(138, "BatteryBlock",                Block::CobbledDeepslate);
    setImport(140, "NotGateBlock",                Block::Air);
    setImport(141, "SwitchBlock",                 Block::Air);
    setImport(142, "ButtonBlock",                 Block::Air);
    setImport(143, "OrGateBlock",                 Block::Air);
    setImport(144, "PressurePlateBlock",          Block::Air);
    setImport(145, "DelayGateBlock",              Block::Air);
    setImport(146, "SRLatchBlock",                Block::Air);
    setImport(147, "DetonatorBlock",              Block::Air);
    setImport(151, "PhotodiodeBlock",             Block::Air);
    setImport(152, "LedBlock",                    Block::Air);
    setImport(156, "XorGateBlock",                Block::Air);
    setImport(157, "RandomGeneratorBlock",        Block::Air);
    setImport(179, "MotionDetectorBlock",         Block::Air);
    setImport(180, "DigitalToAnalogConverterBlock", Block::Air);
    setImport(181, "AnalogToDigitalConverterBlock", Block::Air);
    setImport(182, "FourLedBlock",                Block::Air);
    setImport(183, "SoundGeneratorBlock",         Block::Air);
    setImport(184, "CounterBlock",                Block::Air);
    setImport(185, "SevenSegmentDisplayBlock",    Block::Air);
    setImport(186, "MemoryBankBlock",             Block::Air);
    setImport(187, "RealTimeClockBlock",          Block::Air);
    setImport(188, "TruthTableCircuitBlock",      Block::Air);
    setImport(199, "TargetBlock",                 Block::OakPlanks);
    setImport(224, "AdjustableDelayGateBlock",    Block::Air);
    setImport(253, "OneLedBlock",                 Block::Air);
    setImport(254, "MulticoloredLedBlock",        Block::Air);

    // =========================================================================
    // 2. Engine (all 81 BlockIds) -> Survivalcraft 2.4 export table
    // =========================================================================
    setExport(Block::Air,                  ScBlock::Air,          0);
    setExport(Block::Bedrock,              ScBlock::Bedrock,      0);
    setExport(Block::Stone,                ScBlock::Granite,      0);
    setExport(Block::Dirt,                 ScBlock::Dirt,         0);
    setExport(Block::Grass,                ScBlock::Grass,        0);
    setExport(Block::SnowGrass,            ScBlock::Grass,        0);
    setExport(Block::Podzol,               ScBlock::Dirt,         0);
    setExport(Block::Mycelium,             ScBlock::Dirt,         0);
    setExport(Block::Sand,                 ScBlock::Sand,         0);
    setExport(Block::RedSand,              ScBlock::Sand,         0);
    setExport(Block::Gravel,               ScBlock::Gravel,       0);

    setExport(Block::Deepslate,            ScBlock::Basalt,       0);
    setExport(Block::CobbledDeepslate,     ScBlock::Basalt,       0);
    setExport(Block::Granite,              ScBlock::Granite,      0);
    setExport(Block::Diorite,              ScBlock::Limestone,    0);
    setExport(Block::Andesite,             ScBlock::Granite,      0);
    setExport(Block::Tuff,                 ScBlock::Granite,      0);
    setExport(Block::Calcite,              ScBlock::Marble,       0);
    setExport(Block::Clay,                 ScBlock::Clay,         0);
    setExport(Block::Mud,                  ScBlock::Dirt,         0);
    setExport(Block::MossBlock,            ScBlock::Grass,        0);

    setExport(Block::Snow,                 ScBlock::Snow,         0);
    setExport(Block::Ice,                  ScBlock::Ice,          0);
    setExport(Block::PackedIce,            ScBlock::Ice,          0);
    setExport(Block::Water,                ScBlock::Water,        0); // IsTop set dynamically in toScCell()
    setExport(Block::Lava,                 ScBlock::Magma,        0); // IsTop set dynamically in toScCell()

    setExport(Block::CoalOre,              ScBlock::CoalOre,      0);
    setExport(Block::IronOre,              ScBlock::IronOre,      0);
    setExport(Block::CopperOre,            ScBlock::CopperOre,    0);
    setExport(Block::GoldOre,              ScBlock::SulphurOre,   0);
    setExport(Block::RedstoneOre,          ScBlock::GermaniumOre, 0);
    setExport(Block::LapisOre,             ScBlock::SaltpeterOre, 0);
    setExport(Block::DiamondOre,           ScBlock::DiamondOre,   0);
    setExport(Block::EmeraldOre,           ScBlock::CopperOre,    0);
    setExport(Block::DeepslateCoalOre,     ScBlock::CoalOre,      0);
    setExport(Block::DeepslateIronOre,     ScBlock::IronOre,      0);
    setExport(Block::DeepslateCopperOre,   ScBlock::CopperOre,    0);
    setExport(Block::DeepslateGoldOre,     ScBlock::SulphurOre,   0);
    setExport(Block::DeepslateRedstoneOre, ScBlock::GermaniumOre, 0);
    setExport(Block::DeepslateLapisOre,    ScBlock::SaltpeterOre, 0);
    setExport(Block::DeepslateDiamondOre,  ScBlock::DiamondOre,   0);
    setExport(Block::DeepslateEmeraldOre,  ScBlock::CopperOre,    0);

    setExport(Block::OakLog,               ScBlock::OakWood,      0);
    setExport(Block::OakLeaves,            ScBlock::OakLeaves,    0);
    setExport(Block::OakPlanks,            ScBlock::Planks,       0);
    setExport(Block::BirchLog,             ScBlock::BirchWood,    0);
    setExport(Block::BirchLeaves,          ScBlock::BirchLeaves,  0);
    setExport(Block::BirchPlanks,          ScBlock::Planks,       0);
    setExport(Block::SpruceLog,            ScBlock::SpruceWood,   0);
    setExport(Block::SpruceLeaves,         ScBlock::SpruceLeaves, 0);
    setExport(Block::SprucePlanks,         ScBlock::Planks,       0);
    setExport(Block::JungleLog,            ScBlock::OakWood,      0);
    setExport(Block::JungleLeaves,         ScBlock::OakLeaves,    0);
    setExport(Block::JunglePlanks,         ScBlock::Planks,       0);
    setExport(Block::AcaciaLog,            ScBlock::MimosaWood,   0);
    setExport(Block::AcaciaLeaves,         ScBlock::MimosaLeaves, 0);
    setExport(Block::AcaciaPlanks,         ScBlock::Planks,       0);
    setExport(Block::DarkOakLog,           ScBlock::OakWood,      0);
    setExport(Block::DarkOakLeaves,        ScBlock::OakLeaves,    0);
    setExport(Block::DarkOakPlanks,        ScBlock::Planks,       0);

    setExport(Block::Cobblestone,          ScBlock::Cobble,        0);
    setExport(Block::StoneBricks,          ScBlock::StoneBrick,    0);
    setExport(Block::Bricks,               ScBlock::Bricks,        0);
    setExport(Block::Sandstone,            ScBlock::Sandstone,     0);
    setExport(Block::Terracotta,           ScBlock::Clay,          0);
    setExport(Block::Obsidian,             ScBlock::Basalt,        0);
    setExport(Block::Netherrack,           ScBlock::Bricks,        0);
    setExport(Block::Glass,                ScBlock::Glass,         0);
    setExport(Block::Glowstone,            ScBlock::WickerLamp,    0);
    setExport(Block::Bookshelf,            ScBlock::Planks,        0);
    setExport(Block::CraftingTable,        ScBlock::CraftingTable, 0);
    setExport(Block::Furnace,              ScBlock::Furnace,       0);
    setExport(Block::TNT,                  ScBlock::MediumKeg,     0);
    setExport(Block::Cactus,               ScBlock::Cactus,        0);

    setExport(Block::ShortGrass,           ScBlock::TallGrass,     0);
    setExport(Block::Poppy,                ScBlock::RedFlower,     0);
    setExport(Block::Dandelion,            ScBlock::WhiteFlower,   0);
    setExport(Block::BlueOrchid,           ScBlock::PurpleFlower,  0);
    setExport(Block::OxeyeDaisy,           ScBlock::WhiteFlower,   0);
    setExport(Block::SugarCane,            ScBlock::TallGrass,     0);
    setExport(Block::Torch,                ScBlock::Torch,         4); // data=4: standing upright on floor (+Y)
}

void ScBlockMap::setImport(uint16_t scId, const char* scName, BlockId engineId) {
    if (scId >= SC_MAX_BLOCK_ID) return;
    m_scToEngine[scId] = engineId;
    m_scMapped[scId]   = true;
    m_scNames[scId]    = scName;
}

void ScBlockMap::setExport(BlockId engineId, uint16_t scId, uint32_t defaultData) {
    if (engineId >= Block::Count) return;
    m_engineToSc[engineId] = { scId, defaultData };
}

std::string ScBlockMap::formatScBlockId(uint16_t scContents) const {
    char buf[96];
    if (const char* name = scBlockName(scContents)) {
        std::snprintf(buf, sizeof(buf), "sc:%u (%s)", static_cast<unsigned>(scContents), name);
    } else {
        std::snprintf(buf, sizeof(buf), "sc:%u", static_cast<unsigned>(scContents));
    }
    return std::string(buf);
}

} // namespace voxel
