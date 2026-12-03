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

std::string MinecraftAnvilCodec::toMinecraftBlockName(BlockId id, const BlockRegistry& registry) {
    // MC 1.20.1 (DataVersion 3465) special canonical names
    if (id == Block::ShortGrass) {
        return "minecraft:grass"; // Renamed to short_grass only in 1.20.3+
    }
    if (id == Block::SnowGrass) {
        return "minecraft:grass_block"; // Paired with Properties.snowy="true"
    }

    const BlockDef& def = registry.get(id);
    if (def.stateKind == BlockStateKind::Torch && def.state.wallMounted) {
        return "minecraft:wall_torch";
    }
    if (def.namespacedId == "engine:redstone_lamp_lit") {
        return "minecraft:redstone_lamp";
    }

    const std::string& ns = def.namespacedId;
    if (ns.empty()) {
        return "minecraft:air";
    }
    constexpr std::string_view kEnginePrefix = "engine:";
    if (ns.starts_with(kEnginePrefix)) {
        std::string mcName;
        mcName.reserve(10u + (ns.size() - kEnginePrefix.size()));
        mcName.append("minecraft:");
        mcName.append(ns.data() + kEnginePrefix.size(), ns.size() - kEnginePrefix.size());
        return mcName;
    }
    if (ns.find(':') == std::string::npos) {
        return std::string("minecraft:") + ns;
    }
    return ns;
}

bool MinecraftAnvilCodec::needsDynamicExportNeighbors(BlockId id, const BlockRegistry& registry) noexcept {
    if (id == Block::Air) return false;
    const BlockDef& def = registry.get(id);
    return BlockModel::needsNeighborContext(def.shape) || def.shape == BlockShape::FenceGate;
}

namespace {

const char* stairShapeMcName(StairShape shape) noexcept {
    switch (shape) {
        case StairShape::Straight:   return "straight";
        case StairShape::InnerLeft:  return "inner_left";
        case StairShape::InnerRight: return "inner_right";
        case StairShape::OuterLeft:  return "outer_left";
        case StairShape::OuterRight: return "outer_right";
    }
    return "straight";
}

} // namespace

void MinecraftAnvilCodec::toMinecraftBlockState(BlockId                    id,
                                                const BlockRegistry&       registry,
                                                std::string&               outMcName,
                                                NbtCompound&               outProperties,
                                                const BlockModelNeighbors* optNeighbors) {
    outProperties.clear();
    outMcName = toMinecraftBlockName(id, registry);

    if (id == Block::Air) {
        return;
    }
    if (id == Block::Grass) {
        outProperties["snowy"] = NbtValue::makeString("false");
        return;
    }
    if (id == Block::SnowGrass) {
        outProperties["snowy"] = NbtValue::makeString("true");
        return;
    }
    if (id == Block::Water || id == Block::Lava) {
        outProperties["level"] = NbtValue::makeString("0");
        return;
    }

    const BlockDef& def = registry.get(id);

    // All foliage leaves (both base 6 species & B2 mangrove/cherry/azalea) export persistent=true
    // so imported/exported trees never decay in vanilla Minecraft.
    if (endsWith(outMcName, "_leaves")) {
        outProperties["distance"]    = NbtValue::makeString("1");
        outProperties["persistent"]  = NbtValue::makeString("true");
        outProperties["waterlogged"] = NbtValue::makeString("false");
        return;
    }

    if (def.namespacedId == "engine:redstone_lamp") {
        outProperties["lit"] = NbtValue::makeString("false");
    } else if (def.namespacedId == "engine:redstone_lamp_lit") {
        outProperties["lit"] = NbtValue::makeString("true");
    } else if (def.namespacedId == "engine:copper_bulb") {
        outProperties["lit"]     = NbtValue::makeString("true");
        outProperties["powered"] = NbtValue::makeString("false");
    }

    // Dynamic neighbor-connected non-stateful architectural shapes (Fence, Wall, Pane)
    if (def.shape == BlockShape::Fence || def.shape == BlockShape::Pane) {
        const uint8_t m = optNeighbors
                              ? BlockModel::computeContext(def, *optNeighbors, registry).connectMask
                              : 0u;
        outProperties["north"]       = NbtValue::makeString((m & BlockModelContext::CONNECT_NORTH) != 0u ? "true" : "false");
        outProperties["east"]        = NbtValue::makeString((m & BlockModelContext::CONNECT_EAST)  != 0u ? "true" : "false");
        outProperties["south"]       = NbtValue::makeString((m & BlockModelContext::CONNECT_SOUTH) != 0u ? "true" : "false");
        outProperties["west"]        = NbtValue::makeString((m & BlockModelContext::CONNECT_WEST)  != 0u ? "true" : "false");
        outProperties["waterlogged"] = NbtValue::makeString("false");
        return;
    }

    if (def.shape == BlockShape::Wall) {
        BlockModelContext ctx{};
        if (optNeighbors) {
            ctx = BlockModel::computeContext(def, *optNeighbors, registry);
        }
        const char* sideVal = ctx.wallTall ? "tall" : "low";
        outProperties["north"]       = NbtValue::makeString((ctx.connectMask & BlockModelContext::CONNECT_NORTH) != 0u ? sideVal : "none");
        outProperties["east"]        = NbtValue::makeString((ctx.connectMask & BlockModelContext::CONNECT_EAST)  != 0u ? sideVal : "none");
        outProperties["south"]       = NbtValue::makeString((ctx.connectMask & BlockModelContext::CONNECT_SOUTH) != 0u ? sideVal : "none");
        outProperties["west"]        = NbtValue::makeString((ctx.connectMask & BlockModelContext::CONNECT_WEST)  != 0u ? sideVal : "none");
        outProperties["up"]          = NbtValue::makeString(ctx.wallUp ? "true" : "false");
        outProperties["waterlogged"] = NbtValue::makeString("false");
        return;
    }

    switch (def.stateKind) {
        case BlockStateKind::None:
            break;
        case BlockStateKind::Axis:
            outProperties["axis"] = NbtValue::makeString(BlockRegistry::axisName(def.state.axis));
            if (def.shape == BlockShape::Chain) {
                outProperties["waterlogged"] = NbtValue::makeString("false");
            }
            break;
        case BlockStateKind::Torch:
            if (def.state.wallMounted) {
                outProperties["facing"] = NbtValue::makeString(BlockRegistry::facingName(def.state.facing));
            }
            break;
        case BlockStateKind::Slab:
            outProperties["type"]        = NbtValue::makeString(BlockRegistry::slabTypeName(def.state.slabType));
            outProperties["waterlogged"] = NbtValue::makeString("false");
            break;
        case BlockStateKind::Stairs: {
            const StairShape shape = optNeighbors
                                         ? BlockModel::computeContext(def, *optNeighbors, registry).stairShape
                                         : def.state.stairShape;
            outProperties["facing"]      = NbtValue::makeString(BlockRegistry::facingName(def.state.facing));
            outProperties["half"]        = NbtValue::makeString(BlockRegistry::halfName(def.state.half));
            outProperties["shape"]       = NbtValue::makeString(stairShapeMcName(shape));
            outProperties["waterlogged"] = NbtValue::makeString("false");
            break;
        }
        case BlockStateKind::FenceGate: {
            bool inWall = false;
            if (optNeighbors) {
                const bool facesNS = (def.state.facing == HorizontalFacing::North ||
                                      def.state.facing == HorizontalFacing::South);
                if (facesNS) {
                    inWall = (registry.get(optNeighbors->east).shape == BlockShape::Wall) ||
                             (registry.get(optNeighbors->west).shape == BlockShape::Wall);
                } else {
                    inWall = (registry.get(optNeighbors->north).shape == BlockShape::Wall) ||
                             (registry.get(optNeighbors->south).shape == BlockShape::Wall);
                }
            }
            outProperties["facing"]  = NbtValue::makeString(BlockRegistry::facingName(def.state.facing));
            outProperties["in_wall"] = NbtValue::makeString(inWall ? "true" : "false");
            outProperties["open"]    = NbtValue::makeString(def.state.open ? "true" : "false");
            outProperties["powered"] = NbtValue::makeString("false");
            break;
        }
        case BlockStateKind::Trapdoor:
            outProperties["facing"]      = NbtValue::makeString(BlockRegistry::facingName(def.state.facing));
            outProperties["half"]        = NbtValue::makeString(BlockRegistry::halfName(def.state.half));
            outProperties["open"]        = NbtValue::makeString(def.state.open ? "true" : "false");
            outProperties["powered"]     = NbtValue::makeString("false");
            outProperties["waterlogged"] = NbtValue::makeString("false");
            break;
        case BlockStateKind::Lantern:
            outProperties["hanging"]     = NbtValue::makeString(def.state.hanging ? "true" : "false");
            outProperties["waterlogged"] = NbtValue::makeString("false");
            break;
        case BlockStateKind::Ladder:
            outProperties["facing"]      = NbtValue::makeString(BlockRegistry::facingName(def.state.facing));
            outProperties["waterlogged"] = NbtValue::makeString("false");
            break;
    }
}

std::string MinecraftAnvilCodec::formatMinecraftBlockStateString(std::string_view   mcName,
                                                                 const NbtCompound& properties) {
    if (properties.empty()) return std::string(mcName);

    std::string out(mcName);
    out.push_back('[');
    bool first = true;
    for (const auto& [k, v] : properties) {
        if (!first) out.push_back(',');
        first = false;
        out.append(k);
        out.push_back('=');
        if (const auto* s = v.asString()) {
            out.append(*s);
        }
    }
    out.push_back(']');
    return out;
}

std::string MinecraftAnvilCodec::toMinecraftBlockStateString(BlockId                    id,
                                                             const BlockRegistry&       registry,
                                                             const BlockModelNeighbors* optNeighbors) {
    std::string mcName;
    NbtCompound props;
    toMinecraftBlockState(id, registry, mcName, props, optNeighbors);
    return formatMinecraftBlockStateString(mcName, props);
}

namespace {

BlockId applyMcPropertiesToBase(BlockId              baseId,
                                std::string_view     mcName,
                                const NbtValue*      properties,
                                const BlockRegistry& registry) {
    const BlockDef& def = registry.get(registry.baseState(baseId));
    if (def.stateKind == BlockStateKind::None) {
        return baseId;
    }

    BlockStateProps props = def.state;
    if (def.stateKind == BlockStateKind::Axis && properties) {
        const std::string ax = properties->getString("axis", "y");
        if (ax == "x") props.axis = BlockAxis::X;
        else if (ax == "z") props.axis = BlockAxis::Z;
        else props.axis = BlockAxis::Y;
        return registry.findStateVariant(def.baseStateId, props);
    }

    if (def.stateKind == BlockStateKind::Torch) {
        const bool isWall = (mcName == "minecraft:wall_torch" ||
                             mcName == "minecraft:soul_wall_torch" ||
                             mcName == "minecraft:redstone_wall_torch");
        props.wallMounted = isWall;
        if (isWall && properties) {
            const std::string f = properties->getString("facing", "north");
            if (f == "east") props.facing = HorizontalFacing::East;
            else if (f == "south") props.facing = HorizontalFacing::South;
            else if (f == "west") props.facing = HorizontalFacing::West;
            else props.facing = HorizontalFacing::North;
        }
        return registry.findStateVariant(def.baseStateId, props);
    }

    if (def.stateKind == BlockStateKind::Slab && properties) {
        const std::string t = properties->getString("type", "bottom");
        if (t == "top") props.slabType = SlabType::Top;
        else if (t == "double") props.slabType = SlabType::Double;
        else props.slabType = SlabType::Bottom;
        return registry.findStateVariant(def.baseStateId, props);
    }

    auto parseFacing = [](const std::string& f) noexcept -> HorizontalFacing {
        if (f == "east")  return HorizontalFacing::East;
        if (f == "south") return HorizontalFacing::South;
        if (f == "west")  return HorizontalFacing::West;
        return HorizontalFacing::North;
    };

    if (def.stateKind == BlockStateKind::Stairs && properties) {
        props.facing = parseFacing(properties->getString("facing", "north"));
        props.half   = (properties->getString("half", "bottom") == "top") ? BlockHalf::Top : BlockHalf::Bottom;
        return registry.findStateVariant(def.baseStateId, props);
    }

    if (def.stateKind == BlockStateKind::FenceGate && properties) {
        props.facing = parseFacing(properties->getString("facing", "north"));
        props.open   = (properties->getString("open", "false") == "true");
        return registry.findStateVariant(def.baseStateId, props);
    }

    if (def.stateKind == BlockStateKind::Trapdoor && properties) {
        props.facing = parseFacing(properties->getString("facing", "north"));
        props.half   = (properties->getString("half", "bottom") == "top") ? BlockHalf::Top : BlockHalf::Bottom;
        props.open   = (properties->getString("open", "false") == "true");
        return registry.findStateVariant(def.baseStateId, props);
    }

    if (def.stateKind == BlockStateKind::Lantern && properties) {
        props.hanging = (properties->getString("hanging", "false") == "true");
        return registry.findStateVariant(def.baseStateId, props);
    }

    if (def.stateKind == BlockStateKind::Ladder && properties) {
        props.facing = parseFacing(properties->getString("facing", "north"));
        return registry.findStateVariant(def.baseStateId, props);
    }

    return baseId;
}

} // namespace

BlockId MinecraftAnvilCodec::mapMinecraftBlockState(std::string_view     mcName,
                                                    const NbtValue*      properties,
                                                    const BlockRegistry& registry,
                                                    bool*                outMapped) {
    auto ok = [&](BlockId id) -> BlockId {
        if (outMapped) *outMapped = true;
        return applyMcPropertiesToBase(id, mcName, properties, registry);
    };

    // 1. Air variants & invisible technical blocks
    if (mcName == "minecraft:air" || mcName == "minecraft:cave_air" ||
        mcName == "minecraft:void_air" || mcName == "minecraft:barrier" ||
        mcName == "minecraft:light" || mcName == "minecraft:structure_void") {
        return ok(Block::Air);
    }

    // 2. Property-aware blocks (snowy grass_block, lit redstone_lamp)
    if (mcName == "minecraft:grass_block") {
        if (properties && properties->getString("snowy", "false") == "true") {
            return ok(Block::SnowGrass);
        }
        return ok(Block::Grass);
    }
    if (mcName == "minecraft:redstone_lamp" && properties && properties->getString("lit", "false") == "true") {
        if (auto lit = registry.findByNamespace("engine:redstone_lamp_lit")) {
            return ok(*lit);
        }
    }

    // 3. Underwater flora/columns -> Water (prevents underwater air pockets in MC oceans/rivers!)
    if (mcName == "minecraft:seagrass" || mcName == "minecraft:tall_seagrass" ||
        mcName == "minecraft:kelp" || mcName == "minecraft:kelp_plant" ||
        mcName == "minecraft:bubble_column") {
        return ok(Block::Water);
    }

    // 4. Direct canonical hit in engine BlockRegistry (450+ blocks + registered MC aliases)
    if (auto found = registry.findByNamespace(mcName)) {
        return ok(*found);
    }

    // 4b. Prefix-stripped canonical aliases (waxed_* copper & infested_* stone)
    if (mcName.starts_with("minecraft:waxed_")) {
        std::string unwaxed = "minecraft:";
        unwaxed.append(mcName.substr(16));
        if (auto found = registry.findByNamespace(unwaxed)) {
            return ok(*found);
        }
    } else if (mcName.starts_with("minecraft:infested_")) {
        std::string clean = "minecraft:";
        clean.append(mcName.substr(19));
        if (auto found = registry.findByNamespace(clean)) {
            return ok(*found);
        }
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
        mcName == "minecraft:redstone_wall_torch") {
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

    // Phase B0: Map any Minecraft *_stairs / *_slab to stateful Stairs / Slab families preserving facing/half/type!
    if (endsWith(mcName, "_stairs")) {
        if (containsSubstr(mcName, "spruce") || containsSubstr(mcName, "dark_oak") ||
            containsSubstr(mcName, "mangrove") || containsSubstr(mcName, "jungle")) {
            return ok(Block::SpruceStairs);
        }
        if (containsSubstr(mcName, "oak") || containsSubstr(mcName, "birch") ||
            containsSubstr(mcName, "acacia") || containsSubstr(mcName, "cherry") ||
            containsSubstr(mcName, "bamboo")) {
            return ok(Block::OakStairs);
        }
        if (containsSubstr(mcName, "cobble")) {
            return ok(Block::CobblestoneStairs);
        }
        return ok(Block::StoneBrickStairs);
    }
    if (endsWith(mcName, "_slab")) {
        if (containsSubstr(mcName, "spruce") || containsSubstr(mcName, "dark_oak") ||
            containsSubstr(mcName, "mangrove") || containsSubstr(mcName, "jungle")) {
            return ok(Block::SpruceSlab);
        }
        if (containsSubstr(mcName, "oak") || containsSubstr(mcName, "birch") ||
            containsSubstr(mcName, "acacia") || containsSubstr(mcName, "cherry") ||
            containsSubstr(mcName, "bamboo")) {
            return ok(Block::OakSlab);
        }
        if (containsSubstr(mcName, "cobble")) {
            return ok(Block::CobblestoneSlab);
        }
        return ok(Block::StoneBrickSlab);
    }

    // Phase B1: Connected Fences, Walls, Panes, Interactive FenceGates/Trapdoors & Carpets
    if (endsWith(mcName, "_fence_gate")) {
        if (containsSubstr(mcName, "spruce") || containsSubstr(mcName, "dark_oak") ||
            containsSubstr(mcName, "mangrove") || containsSubstr(mcName, "crimson")) {
            return ok(Block::SpruceFenceGate);
        }
        return ok(Block::OakFenceGate);
    }
    if (endsWith(mcName, "_fence")) {
        if (containsSubstr(mcName, "spruce") || containsSubstr(mcName, "dark_oak") ||
            containsSubstr(mcName, "mangrove") || containsSubstr(mcName, "nether") ||
            containsSubstr(mcName, "crimson")) {
            return ok(Block::SpruceFence);
        }
        return ok(Block::OakFence);
    }
    if (endsWith(mcName, "_wall")) {
        if (containsSubstr(mcName, "cobble") || containsSubstr(mcName, "andesite") ||
            containsSubstr(mcName, "diorite") || containsSubstr(mcName, "granite")) {
            return ok(Block::CobblestoneWall);
        }
        return ok(Block::StoneBrickWall);
    }
    if (endsWith(mcName, "_trapdoor")) {
        if (containsSubstr(mcName, "spruce") || containsSubstr(mcName, "dark_oak") ||
            containsSubstr(mcName, "mangrove") || containsSubstr(mcName, "iron")) {
            return ok(Block::SpruceTrapdoor);
        }
        return ok(Block::OakTrapdoor);
    }
    if (endsWith(mcName, "_glass_pane")) {
        return ok(Block::GlassPane);
    }
    if (endsWith(mcName, "_carpet")) {
        if (containsSubstr(mcName, "red") || containsSubstr(mcName, "orange") ||
            containsSubstr(mcName, "pink") || containsSubstr(mcName, "magenta") ||
            containsSubstr(mcName, "brown")) {
            return ok(Block::RedCarpet);
        }
        return ok(Block::WhiteCarpet);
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

namespace {

inline void writeBE32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

std::vector<int64_t> packMc116LongArray(const uint32_t* values, size_t count, int bitsPerEntry) {
    const int      entriesPerLong = 64 / bitsPerEntry;
    const size_t   longCount      = (count + static_cast<size_t>(entriesPerLong) - 1u) /
                                    static_cast<size_t>(entriesPerLong);
    const uint64_t mask           = (1ULL << bitsPerEntry) - 1ULL;

    std::vector<int64_t> out(longCount, 0);
    for (size_t i = 0; i < count; ++i) {
        const size_t longIdx = i / static_cast<size_t>(entriesPerLong);
        const int    shift   = static_cast<int>(i % static_cast<size_t>(entriesPerLong)) * bitsPerEntry;
        const uint64_t bits  = (static_cast<uint64_t>(values[i]) & mask) << shift;
        out[longIdx] = static_cast<int64_t>(static_cast<uint64_t>(out[longIdx]) | bits);
    }
    return out;
}

NbtValue makeMcBlockStateNbt(BlockId                    id,
                             const BlockRegistry&       registry,
                             const BlockModelNeighbors* optNeighbors = nullptr) {
    NbtCompound state;
    std::string mcName;
    NbtCompound props;

    // MC 1.20.1 (DataVersion 3465) canonical blockstate names & full B3 neighbor-aware properties
    MinecraftAnvilCodec::toMinecraftBlockState(id, registry, mcName, props, optNeighbors);
    state["Name"] = NbtValue::makeString(std::move(mcName));
    if (!props.empty()) {
        state["Properties"] = NbtValue::makeCompound(std::move(props));
    }
    return NbtValue::makeCompound(std::move(state));
}

class CachedExportWorldSampler {
public:
    CachedExportWorldSampler(const MinecraftAnvilCodec::ChunkLookupFn& readChunk,
                             bool                                      fallbackMissingColumnLayer)
        : m_readChunk(readChunk), m_fallbackMissingLayer(fallbackMissingColumnLayer) {}

    void bindColumn(int32_t                                      cx,
                    int32_t                                      cz,
                    const std::array<const ChunkVoxelData*, 12>& layers) noexcept {
        m_colCx  = cx;
        m_colCz  = cz;
        m_layers = layers;
    }

    BlockId sample(int wx, int wy, int wz) const {
        const int cx = floorDiv(wx, CHUNK_SIZE);
        const int cy = floorDiv(wy, CHUNK_SIZE);
        const int cz = floorDiv(wz, CHUNK_SIZE);
        if (cy < MinecraftAnvilCodec::ENGINE_MIN_CY || cy > MinecraftAnvilCodec::ENGINE_MAX_CY) {
            return Block::Air;
        }
        const int lx = floorMod(wx, CHUNK_SIZE);
        const int ly = floorMod(wy, CHUNK_SIZE);
        const int lz = floorMod(wz, CHUNK_SIZE);

        if (cx == m_colCx && cz == m_colCz) {
            const ChunkVoxelData* ch = m_layers[static_cast<size_t>(cy - MinecraftAnvilCodec::ENGINE_MIN_CY)];
            if (ch) {
                return ch->get(lx, ly, lz);
            }
            if (!m_fallbackMissingLayer) {
                return Block::Air;
            }
        }

        const ChunkCoord key{ cx, cy, cz };
        auto it = m_neighborCache.find(key);
        if (it == m_neighborCache.end()) {
            if (m_neighborCache.size() >= 64u) {
                m_neighborCache.clear();
            }
            auto ch = std::make_unique<ChunkVoxelData>();
            if (!m_readChunk || !m_readChunk(key, *ch) || ch->nonAirCount == 0) {
                ch.reset();
            }
            it = m_neighborCache.emplace(key, std::move(ch)).first;
        }
        return it->second ? it->second->get(lx, ly, lz) : Block::Air;
    }

    BlockModelNeighbors sampleNeighbors(int wx, int wy, int wz) const {
        BlockModelNeighbors nb{};
        nb.north = sample(wx, wy, wz - 1);
        nb.east  = sample(wx + 1, wy, wz);
        nb.south = sample(wx, wy, wz + 1);
        nb.west  = sample(wx - 1, wy, wz);
        nb.up    = sample(wx, wy + 1, wz);
        nb.down  = sample(wx, wy - 1, wz);
        return nb;
    }

private:
    const MinecraftAnvilCodec::ChunkLookupFn&                                               m_readChunk;
    bool                                                                                    m_fallbackMissingLayer = false;
    int32_t                                                                                 m_colCx                = 0;
    int32_t                                                                                 m_colCz                = 0;
    std::array<const ChunkVoxelData*, 12>                                                   m_layers{};
    mutable std::unordered_map<ChunkCoord, std::unique_ptr<ChunkVoxelData>, ChunkCoordHash> m_neighborCache;
};

bool isAirBlockName(std::string_view name) noexcept {
    return name == "minecraft:air" || name == "minecraft:cave_air" || name == "minecraft:void_air";
}

bool isNonMotionBlockingName(std::string_view name) noexcept {
    if (isAirBlockName(name)) return true;
    return name == "minecraft:grass" || name == "minecraft:short_grass" ||
           name == "minecraft:tall_grass" || name == "minecraft:fern" ||
           name == "minecraft:poppy" || name == "minecraft:dandelion" ||
           name == "minecraft:blue_orchid" || name == "minecraft:oxeye_daisy" ||
           name == "minecraft:sugar_cane" || name == "minecraft:torch" ||
           name == "minecraft:wall_torch" || name == "minecraft:soul_torch" ||
           name == "minecraft:soul_wall_torch" || name == "minecraft:ladder";
}

NbtValue makeDefaultPlainsBiomesNbt() {
    NbtCompound biomes;
    std::vector<NbtValue> pal;
    pal.push_back(NbtValue::makeString("minecraft:plains"));
    biomes["palette"] = NbtValue::makeList(NbtTagType::String, std::move(pal));
    return NbtValue::makeCompound(std::move(biomes));
}

NbtValue buildStandaloneSectionNbt(int                             mcX,
                                   int                             secY,
                                   int                             mcZ,
                                   const ChunkVoxelData*           chunk32,
                                   int                             sx,
                                   int                             sy,
                                   int                             sz,
                                   const BlockRegistry&            registry,
                                   const CachedExportWorldSampler* worldSampler,
                                   uint64_t&                       outNonAirCount) {
    NbtCompound sec;
    sec["Y"]      = NbtValue::makeByte(static_cast<int8_t>(secY));
    sec["biomes"] = makeDefaultPlainsBiomesNbt();

    NbtCompound blockStates;
    if (!chunk32 || chunk32->nonAirCount == 0) {
        std::vector<NbtValue> pal;
        pal.push_back(makeMcBlockStateNbt(Block::Air, registry));
        blockStates["palette"] = NbtValue::makeList(NbtTagType::Compound, std::move(pal));
        sec["block_states"]    = NbtValue::makeCompound(std::move(blockStates));
        return NbtValue::makeCompound(std::move(sec));
    }

    const int baseX      = sx * 16;
    const int baseY      = sy * 16;
    const int baseZ      = sz * 16;
    const int secWorldX  = mcX * 16;
    const int secWorldY  = secY * 16;
    const int secWorldZ  = mcZ * 16;

    std::vector<uint32_t>                    staticIdToPal(std::max<size_t>(registry.count(), 256u), UINT32_MAX);
    std::unordered_map<std::string, uint32_t> dynamicKeyToPal;
    std::vector<NbtValue>                    palNbt;
    palNbt.reserve(16);
    std::array<uint32_t, 4096> indices{};

    for (int ly = 0; ly < 16; ++ly) {
        for (int lz = 0; lz < 16; ++lz) {
            for (int lx = 0; lx < 16; ++lx) {
                const BlockId bid = chunk32->get(baseX + lx, baseY + ly, baseZ + lz);
                if (bid != Block::Air) outNonAirCount++;

                uint32_t pIdx = UINT32_MAX;
                if (worldSampler && MinecraftAnvilCodec::needsDynamicExportNeighbors(bid, registry)) {
                    const BlockModelNeighbors nb = worldSampler->sampleNeighbors(
                        secWorldX + lx, secWorldY + ly, secWorldZ + lz);
                    std::string mcName;
                    NbtCompound props;
                    MinecraftAnvilCodec::toMinecraftBlockState(bid, registry, mcName, props, &nb);
                    const std::string key = MinecraftAnvilCodec::formatMinecraftBlockStateString(mcName, props);
                    auto it = dynamicKeyToPal.find(key);
                    if (it != dynamicKeyToPal.end()) {
                        pIdx = it->second;
                    } else {
                        pIdx = static_cast<uint32_t>(palNbt.size());
                        dynamicKeyToPal.emplace(key, pIdx);
                        NbtCompound entry;
                        entry["Name"] = NbtValue::makeString(std::move(mcName));
                        if (!props.empty()) {
                            entry["Properties"] = NbtValue::makeCompound(std::move(props));
                        }
                        palNbt.push_back(NbtValue::makeCompound(std::move(entry)));
                    }
                } else {
                    pIdx = (bid < staticIdToPal.size()) ? staticIdToPal[bid] : UINT32_MAX;
                    if (pIdx == UINT32_MAX) {
                        pIdx = static_cast<uint32_t>(palNbt.size());
                        palNbt.push_back(makeMcBlockStateNbt(bid, registry));
                        if (bid < staticIdToPal.size()) staticIdToPal[bid] = pIdx;
                    }
                }

                const size_t mcIdx = static_cast<size_t>((ly << 8) | (lz << 4) | lx);
                indices[mcIdx] = pIdx;
            }
        }
    }

    blockStates["palette"] = NbtValue::makeList(NbtTagType::Compound, std::move(palNbt));

    if (blockStates["palette"].asList()->elements.size() > 1u) {
        const size_t palSz = blockStates["palette"].asList()->elements.size();
        int bits = 4;
        while ((1ULL << bits) < palSz && bits < 16) bits++;
        blockStates["data"] = NbtValue::makeLongArray(packMc116LongArray(indices.data(), 4096u, bits));
    }

    sec["block_states"] = NbtValue::makeCompound(std::move(blockStates));
    return NbtValue::makeCompound(std::move(sec));
}

// Voxel-level diff patcher: preserves every original MC blockstate verbatim (stairs orientation,
// beds, chests, rails, unmapped blocks) wherever engine BlockId matches the original mapped BlockId,
// while newly edited voxels receive full B3 neighbor-aware MC 1.20.1 Properties!
void patchMcSectionNbt(NbtValue&                       sectionTag,
                       int                             mcX,
                       int                             secY,
                       int                             mcZ,
                       const ChunkVoxelData&           chunk32,
                       int                             sx,
                       int                             sy,
                       int                             sz,
                       const BlockRegistry&            registry,
                       const CachedExportWorldSampler* worldSampler,
                       uint64_t&                       outChangedVoxels) {
    NbtCompound* secComp = sectionTag.asCompound();
    if (!secComp) return;

    // Decode original section palette & voxel indices (if present)
    std::vector<NbtValue>      origPalette;
    std::vector<BlockId>       origMappedId;
    std::array<uint32_t, 4096> origIndices{};
    bool                       hasOriginal = false;

    if (const NbtValue* bs = sectionTag.find("block_states")) {
        if (const NbtValue* palTag = bs->find("palette")) {
            if (const NbtList* palList = palTag->asList(); palList && !palList->elements.empty()) {
                origPalette = palList->elements;
                origMappedId.resize(origPalette.size(), Block::Air);
                for (size_t p = 0; p < origPalette.size(); ++p) {
                    const std::string name = origPalette[p].getString("Name", "minecraft:air");
                    origMappedId[p] = MinecraftAnvilCodec::mapMinecraftBlockState(
                        name, origPalette[p].find("Properties"), registry, nullptr);
                }

                if (origPalette.size() == 1u) {
                    origIndices.fill(0u);
                    hasOriginal = true;
                } else if (const NbtValue* dataTag = bs->find("data"); dataTag && dataTag->isLongArray()) {
                    const auto* longs = dataTag->asLongArray();
                    if (longs && !longs->empty()) {
                        int bits = 4;
                        while ((1ULL << bits) < origPalette.size() && bits < 16) bits++;
                        const int      perLong = 64 / bits;
                        const uint64_t mask    = (1ULL << bits) - 1ULL;
                        for (int i = 0; i < 4096; ++i) {
                            const size_t lIdx = static_cast<size_t>(i / perLong);
                            if (lIdx >= longs->size()) break;
                            const int shift = (i % perLong) * bits;
                            const uint32_t pIdx = static_cast<uint32_t>(
                                (static_cast<uint64_t>((*longs)[lIdx]) >> shift) & mask);
                            origIndices[static_cast<size_t>(i)] = (pIdx < origPalette.size()) ? pIdx : 0u;
                        }
                        hasOriginal = true;
                    }
                }
            }
        }
    }

    const int baseX     = sx * 16;
    const int baseY     = sy * 16;
    const int baseZ     = sz * 16;
    const int secWorldX = mcX * 16;
    const int secWorldY = secY * 16;
    const int secWorldZ = mcZ * 16;

    std::vector<NbtValue>                    newPalette;
    std::vector<uint32_t>                    origToNew(origPalette.size(), UINT32_MAX);
    std::vector<uint32_t>                    engineToNew(std::max<size_t>(registry.count(), 256u), UINT32_MAX);
    std::unordered_map<std::string, uint32_t> dynamicKeyToNew;
    std::array<uint32_t, 4096>               newIndices{};

    for (int ly = 0; ly < 16; ++ly) {
        for (int lz = 0; lz < 16; ++lz) {
            for (int lx = 0; lx < 16; ++lx) {
                const size_t  mcIdx  = static_cast<size_t>((ly << 8) | (lz << 4) | lx);
                const BlockId newBid = chunk32.get(baseX + lx, baseY + ly, baseZ + lz);

                if (hasOriginal) {
                    const uint32_t oIdx = origIndices[mcIdx];
                    if (newBid == origMappedId[oIdx]) {
                        uint32_t dstIdx = origToNew[oIdx];
                        if (dstIdx == UINT32_MAX) {
                            dstIdx = static_cast<uint32_t>(newPalette.size());
                            newPalette.push_back(origPalette[oIdx]);
                            origToNew[oIdx] = dstIdx;
                        }
                        newIndices[mcIdx] = dstIdx;
                        continue;
                    }
                }

                outChangedVoxels++;
                uint32_t dstIdx = UINT32_MAX;
                if (worldSampler && MinecraftAnvilCodec::needsDynamicExportNeighbors(newBid, registry)) {
                    const BlockModelNeighbors nb = worldSampler->sampleNeighbors(
                        secWorldX + lx, secWorldY + ly, secWorldZ + lz);
                    std::string mcName;
                    NbtCompound props;
                    MinecraftAnvilCodec::toMinecraftBlockState(newBid, registry, mcName, props, &nb);
                    const std::string key = MinecraftAnvilCodec::formatMinecraftBlockStateString(mcName, props);
                    auto it = dynamicKeyToNew.find(key);
                    if (it != dynamicKeyToNew.end()) {
                        dstIdx = it->second;
                    } else {
                        dstIdx = static_cast<uint32_t>(newPalette.size());
                        dynamicKeyToNew.emplace(key, dstIdx);
                        NbtCompound entry;
                        entry["Name"] = NbtValue::makeString(std::move(mcName));
                        if (!props.empty()) {
                            entry["Properties"] = NbtValue::makeCompound(std::move(props));
                        }
                        newPalette.push_back(NbtValue::makeCompound(std::move(entry)));
                    }
                } else {
                    dstIdx = (newBid < engineToNew.size()) ? engineToNew[newBid] : UINT32_MAX;
                    if (dstIdx == UINT32_MAX) {
                        dstIdx = static_cast<uint32_t>(newPalette.size());
                        newPalette.push_back(makeMcBlockStateNbt(newBid, registry));
                        if (newBid < engineToNew.size()) engineToNew[newBid] = dstIdx;
                    }
                }
                newIndices[mcIdx] = dstIdx;
            }
        }
    }

    NbtCompound newBlockStates;
    newBlockStates["palette"] = NbtValue::makeList(NbtTagType::Compound, newPalette);
    if (newPalette.size() > 1u) {
        int bits = 4;
        while ((1ULL << bits) < newPalette.size() && bits < 16) bits++;
        newBlockStates["data"] = NbtValue::makeLongArray(packMc116LongArray(newIndices.data(), 4096u, bits));
    }

    (*secComp)["block_states"] = NbtValue::makeCompound(std::move(newBlockStates));
    if (secComp->find("biomes") == secComp->end()) {
        (*secComp)["biomes"] = makeDefaultPlainsBiomesNbt();
    }
}

void recomputeChunkHeightmapsFromSections(NbtCompound& chunkComp) {
    std::array<uint32_t, 256> worldSurface{};
    std::array<uint32_t, 256> motionBlocking{};

    auto secIt = chunkComp.find("sections");
    if (secIt != chunkComp.end() && secIt->second.isList()) {
        for (const NbtValue& sec : secIt->second.asList()->elements) {
            const int secY = static_cast<int>(sec.getByte("Y", -128));
            if (secY < -4 || secY > 19) continue;

            const NbtValue* bs = sec.find("block_states");
            if (!bs) continue;
            const NbtValue* palTag = bs->find("palette");
            if (!palTag || !palTag->isList()) continue;
            const auto& pal = palTag->asList()->elements;
            if (pal.empty()) continue;

            std::vector<uint8_t> isAir(pal.size(), 0);
            std::vector<uint8_t> isBlocking(pal.size(), 1);
            bool anyNonAir = false;
            for (size_t p = 0; p < pal.size(); ++p) {
                const std::string name = pal[p].getString("Name", "minecraft:air");
                isAir[p]      = isAirBlockName(name) ? 1 : 0;
                isBlocking[p] = isNonMotionBlockingName(name) ? 0 : 1;
                if (!isAir[p]) anyNonAir = true;
            }
            if (!anyNonAir) continue;

            const int baseWorldY = secY * 16;
            if (pal.size() == 1u) {
                const uint32_t hVal = static_cast<uint32_t>((baseWorldY + 15) + 65);
                for (size_t col = 0; col < 256; ++col) {
                    if (hVal > worldSurface[col]) worldSurface[col] = hVal;
                    if (isBlocking[0] && hVal > motionBlocking[col]) motionBlocking[col] = hVal;
                }
                continue;
            }

            const NbtValue* dataTag = bs->find("data");
            if (!dataTag || !dataTag->isLongArray()) continue;
            const auto* longs = dataTag->asLongArray();
            if (!longs || longs->empty()) continue;

            int bits = 4;
            while ((1ULL << bits) < pal.size() && bits < 16) bits++;
            const int      perLong = 64 / bits;
            const uint64_t mask    = (1ULL << bits) - 1ULL;

            for (int i = 0; i < 4096; ++i) {
                const size_t lIdx = static_cast<size_t>(i / perLong);
                if (lIdx >= longs->size()) break;
                const int      shift = (i % perLong) * bits;
                const uint32_t pIdx  = static_cast<uint32_t>((static_cast<uint64_t>((*longs)[lIdx]) >> shift) & mask);
                if (pIdx >= pal.size() || isAir[pIdx]) continue;

                const int      lx   = i & 15;
                const int      lz   = (i >> 4) & 15;
                const int      ly   = (i >> 8) & 15;
                const size_t   col  = static_cast<size_t>(lx + lz * 16);
                const uint32_t hVal = static_cast<uint32_t>((baseWorldY + ly) + 65);
                if (hVal > worldSurface[col]) worldSurface[col] = hVal;
                if (isBlocking[pIdx] && hVal > motionBlocking[col]) motionBlocking[col] = hVal;
            }
        }
    }

    NbtCompound heightmaps;
    heightmaps["WORLD_SURFACE"]   = NbtValue::makeLongArray(packMc116LongArray(worldSurface.data(), 256u, 9));
    heightmaps["MOTION_BLOCKING"] = NbtValue::makeLongArray(packMc116LongArray(motionBlocking.data(), 256u, 9));
    chunkComp["Heightmaps"]       = NbtValue::makeCompound(std::move(heightmaps));
}

NbtValue buildStandaloneChunkNbt(int                                          mcX,
                                 int                                          mcZ,
                                 const std::array<const ChunkVoxelData*, 12>& layers,
                                 int                                          sx,
                                 int                                          sz,
                                 const BlockRegistry&                         registry,
                                 const CachedExportWorldSampler*              worldSampler,
                                 uint64_t&                                    outNonAirCount) {
    NbtCompound chunk;
    chunk["DataVersion"]    = NbtValue::makeInt(MinecraftAnvilCodec::MC_1_20_1_DATA_VERSION);
    chunk["xPos"]           = NbtValue::makeInt(mcX);
    chunk["zPos"]           = NbtValue::makeInt(mcZ);
    chunk["yPos"]           = NbtValue::makeInt(-4);
    chunk["Status"]         = NbtValue::makeString("minecraft:full");
    chunk["LastUpdate"]     = NbtValue::makeLong(0);
    chunk["InhabitedTime"]  = NbtValue::makeLong(0);
    chunk["isLightOn"]      = NbtValue::makeByte(0); // Force MC 1.20.1 lighting engine to relight cleanly
    chunk["block_entities"] = NbtValue::makeList(NbtTagType::Compound);
    chunk["block_ticks"]    = NbtValue::makeList(NbtTagType::Compound);
    chunk["fluid_ticks"]    = NbtValue::makeList(NbtTagType::Compound);

    NbtCompound structures;
    structures["starts"]     = NbtValue::makeCompound();
    structures["references"] = NbtValue::makeCompound();
    chunk["structures"]      = NbtValue::makeCompound(std::move(structures));

    std::vector<NbtValue> sections;
    sections.reserve(24);
    for (int secY = -4; secY <= 19; ++secY) {
        const int cy       = floorDiv(secY, 2);
        const int layerIdx = cy - MinecraftAnvilCodec::ENGINE_MIN_CY;
        const int sy       = floorMod(secY, 2);
        const ChunkVoxelData* ch = (layerIdx >= 0 && layerIdx < 12)
            ? layers[static_cast<size_t>(layerIdx)]
            : nullptr;
        sections.push_back(buildStandaloneSectionNbt(mcX, secY, mcZ, ch, sx, sy, sz, registry, worldSampler, outNonAirCount));
    }
    chunk["sections"] = NbtValue::makeList(NbtTagType::Compound, std::move(sections));

    recomputeChunkHeightmapsFromSections(chunk);
    return NbtValue::makeCompound(std::move(chunk));
}

NbtValue buildStandaloneLevelDatNbt(const std::string& levelName, const WorldMetadata& meta) {
    const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    NbtCompound versionTag;
    versionTag["Id"]       = NbtValue::makeInt(MinecraftAnvilCodec::MC_1_20_1_DATA_VERSION);
    versionTag["Name"]     = NbtValue::makeString("1.20.1");
    versionTag["Series"]   = NbtValue::makeString("main");
    versionTag["Snapshot"] = NbtValue::makeByte(0);

    NbtCompound biomeSource;
    biomeSource["type"]   = NbtValue::makeString("minecraft:multi_noise");
    biomeSource["preset"] = NbtValue::makeString("minecraft:overworld");

    NbtCompound generator;
    generator["type"]         = NbtValue::makeString("minecraft:noise");
    generator["settings"]     = NbtValue::makeString("minecraft:overworld");
    generator["biome_source"] = NbtValue::makeCompound(std::move(biomeSource));

    NbtCompound overworld;
    overworld["type"]      = NbtValue::makeString("minecraft:overworld");
    overworld["generator"] = NbtValue::makeCompound(std::move(generator));

    NbtCompound dimensions;
    dimensions["minecraft:overworld"] = NbtValue::makeCompound(std::move(overworld));

    NbtCompound wgs;
    wgs["bonus_chest"]       = NbtValue::makeByte(0);
    wgs["generate_features"] = NbtValue::makeByte(1);
    wgs["seed"]              = NbtValue::makeLong(static_cast<int64_t>(meta.terrainParams.seed));
    wgs["dimensions"]        = NbtValue::makeCompound(std::move(dimensions));

    NbtCompound dataPacks;
    std::vector<NbtValue> enabledPacks;
    enabledPacks.push_back(NbtValue::makeString("vanilla"));
    dataPacks["Enabled"]  = NbtValue::makeList(NbtTagType::String, std::move(enabledPacks));
    dataPacks["Disabled"] = NbtValue::makeList(NbtTagType::String);

    const glm::vec3 sp = meta.hasPlayerTransform ? meta.playerPos : meta.spawnPos;
    const int32_t spawnX = static_cast<int32_t>(std::floor(sp.x));
    const int32_t spawnY = std::clamp(static_cast<int32_t>(std::floor(sp.y)), -60, 310);
    const int32_t spawnZ = static_cast<int32_t>(std::floor(sp.z));

    NbtCompound data;
    data["DataVersion"]      = NbtValue::makeInt(MinecraftAnvilCodec::MC_1_20_1_DATA_VERSION);
    data["Version"]          = NbtValue::makeCompound(std::move(versionTag));
    data["version"]          = NbtValue::makeInt(MinecraftAnvilCodec::MC_ANVIL_VERSION);
    data["LevelName"]        = NbtValue::makeString(levelName);
    data["GameType"]         = NbtValue::makeInt(1); // Creative mode for immediate inspection
    data["allowCommands"]    = NbtValue::makeByte(1);
    data["Difficulty"]       = NbtValue::makeByte(2);
    data["DifficultyLocked"] = NbtValue::makeByte(0);
    data["hardcore"]         = NbtValue::makeByte(0);
    data["initialized"]      = NbtValue::makeByte(1);
    data["Time"]             = NbtValue::makeLong(6000);
    data["DayTime"]          = NbtValue::makeLong(6000);
    data["LastPlayed"]       = NbtValue::makeLong(nowMs);
    data["SpawnX"]           = NbtValue::makeInt(spawnX);
    data["SpawnY"]           = NbtValue::makeInt(spawnY);
    data["SpawnZ"]           = NbtValue::makeInt(spawnZ);
    data["SpawnAngle"]       = NbtValue::makeFloat(0.0f);
    data["raining"]          = NbtValue::makeByte(0);
    data["thundering"]       = NbtValue::makeByte(0);
    data["clearWeatherTime"] = NbtValue::makeInt(0);
    data["rainTime"]         = NbtValue::makeInt(120000);
    data["thunderTime"]      = NbtValue::makeInt(120000);
    data["WorldGenSettings"] = NbtValue::makeCompound(std::move(wgs));
    data["DataPacks"]        = NbtValue::makeCompound(std::move(dataPacks));

    NbtCompound root;
    root["Data"] = NbtValue::makeCompound(std::move(data));
    return NbtValue::makeCompound(std::move(root));
}

struct McaColumnBlob {
    uint8_t              compType  = 2;
    uint32_t             timestamp = 0;
    std::vector<uint8_t> payload; // compressed bytes (empty => column absent)
};

void extractRawMcaColumns(const std::vector<uint8_t>& raw, std::array<McaColumnBlob, 1024>& outCols) {
    for (auto& c : outCols) c = {};
    if (raw.size() < MCA_HEADER_BYTES) return;

    for (size_t i = 0; i < 1024u; ++i) {
        const uint32_t loc = readBE32(raw.data() + i * 4u);
        const uint32_t ts  = readBE32(raw.data() + 4096u + i * 4u);
        const uint32_t sectorOffset = loc >> 8;
        const uint32_t sectorCount  = loc & 0xFFu;
        if (sectorOffset < 2u || sectorCount == 0u) continue;

        const size_t byteOff = static_cast<size_t>(sectorOffset) * MCA_SECTOR_BYTES;
        if (byteOff + 5u > raw.size()) continue;
        const uint32_t length = readBE32(raw.data() + byteOff);
        if (length < 2u || byteOff + 4u + static_cast<size_t>(length) > raw.size()) continue;

        outCols[i].compType  = raw[byteOff + 4u];
        outCols[i].timestamp = ts;
        outCols[i].payload.assign(raw.data() + byteOff + 5u,
                                  raw.data() + byteOff + 4u + static_cast<size_t>(length));
    }
}

bool writeMcaRegionFile(const std::filesystem::path&          mcaPath,
                        const std::array<McaColumnBlob, 1024>& cols) {
    std::error_code ec;
    if (mcaPath.has_parent_path()) {
        std::filesystem::create_directories(mcaPath.parent_path(), ec);
    }

    std::array<uint8_t, MCA_HEADER_BYTES> header{};
    std::vector<uint8_t> body;
    body.reserve(1024u * 1024u);

    uint32_t nextSector = 2u; // Sectors 0 and 1 are the 8192-byte header
    for (size_t i = 0; i < 1024u; ++i) {
        const auto& col = cols[i];
        if (col.payload.empty()) continue;

        const uint32_t lengthField = static_cast<uint32_t>(col.payload.size() + 1u);
        const size_t   totalBytes  = 4u + static_cast<size_t>(lengthField);
        const uint32_t sectorCount = static_cast<uint32_t>((totalBytes + MCA_SECTOR_BYTES - 1u) / MCA_SECTOR_BYTES);
        if (sectorCount == 0u || sectorCount > 255u || nextSector > 0xFFFFFFu) {
            log::warn("writeMcaRegionFile: column %zu exceeds .mca sector limits; skipping", i);
            continue;
        }

        const uint32_t loc = (nextSector << 8) | (sectorCount & 0xFFu);
        writeBE32(header.data() + i * 4u, loc);
        writeBE32(header.data() + 4096u + i * 4u, col.timestamp);

        const size_t start = body.size();
        body.resize(start + static_cast<size_t>(sectorCount) * MCA_SECTOR_BYTES, 0);
        writeBE32(body.data() + start, lengthField);
        body[start + 4u] = col.compType;
        std::memcpy(body.data() + start + 5u, col.payload.data(), col.payload.size());

        nextSector += sectorCount;
    }

    const std::filesystem::path tmpPath = mcaPath.parent_path() / (mcaPath.filename().wstring() + L".tmp");
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            log::error("writeMcaRegionFile: failed to open %s", pathToUtf8(tmpPath).c_str());
            return false;
        }
        out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
        if (!body.empty()) {
            out.write(reinterpret_cast<const char*>(body.data()), static_cast<std::streamsize>(body.size()));
        }
        out.flush();
        if (!out.good()) return false;
    }

    std::filesystem::rename(tmpPath, mcaPath, ec);
    if (ec) {
        std::error_code rmEc;
        std::filesystem::remove(mcaPath, rmEc);
        ec.clear();
        std::filesystem::rename(tmpPath, mcaPath, ec);
        if (ec) {
            log::error("writeMcaRegionFile: failed to rename %s: %s",
                       pathToUtf8(mcaPath).c_str(), ec.message().c_str());
            return false;
        }
    }
    return true;
}

bool pathsReferToSameDirectory(const std::filesystem::path& a, const std::filesystem::path& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec1, ec2;
    const auto ca = std::filesystem::weakly_canonical(a, ec1);
    const auto cb = std::filesystem::weakly_canonical(b, ec2);
    if (!ec1 && !ec2) {
        return ca == cb;
    }
    return a == b;
}

} // namespace

bool MinecraftAnvilCodec::exportStandaloneSave(const std::vector<ChunkCoord>& chunkCoords,
                                               const ChunkLookupFn&           readChunk,
                                               const BlockRegistry&           registry,
                                               const WorldMetadata&           meta,
                                               const std::string&             exportLevelName,
                                               const std::filesystem::path&   dstMcSaveDir,
                                               ImportExportStats&             outStats) {
    using Clock = std::chrono::steady_clock;
    const auto tStart = Clock::now();
    outStats = {};

    if (!meta.sourceArchiveDir.empty() && pathsReferToSameDirectory(meta.sourceArchiveDir, dstMcSaveDir)) {
        log::error("exportStandaloneSave: refusing to overwrite original source archive directory!");
        return false;
    }

    std::error_code ec;
    const std::filesystem::path regionDir = dstMcSaveDir / "region";
    std::filesystem::create_directories(regionDir, ec);
    if (ec) {
        log::error("exportStandaloneSave: failed to create %s: %s",
                   pathToUtf8(regionDir).c_str(), ec.message().c_str());
        return false;
    }

    // Group engine ChunkCoords by region (rx, rz) -> horizontal column (cx, cz) -> vertical cy list
    struct ColKey {
        int32_t cx = 0;
        int32_t cz = 0;
        bool operator==(const ColKey& o) const noexcept { return cx == o.cx && cz == o.cz; }
    };
    struct ColKeyHash {
        size_t operator()(const ColKey& k) const noexcept {
            return (static_cast<size_t>(static_cast<uint32_t>(k.cx)) << 32) ^
                    static_cast<size_t>(static_cast<uint32_t>(k.cz));
        }
    };

    std::unordered_map<RegionKey,
                       std::unordered_map<ColKey, std::vector<int32_t>, ColKeyHash>,
                       RegionKeyHash> regionMap;

    for (const ChunkCoord& c : chunkCoords) {
        if (c.y < ENGINE_MIN_CY || c.y > ENGINE_MAX_CY) continue;
        const RegionKey rKey{ floorDiv(c.x, 16), floorDiv(c.z, 16) };
        const ColKey    cKey{ c.x, c.z };
        regionMap[rKey][cKey].push_back(c.y);
    }

    const uint32_t nowSec = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());

    uint32_t mcColumnsExported = 0;
    uint64_t totalNonAirBlocks = 0;
    CachedExportWorldSampler worldSampler(readChunk, false);

    for (const auto& [rKey, colMap] : regionMap) {
        std::array<McaColumnBlob, 1024> mcaCols{};
        bool anyWrittenInRegion = false;

        for (const auto& [cKey, cyList] : colMap) {
            std::array<std::unique_ptr<ChunkVoxelData>, 12> loadedLayers;
            std::array<const ChunkVoxelData*, 12>           layerPtrs{};
            bool anyLayerNonEmpty = false;

            for (int32_t cy : cyList) {
                const int li = cy - ENGINE_MIN_CY;
                if (li < 0 || li >= 12 || loadedLayers[static_cast<size_t>(li)]) continue;
                auto ch = std::make_unique<ChunkVoxelData>();
                if (readChunk(ChunkCoord{ cKey.cx, cy, cKey.cz }, *ch) && ch->nonAirCount > 0) {
                    layerPtrs[static_cast<size_t>(li)]    = ch.get();
                    loadedLayers[static_cast<size_t>(li)] = std::move(ch);
                    anyLayerNonEmpty                      = true;
                }
            }
            if (!anyLayerNonEmpty) continue;

            worldSampler.bindColumn(cKey.cx, cKey.cz, layerPtrs);
            const int localBaseX = floorMod(cKey.cx, 16) * 2;
            const int localBaseZ = floorMod(cKey.cz, 16) * 2;

            for (int sz = 0; sz < 2; ++sz) {
                for (int sx = 0; sx < 2; ++sx) {
                    const int mcX = cKey.cx * 2 + sx;
                    const int mcZ = cKey.cz * 2 + sz;
                    uint64_t colBlocks = 0;
                    NbtValue chunkNbt = buildStandaloneChunkNbt(mcX, mcZ, layerPtrs, sx, sz, registry, &worldSampler, colBlocks);

                    std::vector<uint8_t> rawNbt;
                    std::vector<uint8_t> compressed;
                    if (!writeNbt(chunkNbt, rawNbt, "") ||
                        !zlibCompress(rawNbt.data(), rawNbt.size(), compressed, 6)) {
                        continue;
                    }

                    const size_t idx = static_cast<size_t>((localBaseX + sx) + (localBaseZ + sz) * 32);
                    mcaCols[idx].compType  = 2;
                    mcaCols[idx].timestamp = nowSec;
                    mcaCols[idx].payload   = std::move(compressed);
                    mcColumnsExported++;
                    totalNonAirBlocks += colBlocks;
                    anyWrittenInRegion = true;
                }
            }
        }

        if (anyWrittenInRegion) {
            const std::filesystem::path mcaPath =
                regionDir / ("r." + std::to_string(rKey.rx) + "." + std::to_string(rKey.rz) + ".mca");
            if (!writeMcaRegionFile(mcaPath, mcaCols)) {
                return false;
            }
        }
    }

    const NbtValue levelDat = buildStandaloneLevelDatNbt(exportLevelName, meta);
    if (!saveNbtFileGzip(dstMcSaveDir / "level.dat", levelDat, "")) {
        log::error("exportStandaloneSave: failed to write level.dat");
        return false;
    }

    outStats.chunksProcessed = mcColumnsExported;
    outStats.blocksMapped    = totalNonAirBlocks;
    outStats.elapsedMs       = std::chrono::duration<float, std::milli>(Clock::now() - tStart).count();

    log::info("Standalone MC 1.20.1 export complete in %.1f ms -> %s (%u MC columns across %zu region(s), %llu blocks)",
              outStats.elapsedMs,
              pathToUtf8(dstMcSaveDir).c_str(),
              mcColumnsExported,
              regionMap.size(),
              static_cast<unsigned long long>(totalNonAirBlocks));
    return true;
}

bool MinecraftAnvilCodec::exportPatchSave(const std::filesystem::path&   srcMcSaveDir,
                                          const std::filesystem::path&   dstMcSaveDir,
                                          const std::vector<ChunkCoord>& editedChunks,
                                          const ChunkLookupFn&           readChunk,
                                          const BlockRegistry&           registry,
                                          const std::string&             exportLevelName,
                                          ImportExportStats&             outStats) {
    using Clock = std::chrono::steady_clock;
    const auto tStart = Clock::now();
    outStats = {};

    if (pathsReferToSameDirectory(srcMcSaveDir, dstMcSaveDir)) {
        log::error("exportPatchSave: refusing to overwrite source MC save directory in place!");
        return false;
    }

    std::error_code ec;
    if (!std::filesystem::is_directory(srcMcSaveDir, ec) ||
        !std::filesystem::is_regular_file(srcMcSaveDir / "level.dat", ec)) {
        log::error("exportPatchSave: invalid source MC save directory: %s",
                   pathToUtf8(srcMcSaveDir).c_str());
        return false;
    }

    // 1. Non-destructive full copy of source MC save -> dstMcSaveDir (skipping session.lock)
    if (std::filesystem::exists(dstMcSaveDir, ec)) {
        std::filesystem::remove_all(dstMcSaveDir, ec);
    }
    std::filesystem::create_directories(dstMcSaveDir, ec);
    for (const auto& entry : std::filesystem::recursive_directory_iterator(srcMcSaveDir, ec)) {
        const auto rel = std::filesystem::relative(entry.path(), srcMcSaveDir, ec);
        if (ec) continue;
        if (rel.filename() == "session.lock") continue;

        const auto dst = dstMcSaveDir / rel;
        if (entry.is_directory(ec)) {
            std::filesystem::create_directories(dst, ec);
        } else if (entry.is_regular_file(ec)) {
            std::filesystem::create_directories(dst.parent_path(), ec);
            std::filesystem::copy_file(entry.path(), dst,
                                       std::filesystem::copy_options::overwrite_existing, ec);
        }
    }

    // 2. Update LevelName & LastPlayed inside copied level.dat while preserving all other fields
    {
        NbtValue levelRoot;
        std::string rootName;
        if (loadNbtFile(dstMcSaveDir / "level.dat", levelRoot, &rootName)) {
            if (NbtValue* dataTag = levelRoot.find("Data"); dataTag && dataTag->isCompound()) {
                auto* dataComp = dataTag->asCompound();
                (*dataComp)["LevelName"]  = NbtValue::makeString(exportLevelName);
                const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                (*dataComp)["LastPlayed"] = NbtValue::makeLong(nowMs);
                saveNbtFileGzip(dstMcSaveDir / "level.dat", levelRoot, rootName);
            }
        }
    }

    // 3. Group edited 32^3 chunks by region (rx, rz) -> (cx, cz) -> set of edited cy layers
    struct ColKey {
        int32_t cx = 0;
        int32_t cz = 0;
        bool operator==(const ColKey& o) const noexcept { return cx == o.cx && cz == o.cz; }
    };
    struct ColKeyHash {
        size_t operator()(const ColKey& k) const noexcept {
            return (static_cast<size_t>(static_cast<uint32_t>(k.cx)) << 32) ^
                    static_cast<size_t>(static_cast<uint32_t>(k.cz));
        }
    };

    std::unordered_map<RegionKey,
                       std::unordered_map<ColKey, std::vector<int32_t>, ColKeyHash>,
                       RegionKeyHash> regionMap;
    for (const ChunkCoord& c : editedChunks) {
        if (c.y < ENGINE_MIN_CY || c.y > ENGINE_MAX_CY) continue;
        regionMap[RegionKey{ floorDiv(c.x, 16), floorDiv(c.z, 16) }][ColKey{ c.x, c.z }].push_back(c.y);
    }

    const uint32_t nowSec = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    const std::filesystem::path regionDir = dstMcSaveDir / "region";

    uint32_t mcColumnsPatched = 0;
    uint64_t voxelsChanged    = 0;
    CachedExportWorldSampler patchSampler(readChunk, true);

    for (const auto& [rKey, colMap] : regionMap) {
        const std::filesystem::path mcaPath =
            regionDir / ("r." + std::to_string(rKey.rx) + "." + std::to_string(rKey.rz) + ".mca");

        std::array<McaColumnBlob, 1024> mcaCols{};
        std::vector<uint8_t> existingRaw;
        if (readFileBytes(mcaPath, existingRaw)) {
            extractRawMcaColumns(existingRaw, mcaCols);
        }

        for (const auto& [cKey, cyList] : colMap) {
            std::array<std::unique_ptr<ChunkVoxelData>, 12> editedLayers;
            std::array<const ChunkVoxelData*, 12>           editedPtrs{};
            for (int32_t cy : cyList) {
                const int li = cy - ENGINE_MIN_CY;
                if (li < 0 || li >= 12 || editedLayers[static_cast<size_t>(li)]) continue;
                auto ch = std::make_unique<ChunkVoxelData>();
                if (readChunk(ChunkCoord{ cKey.cx, cy, cKey.cz }, *ch)) {
                    editedPtrs[static_cast<size_t>(li)]   = ch.get();
                    editedLayers[static_cast<size_t>(li)] = std::move(ch);
                }
            }

            patchSampler.bindColumn(cKey.cx, cKey.cz, editedPtrs);
            const int localBaseX = floorMod(cKey.cx, 16) * 2;
            const int localBaseZ = floorMod(cKey.cz, 16) * 2;

            for (int sz = 0; sz < 2; ++sz) {
                for (int sx = 0; sx < 2; ++sx) {
                    const int    mcX = cKey.cx * 2 + sx;
                    const int    mcZ = cKey.cz * 2 + sz;
                    const size_t idx = static_cast<size_t>((localBaseX + sx) + (localBaseZ + sz) * 32);

                    // Decompress existing MC column NBT if present, else build a new column
                    NbtValue chunkNbt;
                    bool     hadExisting = false;
                    if (!mcaCols[idx].payload.empty()) {
                        std::vector<uint8_t> uncompressed;
                        bool okDecomp = false;
                        if (mcaCols[idx].compType == 1) {
                            okDecomp = gzipDecompress(mcaCols[idx].payload.data(), mcaCols[idx].payload.size(), uncompressed);
                        } else if (mcaCols[idx].compType == 2) {
                            okDecomp = zlibDecompress(mcaCols[idx].payload.data(), mcaCols[idx].payload.size(), uncompressed);
                        } else if (mcaCols[idx].compType == 3) {
                            uncompressed = mcaCols[idx].payload;
                            okDecomp = true;
                        }
                        if (okDecomp && parseNbt(uncompressed.data(), uncompressed.size(), chunkNbt) && chunkNbt.isCompound()) {
                            hadExisting = true;
                        }
                    }

                    if (!hadExisting) {
                        uint64_t newBlocks = 0;
                        chunkNbt = buildStandaloneChunkNbt(mcX, mcZ, editedPtrs, sx, sz, registry, &patchSampler, newBlocks);
                        voxelsChanged += newBlocks;
                    } else {
                        NbtCompound* chunkComp = chunkNbt.asCompound();
                        (*chunkComp)["isLightOn"] = NbtValue::makeByte(0); // Recompute MC lighting around edits

                        NbtValue* sectionsTag = chunkNbt.find("sections");
                        if (!sectionsTag || !sectionsTag->isList()) {
                            (*chunkComp)["sections"] = NbtValue::makeList(NbtTagType::Compound);
                            sectionsTag = chunkNbt.find("sections");
                        }
                        NbtList* secList = sectionsTag->asList();

                        for (int li = 0; li < 12; ++li) {
                            const ChunkVoxelData* ch = editedLayers[static_cast<size_t>(li)].get();
                            if (!ch) continue;
                            const int cy = ENGINE_MIN_CY + li;

                            for (int sy = 0; sy < 2; ++sy) {
                                const int targetSecY = cy * 2 + sy;
                                NbtValue* existingSec = nullptr;
                                for (NbtValue& sec : secList->elements) {
                                    if (static_cast<int>(sec.getByte("Y", -128)) == targetSecY) {
                                        existingSec = &sec;
                                        break;
                                    }
                                }
                                if (existingSec) {
                                    patchMcSectionNbt(*existingSec, mcX, targetSecY, mcZ, *ch, sx, sy, sz, registry, &patchSampler, voxelsChanged);
                                } else {
                                    uint64_t addedBlocks = 0;
                                    secList->elements.push_back(
                                        buildStandaloneSectionNbt(mcX, targetSecY, mcZ, ch, sx, sy, sz, registry, &patchSampler, addedBlocks));
                                    voxelsChanged += addedBlocks;
                                }
                            }
                        }

                        recomputeChunkHeightmapsFromSections(*chunkComp);
                    }

                    std::vector<uint8_t> rawNbt;
                    std::vector<uint8_t> compressed;
                    if (!writeNbt(chunkNbt, rawNbt, "") ||
                        !zlibCompress(rawNbt.data(), rawNbt.size(), compressed, 6)) {
                        continue;
                    }

                    mcaCols[idx].compType  = 2;
                    mcaCols[idx].timestamp = nowSec;
                    mcaCols[idx].payload   = std::move(compressed);
                    mcColumnsPatched++;
                }
            }
        }

        if (!writeMcaRegionFile(mcaPath, mcaCols)) {
            return false;
        }
    }

    outStats.chunksProcessed = mcColumnsPatched;
    outStats.blocksMapped    = voxelsChanged;
    outStats.elapsedMs       = std::chrono::duration<float, std::milli>(Clock::now() - tStart).count();

    log::info("Non-destructive Patch MC 1.20.1 export complete in %.1f ms -> %s (%u MC columns patched, %llu voxel edits applied)",
              outStats.elapsedMs,
              pathToUtf8(dstMcSaveDir).c_str(),
              mcColumnsPatched,
              static_cast<unsigned long long>(voxelsChanged));
    return true;
}

} // namespace voxel
