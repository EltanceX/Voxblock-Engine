#include "io/schematic_codec.h"
#include "core/log.h"
#include "io/mc_anvil_codec.h"
#include "io/nbt.h"
#include "io/world_codec.h"

#include <glm/common.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace voxel {

namespace {

int64_t currentEpochMs() noexcept {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

// Parses "minecraft:grass_block[snowy=true,facing=north]" into base name + synthetic NBT Properties compound
BlockId mapBlockStateString(std::string_view     fullState,
                            const BlockRegistry& registry,
                            bool*                outMapped) {
    const size_t bracketPos = fullState.find('[');
    if (bracketPos == std::string_view::npos) {
        return MinecraftAnvilCodec::mapMinecraftBlockState(fullState, nullptr, registry, outMapped);
    }

    const std::string_view baseName = fullState.substr(0, bracketPos);
    const size_t           endPos   = fullState.rfind(']');
    NbtCompound            propsMap;
    if (endPos != std::string_view::npos && endPos > bracketPos + 1) {
        std::string_view propsStr = fullState.substr(bracketPos + 1, endPos - bracketPos - 1);
        size_t           cursor   = 0;
        while (cursor < propsStr.size()) {
            const size_t           comma = propsStr.find(',', cursor);
            const std::string_view pair  = (comma == std::string_view::npos)
                                               ? propsStr.substr(cursor)
                                               : propsStr.substr(cursor, comma - cursor);
            const size_t eq = pair.find('=');
            if (eq != std::string_view::npos && eq > 0 && eq + 1 < pair.size()) {
                propsMap[std::string(pair.substr(0, eq))] = NbtValue::makeString(std::string(pair.substr(eq + 1)));
            }
            if (comma == std::string_view::npos) break;
            cursor = comma + 1;
        }
    }

    const NbtValue propsVal = NbtValue::makeCompound(std::move(propsMap));
    return MinecraftAnvilCodec::mapMinecraftBlockState(baseName, &propsVal, registry, outMapped);
}

void encodeVarInt(uint32_t value, std::vector<int8_t>& outBytes) {
    while ((value & ~0x7Fu) != 0u) {
        outBytes.push_back(static_cast<int8_t>((value & 0x7Fu) | 0x80u));
        value >>= 7u;
    }
    outBytes.push_back(static_cast<int8_t>(value & 0x7Fu));
}

bool decodeVarInt(const std::vector<int8_t>& bytes, size_t& cursor, uint32_t& outValue) noexcept {
    uint32_t result = 0u;
    int      shift  = 0;
    while (cursor < bytes.size() && shift < 35) {
        const uint8_t b = static_cast<uint8_t>(bytes[cursor++]);
        result |= static_cast<uint32_t>(b & 0x7Fu) << shift;
        if ((b & 0x80u) == 0u) {
            outValue = result;
            return true;
        }
        shift += 7;
    }
    return false;
}

const NbtValue* unwrapSpongeRoot(const NbtValue& root) noexcept {
    if (const NbtValue* inner = root.find("Schematic")) {
        if (inner->isCompound()) return inner;
    }
    return &root;
}

int litematicBitsPerEntry(size_t paletteSize) noexcept {
    int bits = 2;
    while ((1ull << bits) < paletteSize && bits < 16) {
        ++bits;
    }
    return bits;
}

uint32_t unpackLitematicIndex(const std::vector<int64_t>& longs, uint64_t voxelIndex, int bitsPerEntry) noexcept {
    const uint64_t bitOffset = voxelIndex * static_cast<uint64_t>(bitsPerEntry);
    const size_t   longIdx   = static_cast<size_t>(bitOffset / 64ull);
    const uint32_t bitInLong = static_cast<uint32_t>(bitOffset % 64ull);
    const uint64_t mask      = (1ull << bitsPerEntry) - 1ull;

    if (longIdx >= longs.size()) return 0u;
    uint64_t val = static_cast<uint64_t>(longs[longIdx]) >> bitInLong;
    if (bitInLong + static_cast<uint32_t>(bitsPerEntry) > 64u && (longIdx + 1u) < longs.size()) {
        val |= static_cast<uint64_t>(longs[longIdx + 1u]) << (64u - bitInLong);
    }
    return static_cast<uint32_t>(val & mask);
}

void packLitematicIndex(std::vector<int64_t>& longs, uint64_t voxelIndex, int bitsPerEntry, uint32_t palIdx) noexcept {
    const uint64_t bitOffset = voxelIndex * static_cast<uint64_t>(bitsPerEntry);
    const size_t   longIdx   = static_cast<size_t>(bitOffset / 64ull);
    const uint32_t bitInLong = static_cast<uint32_t>(bitOffset % 64ull);
    const uint64_t mask      = (1ull << bitsPerEntry) - 1ull;
    const uint64_t v         = static_cast<uint64_t>(palIdx) & mask;

    if (longIdx >= longs.size()) return;
    uint64_t lo = static_cast<uint64_t>(longs[longIdx]);
    lo &= ~(mask << bitInLong);
    lo |= (v << bitInLong);
    longs[longIdx] = static_cast<int64_t>(lo);

    if (bitInLong + static_cast<uint32_t>(bitsPerEntry) > 64u && (longIdx + 1u) < longs.size()) {
        const uint32_t spillBits = bitInLong + static_cast<uint32_t>(bitsPerEntry) - 64u;
        const uint64_t spillMask = (1ull << spillBits) - 1ull;
        uint64_t       hi        = static_cast<uint64_t>(longs[longIdx + 1u]);
        hi &= ~spillMask;
        hi |= (v >> (64u - bitInLong)) & spillMask;
        longs[longIdx + 1u] = static_cast<int64_t>(hi);
    }
}

BlockModelNeighbors sampleBufferNeighbors(const VoxelBuffer& buffer, int x, int y, int z) noexcept {
    auto at = [&](int nx, int ny, int nz) noexcept -> BlockId {
        const glm::ivec3 p{ nx, ny, nz };
        if (!buffer.inBounds(p) || !buffer.isPresent(p)) return Block::Air;
        return buffer.getVoxel(p);
    };
    BlockModelNeighbors nb{};
    nb.north = at(x, y, z - 1);
    nb.east  = at(x + 1, y, z);
    nb.south = at(x, y, z + 1);
    nb.west  = at(x - 1, y, z);
    nb.up    = at(x, y + 1, z);
    nb.down  = at(x, y - 1, z);
    return nb;
}

} // namespace

// -----------------------------------------------------------------------------
// Sponge Schematic v2 / v3 (.schem)
// -----------------------------------------------------------------------------

bool SchematicCodec::loadSchem(const std::filesystem::path& filePath,
                               const BlockRegistry&         registry,
                               VoxelBuffer&                 outBuffer,
                               BlueprintInfo*               outInfo,
                               SchematicStats*              outStats,
                               std::string*                 outErrorMsg) {
    NbtValue root;
    if (!loadNbtFile(filePath, root)) {
        if (outErrorMsg) *outErrorMsg = "Failed to read/decompress .schem NBT file";
        return false;
    }

    const NbtValue* schem = unwrapSpongeRoot(root);
    if (!schem || !schem->isCompound()) {
        if (outErrorMsg) *outErrorMsg = "Invalid Sponge schematic root compound";
        return false;
    }

    const int32_t version = schem->getInt("Version", 2);
    const int32_t width   = schem->getInt("Width", 0);
    const int32_t height  = schem->getInt("Height", 0);
    const int32_t length  = schem->getInt("Length", 0);
    if (width <= 0 || height <= 0 || length <= 0) {
        if (outErrorMsg) *outErrorMsg = "Invalid .schem dimensions";
        return false;
    }

    const uint64_t vol = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * static_cast<uint64_t>(length);
    if (vol > VoxelBuffer::MAX_VOLUME_VOXELS) {
        if (outErrorMsg) *outErrorMsg = "Schematic exceeds 512,000 voxel buffer limit";
        return false;
    }

    // Sponge v3 nests blocks under `Blocks { Palette, Data }`; v2 places `Palette` and `BlockData` at top level
    const NbtValue* paletteNbt   = nullptr;
    const NbtValue* blockDataNbt = nullptr;
    if (const NbtValue* blocksComp = schem->find("Blocks"); blocksComp && blocksComp->isCompound()) {
        paletteNbt   = blocksComp->find("Palette");
        blockDataNbt = blocksComp->find("Data");
    }
    if (!paletteNbt) paletteNbt = schem->find("Palette");
    if (!blockDataNbt) blockDataNbt = schem->find("BlockData");

    if (!paletteNbt || !paletteNbt->isCompound() || !blockDataNbt || !blockDataNbt->asByteArray()) {
        if (outErrorMsg) *outErrorMsg = "Missing Palette or BlockData in .schem file";
        return false;
    }

    const NbtCompound*         palMap    = paletteNbt->asCompound();
    const std::vector<int8_t>* dataBytes = blockDataNbt->asByteArray();

    int32_t maxPalIdx = 0;
    for (const auto& [name, val] : *palMap) {
        maxPalIdx = std::max<int32_t>(maxPalIdx, static_cast<int32_t>(val.asInt64(0)));
    }
    if (maxPalIdx < 0 || maxPalIdx > 65535) {
        if (outErrorMsg) *outErrorMsg = "Invalid palette index range in .schem";
        return false;
    }

    std::vector<BlockId> palIds(static_cast<size_t>(maxPalIdx) + 1u, Block::Air);
    std::vector<uint8_t> palMapped(static_cast<size_t>(maxPalIdx) + 1u, 1u);
    for (const auto& [stateStr, idxVal] : *palMap) {
        const int32_t idx = static_cast<int32_t>(idxVal.asInt64(-1));
        if (idx < 0 || static_cast<size_t>(idx) >= palIds.size()) continue;
        bool wasMapped = false;
        palIds[static_cast<size_t>(idx)]    = mapBlockStateString(stateStr, registry, &wasMapped);
        palMapped[static_cast<size_t>(idx)] = wasMapped ? 1u : 0u;
    }

    if (!outBuffer.allocate({ width, height, length })) {
        if (outErrorMsg) *outErrorMsg = "Failed to allocate VoxelBuffer for .schem";
        return false;
    }

    SchematicStats stats{};
    stats.formatVersion = version;

    size_t cursor = 0;
    for (int32_t y = 0; y < height; ++y) {
        for (int32_t z = 0; z < length; ++z) {
            for (int32_t x = 0; x < width; ++x) {
                uint32_t palIdx = 0u;
                if (!decodeVarInt(*dataBytes, cursor, palIdx)) {
                    if (outErrorMsg) *outErrorMsg = "Truncated VarInt stream in .schem BlockData";
                    return false;
                }
                if (palIdx >= palIds.size()) continue;
                const BlockId bid = palIds[palIdx];
                if (bid != Block::Air) {
                    outBuffer.setVoxel({ x, y, z }, bid, true);
                    if (palMapped[palIdx]) stats.mappedBlocks++;
                    else stats.unmappedBlocks++;
                } else if (!palMapped[palIdx]) {
                    stats.unmappedBlocks++;
                }
            }
        }
    }

    std::string metaName   = pathToUtf8(filePath.stem());
    std::string metaAuthor = "Minecraft";
    if (const NbtValue* meta = schem->find("Metadata"); meta && meta->isCompound()) {
        const std::string n = meta->getString("Name", "");
        const std::string a = meta->getString("Author", "");
        if (!n.empty()) metaName = n;
        if (!a.empty()) metaAuthor = a;
    }

    if (outStats) *outStats = stats;
    if (outInfo) {
        outInfo->path        = filePath;
        outInfo->name        = std::move(metaName);
        outInfo->author      = std::move(metaAuthor);
        outInfo->size        = outBuffer.size();
        outInfo->nonAirCount = outBuffer.nonAirCount();
        outInfo->format      = BlueprintFormat::SpongeSchem;
    }
    return true;
}

bool SchematicCodec::saveSchem(const std::filesystem::path& filePath,
                               const VoxelBuffer&           buffer,
                               const BlockRegistry&         registry,
                               const std::string&           displayName,
                               const std::string&           author,
                               std::string*                 outErrorMsg) {
    if (buffer.empty()) {
        if (outErrorMsg) *outErrorMsg = "Cannot export empty buffer to .schem";
        return false;
    }

    const glm::ivec3 sz = buffer.size();
    if (sz.x > 32767 || sz.y > 32767 || sz.z > 32767) {
        if (outErrorMsg) *outErrorMsg = "Buffer dimensions exceed Sponge .schem Short limits";
        return false;
    }

    std::unordered_map<std::string, int32_t> nameToPalIdx;
    NbtCompound                              paletteMap;
    auto internMcName = [&](const std::string& mcName) -> uint32_t {
        auto it = nameToPalIdx.find(mcName);
        if (it != nameToPalIdx.end()) return static_cast<uint32_t>(it->second);
        const int32_t idx        = static_cast<int32_t>(nameToPalIdx.size());
        nameToPalIdx[mcName]     = idx;
        paletteMap[mcName]       = NbtValue::makeInt(idx);
        return static_cast<uint32_t>(idx);
    };

    const uint32_t airIdx = internMcName("minecraft:air");

    std::vector<int8_t> blockData;
    blockData.reserve(static_cast<size_t>(sz.x) * static_cast<size_t>(sz.y) * static_cast<size_t>(sz.z));

    for (int y = 0; y < sz.y; ++y) {
        for (int z = 0; z < sz.z; ++z) {
            for (int x = 0; x < sz.x; ++x) {
                uint32_t palIdx = airIdx;
                if (buffer.isPresent({ x, y, z })) {
                    const BlockId bid = buffer.getVoxel({ x, y, z });
                    if (bid != Block::Air) {
                        if (MinecraftAnvilCodec::needsDynamicExportNeighbors(bid, registry)) {
                            const BlockModelNeighbors nb = sampleBufferNeighbors(buffer, x, y, z);
                            palIdx = internMcName(MinecraftAnvilCodec::toMinecraftBlockStateString(bid, registry, &nb));
                        } else {
                            palIdx = internMcName(MinecraftAnvilCodec::toMinecraftBlockStateString(bid, registry));
                        }
                    }
                }
                encodeVarInt(palIdx, blockData);
            }
        }
    }

    NbtCompound meta;
    meta["Name"]   = NbtValue::makeString(displayName.empty() ? "Structure" : displayName);
    meta["Author"] = NbtValue::makeString(author.empty() ? "Player" : author);
    meta["Date"]   = NbtValue::makeLong(currentEpochMs());

    NbtCompound root;
    root["Version"]     = NbtValue::makeInt(2);
    root["DataVersion"] = NbtValue::makeInt(MinecraftAnvilCodec::MC_1_20_1_DATA_VERSION);
    root["Width"]       = NbtValue::makeShort(static_cast<int16_t>(sz.x));
    root["Height"]      = NbtValue::makeShort(static_cast<int16_t>(sz.y));
    root["Length"]      = NbtValue::makeShort(static_cast<int16_t>(sz.z));
    root["Offset"]      = NbtValue::makeIntArray({ 0, 0, 0 });
    root["PaletteMax"]  = NbtValue::makeInt(static_cast<int32_t>(paletteMap.size()));
    root["Palette"]     = NbtValue::makeCompound(std::move(paletteMap));
    root["BlockData"]   = NbtValue::makeByteArray(std::move(blockData));
    root["Metadata"]    = NbtValue::makeCompound(std::move(meta));

    std::error_code ec;
    if (filePath.has_parent_path()) {
        std::filesystem::create_directories(filePath.parent_path(), ec);
    }

    if (!saveNbtFileGzip(filePath, NbtValue::makeCompound(std::move(root)), "Schematic")) {
        if (outErrorMsg) *outErrorMsg = "Failed to write gzipped .schem file";
        return false;
    }

    log::info("Exported Sponge v2 schematic '%s' (%dx%dx%d, %u blocks) -> %s",
              displayName.c_str(), sz.x, sz.y, sz.z, buffer.nonAirCount(), pathToUtf8(filePath).c_str());
    return true;
}

bool SchematicCodec::readSchemMetadata(const std::filesystem::path& filePath, BlueprintInfo& outInfo) {
    NbtValue root;
    if (!loadNbtFile(filePath, root)) return false;
    const NbtValue* schem = unwrapSpongeRoot(root);
    if (!schem || !schem->isCompound()) return false;

    const int32_t w = schem->getInt("Width", 0);
    const int32_t h = schem->getInt("Height", 0);
    const int32_t l = schem->getInt("Length", 0);
    if (w <= 0 || h <= 0 || l <= 0) return false;

    std::string metaName   = pathToUtf8(filePath.stem());
    std::string metaAuthor = "Minecraft";
    if (const NbtValue* meta = schem->find("Metadata"); meta && meta->isCompound()) {
        const std::string n = meta->getString("Name", "");
        const std::string a = meta->getString("Author", "");
        if (!n.empty()) metaName = n;
        if (!a.empty()) metaAuthor = a;
    }

    outInfo.path        = filePath;
    outInfo.name        = std::move(metaName);
    outInfo.author      = std::move(metaAuthor);
    outInfo.size        = { w, h, l };
    outInfo.nonAirCount = 0; // Deferred until full load
    outInfo.format      = BlueprintFormat::SpongeSchem;
    return true;
}

// -----------------------------------------------------------------------------
// Litematica (.litematic)
// -----------------------------------------------------------------------------

bool SchematicCodec::loadLitematic(const std::filesystem::path& filePath,
                                   const BlockRegistry&         registry,
                                   VoxelBuffer&                 outBuffer,
                                   BlueprintInfo*               outInfo,
                                   SchematicStats*              outStats,
                                   std::string*                 outErrorMsg) {
    NbtValue root;
    if (!loadNbtFile(filePath, root)) {
        if (outErrorMsg) *outErrorMsg = "Failed to read/decompress .litematic NBT file";
        return false;
    }
    if (!root.isCompound()) {
        if (outErrorMsg) *outErrorMsg = "Invalid .litematic root compound";
        return false;
    }

    const NbtValue* regionsVal = root.find("Regions");
    if (!regionsVal || !regionsVal->isCompound() || regionsVal->asCompound()->empty()) {
        if (outErrorMsg) *outErrorMsg = "No Regions compound found in .litematic file";
        return false;
    }

    struct ParsedRegion {
        glm::ivec3                   minOrigin{ 0, 0, 0 };
        glm::ivec3                   absSize{ 0, 0, 0 };
        std::vector<BlockId>         palIds;
        std::vector<uint8_t>         palMapped;
        const std::vector<int64_t>*  blockStates = nullptr;
    };

    std::vector<ParsedRegion> parsed;
    glm::ivec3                globalMin{ std::numeric_limits<int>::max() };
    glm::ivec3                globalMax{ std::numeric_limits<int>::lowest() };

    for (const auto& [regName, regVal] : *regionsVal->asCompound()) {
        (void)regName;
        if (!regVal.isCompound()) continue;
        const NbtValue* posVal = regVal.find("Position");
        const NbtValue* szVal  = regVal.find("Size");
        const NbtValue* palVal = regVal.find("BlockStatePalette");
        const NbtValue* stVal  = regVal.find("BlockStates");
        if (!posVal || !szVal || !palVal || !palVal->isList() || !stVal || !stVal->asLongArray()) continue;

        const glm::ivec3 rawPos{ posVal->getInt("x", 0), posVal->getInt("y", 0), posVal->getInt("z", 0) };
        const glm::ivec3 rawSz{ szVal->getInt("x", 0), szVal->getInt("y", 0), szVal->getInt("z", 0) };
        if (rawSz.x == 0 || rawSz.y == 0 || rawSz.z == 0) continue;

        // Litematica negative Size components extend backwards from Position
        ParsedRegion pr{};
        pr.minOrigin = {
            (rawSz.x >= 0) ? rawPos.x : (rawPos.x + rawSz.x + 1),
            (rawSz.y >= 0) ? rawPos.y : (rawPos.y + rawSz.y + 1),
            (rawSz.z >= 0) ? rawPos.z : (rawPos.z + rawSz.z + 1)
        };
        pr.absSize = { std::abs(rawSz.x), std::abs(rawSz.y), std::abs(rawSz.z) };

        const auto& elems = palVal->asList()->elements;
        pr.palIds.reserve(elems.size());
        pr.palMapped.reserve(elems.size());
        for (const NbtValue& entry : elems) {
            const std::string name = entry.getString("Name", "minecraft:air");
            const NbtValue*   props = entry.find("Properties");
            bool              mapped = false;
            pr.palIds.push_back(MinecraftAnvilCodec::mapMinecraftBlockState(name, props, registry, &mapped));
            pr.palMapped.push_back(mapped ? 1u : 0u);
        }
        pr.blockStates = stVal->asLongArray();

        globalMin = glm::min(globalMin, pr.minOrigin);
        globalMax = glm::max(globalMax, pr.minOrigin + pr.absSize - glm::ivec3(1));
        parsed.push_back(std::move(pr));
    }

    if (parsed.empty() || globalMax.x < globalMin.x) {
        if (outErrorMsg) *outErrorMsg = "No valid voxel regions in .litematic file";
        return false;
    }

    const glm::ivec3 totalDims = globalMax - globalMin + glm::ivec3(1);
    const uint64_t   totalVol  = static_cast<uint64_t>(totalDims.x) *
                                 static_cast<uint64_t>(totalDims.y) *
                                 static_cast<uint64_t>(totalDims.z);
    if (totalVol > VoxelBuffer::MAX_VOLUME_VOXELS) {
        if (outErrorMsg) *outErrorMsg = "Litematic enclosing volume exceeds 512,000 voxel limit";
        return false;
    }

    if (!outBuffer.allocate(totalDims)) {
        if (outErrorMsg) *outErrorMsg = "Failed to allocate VoxelBuffer for .litematic";
        return false;
    }

    SchematicStats stats{};
    stats.formatVersion = root.getInt("Version", 6);

    for (const ParsedRegion& pr : parsed) {
        if (pr.palIds.empty() || !pr.blockStates) continue;
        const int bits = litematicBitsPerEntry(pr.palIds.size());
        const glm::ivec3 relOff = pr.minOrigin - globalMin;

        for (int y = 0; y < pr.absSize.y; ++y) {
            for (int z = 0; z < pr.absSize.z; ++z) {
                for (int x = 0; x < pr.absSize.x; ++x) {
                    const uint64_t idx = (static_cast<uint64_t>(y) * static_cast<uint64_t>(pr.absSize.z) +
                                          static_cast<uint64_t>(z)) * static_cast<uint64_t>(pr.absSize.x) +
                                         static_cast<uint64_t>(x);
                    const uint32_t palIdx = unpackLitematicIndex(*pr.blockStates, idx, bits);
                    if (palIdx >= pr.palIds.size()) continue;
                    const BlockId bid = pr.palIds[palIdx];
                    if (bid != Block::Air) {
                        outBuffer.setVoxel(relOff + glm::ivec3(x, y, z), bid, true);
                        if (pr.palMapped[palIdx]) stats.mappedBlocks++;
                        else stats.unmappedBlocks++;
                    } else if (!pr.palMapped[palIdx]) {
                        stats.unmappedBlocks++;
                    }
                }
            }
        }
    }

    std::string metaName   = pathToUtf8(filePath.stem());
    std::string metaAuthor = "Litematica";
    if (const NbtValue* meta = root.find("Metadata"); meta && meta->isCompound()) {
        const std::string n = meta->getString("Name", "");
        const std::string a = meta->getString("Author", "");
        if (!n.empty()) metaName = n;
        if (!a.empty()) metaAuthor = a;
    }

    if (outStats) *outStats = stats;
    if (outInfo) {
        outInfo->path        = filePath;
        outInfo->name        = std::move(metaName);
        outInfo->author      = std::move(metaAuthor);
        outInfo->size        = outBuffer.size();
        outInfo->nonAirCount = outBuffer.nonAirCount();
        outInfo->format      = BlueprintFormat::Litematic;
    }
    return true;
}

bool SchematicCodec::saveLitematic(const std::filesystem::path& filePath,
                                   const VoxelBuffer&           buffer,
                                   const BlockRegistry&         registry,
                                   const std::string&           displayName,
                                   const std::string&           author,
                                   std::string*                 outErrorMsg) {
    if (buffer.empty()) {
        if (outErrorMsg) *outErrorMsg = "Cannot export empty buffer to .litematic";
        return false;
    }

    const glm::ivec3 sz  = buffer.size();
    const uint64_t   vol = static_cast<uint64_t>(sz.x) * static_cast<uint64_t>(sz.y) * static_cast<uint64_t>(sz.z);

    std::unordered_map<std::string, uint32_t> stateKeyToPalIdx;
    std::vector<NbtValue>                     palEntries;
    auto internBlockState = [&](BlockId bid, const BlockModelNeighbors* optNb) -> uint32_t {
        std::string mcName;
        NbtCompound props;
        if (bid == Block::Air) {
            mcName = "minecraft:air";
        } else {
            MinecraftAnvilCodec::toMinecraftBlockState(bid, registry, mcName, props, optNb);
        }
        const std::string key = MinecraftAnvilCodec::formatMinecraftBlockStateString(mcName, props);
        auto it = stateKeyToPalIdx.find(key);
        if (it != stateKeyToPalIdx.end()) return it->second;

        const uint32_t idx    = static_cast<uint32_t>(palEntries.size());
        stateKeyToPalIdx[key] = idx;
        NbtCompound entry;
        entry["Name"] = NbtValue::makeString(std::move(mcName));
        if (!props.empty()) {
            entry["Properties"] = NbtValue::makeCompound(std::move(props));
        }
        palEntries.push_back(NbtValue::makeCompound(std::move(entry)));
        return idx;
    };

    const uint32_t airIdx = internBlockState(Block::Air, nullptr);

    // Pre-pass to discover full neighbor-aware palette so bitsPerEntry is exact
    std::vector<uint32_t> voxelPalIndices(static_cast<size_t>(vol), airIdx);
    uint32_t              totalBlocks = 0u;
    for (int y = 0; y < sz.y; ++y) {
        for (int z = 0; z < sz.z; ++z) {
            for (int x = 0; x < sz.x; ++x) {
                if (!buffer.isPresent({ x, y, z })) continue;
                const BlockId bid = buffer.getVoxel({ x, y, z });
                if (bid == Block::Air) continue;
                const uint64_t idx = (static_cast<uint64_t>(y) * static_cast<uint64_t>(sz.z) +
                                      static_cast<uint64_t>(z)) * static_cast<uint64_t>(sz.x) +
                                     static_cast<uint64_t>(x);
                if (MinecraftAnvilCodec::needsDynamicExportNeighbors(bid, registry)) {
                    const BlockModelNeighbors nb = sampleBufferNeighbors(buffer, x, y, z);
                    voxelPalIndices[static_cast<size_t>(idx)] = internBlockState(bid, &nb);
                } else {
                    voxelPalIndices[static_cast<size_t>(idx)] = internBlockState(bid, nullptr);
                }
                ++totalBlocks;
            }
        }
    }

    const int    bits      = litematicBitsPerEntry(palEntries.size());
    const size_t longCount = static_cast<size_t>((vol * static_cast<uint64_t>(bits) + 63ull) / 64ull);
    std::vector<int64_t> blockStates(longCount, 0);
    for (uint64_t i = 0; i < vol; ++i) {
        packLitematicIndex(blockStates, i, bits, voxelPalIndices[static_cast<size_t>(i)]);
    }

    auto makeVec3Comp = [](int32_t x, int32_t y, int32_t z) -> NbtValue {
        NbtCompound c;
        c["x"] = NbtValue::makeInt(x);
        c["y"] = NbtValue::makeInt(y);
        c["z"] = NbtValue::makeInt(z);
        return NbtValue::makeCompound(std::move(c));
    };

    NbtCompound mainRegion;
    mainRegion["Position"]          = makeVec3Comp(0, 0, 0);
    mainRegion["Size"]              = makeVec3Comp(sz.x, sz.y, sz.z);
    mainRegion["BlockStatePalette"] = NbtValue::makeList(NbtTagType::Compound, std::move(palEntries));
    mainRegion["BlockStates"]       = NbtValue::makeLongArray(std::move(blockStates));
    mainRegion["Entities"]          = NbtValue::makeList(NbtTagType::Compound);
    mainRegion["TileEntities"]      = NbtValue::makeList(NbtTagType::Compound);
    mainRegion["PendingBlockTicks"] = NbtValue::makeList(NbtTagType::Compound);
    mainRegion["PendingFluidTicks"] = NbtValue::makeList(NbtTagType::Compound);

    NbtCompound regions;
    const std::string regTitle = displayName.empty() ? "Main" : displayName;
    regions[regTitle]          = NbtValue::makeCompound(std::move(mainRegion));

    const int64_t nowMs = currentEpochMs();
    NbtCompound   meta;
    meta["Name"]          = NbtValue::makeString(regTitle);
    meta["Author"]        = NbtValue::makeString(author.empty() ? "Player" : author);
    meta["Description"]   = NbtValue::makeString("Exported from Voxblock Engine");
    meta["EnclosingSize"] = makeVec3Comp(sz.x, sz.y, sz.z);
    meta["RegionCount"]   = NbtValue::makeInt(1);
    meta["TotalBlocks"]   = NbtValue::makeInt(static_cast<int32_t>(totalBlocks));
    meta["TotalVolume"]   = NbtValue::makeInt(static_cast<int32_t>(vol));
    meta["TimeCreated"]   = NbtValue::makeLong(nowMs);
    meta["TimeModified"]  = NbtValue::makeLong(nowMs);

    NbtCompound root;
    root["Version"]              = NbtValue::makeInt(6);
    root["SubVersion"]           = NbtValue::makeInt(1);
    root["MinecraftDataVersion"] = NbtValue::makeInt(MinecraftAnvilCodec::MC_1_20_1_DATA_VERSION);
    root["Metadata"]             = NbtValue::makeCompound(std::move(meta));
    root["Regions"]              = NbtValue::makeCompound(std::move(regions));

    std::error_code ec;
    if (filePath.has_parent_path()) {
        std::filesystem::create_directories(filePath.parent_path(), ec);
    }

    if (!saveNbtFileGzip(filePath, NbtValue::makeCompound(std::move(root)), "")) {
        if (outErrorMsg) *outErrorMsg = "Failed to write gzipped .litematic file";
        return false;
    }

    log::info("Exported Litematica v6 schematic '%s' (%dx%dx%d, %u blocks) -> %s",
              regTitle.c_str(), sz.x, sz.y, sz.z, totalBlocks, pathToUtf8(filePath).c_str());
    return true;
}

bool SchematicCodec::readLitematicMetadata(const std::filesystem::path& filePath, BlueprintInfo& outInfo) {
    NbtValue root;
    if (!loadNbtFile(filePath, root) || !root.isCompound()) return false;

    std::string metaName   = pathToUtf8(filePath.stem());
    std::string metaAuthor = "Litematica";
    glm::ivec3  dims{ 0, 0, 0 };
    uint32_t    totalBlocks = 0;

    if (const NbtValue* meta = root.find("Metadata"); meta && meta->isCompound()) {
        const std::string n = meta->getString("Name", "");
        const std::string a = meta->getString("Author", "");
        if (!n.empty()) metaName = n;
        if (!a.empty()) metaAuthor = a;
        totalBlocks = static_cast<uint32_t>(std::max<int32_t>(0, meta->getInt("TotalBlocks", 0)));
        if (const NbtValue* enc = meta->find("EnclosingSize"); enc && enc->isCompound()) {
            dims = {
                std::abs(enc->getInt("x", 0)),
                std::abs(enc->getInt("y", 0)),
                std::abs(enc->getInt("z", 0))
            };
        }
    }
    if (dims.x <= 0 || dims.y <= 0 || dims.z <= 0) return false;

    outInfo.path        = filePath;
    outInfo.name        = std::move(metaName);
    outInfo.author      = std::move(metaAuthor);
    outInfo.size        = dims;
    outInfo.nonAirCount = totalBlocks;
    outInfo.format      = BlueprintFormat::Litematic;
    return true;
}

} // namespace voxel
