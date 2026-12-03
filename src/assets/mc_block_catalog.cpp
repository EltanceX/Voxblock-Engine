#include "assets/mc_block_catalog.h"

#include <unordered_set>

namespace voxel {

namespace {

CatalogFaceSpec fSimple(const std::string& png, bool alphaTest = false) {
    CatalogFaceSpec f{};
    f.png         = png;
    f.isAlphaTest = alphaTest;
    return f;
}

CatalogFaceSpec fMcTinted(const std::string& png, CatalogRgba tint, bool alphaTest = false) {
    CatalogFaceSpec f{};
    f.png           = png;
    f.mcDefaultTint = true;
    f.tint          = tint;
    f.isAlphaTest   = alphaTest;
    return f;
}

std::array<CatalogFaceSpec, 6> allFaces(const CatalogFaceSpec& f) {
    return { f, f, f, f, f, f };
}

std::array<CatalogFaceSpec, 6> topBottomSides(const CatalogFaceSpec& top,
                                              const CatalogFaceSpec& bottom,
                                              const CatalogFaceSpec& side) {
    // FaceDir: +X, -X, +Y, -Y, +Z, -Z
    return { side, side, top, bottom, side, side };
}

std::array<CatalogFaceSpec, 6> frontTopBottomSide(const CatalogFaceSpec& front,
                                                  const CatalogFaceSpec& top,
                                                  const CatalogFaceSpec& bottom,
                                                  const CatalogFaceSpec& side) {
    return { side, side, top, bottom, front, side };
}

class CatalogBuilder {
public:
    explicit CatalogBuilder(std::vector<CatalogBlockSpec>& specs) : m_specs(specs) {
        m_existing.reserve(640);
        for (const CatalogBlockSpec& s : specs) {
            if (!s.namespacedId.empty()) {
                m_existing.insert(s.namespacedId);
            }
            if (s.id >= m_nextId) {
                m_nextId = static_cast<BlockId>(s.id + 1u);
            }
        }
    }

    void add(CatalogBlockSpec spec) {
        if (spec.namespacedId.empty()) return;
        if (!m_existing.insert(spec.namespacedId).second) {
            return; // Already registered in fixed canonical block table (0..104)
        }
        spec.id = m_nextId++;
        m_specs.push_back(std::move(spec));
    }

    void addCube(const std::string&                    name,
                 const std::string&                    nsStem,
                 const std::array<CatalogFaceSpec, 6>& faces,
                 BlockCatalogGroup                     group,
                 BlockStateKind                        stateKind = BlockStateKind::None,
                 uint8_t                               emission  = 0) {
        CatalogBlockSpec s{};
        s.name         = name;
        s.namespacedId = "engine:" + nsStem;
        s.renderLayer  = BlockRenderLayer::Opaque;
        s.shape        = BlockShape::Cube;
        s.stateKind    = stateKind;
        s.catalogGroup = group;
        s.isSolid      = true;
        s.castsAO      = true;
        s.selectable   = true;
        s.emission     = emission;
        s.faces        = faces;
        add(std::move(s));
    }

    void addAlphaCube(const std::string&                    name,
                      const std::string&                    nsStem,
                      const std::array<CatalogFaceSpec, 6>& faces,
                      BlockCatalogGroup                     group,
                      bool                                  castsAO      = false,
                      bool                                  cullSameType = false) {
        CatalogBlockSpec s{};
        s.name         = name;
        s.namespacedId = "engine:" + nsStem;
        s.renderLayer  = BlockRenderLayer::AlphaTest;
        s.shape        = BlockShape::Cube;
        s.stateKind    = BlockStateKind::None;
        s.catalogGroup = group;
        s.isSolid      = false;
        s.castsAO      = castsAO;
        s.selectable   = true;
        s.cullSameType = cullSameType;
        s.faces        = faces;
        add(std::move(s));
    }

    void addTransparentCube(const std::string&                    name,
                            const std::string&                    nsStem,
                            const std::array<CatalogFaceSpec, 6>& faces,
                            BlockCatalogGroup                     group) {
        CatalogBlockSpec s{};
        s.name         = name;
        s.namespacedId = "engine:" + nsStem;
        s.renderLayer  = BlockRenderLayer::Transparent;
        s.shape        = BlockShape::Cube;
        s.stateKind    = BlockStateKind::None;
        s.catalogGroup = group;
        s.isSolid      = false;
        s.castsAO      = false;
        s.selectable   = true;
        s.cullSameType = true;
        s.faces        = faces;
        add(std::move(s));
    }

    void addNonCube(const std::string&                    name,
                    const std::string&                    nsStem,
                    BlockShape                            shape,
                    BlockStateKind                        stateKind,
                    BlockRenderLayer                      layer,
                    BlockCatalogGroup                     group,
                    const std::array<CatalogFaceSpec, 6>& faces,
                    bool                                  cullSameType = false,
                    uint8_t                               emission     = 0) {
        CatalogBlockSpec s{};
        s.name         = name;
        s.namespacedId = "engine:" + nsStem;
        s.renderLayer  = layer;
        s.shape        = shape;
        s.stateKind    = stateKind;
        s.catalogGroup = group;
        s.isSolid      = false;
        s.castsAO      = false;
        s.selectable   = true;
        s.cullSameType = cullSameType;
        s.emission     = emission;
        s.faces        = faces;
        add(std::move(s));
    }

    // Generates a full masonry family (Block + Stairs + Slab + optional Wall + optional Fence)
    void addMasonryFamily(const std::string&                    displayPrefix,
                          const std::string&                    blockNs,
                          const std::string&                    variantStem,
                          const std::array<CatalogFaceSpec, 6>& faces,
                          bool                                  hasBlock,
                          bool                                  hasStairs,
                          bool                                  hasSlab,
                          bool                                  hasWall,
                          bool                                  hasFence      = false,
                          BlockCatalogGroup                     blockGroup    = BlockCatalogGroup::Building,
                          const std::array<CatalogFaceSpec, 6>* optSlabFaces  = nullptr) {
        if (hasBlock) {
            addCube(displayPrefix, blockNs, faces, blockGroup);
        }
        if (hasStairs) {
            addNonCube(displayPrefix + " Stairs", variantStem + "_stairs",
                       BlockShape::Stairs, BlockStateKind::Stairs, BlockRenderLayer::Opaque,
                       BlockCatalogGroup::StairsSlabs, faces);
        }
        if (hasSlab) {
            const auto& sf = optSlabFaces ? *optSlabFaces : faces;
            addNonCube(displayPrefix + " Slab", variantStem + "_slab",
                       BlockShape::Slab, BlockStateKind::Slab, BlockRenderLayer::Opaque,
                       BlockCatalogGroup::StairsSlabs, sf);
        }
        if (hasWall) {
            addNonCube(displayPrefix + " Wall", variantStem + "_wall",
                       BlockShape::Wall, BlockStateKind::None, BlockRenderLayer::Opaque,
                       BlockCatalogGroup::FencesWalls, faces);
        }
        if (hasFence) {
            addNonCube(displayPrefix + " Fence", variantStem + "_fence",
                       BlockShape::Fence, BlockStateKind::None, BlockRenderLayer::Opaque,
                       BlockCatalogGroup::FencesWalls, faces);
        }
    }

private:
    std::vector<CatalogBlockSpec>&  m_specs;
    std::unordered_set<std::string> m_existing;
    BlockId                         m_nextId = Block::Count;
};

} // namespace

void appendMcCatalogBlockSpecs(std::vector<CatalogBlockSpec>& ioSpecs) {
    CatalogBuilder cb(ioSpecs);

    // =========================================================================
    // 1. 11 WOOD & NETHER STEM FAMILIES
    //    (Logs, Stripped Logs, Wood/Hyphae, Planks, Stairs, Slabs, Fences, Gates, Trapdoors, Leaves)
    // =========================================================================
    struct WoodFamilyDesc {
        const char* displayName;
        const char* stem;
        const char* logSuffix;      // "log", "stem", or "block"
        const char* woodSuffix;     // "wood", "hyphae", or "" (Bamboo uses mosaic)
        bool        hasWoodBlock;
    };

    static constexpr WoodFamilyDesc kWoodFamilies[] = {
        { "Oak",      "oak",      "log",   "wood",   true  },
        { "Spruce",   "spruce",   "log",   "wood",   true  },
        { "Birch",    "birch",    "log",   "wood",   true  },
        { "Jungle",   "jungle",   "log",   "wood",   true  },
        { "Acacia",   "acacia",   "log",   "wood",   true  },
        { "Dark Oak", "dark_oak", "log",   "wood",   true  },
        { "Mangrove", "mangrove", "log",   "wood",   true  },
        { "Cherry",   "cherry",   "log",   "wood",   true  },
        { "Bamboo",   "bamboo",   "block", "",       false },
        { "Crimson",  "crimson",  "stem",  "hyphae", true  },
        { "Warped",   "warped",   "stem",  "hyphae", true  },
    };

    for (const WoodFamilyDesc& wf : kWoodFamilies) {
        const std::string disp(wf.displayName);
        const std::string st(wf.stem);
        const std::string logNs   = st + "_" + wf.logSuffix;
        const std::string logPng  = logNs + ".png";
        const std::string logTop  = logNs + "_top.png";
        const std::string sLogNs  = "stripped_" + logNs;
        const std::string sLogPng = sLogNs + ".png";
        const std::string sLogTop = sLogNs + "_top.png";

        // Log / Stem / Bamboo Block (3-axis)
        const std::string logLabel = (std::string(wf.logSuffix) == "stem")
                                         ? (disp + " Stem")
                                         : ((std::string(wf.logSuffix) == "block")
                                                ? ("Block of " + disp)
                                                : (disp + " Log"));
        cb.addCube(logLabel, logNs,
                   topBottomSides(fSimple(logTop), fSimple(logTop), fSimple(logPng)),
                   BlockCatalogGroup::WoodFlora, BlockStateKind::Axis);

        // Stripped Log / Stem / Bamboo Block (3-axis)
        const std::string sLogLabel = "Stripped " + logLabel;
        cb.addCube(sLogLabel, sLogNs,
                   topBottomSides(fSimple(sLogTop), fSimple(sLogTop), fSimple(sLogPng)),
                   BlockCatalogGroup::WoodFlora, BlockStateKind::Axis);

        // Wood / Hyphae (all-bark 3-axis) & Stripped Wood / Hyphae
        if (wf.hasWoodBlock) {
            const std::string woodSuffixDisp = (std::string(wf.woodSuffix) == "hyphae") ? " Hyphae" : " Wood";
            cb.addCube(disp + woodSuffixDisp, st + "_" + wf.woodSuffix,
                       allFaces(fSimple(logPng)), BlockCatalogGroup::WoodFlora, BlockStateKind::Axis);
            cb.addCube("Stripped " + disp + woodSuffixDisp, "stripped_" + st + "_" + wf.woodSuffix,
                       allFaces(fSimple(sLogPng)), BlockCatalogGroup::WoodFlora, BlockStateKind::Axis);
        }

        // Planks, Stairs, Slab, Fence, FenceGate, Trapdoor
        const auto planksFaces = allFaces(fSimple(st + "_planks.png"));
        cb.addCube(disp + " Planks", st + "_planks", planksFaces, BlockCatalogGroup::WoodFlora);

        cb.addNonCube(disp + " Stairs", st + "_stairs",
                      BlockShape::Stairs, BlockStateKind::Stairs, BlockRenderLayer::Opaque,
                      BlockCatalogGroup::StairsSlabs, planksFaces);
        cb.addNonCube(disp + " Slab", st + "_slab",
                      BlockShape::Slab, BlockStateKind::Slab, BlockRenderLayer::Opaque,
                      BlockCatalogGroup::StairsSlabs, planksFaces);
        cb.addNonCube(disp + " Fence", st + "_fence",
                      BlockShape::Fence, BlockStateKind::None, BlockRenderLayer::Opaque,
                      BlockCatalogGroup::FencesWalls, planksFaces);
        cb.addNonCube(disp + " Fence Gate", st + "_fence_gate",
                      BlockShape::FenceGate, BlockStateKind::FenceGate, BlockRenderLayer::Opaque,
                      BlockCatalogGroup::FencesWalls, planksFaces);
        cb.addNonCube(disp + " Trapdoor", st + "_trapdoor",
                      BlockShape::Trapdoor, BlockStateKind::Trapdoor, BlockRenderLayer::AlphaTest,
                      BlockCatalogGroup::FencesWalls, allFaces(fSimple(st + "_trapdoor.png", true)));
    }

    // Bamboo Mosaic set + extra Leaves + Iron Trapdoor
    cb.addMasonryFamily("Bamboo Mosaic", "bamboo_mosaic", "bamboo_mosaic",
                        allFaces(fSimple("bamboo_mosaic.png")), true, true, true, false, false,
                        BlockCatalogGroup::WoodFlora);

    cb.addAlphaCube("Mangrove Leaves", "mangrove_leaves",
                    allFaces(fMcTinted("mangrove_leaves.png", { 126, 179, 76, 255 }, true)),
                    BlockCatalogGroup::WoodFlora, true, false);
    cb.addAlphaCube("Cherry Leaves", "cherry_leaves",
                    allFaces(fSimple("cherry_leaves.png", true)),
                    BlockCatalogGroup::WoodFlora, true, false);
    cb.addAlphaCube("Azalea Leaves", "azalea_leaves",
                    allFaces(fSimple("azalea_leaves.png", true)),
                    BlockCatalogGroup::WoodFlora, true, false);
    cb.addAlphaCube("Flowering Azalea Leaves", "flowering_azalea_leaves",
                    allFaces(fSimple("flowering_azalea_leaves.png", true)),
                    BlockCatalogGroup::WoodFlora, true, false);

    cb.addNonCube("Iron Trapdoor", "iron_trapdoor",
                  BlockShape::Trapdoor, BlockStateKind::Trapdoor, BlockRenderLayer::AlphaTest,
                  BlockCatalogGroup::FencesWalls, allFaces(fSimple("iron_trapdoor.png", true)));

    // =========================================================================
    // 2. STONE, MASONRY, DEEPSLATE, TUFF, SANDSTONE, QUARTZ, PRISMARINE,
    //    END, BLACKSTONE, NETHER, BASALT & 4-TIER COPPER FAMILIES
    // =========================================================================
    cb.addMasonryFamily("Stone", "stone", "stone", allFaces(fSimple("stone.png")),
                        false, true, true, false);
    {
        const auto smoothFaces = allFaces(fSimple("smooth_stone.png"));
        const auto smoothSlabFaces = topBottomSides(
            fSimple("smooth_stone.png"), fSimple("smooth_stone.png"), fSimple("smooth_stone_slab_side.png"));
        cb.addMasonryFamily("Smooth Stone", "smooth_stone", "smooth_stone", smoothFaces,
                            true, false, true, false, false, BlockCatalogGroup::Building, &smoothSlabFaces);
    }

    cb.addMasonryFamily("Mossy Cobblestone", "mossy_cobblestone", "mossy_cobblestone",
                        allFaces(fSimple("mossy_cobblestone.png")), true, true, true, true);
    cb.addMasonryFamily("Mossy Stone Bricks", "mossy_stone_bricks", "mossy_stone_brick",
                        allFaces(fSimple("mossy_stone_bricks.png")), true, true, true, true);
    cb.addCube("Cracked Stone Bricks", "cracked_stone_bricks", allFaces(fSimple("cracked_stone_bricks.png")),
               BlockCatalogGroup::Building);
    cb.addCube("Chiseled Stone Bricks", "chiseled_stone_bricks", allFaces(fSimple("chiseled_stone_bricks.png")),
               BlockCatalogGroup::Building);

    // Granite / Diorite / Andesite & Polished variants
    cb.addMasonryFamily("Granite", "granite", "granite", allFaces(fSimple("granite.png")),
                        false, true, true, true);
    cb.addMasonryFamily("Polished Granite", "polished_granite", "polished_granite",
                        allFaces(fSimple("polished_granite.png")), true, true, true, false);
    cb.addMasonryFamily("Diorite", "diorite", "diorite", allFaces(fSimple("diorite.png")),
                        false, true, true, true);
    cb.addMasonryFamily("Polished Diorite", "polished_diorite", "polished_diorite",
                        allFaces(fSimple("polished_diorite.png")), true, true, true, false);
    cb.addMasonryFamily("Andesite", "andesite", "andesite", allFaces(fSimple("andesite.png")),
                        false, true, true, true);
    cb.addMasonryFamily("Polished Andesite", "polished_andesite", "polished_andesite",
                        allFaces(fSimple("polished_andesite.png")), true, true, true, false);

    // Deepslate family
    cb.addMasonryFamily("Cobbled Deepslate", "cobbled_deepslate", "cobbled_deepslate",
                        allFaces(fSimple("cobbled_deepslate.png")), false, true, true, true);
    cb.addMasonryFamily("Polished Deepslate", "polished_deepslate", "polished_deepslate",
                        allFaces(fSimple("polished_deepslate.png")), true, true, true, true);
    cb.addMasonryFamily("Deepslate Bricks", "deepslate_bricks", "deepslate_brick",
                        allFaces(fSimple("deepslate_bricks.png")), true, true, true, true);
    cb.addCube("Cracked Deepslate Bricks", "cracked_deepslate_bricks", allFaces(fSimple("cracked_deepslate_bricks.png")),
               BlockCatalogGroup::Building);
    cb.addMasonryFamily("Deepslate Tiles", "deepslate_tiles", "deepslate_tile",
                        allFaces(fSimple("deepslate_tiles.png")), true, true, true, true);
    cb.addCube("Cracked Deepslate Tiles", "cracked_deepslate_tiles", allFaces(fSimple("cracked_deepslate_tiles.png")),
               BlockCatalogGroup::Building);
    cb.addCube("Chiseled Deepslate", "chiseled_deepslate", allFaces(fSimple("chiseled_deepslate.png")),
               BlockCatalogGroup::Building);

    // Tuff 1.21 family
    cb.addMasonryFamily("Tuff", "tuff", "tuff", allFaces(fSimple("tuff.png")),
                        false, true, true, true);
    cb.addMasonryFamily("Polished Tuff", "polished_tuff", "polished_tuff",
                        allFaces(fSimple("polished_tuff.png")), true, true, true, true);
    cb.addMasonryFamily("Tuff Bricks", "tuff_bricks", "tuff_brick",
                        allFaces(fSimple("tuff_bricks.png")), true, true, true, true);
    cb.addCube("Chiseled Tuff", "chiseled_tuff", allFaces(fSimple("chiseled_tuff.png")), BlockCatalogGroup::Building);
    cb.addCube("Chiseled Tuff Bricks", "chiseled_tuff_bricks", allFaces(fSimple("chiseled_tuff_bricks.png")),
               BlockCatalogGroup::Building);

    // Clay Bricks & Mud Bricks
    cb.addMasonryFamily("Bricks", "bricks", "brick", allFaces(fSimple("bricks.png")),
                        false, true, true, true);
    cb.addCube("Packed Mud", "packed_mud", allFaces(fSimple("packed_mud.png")), BlockCatalogGroup::Building);
    cb.addMasonryFamily("Mud Bricks", "mud_bricks", "mud_brick", allFaces(fSimple("mud_bricks.png")),
                        true, true, true, true);

    // Sandstone & Red Sandstone families
    {
        const auto ssFaces = topBottomSides(fSimple("sandstone_top.png"), fSimple("sandstone_bottom.png"), fSimple("sandstone.png"));
        cb.addMasonryFamily("Sandstone", "sandstone", "sandstone", ssFaces, false, true, true, true);
        cb.addMasonryFamily("Smooth Sandstone", "smooth_sandstone", "smooth_sandstone",
                            allFaces(fSimple("sandstone_top.png")), true, true, true, false);
        const auto cutSsFaces = topBottomSides(fSimple("sandstone_top.png"), fSimple("sandstone_top.png"), fSimple("cut_sandstone.png"));
        cb.addMasonryFamily("Cut Sandstone", "cut_sandstone", "cut_sandstone", cutSsFaces, true, false, true, false);
        cb.addCube("Chiseled Sandstone", "chiseled_sandstone",
                   topBottomSides(fSimple("sandstone_top.png"), fSimple("sandstone_top.png"), fSimple("chiseled_sandstone.png")),
                   BlockCatalogGroup::Building);

        const auto rssFaces = topBottomSides(fSimple("red_sandstone_top.png"), fSimple("red_sandstone_bottom.png"), fSimple("red_sandstone.png"));
        cb.addMasonryFamily("Red Sandstone", "red_sandstone", "red_sandstone", rssFaces, true, true, true, true);
        cb.addMasonryFamily("Smooth Red Sandstone", "smooth_red_sandstone", "smooth_red_sandstone",
                            allFaces(fSimple("red_sandstone_top.png")), true, true, true, false);
        const auto cutRssFaces = topBottomSides(fSimple("red_sandstone_top.png"), fSimple("red_sandstone_top.png"), fSimple("cut_red_sandstone.png"));
        cb.addMasonryFamily("Cut Red Sandstone", "cut_red_sandstone", "cut_red_sandstone", cutRssFaces, true, false, true, false);
        cb.addCube("Chiseled Red Sandstone", "chiseled_red_sandstone",
                   topBottomSides(fSimple("red_sandstone_top.png"), fSimple("red_sandstone_top.png"), fSimple("chiseled_red_sandstone.png")),
                   BlockCatalogGroup::Building);
    }

    // Quartz family
    {
        const auto qFaces = topBottomSides(fSimple("quartz_block_top.png"), fSimple("quartz_block_bottom.png"), fSimple("quartz_block_side.png"));
        cb.addMasonryFamily("Block of Quartz", "quartz_block", "quartz", qFaces, true, true, true, false);
        cb.addMasonryFamily("Smooth Quartz", "smooth_quartz", "smooth_quartz",
                            allFaces(fSimple("quartz_block_bottom.png")), true, true, true, false);
        cb.addCube("Quartz Bricks", "quartz_bricks", allFaces(fSimple("quartz_bricks.png")), BlockCatalogGroup::Building);
        cb.addCube("Quartz Pillar", "quartz_pillar",
                   topBottomSides(fSimple("quartz_pillar_top.png"), fSimple("quartz_pillar_top.png"), fSimple("quartz_pillar.png")),
                   BlockCatalogGroup::Building, BlockStateKind::Axis);
        cb.addCube("Chiseled Quartz Block", "chiseled_quartz_block",
                   topBottomSides(fSimple("chiseled_quartz_block_top.png"), fSimple("chiseled_quartz_block_top.png"), fSimple("chiseled_quartz_block.png")),
                   BlockCatalogGroup::Building);
    }

    // Prismarine, End Stone & Purpur
    cb.addMasonryFamily("Prismarine", "prismarine", "prismarine", allFaces(fSimple("prismarine.png")),
                        true, true, true, true);
    cb.addMasonryFamily("Prismarine Bricks", "prismarine_bricks", "prismarine_brick",
                        allFaces(fSimple("prismarine_bricks.png")), true, true, true, false);
    cb.addMasonryFamily("Dark Prismarine", "dark_prismarine", "dark_prismarine",
                        allFaces(fSimple("dark_prismarine.png")), true, true, true, false);

    cb.addCube("End Stone", "end_stone", allFaces(fSimple("end_stone.png")), BlockCatalogGroup::Terrain);
    cb.addMasonryFamily("End Stone Bricks", "end_stone_bricks", "end_stone_brick",
                        allFaces(fSimple("end_stone_bricks.png")), true, true, true, true);
    cb.addMasonryFamily("Purpur Block", "purpur_block", "purpur",
                        allFaces(fSimple("purpur_block.png")), true, true, true, false);
    cb.addCube("Purpur Pillar", "purpur_pillar",
               topBottomSides(fSimple("purpur_pillar_top.png"), fSimple("purpur_pillar_top.png"), fSimple("purpur_pillar.png")),
               BlockCatalogGroup::Building, BlockStateKind::Axis);

    // Blackstone, Nether Bricks & Basalt
    {
        const auto bsFaces = topBottomSides(fSimple("blackstone_top.png"), fSimple("blackstone_top.png"), fSimple("blackstone.png"));
        cb.addMasonryFamily("Blackstone", "blackstone", "blackstone", bsFaces, true, true, true, true);
        cb.addMasonryFamily("Polished Blackstone", "polished_blackstone", "polished_blackstone",
                            allFaces(fSimple("polished_blackstone.png")), true, true, true, true);
        cb.addMasonryFamily("Polished Blackstone Bricks", "polished_blackstone_bricks", "polished_blackstone_brick",
                            allFaces(fSimple("polished_blackstone_bricks.png")), true, true, true, true);
        cb.addCube("Cracked Polished Blackstone Bricks", "cracked_polished_blackstone_bricks",
                   allFaces(fSimple("cracked_polished_blackstone_bricks.png")), BlockCatalogGroup::Building);
        cb.addCube("Chiseled Polished Blackstone", "chiseled_polished_blackstone",
                   allFaces(fSimple("chiseled_polished_blackstone.png")), BlockCatalogGroup::Building);
        cb.addCube("Gilded Blackstone", "gilded_blackstone", allFaces(fSimple("gilded_blackstone.png")),
                   BlockCatalogGroup::Building);

        cb.addMasonryFamily("Nether Bricks", "nether_bricks", "nether_brick",
                            allFaces(fSimple("nether_bricks.png")), true, true, true, true, true);
        cb.addCube("Cracked Nether Bricks", "cracked_nether_bricks", allFaces(fSimple("cracked_nether_bricks.png")),
                   BlockCatalogGroup::Building);
        cb.addCube("Chiseled Nether Bricks", "chiseled_nether_bricks", allFaces(fSimple("chiseled_nether_bricks.png")),
                   BlockCatalogGroup::Building);
        cb.addMasonryFamily("Red Nether Bricks", "red_nether_bricks", "red_nether_brick",
                            allFaces(fSimple("red_nether_bricks.png")), true, true, true, true);

        cb.addCube("Basalt", "basalt",
                   topBottomSides(fSimple("basalt_top.png"), fSimple("basalt_top.png"), fSimple("basalt_side.png")),
                   BlockCatalogGroup::GeologyOres, BlockStateKind::Axis);
        cb.addCube("Polished Basalt", "polished_basalt",
                   topBottomSides(fSimple("polished_basalt_top.png"), fSimple("polished_basalt_top.png"), fSimple("polished_basalt_side.png")),
                   BlockCatalogGroup::Building, BlockStateKind::Axis);
        cb.addCube("Smooth Basalt", "smooth_basalt", allFaces(fSimple("smooth_basalt.png")),
                   BlockCatalogGroup::GeologyOres);
    }

    // 4-Tier Copper Family (Normal, Exposed, Weathered, Oxidized)
    struct CopperTier {
        const char* dispPrefix;
        const char* nsPrefix;
        const char* blockNs;
        const char* blockPng;
    };
    static constexpr CopperTier kCopperTiers[] = {
        { "",           "",           "copper_block",    "copper_block.png"    },
        { "Exposed ",   "exposed_",   "exposed_copper",  "exposed_copper.png"  },
        { "Weathered ", "weathered_", "weathered_copper","weathered_copper.png"},
        { "Oxidized ",  "oxidized_",  "oxidized_copper", "oxidized_copper.png" },
    };
    for (const CopperTier& ct : kCopperTiers) {
        const std::string dp(ct.dispPrefix);
        const std::string np(ct.nsPrefix);
        cb.addCube(dp.empty() ? "Block of Copper" : (dp + "Copper"), ct.blockNs,
                   allFaces(fSimple(ct.blockPng)), BlockCatalogGroup::Building);
        cb.addMasonryFamily(dp + "Cut Copper", np + "cut_copper", np + "cut_copper",
                            allFaces(fSimple(np + "cut_copper.png")), true, true, true, false);
        cb.addAlphaCube(dp + "Copper Grate", np + "copper_grate",
                        allFaces(fSimple(np + "copper_grate.png", true)),
                        BlockCatalogGroup::Building, false, true);
    }
    cb.addCube("Chiseled Copper", "chiseled_copper", allFaces(fSimple("chiseled_copper.png")),
               BlockCatalogGroup::Building);
    cb.addCube("Copper Bulb", "copper_bulb", allFaces(fSimple("copper_bulb_lit.png")),
               BlockCatalogGroup::LightingDecor, BlockStateKind::None, 15);

    // =========================================================================
    // 3. 16-COLOR DECORATIVE FAMILIES (126+ Blocks)
    //    Wool, Carpet, Concrete, Concrete Powder, Terracotta, Glazed Terracotta,
    //    Stained Glass (Transparent), Stained Glass Pane (Transparent Connected Pane)
    // =========================================================================
    struct ColorDesc {
        const char* displayName;
        const char* stem;
    };
    static constexpr ColorDesc kColors[16] = {
        { "White",      "white"      },
        { "Light Gray", "light_gray" },
        { "Gray",       "gray"       },
        { "Black",      "black"      },
        { "Brown",      "brown"      },
        { "Red",        "red"        },
        { "Orange",     "orange"     },
        { "Yellow",     "yellow"     },
        { "Lime",       "lime"       },
        { "Green",      "green"      },
        { "Cyan",       "cyan"       },
        { "Light Blue", "light_blue" },
        { "Blue",       "blue"       },
        { "Purple",     "purple"     },
        { "Magenta",    "magenta"    },
        { "Pink",       "pink"       },
    };

    for (const ColorDesc& c : kColors) {
        const std::string dp(c.displayName);
        const std::string st(c.stem);

        cb.addCube(dp + " Wool", st + "_wool",
                   allFaces(fSimple(st + "_wool.png")), BlockCatalogGroup::Colors);
        cb.addNonCube(dp + " Carpet", st + "_carpet",
                      BlockShape::Carpet, BlockStateKind::None, BlockRenderLayer::Opaque,
                      BlockCatalogGroup::Colors, allFaces(fSimple(st + "_wool.png")));
        cb.addCube(dp + " Concrete", st + "_concrete",
                   allFaces(fSimple(st + "_concrete.png")), BlockCatalogGroup::Colors);
        cb.addCube(dp + " Concrete Powder", st + "_concrete_powder",
                   allFaces(fSimple(st + "_concrete_powder.png")), BlockCatalogGroup::Colors);
        cb.addCube(dp + " Terracotta", st + "_terracotta",
                   allFaces(fSimple(st + "_terracotta.png")), BlockCatalogGroup::Colors);
        cb.addCube(dp + " Glazed Terracotta", st + "_glazed_terracotta",
                   allFaces(fSimple(st + "_glazed_terracotta.png")), BlockCatalogGroup::Colors);
        cb.addTransparentCube(dp + " Stained Glass", st + "_stained_glass",
                              allFaces(fSimple(st + "_stained_glass.png")), BlockCatalogGroup::Colors);
        cb.addNonCube(dp + " Stained Glass Pane", st + "_stained_glass_pane",
                      BlockShape::Pane, BlockStateKind::None, BlockRenderLayer::Transparent,
                      BlockCatalogGroup::Colors,
                      topBottomSides(fSimple(st + "_stained_glass_pane_top.png"),
                                     fSimple(st + "_stained_glass_pane_top.png"),
                                     fSimple(st + "_stained_glass.png")),
                      true);
    }

    // =========================================================================
    // 4. METALS, GEMS, LIGHTING, TERRAIN & FUNCTIONAL DECOR
    // =========================================================================
    // Metals & Gems
    cb.addCube("Block of Coal",      "coal_block",      allFaces(fSimple("coal_block.png")),      BlockCatalogGroup::GeologyOres);
    cb.addCube("Block of Iron",      "iron_block",      allFaces(fSimple("iron_block.png")),      BlockCatalogGroup::GeologyOres);
    cb.addCube("Block of Gold",      "gold_block",      allFaces(fSimple("gold_block.png")),      BlockCatalogGroup::GeologyOres);
    cb.addCube("Block of Diamond",   "diamond_block",   allFaces(fSimple("diamond_block.png")),   BlockCatalogGroup::GeologyOres);
    cb.addCube("Block of Emerald",   "emerald_block",   allFaces(fSimple("emerald_block.png")),   BlockCatalogGroup::GeologyOres);
    cb.addCube("Block of Lapis",     "lapis_block",     allFaces(fSimple("lapis_block.png")),     BlockCatalogGroup::GeologyOres);
    cb.addCube("Block of Redstone",  "redstone_block",  allFaces(fSimple("redstone_block.png")),  BlockCatalogGroup::GeologyOres);
    cb.addCube("Block of Netherite", "netherite_block", allFaces(fSimple("netherite_block.png")), BlockCatalogGroup::GeologyOres);
    cb.addCube("Block of Amethyst",  "amethyst_block",  allFaces(fSimple("amethyst_block.png")),  BlockCatalogGroup::GeologyOres);
    cb.addCube("Nether Quartz Ore",  "nether_quartz_ore", allFaces(fSimple("nether_quartz_ore.png")), BlockCatalogGroup::GeologyOres);
    cb.addCube("Nether Gold Ore",    "nether_gold_ore", allFaces(fSimple("nether_gold_ore.png")), BlockCatalogGroup::GeologyOres);
    cb.addCube("Ancient Debris",     "ancient_debris",
               topBottomSides(fSimple("ancient_debris_top.png"), fSimple("ancient_debris_top.png"), fSimple("ancient_debris_side.png")),
               BlockCatalogGroup::GeologyOres);

    // Extra Terrain
    cb.addCube("Coarse Dirt",  "coarse_dirt",  allFaces(fSimple("coarse_dirt.png")),  BlockCatalogGroup::Terrain);
    cb.addCube("Rooted Dirt",  "rooted_dirt",  allFaces(fSimple("rooted_dirt.png")),  BlockCatalogGroup::Terrain);
    cb.addCube("Soul Sand",    "soul_sand",    allFaces(fSimple("soul_sand.png")),    BlockCatalogGroup::Terrain);
    cb.addCube("Soul Soil",    "soul_soil",    allFaces(fSimple("soul_soil.png")),    BlockCatalogGroup::Terrain);
    cb.addCube("Blue Ice",     "blue_ice",     allFaces(fSimple("blue_ice.png")),     BlockCatalogGroup::Terrain);

    // Lighting & Emissive
    cb.addCube("Sea Lantern", "sea_lantern", allFaces(fSimple("sea_lantern.png")),
               BlockCatalogGroup::LightingDecor, BlockStateKind::None, 15);
    cb.addCube("Shroomlight", "shroomlight", allFaces(fSimple("shroomlight.png")),
               BlockCatalogGroup::LightingDecor, BlockStateKind::None, 15);
    cb.addCube("Redstone Lamp", "redstone_lamp", allFaces(fSimple("redstone_lamp.png")),
               BlockCatalogGroup::LightingDecor);
    cb.addCube("Lit Redstone Lamp", "redstone_lamp_lit", allFaces(fSimple("redstone_lamp_on.png")),
               BlockCatalogGroup::LightingDecor, BlockStateKind::None, 15);
    cb.addCube("Ochre Froglight", "ochre_froglight",
               topBottomSides(fSimple("ochre_froglight_top.png"), fSimple("ochre_froglight_top.png"), fSimple("ochre_froglight_side.png")),
               BlockCatalogGroup::LightingDecor, BlockStateKind::Axis, 15);
    cb.addCube("Verdant Froglight", "verdant_froglight",
               topBottomSides(fSimple("verdant_froglight_top.png"), fSimple("verdant_froglight_top.png"), fSimple("verdant_froglight_side.png")),
               BlockCatalogGroup::LightingDecor, BlockStateKind::Axis, 15);
    cb.addCube("Pearlescent Froglight", "pearlescent_froglight",
               topBottomSides(fSimple("pearlescent_froglight_top.png"), fSimple("pearlescent_froglight_top.png"), fSimple("pearlescent_froglight_side.png")),
               BlockCatalogGroup::LightingDecor, BlockStateKind::Axis, 15);
    cb.addCube("Jack o'Lantern", "jack_o_lantern",
               frontTopBottomSide(fSimple("jack_o_lantern.png"), fSimple("pumpkin_top.png"), fSimple("pumpkin_top.png"), fSimple("pumpkin_side.png")),
               BlockCatalogGroup::LightingDecor, BlockStateKind::None, 15);
    cb.addCube("Magma Block", "magma_block", allFaces(fSimple("magma.png")),
               BlockCatalogGroup::LightingDecor, BlockStateKind::None, 8);
    cb.addCube("Crying Obsidian", "crying_obsidian", allFaces(fSimple("crying_obsidian.png")),
               BlockCatalogGroup::LightingDecor, BlockStateKind::None, 10);

    // Architectural & Functional Decor
    cb.addCube("Hay Bale", "hay_block",
               topBottomSides(fSimple("hay_block_top.png"), fSimple("hay_block_top.png"), fSimple("hay_block_side.png")),
               BlockCatalogGroup::LightingDecor, BlockStateKind::Axis);
    cb.addCube("Bone Block", "bone_block",
               topBottomSides(fSimple("bone_block_top.png"), fSimple("bone_block_top.png"), fSimple("bone_block_side.png")),
               BlockCatalogGroup::LightingDecor, BlockStateKind::Axis);
    cb.addCube("Barrel", "barrel",
               topBottomSides(fSimple("barrel_top.png"), fSimple("barrel_bottom.png"), fSimple("barrel_side.png")),
               BlockCatalogGroup::LightingDecor);
    cb.addCube("Pumpkin", "pumpkin",
               topBottomSides(fSimple("pumpkin_top.png"), fSimple("pumpkin_top.png"), fSimple("pumpkin_side.png")),
               BlockCatalogGroup::LightingDecor);
    cb.addCube("Carved Pumpkin", "carved_pumpkin",
               frontTopBottomSide(fSimple("carved_pumpkin.png"), fSimple("pumpkin_top.png"), fSimple("pumpkin_top.png"), fSimple("pumpkin_side.png")),
               BlockCatalogGroup::LightingDecor);
    cb.addCube("Melon", "melon",
               topBottomSides(fSimple("melon_top.png"), fSimple("melon_top.png"), fSimple("melon_side.png")),
               BlockCatalogGroup::LightingDecor);
    cb.addCube("Honeycomb Block", "honeycomb_block", allFaces(fSimple("honeycomb_block.png")),
               BlockCatalogGroup::LightingDecor);
    cb.addTransparentCube("Slime Block", "slime_block", allFaces(fSimple("slime_block.png")),
                          BlockCatalogGroup::LightingDecor);
    cb.addTransparentCube("Tinted Glass", "tinted_glass", allFaces(fSimple("tinted_glass.png")),
                          BlockCatalogGroup::LightingDecor);
    cb.addCube("Sponge", "sponge", allFaces(fSimple("sponge.png")), BlockCatalogGroup::LightingDecor);
    cb.addCube("Wet Sponge", "wet_sponge", allFaces(fSimple("wet_sponge.png")), BlockCatalogGroup::LightingDecor);
    cb.addCube("Dried Kelp Block", "dried_kelp_block",
               topBottomSides(fSimple("dried_kelp_top.png"), fSimple("dried_kelp_bottom.png"), fSimple("dried_kelp_side.png")),
               BlockCatalogGroup::LightingDecor);
    cb.addCube("Chiseled Bookshelf", "chiseled_bookshelf",
               frontTopBottomSide(fSimple("chiseled_bookshelf_occupied.png"),
                                  fSimple("chiseled_bookshelf_top.png"),
                                  fSimple("chiseled_bookshelf_top.png"),
                                  fSimple("chiseled_bookshelf_side.png")),
               BlockCatalogGroup::LightingDecor);
}

} // namespace voxel
