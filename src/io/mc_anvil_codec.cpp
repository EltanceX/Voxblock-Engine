#include "io/mc_anvil_codec.h"
#include "core/log.h"
#include "io/native_region_codec.h"
#include "voxel/chunk.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstring>
#include <fstream>
#include <thread>

namespace voxel {

namespace {

constexpr size_t MCA_HEADER_BYTES = 8192u;
constexpr size_t MCA_SECTOR_BYTES = 4096u;

inline uint32_t readBE32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
            static_cast<uint32_t>(p[3]);
}

bool parseMcaFilename(const std::string& filename, int32_t& outRx, int32_t& outRz) {
    // Expected: r.<rx>.<rz>.mca
    if (filename.size() < 9) return false;
    if (filename[0] != 'r' || filename[1] != '.') return false;
    if (filename.compare(filename.size() - 4, 4, ".mca") != 0) return false;

    const size_t dot2 = filename.find('.', 2);
    if (dot2 == std::string::npos || dot2 >= filename.size() - 4) return false;

    const std::string_view sx(filename.data() + 2, dot2 - 2);
    const std::string_view sz(filename.data() + dot2 + 1, filename.size() - 4 - (dot2 + 1));
    if (sx.empty() || sz.empty()) return false;

    int32_t rx = 0;
    int32_t rz = 0;
    const auto r1 = std::from_chars(sx.data(), sx.data() + sx.size(), rx);
    const auto r2 = std::from_chars(sz.data(), sz.data() + sz.size(), rz);
    if (r1.ec != std::errc{} || r1.ptr != sx.data() + sx.size()) return false;
    if (r2.ec != std::errc{} || r2.ptr != sz.data() + sz.size()) return false;

    outRx = rx;
    outRz = rz;
    return true;
}

bool readFileBytes(const std::filesystem::path& path, std::vector<uint8_t>& outBytes) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) return false;
    const std::streamoff sz = in.tellg();
    if (sz < static_cast<std::streamoff>(MCA_HEADER_BYTES)) return false;

    outBytes.resize(static_cast<size_t>(sz));
    in.seekg(0, std::ios::beg);
    in.read(reinterpret_cast<char*>(outBytes.data()), sz);
    return in.good();
}

bool mcaHasColumn(const std::vector<uint8_t>& raw, int localMcX, int localMcZ) noexcept {
    if (raw.size() < MCA_HEADER_BYTES) return false;
    const size_t idx = static_cast<size_t>(localMcX + localMcZ * 32);
    const uint32_t loc = readBE32(raw.data() + idx * 4u);
    const uint32_t sectorOffset = loc >> 8;
    const uint32_t sectorCount  = loc & 0xFFu;
    return sectorOffset >= 2u && sectorCount > 0u &&
           static_cast<size_t>(sectorOffset) * MCA_SECTOR_BYTES + 5u <= raw.size();
}

bool decodeMcaColumnNbt(const std::vector<uint8_t>& raw,
                        int                         localMcX,
                        int                         localMcZ,
                        NbtValue&                   outChunkNbt) {
    if (raw.size() < MCA_HEADER_BYTES) return false;
    const size_t   idx          = static_cast<size_t>(localMcX + localMcZ * 32);
    const uint32_t loc          = readBE32(raw.data() + idx * 4u);
    const uint32_t sectorOffset = loc >> 8;
    const uint32_t sectorCount  = loc & 0xFFu;
    if (sectorOffset < 2u || sectorCount == 0u) return false;

    const size_t byteOff = static_cast<size_t>(sectorOffset) * MCA_SECTOR_BYTES;
    if (byteOff + 5u > raw.size()) return false;

    const uint32_t length = readBE32(raw.data() + byteOff);
    if (length < 2u || byteOff + 4u + static_cast<size_t>(length) > raw.size()) {
        return false;
    }

    const uint8_t  compType    = raw[byteOff + 4u];
    const uint8_t* payloadPtr  = raw.data() + byteOff + 5u;
    const size_t   payloadSize = static_cast<size_t>(length - 1u);

    if ((compType & 0x80u) != 0u) {
        // External .mcc oversized chunk (very rare)
        return false;
    }

    std::vector<uint8_t> uncompressed;
    if (compType == 1u) {
        if (!gzipDecompress(payloadPtr, payloadSize, uncompressed)) return false;
        return parseNbt(uncompressed.data(), uncompressed.size(), outChunkNbt);
    }
    if (compType == 2u) {
        if (!zlibDecompress(payloadPtr, payloadSize, uncompressed)) return false;
        return parseNbt(uncompressed.data(), uncompressed.size(), outChunkNbt);
    }
    if (compType == 3u) {
        return parseNbt(payloadPtr, payloadSize, outChunkNbt);
    }
    return false;
}

struct SectionDecodeStats {
    uint64_t                                 mapped   = 0;
    uint64_t                                 unmapped = 0;
    std::unordered_map<std::string, uint64_t> unmappedCounts;
};

void decodeMcSectionIntoChunk32(const NbtValue&      sectionTag,
                                int                  sx,
                                int                  sy,
                                int                  sz,
                                const BlockRegistry& registry,
                                ChunkVoxelData&      dstChunk,
                                SectionDecodeStats*  stats) {
    const NbtValue* blockStates = sectionTag.find("block_states");
    if (!blockStates || !blockStates->isCompound()) return;

    const NbtValue* paletteTag = blockStates->find("palette");
    if (!paletteTag || !paletteTag->isList()) return;
    const NbtList* palList = paletteTag->asList();
    if (!palList || palList->elements.empty()) return;

    const size_t palSize = palList->elements.size();
    std::vector<BlockId>     resolved(palSize, Block::Air);
    std::vector<uint8_t>     wasMapped(palSize, 1);
    std::vector<std::string> rawNames(palSize);

    bool hasAnyNonAir = false;
    for (size_t p = 0; p < palSize; ++p) {
        const NbtValue& entry = palList->elements[p];
        const std::string name = entry.getString("Name", "minecraft:air");
        const NbtValue* props  = entry.find("Properties");
        bool mapped = true;
        const BlockId bid = MinecraftAnvilCodec::mapMinecraftBlockState(name, props, registry, &mapped);
        resolved[p]  = bid;
        wasMapped[p] = mapped ? 1 : 0;
        rawNames[p]  = name;
        if (bid != Block::Air) hasAnyNonAir = true;
    }

    const int baseX = sx * 16;
    const int baseY = sy * 16;
    const int baseZ = sz * 16;

    // Single-entry uniform section (no "data" LongArray in MC 1.18+)
    if (palSize == 1u) {
        if (stats) {
            if (wasMapped[0]) {
                if (resolved[0] != Block::Air) stats->mapped += 4096u;
            } else {
                stats->unmapped += 4096u;
                stats->unmappedCounts[rawNames[0]] += 4096u;
            }
        }
        if (resolved[0] == Block::Air) return;
        const BlockId fill = resolved[0];
        for (int ly = 0; ly < 16; ++ly) {
            for (int lz = 0; lz < 16; ++lz) {
                for (int lx = 0; lx < 16; ++lx) {
                    dstChunk.set(baseX + lx, baseY + ly, baseZ + lz, fill);
                }
            }
        }
        return;
    }

    const NbtValue* dataTag = blockStates->find("data");
    if (!dataTag || !dataTag->isLongArray()) return;
    const auto* longs = dataTag->asLongArray();
    if (!longs || longs->empty()) return;

    // If all palette entries resolved to Air and caller doesn't want stats, skip
    if (!hasAnyNonAir && !stats) return;

    int bits = 4;
    while ((1ULL << bits) < palSize && bits < 16) {
        bits++;
    }
    const int      entriesPerLong = 64 / bits;
    const uint64_t mask           = (1ULL << bits) - 1ULL;

    for (int i = 0; i < 4096; ++i) {
        const size_t longIdx = static_cast<size_t>(i / entriesPerLong);
        if (longIdx >= longs->size()) break;
        const int      shift = (i % entriesPerLong) * bits;
        const uint32_t pIdx  = static_cast<uint32_t>((static_cast<uint64_t>((*longs)[longIdx]) >> shift) & mask);
        if (pIdx >= palSize) continue;

        const BlockId bid = resolved[pIdx];
        if (stats) {
            if (wasMapped[pIdx]) {
                if (bid != Block::Air) stats->mapped++;
            } else {
                stats->unmapped++;
                stats->unmappedCounts[rawNames[pIdx]]++;
            }
        }
        if (bid != Block::Air) {
            const int lx = i & 15;
            const int lz = (i >> 4) & 15;
            const int ly = (i >> 8) & 15;
            dstChunk.set(baseX + lx, baseY + ly, baseZ + lz, bid);
        }
    }
}

bool containsSubstr(std::string_view s, std::string_view needle) noexcept {
    return s.find(needle) != std::string_view::npos;
}

bool endsWith(std::string_view s, std::string_view suffix) noexcept {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

} // namespace

MinecraftAnvilCodec::~MinecraftAnvilCodec() {
    close();
}

bool MinecraftAnvilCodec::probePath(const std::filesystem::path& path) const {
    std::error_code ec;
    if (!std::filesystem::is_directory(path, ec)) return false;
    return std::filesystem::is_regular_file(path / "level.dat", ec) &&
           std::filesystem::is_directory(path / "region", ec);
}

BlockId MinecraftAnvilCodec::mapMinecraftBlockState(std::string_view     mcName,
                                                    const NbtValue*      properties,
                                                    const BlockRegistry& registry,
                                                    bool*                outMapped) {
    auto ok = [&](BlockId id) -> BlockId {
        if (outMapped) *outMapped = true;
        return id;
    };

    // 1. Air variants & invisible technical blocks
    if (mcName == "minecraft:air" || mcName == "minecraft:cave_air" ||
        mcName == "minecraft:void_air" || mcName == "minecraft:barrier" ||
        mcName == "minecraft:light" || mcName == "minecraft:structure_void") {
        return ok(Block::Air);
    }

    // 2. Property-aware snow grass
    if (mcName == "minecraft:grass_block") {
        if (properties && properties->getString("snowy", "false") == "true") {
            return ok(Block::SnowGrass);
        }
        return ok(Block::Grass);
    }

    // 3. Underwater flora/columns -> Water (prevents underwater air pockets in MC oceans/rivers!)
    if (mcName == "minecraft:seagrass" || mcName == "minecraft:tall_seagrass" ||
        mcName == "minecraft:kelp" || mcName == "minecraft:kelp_plant" ||
        mcName == "minecraft:bubble_column") {
        return ok(Block::Water);
    }

    // 4. Direct canonical hit in engine BlockRegistry (81 blocks + registered MC aliases)
    if (auto found = registry.findByNamespace(mcName)) {
        return ok(*found);
    }

    // 5. High-coverage Minecraft 1.20.1 semantic fallbacks for terrain, caves, flora, and villages
    if (mcName == "minecraft:snow" || mcName == "minecraft:powder_snow") return ok(Block::Snow);
    if (mcName == "minecraft:blue_ice" || mcName == "minecraft:frosted_ice") return ok(Block::PackedIce);

    if (mcName == "minecraft:coarse_dirt" || mcName == "minecraft:rooted_dirt" ||
        mcName == "minecraft:dirt_path" || mcName == "minecraft:farmland") {
        return ok(Block::Dirt);
    }
    if (mcName == "minecraft:muddy_mangrove_roots" || mcName == "minecraft:packed_mud") return ok(Block::Mud);
    if (mcName == "minecraft:moss_carpet") return ok(Block::MossBlock);
    if (mcName == "minecraft:dripstone_block" || mcName == "minecraft:pointed_dripstone") return ok(Block::Tuff);
    if (mcName == "minecraft:smooth_stone" || mcName == "minecraft:infested_stone") return ok(Block::Stone);
    if (mcName == "minecraft:infested_deepslate" || mcName == "minecraft:chiseled_deepslate" ||
        mcName == "minecraft:polished_deepslate") {
        return ok(Block::Deepslate);
    }
    if (mcName == "minecraft:amethyst_block" || mcName == "minecraft:budding_amethyst" ||
        mcName == "minecraft:smooth_basalt" || mcName == "minecraft:basalt" ||
        mcName == "minecraft:crying_obsidian") {
        return ok(Block::Obsidian);
    }
    if (mcName == "minecraft:raw_iron_block") return ok(Block::IronOre);
    if (mcName == "minecraft:raw_copper_block") return ok(Block::CopperOre);
    if (mcName == "minecraft:raw_gold_block") return ok(Block::GoldOre);

    // Flora & crops
    if (mcName == "minecraft:grass" || mcName == "minecraft:short_grass" ||
        mcName == "minecraft:tall_grass" || mcName == "minecraft:fern" ||
        mcName == "minecraft:large_fern" || mcName == "minecraft:dead_bush" ||
        mcName == "minecraft:vine" || mcName == "minecraft:sweet_berry_bush" ||
        mcName == "minecraft:wheat" || mcName == "minecraft:carrots" ||
        mcName == "minecraft:potatoes" || mcName == "minecraft:beetroots" ||
        mcName == "minecraft:lily_pad" || mcName == "minecraft:azalea") {
        return ok(Block::ShortGrass);
    }
    if (mcName == "minecraft:bamboo" || mcName == "minecraft:bamboo_sapling") {
        return ok(Block::SugarCane);
    }
    if (mcName == "minecraft:cornflower" || mcName == "minecraft:azure_bluet" ||
        mcName == "minecraft:lily_of_the_valley" || mcName == "minecraft:white_tulip") {
        return ok(Block::OxeyeDaisy);
    }
    if (mcName == "minecraft:red_tulip" || mcName == "minecraft:orange_tulip" ||
        mcName == "minecraft:pink_tulip" || mcName == "minecraft:rose_bush" ||
        mcName == "minecraft:peony" || mcName == "minecraft:allium" ||
        mcName == "minecraft:lilac") {
        return ok(Block::Poppy);
    }
    if (mcName == "minecraft:sunflower" || mcName == "minecraft:torchflower") {
        return ok(Block::Dandelion);
    }

    // Torches & lights
    if (mcName == "minecraft:wall_torch" || mcName == "minecraft:soul_torch" ||
        mcName == "minecraft:soul_wall_torch" || mcName == "minecraft:redstone_torch" ||
        mcName == "minecraft:redstone_wall_torch" || mcName == "minecraft:lantern" ||
        mcName == "minecraft:soul_lantern") {
        return ok(Block::Torch);
    }
    if (mcName == "minecraft:shroomlight" || mcName == "minecraft:sea_lantern" ||
        mcName == "minecraft:jack_o_lantern" || mcName == "minecraft:ochre_froglight" ||
        mcName == "minecraft:verdant_froglight" || mcName == "minecraft:pearlescent_froglight") {
        return ok(Block::Glowstone);
    }

    // Leaves & wood families
    if (endsWith(mcName, "_leaves")) {
        if (containsSubstr(mcName, "birch")) return ok(Block::BirchLeaves);
        if (containsSubstr(mcName, "spruce")) return ok(Block::SpruceLeaves);
        if (containsSubstr(mcName, "jungle")) return ok(Block::JungleLeaves);
        if (containsSubstr(mcName, "acacia")) return ok(Block::AcaciaLeaves);
        if (containsSubstr(mcName, "dark_oak")) return ok(Block::DarkOakLeaves);
        return ok(Block::OakLeaves);
    }
    if (endsWith(mcName, "_log") || endsWith(mcName, "_wood")) {
        if (containsSubstr(mcName, "birch")) return ok(Block::BirchLog);
        if (containsSubstr(mcName, "spruce")) return ok(Block::SpruceLog);
        if (containsSubstr(mcName, "jungle")) return ok(Block::JungleLog);
        if (containsSubstr(mcName, "acacia")) return ok(Block::AcaciaLog);
        if (containsSubstr(mcName, "dark_oak")) return ok(Block::DarkOakLog);
        return ok(Block::OakLog);
    }

    // Terracotta / Glass / Sandstone / Bricks / Masonry
    if (endsWith(mcName, "_terracotta") || endsWith(mcName, "_concrete") || endsWith(mcName, "_concrete_powder")) {
        return ok(Block::Terracotta);
    }
    if (containsSubstr(mcName, "glass")) {
        return ok(Block::Glass);
    }
    if (containsSubstr(mcName, "sandstone")) {
        return ok(Block::Sandstone);
    }
    if (containsSubstr(mcName, "stone_brick") || containsSubstr(mcName, "deepslate_brick") ||
        containsSubstr(mcName, "deepslate_tile")) {
        return ok(Block::StoneBricks);
    }
    if (containsSubstr(mcName, "cobblestone")) {
        return ok(Block::Cobblestone);
    }
    if (containsSubstr(mcName, "granite")) return ok(Block::Granite);
    if (containsSubstr(mcName, "diorite")) return ok(Block::Diorite);
    if (containsSubstr(mcName, "andesite")) return ok(Block::Andesite);
    if (containsSubstr(mcName, "deepslate")) return ok(Block::CobbledDeepslate);
    if (containsSubstr(mcName, "brick")) return ok(Block::Bricks);

    // Structural wooden / stone architectural parts (stairs, slabs, fences, doors, chests)
    if (endsWith(mcName, "_planks") || endsWith(mcName, "_stairs") || endsWith(mcName, "_slab") ||
        endsWith(mcName, "_fence") || endsWith(mcName, "_fence_gate") || endsWith(mcName, "_wall") ||
        endsWith(mcName, "_door") || endsWith(mcName, "_trapdoor")) {
        if (containsSubstr(mcName, "birch")) return ok(Block::BirchPlanks);
        if (containsSubstr(mcName, "spruce")) return ok(Block::SprucePlanks);
        if (containsSubstr(mcName, "jungle")) return ok(Block::JunglePlanks);
        if (containsSubstr(mcName, "acacia")) return ok(Block::AcaciaPlanks);
        if (containsSubstr(mcName, "dark_oak")) return ok(Block::DarkOakPlanks);
        if (containsSubstr(mcName, "oak") || containsSubstr(mcName, "mangrove") ||
            containsSubstr(mcName, "cherry") || containsSubstr(mcName, "bamboo")) {
            return ok(Block::OakPlanks);
        }
        return ok(Block::Stone);
    }

    if (mcName == "minecraft:chest" || mcName == "minecraft:trapped_chest" ||
        mcName == "minecraft:barrel" || mcName == "minecraft:composter" ||
        mcName == "minecraft:lectern" || mcName == "minecraft:loom" ||
        mcName == "minecraft:cartography_table" || mcName == "minecraft:fletching_table" ||
        mcName == "minecraft:smithing_table") {
        return ok(Block::OakPlanks);
    }
    if (mcName == "minecraft:blast_furnace" || mcName == "minecraft:smoker" ||
        mcName == "minecraft:dispenser" || mcName == "minecraft:dropper" ||
        mcName == "minecraft:observer") {
        return ok(Block::Furnace);
    }
    if (mcName == "minecraft:hay_block" || mcName == "minecraft:pumpkin" ||
        mcName == "minecraft:carved_pumpkin") {
        return ok(Block::Sandstone);
    }
    if (mcName == "minecraft:melon" || mcName == "minecraft:slime_block") {
        return ok(Block::MossBlock);
    }
    if (endsWith(mcName, "_wool")) {
        return ok(Block::Snow);
    }
    if (mcName == "minecraft:magma_block") {
        return ok(Block::Lava);
    }

    // Unmapped minor/modded/decorative block -> Air (avoids floating stone cubes in caves/forests)
    if (outMapped) *outMapped = false;
    return Block::Air;
}

bool MinecraftAnvilCodec::readLevelDatMetadata(const std::filesystem::path& mcSaveDir,
                                               WorldMetadata&               outMeta,
                                               int32_t*                     outDataVersion) {
    const std::filesystem::path levelDat = mcSaveDir / "level.dat";
    NbtValue root;
    if (!loadNbtFile(levelDat, root)) {
        log::error("MinecraftAnvilCodec: failed to load %s", pathToUtf8(levelDat).c_str());
        return false;
    }

    const NbtValue* data = root.find("Data");
    if (!data || !data->isCompound()) {
        log::error("MinecraftAnvilCodec: missing Data compound in %s", pathToUtf8(levelDat).c_str());
        return false;
    }

    const int32_t dataVersion = data->getInt("DataVersion", 0);
    if (outDataVersion) *outDataVersion = dataVersion;

    outMeta.worldName               = data->getString("LevelName", pathToUtf8(mcSaveDir.filename()));
    outMeta.sourceFormat            = "minecraft_anvil";
    outMeta.sourceArchiveDir        = mcSaveDir;
    outMeta.allowProceduralFallback = false;
    outMeta.terrainParams.minChunkY = ENGINE_MIN_CY;
    outMeta.terrainParams.maxChunkY = ENGINE_MAX_CY;

    const int32_t sx = data->getInt("SpawnX", 0);
    const int32_t sy = data->getInt("SpawnY", 80);
    const int32_t sz = data->getInt("SpawnZ", 0);
    outMeta.spawnPos = glm::vec3(static_cast<float>(sx) + 0.5f,
                                 static_cast<float>(sy) + 2.0f,
                                 static_cast<float>(sz) + 0.5f);

    // Extract seed from WorldGenSettings.seed (MC 1.16+) or fallback RandomSeed
    int64_t seed64 = data->getLong("RandomSeed", 1337);
    if (const NbtValue* wgs = data->find("WorldGenSettings")) {
        seed64 = wgs->getLong("seed", seed64);
    }
    outMeta.terrainParams.seed = static_cast<int>(seed64 & 0x7FFFFFFFLL);

    // Extract singleplayer Player Pos/Rotation if present inside level.dat
    outMeta.hasPlayerTransform = false;
    if (const NbtValue* player = data->find("Player")) {
        if (const NbtValue* posTag = player->find("Pos")) {
            if (const NbtList* posList = posTag->asList(); posList && posList->elements.size() >= 3) {
                outMeta.playerPos = glm::vec3(
                    static_cast<float>(posList->elements[0].asDouble(outMeta.spawnPos.x)),
                    static_cast<float>(posList->elements[1].asDouble(outMeta.spawnPos.y)) + 1.62f,
                    static_cast<float>(posList->elements[2].asDouble(outMeta.spawnPos.z)));
                outMeta.hasPlayerTransform = true;
            }
        }
        if (const NbtValue* rotTag = player->find("Rotation")) {
            if (const NbtList* rotList = rotTag->asList(); rotList && rotList->elements.size() >= 2) {
                // Convert MC yaw (0=+Z) / pitch (+down) to engine camera yaw (0=+X) / pitch (+up)
                const float mcYaw   = static_cast<float>(rotList->elements[0].asDouble(0.0));
                const float mcPitch = static_cast<float>(rotList->elements[1].asDouble(0.0));
                outMeta.playerYawDeg   = mcYaw + 90.0f;
                outMeta.playerPitchDeg = std::clamp(-mcPitch, -89.0f, 89.0f);
            }
        }
    }

    if (!outMeta.hasPlayerTransform) {
        outMeta.playerPos          = outMeta.spawnPos + glm::vec3(0.0f, 12.0f, 0.0f);
        outMeta.playerYawDeg       = 45.0f;
        outMeta.playerPitchDeg     = -24.0f;
        outMeta.hasPlayerTransform = true;
    }

    const int64_t lastPlayedMs = data->getLong("LastPlayed", 0);
    outMeta.lastPlayedTs = lastPlayedMs / 1000LL;
    return true;
}

std::vector<MinecraftSaveInfo> MinecraftAnvilCodec::scanMinecraftSaves(const std::filesystem::path& mcSavesRoot) {
    std::vector<MinecraftSaveInfo> results;
    std::error_code ec;
    if (!std::filesystem::is_directory(mcSavesRoot, ec)) {
        return results;
    }

    MinecraftAnvilCodec prober;
    for (const auto& entry : std::filesystem::directory_iterator(mcSavesRoot, ec)) {
        if (!entry.is_directory(ec)) continue;
        if (!prober.probePath(entry.path())) continue;

        MinecraftSaveInfo info{};
        info.directory  = entry.path();
        info.folderName = pathToUtf8(entry.path().filename());

        WorldMetadata meta{};
        int32_t dataVer = 0;
        if (readLevelDatMetadata(entry.path(), meta, &dataVer)) {
            info.levelName    = meta.worldName;
            info.dataVersion  = dataVer;
            info.spawnPos     = meta.spawnPos;
            info.lastPlayedMs = meta.lastPlayedTs * 1000LL;
        } else {
            info.levelName = info.folderName;
        }

        // Count .mca files in region/
        uint32_t regionCount = 0;
        for (const auto& r : std::filesystem::directory_iterator(entry.path() / "region", ec)) {
            if (!r.is_regular_file(ec)) continue;
            int32_t rx = 0, rz = 0;
            if (parseMcaFilename(pathToUtf8(r.path().filename()), rx, rz)) {
                regionCount++;
            }
        }
        info.regionCount = regionCount;
        results.push_back(std::move(info));
    }

    std::sort(results.begin(), results.end(), [](const MinecraftSaveInfo& a, const MinecraftSaveInfo& b) {
        if (a.lastPlayedMs != b.lastPlayedMs) return a.lastPlayedMs > b.lastPlayedMs;
        return a.folderName < b.folderName;
    });
    return results;
}

bool MinecraftAnvilCodec::open(const std::filesystem::path& path,
                               const BlockRegistry&         registry,
                               WorldMetadata&               ioMeta,
                               bool                         /*createIfMissing*/) {
    close();
    if (!probePath(path)) {
        log::error("MinecraftAnvilCodec: %s is not a valid Minecraft Anvil save directory",
                   pathToUtf8(path).c_str());
        return false;
    }

    int32_t dataVer = 0;
    if (!readLevelDatMetadata(path, ioMeta, &dataVer)) {
        return false;
    }

    m_mcSaveDir = path;
    m_regionDir = path / "region";
    m_registry  = &registry;
    m_isOpen    = true;

    log::info("MinecraftAnvilCodec opened '%s' (DataVersion=%d, Spawn=(%.0f,%.0f,%.0f))",
              ioMeta.worldName.c_str(), dataVer,
              ioMeta.spawnPos.x, ioMeta.spawnPos.y, ioMeta.spawnPos.z);
    return true;
}

void MinecraftAnvilCodec::close() {
    std::lock_guard<std::mutex> lock(m_regionsMutex);
    m_regions.clear();
    m_isOpen   = false;
    m_registry = nullptr;
}

bool MinecraftAnvilCodec::saveMetadata(const WorldMetadata& /*meta*/) {
    // M8 is read-only; M9 will add Anvil write/export support.
    return false;
}

std::shared_ptr<const MinecraftAnvilCodec::McaRegionCache>
MinecraftAnvilCodec::getRegion(int32_t rx, int32_t rz) const {
    const RegionKey key{ rx, rz };
    std::lock_guard<std::mutex> lock(m_regionsMutex);
    auto it = m_regions.find(key);
    if (it != m_regions.end()) {
        return it->second;
    }

    auto cache = std::make_shared<McaRegionCache>();
    const std::filesystem::path mcaPath =
        m_regionDir / ("r." + std::to_string(rx) + "." + std::to_string(rz) + ".mca");

    std::error_code ec;
    if (std::filesystem::is_regular_file(mcaPath, ec)) {
        if (readFileBytes(mcaPath, cache->rawFile)) {
            cache->existsOnDisk = true;
        }
    }
    m_regions.emplace(key, cache);
    return cache;
}

bool MinecraftAnvilCodec::hasChunk32(const ChunkCoord& coord) const {
    if (!m_isOpen || coord.y < ENGINE_MIN_CY || coord.y > ENGINE_MAX_CY) {
        return false;
    }
    const int32_t rx = floorDiv(coord.x, 16);
    const int32_t rz = floorDiv(coord.z, 16);
    auto region = getRegion(rx, rz);
    if (!region || !region->existsOnDisk) return false;

    const int baseMcX = floorMod(coord.x, 16) * 2;
    const int baseMcZ = floorMod(coord.z, 16) * 2;
    for (int sz = 0; sz < 2; ++sz) {
        for (int sx = 0; sx < 2; ++sx) {
            if (mcaHasColumn(region->rawFile, baseMcX + sx, baseMcZ + sz)) {
                return true;
            }
        }
    }
    return false;
}

bool MinecraftAnvilCodec::readChunk32(const ChunkCoord& coord, ChunkVoxelData& outChunk) {
    if (!m_isOpen || !m_registry || coord.y < ENGINE_MIN_CY || coord.y > ENGINE_MAX_CY) {
        return false;
    }

    const int32_t rx = floorDiv(coord.x, 16);
    const int32_t rz = floorDiv(coord.z, 16);
    auto region = getRegion(rx, rz);
    if (!region || !region->existsOnDisk) return false;

    const int baseMcX   = floorMod(coord.x, 16) * 2;
    const int baseMcZ   = floorMod(coord.z, 16) * 2;
    const int targetY0  = coord.y * 2;
    const int targetY1  = coord.y * 2 + 1;

    outChunk.clear();
    bool anyColumnLoaded = false;

    for (int sz = 0; sz < 2; ++sz) {
        for (int sx = 0; sx < 2; ++sx) {
            NbtValue colNbt;
            if (!decodeMcaColumnNbt(region->rawFile, baseMcX + sx, baseMcZ + sz, colNbt)) {
                continue;
            }
            const std::string status = colNbt.getString("Status", "");
            if (status == "minecraft:empty" || status == "empty") continue;

            const NbtValue* sectionsTag = colNbt.find("sections");
            if (!sectionsTag || !sectionsTag->isList()) continue;
            anyColumnLoaded = true;

            for (const NbtValue& sec : sectionsTag->asList()->elements) {
                const int secY = static_cast<int>(sec.getByte("Y", -128));
                if (secY == targetY0 || secY == targetY1) {
                    const int sy = secY - targetY0;
                    decodeMcSectionIntoChunk32(sec, sx, sy, sz, *m_registry, outChunk, nullptr);
                }
            }
        }
    }
    return anyColumnLoaded;
}

bool MinecraftAnvilCodec::writeChunk32(const ChunkCoord& /*coord*/, const ChunkVoxelData& /*chunk*/) {
    // M8 is read-only; M9 implements Anvil export.
    return false;
}

std::vector<ChunkCoord> MinecraftAnvilCodec::listStoredChunks() const {
    std::vector<ChunkCoord> out;
    if (!m_isOpen) return out;

    std::error_code ec;
    if (!std::filesystem::is_directory(m_regionDir, ec)) return out;

    for (const auto& entry : std::filesystem::directory_iterator(m_regionDir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        int32_t rx = 0, rz = 0;
        if (!parseMcaFilename(pathToUtf8(entry.path().filename()), rx, rz)) continue;

        auto region = getRegion(rx, rz);
        if (!region || !region->existsOnDisk) continue;

        for (int czLocal = 0; czLocal < 16; ++czLocal) {
            for (int cxLocal = 0; cxLocal < 16; ++cxLocal) {
                bool any = false;
                for (int sz = 0; sz < 2 && !any; ++sz) {
                    for (int sx = 0; sx < 2 && !any; ++sx) {
                        if (mcaHasColumn(region->rawFile, cxLocal * 2 + sx, czLocal * 2 + sz)) {
                            any = true;
                        }
                    }
                }
                if (any) {
                    for (int cy = ENGINE_MIN_CY; cy <= ENGINE_MAX_CY; ++cy) {
                        out.emplace_back(rx * 16 + cxLocal, cy, rz * 16 + czLocal);
                    }
                }
            }
        }
    }
    return out;
}

void MinecraftAnvilCodec::flush() {}

bool MinecraftAnvilCodec::importSaveToNative(const std::filesystem::path& mcSaveDir,
                                             const std::filesystem::path& dstNativeDir,
                                             const BlockRegistry&         registry,
                                             WorldMetadata&               outMeta,
                                             ImportExportStats&           outStats) {
    using Clock = std::chrono::steady_clock;
    const auto tStart = Clock::now();
    outStats = {};

    int32_t dataVersion = 0;
    if (!readLevelDatMetadata(mcSaveDir, outMeta, &dataVersion)) {
        return false;
    }

    // Prepare clean destination native .vxr directory (never touches source mcSaveDir!)
    std::error_code ec;
    std::filesystem::remove_all(dstNativeDir / "regions", ec);
    std::filesystem::create_directories(dstNativeDir / "regions", ec);

    WorldMetadata nativeMeta = outMeta;
    nativeMeta.sourceFormat            = "voxel_native";
    nativeMeta.sourceArchiveDir        = mcSaveDir;
    nativeMeta.allowProceduralFallback = false;

    NativeRegionCodec dstCodec;
    if (!dstCodec.open(dstNativeDir, registry, nativeMeta, true)) {
        log::error("importSaveToNative: failed to create destination native save at %s",
                   pathToUtf8(dstNativeDir).c_str());
        return false;
    }

    const std::filesystem::path regionDir = mcSaveDir / "region";
    struct McaFileEntry {
        std::filesystem::path path;
        int32_t               rx = 0;
        int32_t               rz = 0;
    };
    std::vector<McaFileEntry> mcaFiles;
    if (std::filesystem::is_directory(regionDir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(regionDir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            int32_t rx = 0, rz = 0;
            if (parseMcaFilename(pathToUtf8(entry.path().filename()), rx, rz)) {
                mcaFiles.push_back(McaFileEntry{ entry.path(), rx, rz });
            }
        }
    }

    log::info("Importing MC save '%s' (DataVersion=%d, %zu .mca region file(s)) -> %s",
              nativeMeta.worldName.c_str(), dataVersion, mcaFiles.size(),
              pathToUtf8(dstNativeDir).c_str());

    const unsigned int hwThreads  = std::max(1u, std::thread::hardware_concurrency());
    const unsigned int numWorkers = std::min(hwThreads, 8u);

    std::unordered_map<std::string, uint64_t> globalUnmapped;
    uint32_t totalChunksWritten = 0;
    uint32_t totalColumnsEmpty  = 0;
    uint64_t totalMapped        = 0;
    uint64_t totalUnmapped      = 0;

    constexpr int LAYER_COUNT = ENGINE_MAX_CY - ENGINE_MIN_CY + 1; // 12 layers (cy = -2..9)

    for (const auto& mca : mcaFiles) {
        std::vector<uint8_t> rawFile;
        if (!readFileBytes(mca.path, rawFile)) {
            log::warn("importSaveToNative: skipped unreadable %s", pathToUtf8(mca.path).c_str());
            continue;
        }

        // Collect all non-empty 2x2 MC column groups (= 1 engine 32x384x32 column) in this .mca
        struct ColWork {
            int cxLocal = 0;
            int czLocal = 0;
        };
        std::vector<ColWork> columns;
        columns.reserve(256);
        for (int cz = 0; cz < 16; ++cz) {
            for (int cx = 0; cx < 16; ++cx) {
                bool present = false;
                for (int sz = 0; sz < 2 && !present; ++sz) {
                    for (int sx = 0; sx < 2 && !present; ++sx) {
                        if (mcaHasColumn(rawFile, cx * 2 + sx, cz * 2 + sz)) {
                            present = true;
                        }
                    }
                }
                if (present) {
                    columns.push_back(ColWork{ cx, cz });
                }
            }
        }
        if (columns.empty()) continue;

        std::atomic<size_t> nextCol{ 0 };
        struct WorkerResult {
            uint32_t           chunksWritten = 0;
            uint32_t           skipped       = 0;
            SectionDecodeStats secStats;
        };
        std::vector<WorkerResult> workerResults(numWorkers);
        std::vector<std::thread>  threads;
        threads.reserve(numWorkers);

        for (unsigned int w = 0; w < numWorkers; ++w) {
            threads.emplace_back([&, w]() {
                auto& res = workerResults[w];
                std::vector<ChunkVoxelData> layerChunks(LAYER_COUNT);

                while (true) {
                    const size_t idx = nextCol.fetch_add(1, std::memory_order_relaxed);
                    if (idx >= columns.size()) break;

                    const int cxLocal = columns[idx].cxLocal;
                    const int czLocal = columns[idx].czLocal;
                    for (auto& ch : layerChunks) ch.clear();
                    std::array<bool, LAYER_COUNT> layerTouched{};

                    bool anyValidMcCol = false;
                    for (int sz = 0; sz < 2; ++sz) {
                        for (int sx = 0; sx < 2; ++sx) {
                            NbtValue colNbt;
                            if (!decodeMcaColumnNbt(rawFile, cxLocal * 2 + sx, czLocal * 2 + sz, colNbt)) {
                                continue;
                            }
                            const std::string status = colNbt.getString("Status", "");
                            if (status == "minecraft:empty" || status == "empty") {
                                continue;
                            }
                            const NbtValue* sectionsTag = colNbt.find("sections");
                            if (!sectionsTag || !sectionsTag->isList()) continue;
                            anyValidMcCol = true;

                            for (const NbtValue& sec : sectionsTag->asList()->elements) {
                                const int secY = static_cast<int>(sec.getByte("Y", -128));
                                const int cy   = floorDiv(secY, 2);
                                if (cy < ENGINE_MIN_CY || cy > ENGINE_MAX_CY) continue;
                                const int layerIdx = cy - ENGINE_MIN_CY;
                                const int sy       = floorMod(secY, 2);

                                decodeMcSectionIntoChunk32(
                                    sec, sx, sy, sz, registry,
                                    layerChunks[static_cast<size_t>(layerIdx)],
                                    &res.secStats);
                                layerTouched[static_cast<size_t>(layerIdx)] = true;
                            }
                        }
                    }

                    if (!anyValidMcCol) {
                        res.skipped++;
                        continue;
                    }

                    const int worldCx = mca.rx * 16 + cxLocal;
                    const int worldCz = mca.rz * 16 + czLocal;
                    for (int li = 0; li < LAYER_COUNT; ++li) {
                        const auto& ch = layerChunks[static_cast<size_t>(li)];
                        if (!layerTouched[static_cast<size_t>(li)] || ch.nonAirCount == 0) {
                            continue;
                        }
                        const ChunkCoord coord{ worldCx, ENGINE_MIN_CY + li, worldCz };
                        if (dstCodec.writeChunk32(coord, ch)) {
                            res.chunksWritten++;
                        }
                    }
                }
            });
        }

        for (auto& t : threads) t.join();

        for (const auto& wr : workerResults) {
            totalChunksWritten += wr.chunksWritten;
            totalColumnsEmpty  += wr.skipped;
            totalMapped        += wr.secStats.mapped;
            totalUnmapped      += wr.secStats.unmapped;
            for (const auto& [name, cnt] : wr.secStats.unmappedCounts) {
                globalUnmapped[name] += cnt;
            }
        }
    }

    dstCodec.saveMetadata(nativeMeta);
    dstCodec.flush();
    dstCodec.close();

    outMeta                  = nativeMeta;
    outStats.chunksProcessed = totalChunksWritten;
    outStats.chunksSkipped   = totalColumnsEmpty;
    outStats.blocksMapped    = totalMapped;
    outStats.blocksUnmapped  = totalUnmapped;
    outStats.elapsedMs       = std::chrono::duration<float, std::milli>(Clock::now() - tStart).count();

    std::vector<std::pair<std::string, uint64_t>> sortedUnmapped(globalUnmapped.begin(), globalUnmapped.end());
    std::sort(sortedUnmapped.begin(), sortedUnmapped.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    if (sortedUnmapped.size() > 10) sortedUnmapped.resize(10);
    outStats.topUnmappedNames = std::move(sortedUnmapped);

    const double totalNonAir = static_cast<double>(totalMapped + totalUnmapped);
    const double hitPct = (totalNonAir > 0.0) ? (100.0 * static_cast<double>(totalMapped) / totalNonAir) : 100.0;
    log::info("MC import complete in %.1f ms: %u engine chunks written, %.2f%% blocks mapped (%llu mapped / %llu unmapped)",
              outStats.elapsedMs, totalChunksWritten, hitPct,
              static_cast<unsigned long long>(totalMapped),
              static_cast<unsigned long long>(totalUnmapped));
    for (size_t i = 0; i < std::min<size_t>(5, outStats.topUnmappedNames.size()); ++i) {
        log::info("  Top unmapped #%zu: %s (%llu blocks)",
                  i + 1,
                  outStats.topUnmappedNames[i].first.c_str(),
                  static_cast<unsigned long long>(outStats.topUnmappedNames[i].second));
    }

    return true;
}

} // namespace voxel
