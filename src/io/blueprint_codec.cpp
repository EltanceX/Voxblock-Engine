#include "io/blueprint_codec.h"
#include "core/log.h"
#include "io/schematic_codec.h"
#include "io/world_codec.h"

#pragma warning(push, 0)
#include <miniz/miniz.h>
#pragma warning(pop)

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <string_view>
#include <unordered_map>

namespace voxel {

namespace {

constexpr char     kBlueprintMagic[8] = { 'V', 'X', 'S', 'T', 'R', 'C', 'T', '1' };
constexpr uint32_t kBlueprintVersion  = 1u;
constexpr uint16_t kHolePaletteIdx    = 0xFFFFu;

struct BlueprintFileHeader {
    char     magic[8]{};
    uint32_t version               = kBlueprintVersion;
    uint32_t sizeX                 = 0;
    uint32_t sizeY                 = 0;
    uint32_t sizeZ                 = 0;
    uint32_t nonAirCount           = 0;
    uint16_t nameLen               = 0;
    uint16_t authorLen             = 0;
    uint32_t rawPayloadSize        = 0;
    uint32_t compressedPayloadSize = 0;
};
static_assert(sizeof(BlueprintFileHeader) == 40);

template <typename T>
void appendPOD(std::vector<uint8_t>& buf, const T& val) {
    const auto* p = reinterpret_cast<const uint8_t*>(&val);
    buf.insert(buf.end(), p, p + sizeof(T));
}

template <typename T>
bool readPOD(const uint8_t* data, size_t size, size_t& cursor, T& outVal) {
    if (cursor + sizeof(T) > size) return false;
    std::memcpy(&outVal, data + cursor, sizeof(T));
    cursor += sizeof(T);
    return true;
}

} // namespace

bool BlueprintCodec::saveFile(const std::filesystem::path& filePath,
                              const VoxelBuffer&           buffer,
                              const BlockRegistry&         registry,
                              const std::string&           displayName,
                              const std::string&           author,
                              std::string*                 outErrorMsg) {
    if (buffer.empty()) {
        if (outErrorMsg) *outErrorMsg = "Buffer is empty";
        return false;
    }

    std::error_code ec;
    if (filePath.has_parent_path()) {
        std::filesystem::create_directories(filePath.parent_path(), ec);
    }

    // 1. Build compact engine:* block palette + RLE stream
    std::vector<std::string>            paletteNames;
    std::unordered_map<BlockId, uint16_t> idToPalIdx;

    auto internBlock = [&](BlockId id) -> uint16_t {
        auto it = idToPalIdx.find(id);
        if (it != idToPalIdx.end()) return it->second;
        const uint16_t    idx   = static_cast<uint16_t>(paletteNames.size());
        const std::string state = registry.formatStateString(id);
        paletteNames.push_back(state.empty() ? "engine:air" : state);
        idToPalIdx.emplace(id, idx);
        return idx;
    };

    const auto& rawVox  = buffer.rawVoxels();
    const auto& rawPres = buffer.rawPresent();

    struct RleRun {
        uint16_t count   = 0;
        uint16_t palIdx  = kHolePaletteIdx;
    };
    std::vector<RleRun> runs;
    runs.reserve(rawVox.size() / 4u + 16u);

    for (size_t i = 0; i < rawVox.size(); ++i) {
        const uint16_t sym = (rawPres[i] != 0u) ? internBlock(rawVox[i]) : kHolePaletteIdx;
        if (!runs.empty() && runs.back().palIdx == sym && runs.back().count < 0xFFFFu) {
            runs.back().count++;
        } else {
            runs.push_back(RleRun{ 1u, sym });
        }
    }

    std::vector<uint8_t> rawPayload;
    rawPayload.reserve(paletteNames.size() * 24u + runs.size() * 4u + 16u);

    const uint16_t palCount = static_cast<uint16_t>(paletteNames.size());
    appendPOD(rawPayload, palCount);
    for (const std::string& ns : paletteNames) {
        const uint16_t slen = static_cast<uint16_t>(std::min<size_t>(ns.size(), 1024u));
        appendPOD(rawPayload, slen);
        rawPayload.insert(rawPayload.end(), ns.begin(), ns.begin() + slen);
    }

    const uint32_t runCount = static_cast<uint32_t>(runs.size());
    appendPOD(rawPayload, runCount);
    for (const RleRun& r : runs) {
        appendPOD(rawPayload, r.count);
        appendPOD(rawPayload, r.palIdx);
    }

    // 2. Deflate-compress payload with miniz
    mz_ulong compBound = mz_compressBound(static_cast<mz_ulong>(rawPayload.size()));
    std::vector<uint8_t> compPayload(static_cast<size_t>(compBound));
    mz_ulong compSize = compBound;
    const int mzRes   = mz_compress2(compPayload.data(), &compSize,
                                     rawPayload.data(), static_cast<mz_ulong>(rawPayload.size()),
                                     MZ_BEST_SPEED);
    if (mzRes != MZ_OK) {
        if (outErrorMsg) *outErrorMsg = "Deflate compression failed";
        return false;
    }
    compPayload.resize(static_cast<size_t>(compSize));

    // 3. Write header + UTF-8 name/author + compressed payload
    const std::string safeName   = displayName.substr(0, 128);
    const std::string safeAuthor = author.substr(0, 64);

    BlueprintFileHeader hdr{};
    std::memcpy(hdr.magic, kBlueprintMagic, sizeof(kBlueprintMagic));
    hdr.version               = kBlueprintVersion;
    hdr.sizeX                 = static_cast<uint32_t>(buffer.size().x);
    hdr.sizeY                 = static_cast<uint32_t>(buffer.size().y);
    hdr.sizeZ                 = static_cast<uint32_t>(buffer.size().z);
    hdr.nonAirCount           = buffer.nonAirCount();
    hdr.nameLen               = static_cast<uint16_t>(safeName.size());
    hdr.authorLen             = static_cast<uint16_t>(safeAuthor.size());
    hdr.rawPayloadSize        = static_cast<uint32_t>(rawPayload.size());
    hdr.compressedPayloadSize = static_cast<uint32_t>(compPayload.size());

    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        if (outErrorMsg) *outErrorMsg = "Unable to open output file for writing";
        return false;
    }

    out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    if (!safeName.empty())   out.write(safeName.data(), static_cast<std::streamsize>(safeName.size()));
    if (!safeAuthor.empty()) out.write(safeAuthor.data(), static_cast<std::streamsize>(safeAuthor.size()));
    if (!compPayload.empty()) {
        out.write(reinterpret_cast<const char*>(compPayload.data()), static_cast<std::streamsize>(compPayload.size()));
    }
    if (!out.good()) {
        if (outErrorMsg) *outErrorMsg = "I/O error while writing blueprint file";
        return false;
    }

    log::info("Saved blueprint '%s' (%ux%ux%u, %u blocks, %.1f KB) -> %s",
              safeName.c_str(), hdr.sizeX, hdr.sizeY, hdr.sizeZ, hdr.nonAirCount,
              static_cast<double>(sizeof(hdr) + safeName.size() + safeAuthor.size() + compPayload.size()) / 1024.0,
              pathToUtf8(filePath).c_str());
    return true;
}

bool BlueprintCodec::readHeaderOnly(const std::filesystem::path& filePath, BlueprintInfo& outInfo) {
    std::ifstream in(filePath, std::ios::binary);
    if (!in.is_open()) return false;

    BlueprintFileHeader hdr{};
    in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!in.good()) return false;
    if (std::memcmp(hdr.magic, kBlueprintMagic, sizeof(kBlueprintMagic)) != 0 || hdr.version != kBlueprintVersion) {
        return false;
    }
    if (hdr.sizeX == 0 || hdr.sizeY == 0 || hdr.sizeZ == 0 || hdr.nameLen > 512 || hdr.authorLen > 256) {
        return false;
    }

    std::string name(hdr.nameLen, '\0');
    std::string author(hdr.authorLen, '\0');
    if (hdr.nameLen > 0)   in.read(name.data(), hdr.nameLen);
    if (hdr.authorLen > 0) in.read(author.data(), hdr.authorLen);
    if (!in.good()) return false;

    outInfo.path        = filePath;
    outInfo.name        = name.empty() ? pathToUtf8(filePath.stem()) : std::move(name);
    outInfo.author      = std::move(author);
    outInfo.size        = { static_cast<int>(hdr.sizeX), static_cast<int>(hdr.sizeY), static_cast<int>(hdr.sizeZ) };
    outInfo.nonAirCount = hdr.nonAirCount;
    return true;
}

bool BlueprintCodec::loadFile(const std::filesystem::path& filePath,
                              const BlockRegistry&         registry,
                              VoxelBuffer&                 outBuffer,
                              BlueprintInfo*               outInfo,
                              std::string*                 outErrorMsg) {
    std::ifstream in(filePath, std::ios::binary);
    if (!in.is_open()) {
        if (outErrorMsg) *outErrorMsg = "Unable to open blueprint file";
        return false;
    }

    BlueprintFileHeader hdr{};
    in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!in.good() || std::memcmp(hdr.magic, kBlueprintMagic, sizeof(kBlueprintMagic)) != 0 ||
        hdr.version != kBlueprintVersion) {
        if (outErrorMsg) *outErrorMsg = "Invalid .vxstruct header or unsupported version";
        return false;
    }

    const uint64_t vol = static_cast<uint64_t>(hdr.sizeX) * hdr.sizeY * hdr.sizeZ;
    if (vol == 0 || vol > VoxelBuffer::MAX_VOLUME_VOXELS ||
        hdr.rawPayloadSize > 32u * 1024u * 1024u || hdr.compressedPayloadSize > 32u * 1024u * 1024u) {
        if (outErrorMsg) *outErrorMsg = "Blueprint dimensions or payload exceed safe limits";
        return false;
    }

    std::string name(hdr.nameLen, '\0');
    std::string author(hdr.authorLen, '\0');
    if (hdr.nameLen > 0)   in.read(name.data(), hdr.nameLen);
    if (hdr.authorLen > 0) in.read(author.data(), hdr.authorLen);

    std::vector<uint8_t> compPayload(hdr.compressedPayloadSize);
    if (hdr.compressedPayloadSize > 0) {
        in.read(reinterpret_cast<char*>(compPayload.data()), static_cast<std::streamsize>(compPayload.size()));
    }
    if (!in.good()) {
        if (outErrorMsg) *outErrorMsg = "Unexpected EOF reading blueprint payload";
        return false;
    }

    std::vector<uint8_t> rawPayload(hdr.rawPayloadSize);
    mz_ulong rawLen = static_cast<mz_ulong>(rawPayload.size());
    if (mz_uncompress(rawPayload.data(), &rawLen,
                      compPayload.data(), static_cast<mz_ulong>(compPayload.size())) != MZ_OK ||
        rawLen != hdr.rawPayloadSize) {
        if (outErrorMsg) *outErrorMsg = "Deflate decompression failed";
        return false;
    }

    size_t   cursor   = 0;
    uint16_t palCount = 0;
    if (!readPOD(rawPayload.data(), rawPayload.size(), cursor, palCount)) {
        if (outErrorMsg) *outErrorMsg = "Corrupt blueprint palette header";
        return false;
    }

    std::vector<BlockId> palIds(palCount, Block::Stone);
    for (uint16_t i = 0; i < palCount; ++i) {
        uint16_t slen = 0;
        if (!readPOD(rawPayload.data(), rawPayload.size(), cursor, slen) || cursor + slen > rawPayload.size()) {
            if (outErrorMsg) *outErrorMsg = "Corrupt blueprint palette string";
            return false;
        }
        const std::string_view sv(reinterpret_cast<const char*>(rawPayload.data() + cursor), slen);
        cursor += slen;
        const auto found = registry.findByStateString(sv);
        palIds[i] = found.value_or(Block::Stone);
    }

    uint32_t runCount = 0;
    if (!readPOD(rawPayload.data(), rawPayload.size(), cursor, runCount)) {
        if (outErrorMsg) *outErrorMsg = "Corrupt blueprint RLE header";
        return false;
    }

    const glm::ivec3 dims{ static_cast<int>(hdr.sizeX), static_cast<int>(hdr.sizeY), static_cast<int>(hdr.sizeZ) };
    if (!outBuffer.allocate(dims)) {
        if (outErrorMsg) *outErrorMsg = "Failed to allocate VoxelBuffer";
        return false;
    }

    size_t writeIdx = 0;
    for (uint32_t r = 0; r < runCount; ++r) {
        uint16_t cnt    = 0;
        uint16_t palIdx = kHolePaletteIdx;
        if (!readPOD(rawPayload.data(), rawPayload.size(), cursor, cnt) ||
            !readPOD(rawPayload.data(), rawPayload.size(), cursor, palIdx)) {
            if (outErrorMsg) *outErrorMsg = "Corrupt blueprint RLE entry";
            return false;
        }
        for (uint16_t k = 0; k < cnt && writeIdx < static_cast<size_t>(vol); ++k, ++writeIdx) {
            if (palIdx == kHolePaletteIdx) continue;
            const int x = static_cast<int>(writeIdx % static_cast<size_t>(dims.x));
            const int z = static_cast<int>((writeIdx / static_cast<size_t>(dims.x)) % static_cast<size_t>(dims.z));
            const int y = static_cast<int>(writeIdx / (static_cast<size_t>(dims.x) * static_cast<size_t>(dims.z)));
            const BlockId bid = (palIdx < palIds.size()) ? palIds[palIdx] : Block::Stone;
            outBuffer.setVoxel({ x, y, z }, bid, true);
        }
    }

    if (outInfo) {
        outInfo->path        = filePath;
        outInfo->name        = name.empty() ? pathToUtf8(filePath.stem()) : std::move(name);
        outInfo->author      = std::move(author);
        outInfo->size        = dims;
        outInfo->nonAirCount = outBuffer.nonAirCount();
    }
    return true;
}

const char* BlueprintCodec::formatBadge(BlueprintFormat fmt) noexcept {
    switch (fmt) {
        case BlueprintFormat::VxStruct:    return "VX";
        case BlueprintFormat::SpongeSchem: return "SCHEM";
        case BlueprintFormat::Litematic:   return "LITEM";
    }
    return "VX";
}

bool BlueprintCodec::loadAnyFile(const std::filesystem::path& filePath,
                                 const BlockRegistry&         registry,
                                 VoxelBuffer&                 outBuffer,
                                 BlueprintInfo*               outInfo,
                                 std::string*                 outErrorMsg) {
    std::string ext = filePath.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (ext == ".schem") {
        return SchematicCodec::loadSchem(filePath, registry, outBuffer, outInfo, nullptr, outErrorMsg);
    }
    if (ext == ".litematic") {
        return SchematicCodec::loadLitematic(filePath, registry, outBuffer, outInfo, nullptr, outErrorMsg);
    }
    return loadFile(filePath, registry, outBuffer, outInfo, outErrorMsg);
}

std::vector<BlueprintInfo> BlueprintCodec::scanDirectory(const std::filesystem::path& blueprintsDir) {
    std::vector<BlueprintInfo> list;
    std::error_code ec;
    if (!std::filesystem::is_directory(blueprintsDir, ec)) {
        return list;
    }

    for (const auto& entry : std::filesystem::directory_iterator(blueprintsDir, ec)) {
        if (ec || !entry.is_regular_file()) continue;
        std::string ext = entry.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });

        BlueprintInfo info{};
        if (ext == ".vxstruct") {
            if (readHeaderOnly(entry.path(), info)) {
                info.format = BlueprintFormat::VxStruct;
                list.push_back(std::move(info));
            }
        } else if (ext == ".schem") {
            if (SchematicCodec::readSchemMetadata(entry.path(), info)) {
                list.push_back(std::move(info));
            }
        } else if (ext == ".litematic") {
            if (SchematicCodec::readLitematicMetadata(entry.path(), info)) {
                list.push_back(std::move(info));
            }
        }
    }

    std::sort(list.begin(), list.end(), [](const BlueprintInfo& a, const BlueprintInfo& b) {
        return a.name < b.name;
    });
    return list;
}

} // namespace voxel
