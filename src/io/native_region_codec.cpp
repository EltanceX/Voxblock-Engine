#include "io/native_region_codec.h"
#include "assets/block_registry.h"
#include "core/log.h"
#include "voxel/chunk.h"

#pragma warning(push, 0)
#include <miniz/miniz.h>
#pragma warning(pop)

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <sstream>

namespace voxel {

namespace {

constexpr uint64_t VXR_TABLE_OFFSET = sizeof(uint8_t) * 64u;
constexpr uint64_t VXR_DATA_START   = VXR_TABLE_OFFSET +
                                      static_cast<uint64_t>(NativeRegionCodec::REGION_SLOT_COUNT) * 16u;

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

bool parseRegionFilename(const std::string& filename, int32_t& outRx, int32_t& outRz) {
    // Expected: r.<rx>.<rz>.vxr
    if (filename.size() < 9) return false;
    if (filename[0] != 'r' || filename[1] != '.') return false;
    if (filename.compare(filename.size() - 4, 4, ".vxr") != 0) return false;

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

std::string sanitizeMetaValue(std::string s) {
    for (char& c : s) {
        if (c == '\r' || c == '\n') c = ' ';
    }
    return s;
}

} // namespace

NativeRegionCodec::~NativeRegionCodec() {
    close();
}

bool NativeRegionCodec::probePath(const std::filesystem::path& path) const {
    std::error_code ec;
    if (!std::filesystem::is_directory(path, ec)) {
        return false;
    }
    return std::filesystem::is_regular_file(path / "world.meta", ec);
}

bool NativeRegionCodec::readMetadataFile(const std::filesystem::path& metaPath, WorldMetadata& outMeta) {
    std::ifstream in(metaPath, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }

    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') continue;

        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        const std::string key = line.substr(0, eq);
        const std::string val = line.substr(eq + 1);

        try {
            if (key == "worldName") outMeta.worldName = val;
            else if (key == "sourceFormat") outMeta.sourceFormat = val;
            else if (key == "seed") outMeta.terrainParams.seed = std::stoi(val);
            else if (key == "seaLevel") outMeta.terrainParams.seaLevel = std::stoi(val);
            else if (key == "minChunkY") outMeta.terrainParams.minChunkY = std::stoi(val);
            else if (key == "maxChunkY") outMeta.terrainParams.maxChunkY = std::stoi(val);
            else if (key == "heightScale") outMeta.terrainParams.heightScale = std::stof(val);
            else if (key == "enableCaves") outMeta.terrainParams.enableCaves = (val != "0");
            else if (key == "enableTrees") outMeta.terrainParams.enableTrees = (val != "0");
            else if (key == "enableFlora") outMeta.terrainParams.enableFlora = (val != "0");
            else if (key == "treeDensity") outMeta.terrainParams.treeDensity = std::stof(val);
            else if (key == "spawnX") outMeta.spawnPos.x = std::stof(val);
            else if (key == "spawnY") outMeta.spawnPos.y = std::stof(val);
            else if (key == "spawnZ") outMeta.spawnPos.z = std::stof(val);
            else if (key == "playerX") outMeta.playerPos.x = std::stof(val);
            else if (key == "playerY") outMeta.playerPos.y = std::stof(val);
            else if (key == "playerZ") outMeta.playerPos.z = std::stof(val);
            else if (key == "playerYaw") outMeta.playerYawDeg = std::stof(val);
            else if (key == "playerPitch") outMeta.playerPitchDeg = std::stof(val);
            else if (key == "hasPlayerTransform") outMeta.hasPlayerTransform = (val != "0");
            else if (key == "allowProceduralFallback") outMeta.allowProceduralFallback = (val != "0");
            else if (key == "lastPlayedTs") outMeta.lastPlayedTs = std::stoll(val);
            else if (key == "sourceArchiveDir") {
                outMeta.sourceArchiveDir = val.empty() ? std::filesystem::path{} : pathFromUtf8(val);
            }
        } catch (...) {
            log::warn("NativeRegionCodec: ignored malformed world.meta entry: %s=%s",
                      key.c_str(), val.c_str());
        }
    }
    return true;
}

bool NativeRegionCodec::writeMetadataFileAtomic(const std::filesystem::path& metaPath, const WorldMetadata& meta) {
    std::error_code ec;
    if (metaPath.has_parent_path()) {
        std::filesystem::create_directories(metaPath.parent_path(), ec);
    }

    const std::filesystem::path tmpPath = metaPath.parent_path() / "world.meta.tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            log::error("NativeRegionCodec: failed to open %s for writing", pathToUtf8(tmpPath).c_str());
            return false;
        }

        out << "# Voxel Engine World Metadata (V1)\n";
        out << "version=1\n";
        out << "worldName=" << sanitizeMetaValue(meta.worldName) << "\n";
        out << "sourceFormat=" << sanitizeMetaValue(meta.sourceFormat) << "\n";
        out << "seed=" << meta.terrainParams.seed << "\n";
        out << "seaLevel=" << meta.terrainParams.seaLevel << "\n";
        out << "minChunkY=" << meta.terrainParams.minChunkY << "\n";
        out << "maxChunkY=" << meta.terrainParams.maxChunkY << "\n";
        out << "heightScale=" << meta.terrainParams.heightScale << "\n";
        out << "enableCaves=" << (meta.terrainParams.enableCaves ? 1 : 0) << "\n";
        out << "enableTrees=" << (meta.terrainParams.enableTrees ? 1 : 0) << "\n";
        out << "enableFlora=" << (meta.terrainParams.enableFlora ? 1 : 0) << "\n";
        out << "treeDensity=" << meta.terrainParams.treeDensity << "\n";
        out << "spawnX=" << meta.spawnPos.x << "\n";
        out << "spawnY=" << meta.spawnPos.y << "\n";
        out << "spawnZ=" << meta.spawnPos.z << "\n";
        out << "playerX=" << meta.playerPos.x << "\n";
        out << "playerY=" << meta.playerPos.y << "\n";
        out << "playerZ=" << meta.playerPos.z << "\n";
        out << "playerYaw=" << meta.playerYawDeg << "\n";
        out << "playerPitch=" << meta.playerPitchDeg << "\n";
        out << "hasPlayerTransform=" << (meta.hasPlayerTransform ? 1 : 0) << "\n";
        out << "allowProceduralFallback=" << (meta.allowProceduralFallback ? 1 : 0) << "\n";
        out << "lastPlayedTs=" << meta.lastPlayedTs << "\n";
        out << "sourceArchiveDir=" << sanitizeMetaValue(pathToUtf8(meta.sourceArchiveDir)) << "\n";

        out.flush();
        if (!out.good()) {
            log::error("NativeRegionCodec: failed while writing %s", pathToUtf8(tmpPath).c_str());
            return false;
        }
    }

    std::filesystem::rename(tmpPath, metaPath, ec);
    if (ec) {
        // Fallback if target cannot be atomically replaced on older FS
        std::error_code rmEc;
        std::filesystem::remove(metaPath, rmEc);
        ec.clear();
        std::filesystem::rename(tmpPath, metaPath, ec);
        if (ec) {
            log::error("NativeRegionCodec: failed to commit world.meta rename: %s", ec.message().c_str());
            return false;
        }
    }
    return true;
}

bool NativeRegionCodec::open(const std::filesystem::path& path,
                             const BlockRegistry&         registry,
                             WorldMetadata&               ioMeta,
                             bool                         createIfMissing) {
    close();

    m_worldDir   = path;
    m_regionsDir = path / "regions";
    m_registry   = &registry;
    m_blockMapper.setRegistry(&registry);
    m_blockMapper.setUnknownPolicy(UnknownBlockPolicy::MapToFallback, Block::Stone);

    const std::filesystem::path metaPath = m_worldDir / "world.meta";
    std::error_code ec;
    const bool metaExists = std::filesystem::is_regular_file(metaPath, ec);

    if (metaExists) {
        if (!readMetadataFile(metaPath, ioMeta)) {
            log::error("NativeRegionCodec: failed to read %s", pathToUtf8(metaPath).c_str());
            return false;
        }
    } else if (createIfMissing) {
        std::filesystem::create_directories(m_regionsDir, ec);
        if (ec) {
            log::error("NativeRegionCodec: failed to create save directory %s: %s",
                       pathToUtf8(m_regionsDir).c_str(), ec.message().c_str());
            return false;
        }
        ioMeta.sourceFormat = formatId();
        ioMeta.lastPlayedTs = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        if (!writeMetadataFileAtomic(metaPath, ioMeta)) {
            return false;
        }
    } else {
        log::error("NativeRegionCodec: save directory does not exist: %s", pathToUtf8(path).c_str());
        return false;
    }

    m_isOpen = true;
    log::info("NativeRegionCodec opened world '%s' at %s (seed=%d, y=%d..%d)",
              ioMeta.worldName.c_str(),
              pathToUtf8(m_worldDir).c_str(),
              ioMeta.terrainParams.seed,
              ioMeta.terrainParams.minChunkY * CHUNK_SIZE,
              (ioMeta.terrainParams.maxChunkY + 1) * CHUNK_SIZE - 1);
    return true;
}

void NativeRegionCodec::close() {
    if (!m_isOpen) return;

    flush();

    std::lock_guard<std::mutex> lock(m_regionsMutex);
    for (auto& [key, handle] : m_regions) {
        if (!handle) continue;
        std::lock_guard<std::mutex> rlock(handle->ioMutex);
        if (handle->fileOpen && handle->stream.is_open()) {
            handle->stream.flush();
            handle->stream.close();
            handle->fileOpen = false;
        }
    }
    m_regions.clear();
    m_isOpen   = false;
    m_registry = nullptr;
}

bool NativeRegionCodec::saveMetadata(const WorldMetadata& meta) {
    if (!m_isOpen) return false;
    return writeMetadataFileAtomic(m_worldDir / "world.meta", meta);
}

bool NativeRegionCodec::computeSlotIndex(const ChunkCoord& coord,
                                         int32_t           minChunkY,
                                         uint32_t          layerCountY,
                                         uint32_t&         outSlotIdx) noexcept {
    const int32_t ly = coord.y - minChunkY;
    if (ly < 0 || static_cast<uint32_t>(ly) >= layerCountY) {
        return false;
    }
    const uint32_t lx = static_cast<uint32_t>(floorMod(coord.x, REGION_SPAN));
    const uint32_t lz = static_cast<uint32_t>(floorMod(coord.z, REGION_SPAN));
    outSlotIdx = static_cast<uint32_t>(ly) * 256u + lz * 16u + lx;
    return outSlotIdx < REGION_SLOT_COUNT;
}

std::filesystem::path NativeRegionCodec::regionFilePath(int32_t rx, int32_t rz) const {
    return m_regionsDir / ("r." + std::to_string(rx) + "." + std::to_string(rz) + ".vxr");
}

std::shared_ptr<NativeRegionCodec::RegionHandle>
NativeRegionCodec::getOrOpenRegion(int32_t rx, int32_t rz, bool createIfMissing) const {
    const RegionKey key{ rx, rz };

    std::shared_ptr<RegionHandle> handle;
    {
        std::lock_guard<std::mutex> lock(m_regionsMutex);
        auto it = m_regions.find(key);
        if (it != m_regions.end()) {
            handle = it->second;
        } else {
            handle           = std::make_shared<RegionHandle>();
            handle->filePath = regionFilePath(rx, rz);

            std::error_code ec;
            if (std::filesystem::is_regular_file(handle->filePath, ec)) {
                handle->stream.open(handle->filePath, std::ios::in | std::ios::out | std::ios::binary);
                if (handle->stream.is_open()) {
                    handle->stream.seekg(0, std::ios::end);
                    const auto endPos = handle->stream.tellg();
                    if (endPos >= static_cast<std::streamoff>(VXR_DATA_START)) {
                        handle->fileSize = static_cast<uint64_t>(endPos);
                        handle->stream.seekg(0, std::ios::beg);
                        handle->stream.read(reinterpret_cast<char*>(&handle->header), sizeof(VxrHeader));
                        handle->stream.read(reinterpret_cast<char*>(handle->slots.data()),
                                            static_cast<std::streamsize>(handle->slots.size() * sizeof(VxrSlotEntry)));
                        if (handle->stream.good() &&
                            std::memcmp(handle->header.magic, "VXR1", 4) == 0 &&
                            handle->header.version == 1) {
                            handle->existsOnDisk = true;
                            handle->fileOpen     = true;
                        } else {
                            log::warn("NativeRegionCodec: invalid .vxr header in %s",
                                      pathToUtf8(handle->filePath).c_str());
                            handle->stream.close();
                        }
                    } else {
                        handle->stream.close();
                    }
                }
            }
            m_regions.emplace(key, handle);
        }
    }

    if (!handle->existsOnDisk && !createIfMissing) {
        return nullptr;
    }
    return handle;
}

bool NativeRegionCodec::ensureRegionFileCreatedLocked(RegionHandle& handle) const {
    if (handle.existsOnDisk && handle.fileOpen && handle.stream.is_open()) {
        return true;
    }

    std::error_code ec;
    std::filesystem::create_directories(m_regionsDir, ec);
    if (ec) {
        log::error("NativeRegionCodec: failed to create regions directory %s: %s",
                   pathToUtf8(m_regionsDir).c_str(), ec.message().c_str());
        return false;
    }

    // Create empty file first with trunc, then re-open read+write
    {
        std::ofstream initOut(handle.filePath, std::ios::binary | std::ios::trunc);
        if (!initOut.is_open()) {
            log::error("NativeRegionCodec: failed to create region file %s",
                       pathToUtf8(handle.filePath).c_str());
            return false;
        }
        handle.header = VxrHeader{};
        handle.slots.fill(VxrSlotEntry{});
        initOut.write(reinterpret_cast<const char*>(&handle.header), sizeof(VxrHeader));
        initOut.write(reinterpret_cast<const char*>(handle.slots.data()),
                      static_cast<std::streamsize>(handle.slots.size() * sizeof(VxrSlotEntry)));
        initOut.flush();
        if (!initOut.good()) {
            return false;
        }
    }

    handle.stream.open(handle.filePath, std::ios::in | std::ios::out | std::ios::binary);
    if (!handle.stream.is_open()) {
        log::error("NativeRegionCodec: failed to reopen region file %s",
                   pathToUtf8(handle.filePath).c_str());
        return false;
    }

    handle.fileSize     = VXR_DATA_START;
    handle.existsOnDisk = true;
    handle.fileOpen     = true;
    return true;
}

bool NativeRegionCodec::encodeChunkPayload(const ChunkVoxelData& chunk, std::vector<uint8_t>& outRaw) const {
    if (!m_registry) return false;

    const size_t maxBlockIds = std::max<size_t>(m_registry->count(), 256u);
    std::vector<uint16_t> idToPal(maxBlockIds, 0xFFFFu);
    std::vector<BlockId>  palette;
    palette.reserve(32);

    std::array<uint16_t, CHUNK_VOLUME> indices{};
    for (size_t i = 0; i < CHUNK_VOLUME; ++i) {
        const BlockId bid = chunk.blocks[i];
        uint16_t palIdx = 0xFFFFu;
        if (bid < idToPal.size()) {
            palIdx = idToPal[bid];
        }
        if (palIdx == 0xFFFFu) {
            palIdx = static_cast<uint16_t>(palette.size());
            palette.push_back(bid);
            if (bid < idToPal.size()) {
                idToPal[bid] = palIdx;
            }
        }
        indices[i] = palIdx;
    }

    uint8_t bitsPerVoxel = 0;
    if (palette.size() <= 1)       bitsPerVoxel = 0;
    else if (palette.size() <= 2)  bitsPerVoxel = 1;
    else if (palette.size() <= 4)  bitsPerVoxel = 2;
    else if (palette.size() <= 16) bitsPerVoxel = 4;
    else if (palette.size() <= 256) bitsPerVoxel = 8;
    else                           bitsPerVoxel = 16;

    outRaw.clear();
    outRaw.reserve(256u + (bitsPerVoxel == 0 ? 0u : (CHUNK_VOLUME * bitsPerVoxel) / 8u));

    const uint16_t palCount = static_cast<uint16_t>(palette.size());
    appendPOD(outRaw, palCount);
    for (BlockId bid : palette) {
        const std::string& nsId = m_registry->get(bid).namespacedId;
        const uint16_t len = static_cast<uint16_t>(nsId.size());
        appendPOD(outRaw, len);
        outRaw.insert(outRaw.end(), nsId.begin(), nsId.end());
    }

    appendPOD(outRaw, bitsPerVoxel);

    if (bitsPerVoxel == 1 || bitsPerVoxel == 2 || bitsPerVoxel == 4) {
        const uint32_t perByte = 8u / bitsPerVoxel;
        const uint32_t mask    = (1u << bitsPerVoxel) - 1u;
        const size_t   outBytes = CHUNK_VOLUME / perByte;
        const size_t   base     = outRaw.size();
        outRaw.resize(base + outBytes, 0);

        for (size_t i = 0; i < CHUNK_VOLUME; i += perByte) {
            uint8_t byteVal = 0;
            for (uint32_t j = 0; j < perByte; ++j) {
                byteVal |= static_cast<uint8_t>((indices[i + j] & mask) << (j * bitsPerVoxel));
            }
            outRaw[base + (i / perByte)] = byteVal;
        }
    } else if (bitsPerVoxel == 8) {
        const size_t base = outRaw.size();
        outRaw.resize(base + CHUNK_VOLUME);
        for (size_t i = 0; i < CHUNK_VOLUME; ++i) {
            outRaw[base + i] = static_cast<uint8_t>(indices[i] & 0xFFu);
        }
    } else if (bitsPerVoxel == 16) {
        const size_t base = outRaw.size();
        outRaw.resize(base + CHUNK_VOLUME * 2u);
        std::memcpy(outRaw.data() + base, indices.data(), CHUNK_VOLUME * sizeof(uint16_t));
    }

    return true;
}

bool NativeRegionCodec::decodeChunkPayload(const uint8_t* raw, size_t rawSize, ChunkVoxelData& outChunk) const {
    if (!m_registry || !raw || rawSize == 0) return false;

    size_t   cursor   = 0;
    uint16_t palCount = 0;
    if (!readPOD(raw, rawSize, cursor, palCount) || palCount == 0) {
        return false;
    }

    std::vector<BlockId> palette(palCount, Block::Air);
    for (uint16_t i = 0; i < palCount; ++i) {
        uint16_t len = 0;
        if (!readPOD(raw, rawSize, cursor, len) || cursor + len > rawSize) {
            return false;
        }
        const std::string_view nsId(reinterpret_cast<const char*>(raw + cursor), len);
        cursor += len;
        palette[i] = m_blockMapper.fromExternal(nsId);
    }

    uint8_t bitsPerVoxel = 0;
    if (!readPOD(raw, rawSize, cursor, bitsPerVoxel)) {
        return false;
    }

    uint32_t nonAir = 0;
    if (bitsPerVoxel == 0) {
        const BlockId fill = palette[0];
        outChunk.blocks.fill(fill);
        nonAir = (fill == Block::Air) ? 0u : static_cast<uint32_t>(CHUNK_VOLUME);
    } else if (bitsPerVoxel == 1 || bitsPerVoxel == 2 || bitsPerVoxel == 4) {
        const uint32_t perByte = 8u / bitsPerVoxel;
        const uint32_t mask    = (1u << bitsPerVoxel) - 1u;
        const size_t   needed  = CHUNK_VOLUME / perByte;
        if (cursor + needed > rawSize) return false;

        const uint8_t* packed = raw + cursor;
        for (size_t i = 0; i < CHUNK_VOLUME; i += perByte) {
            const uint8_t byteVal = packed[i / perByte];
            for (uint32_t j = 0; j < perByte; ++j) {
                const uint32_t palIdx = (byteVal >> (j * bitsPerVoxel)) & mask;
                const BlockId  bid    = (palIdx < palCount) ? palette[palIdx] : Block::Air;
                outChunk.blocks[i + j] = bid;
                if (bid != Block::Air) nonAir++;
            }
        }
    } else if (bitsPerVoxel == 8) {
        if (cursor + CHUNK_VOLUME > rawSize) return false;
        const uint8_t* packed = raw + cursor;
        for (size_t i = 0; i < CHUNK_VOLUME; ++i) {
            const uint32_t palIdx = packed[i];
            const BlockId  bid    = (palIdx < palCount) ? palette[palIdx] : Block::Air;
            outChunk.blocks[i] = bid;
            if (bid != Block::Air) nonAir++;
        }
    } else if (bitsPerVoxel == 16) {
        if (cursor + CHUNK_VOLUME * 2u > rawSize) return false;
        const uint8_t* packed = raw + cursor;
        for (size_t i = 0; i < CHUNK_VOLUME; ++i) {
            uint16_t palIdx = 0;
            std::memcpy(&palIdx, packed + i * 2u, sizeof(uint16_t));
            const BlockId bid = (palIdx < palCount) ? palette[palIdx] : Block::Air;
            outChunk.blocks[i] = bid;
            if (bid != Block::Air) nonAir++;
        }
    } else {
        return false;
    }

    outChunk.nonAirCount = nonAir;
    return true;
}

bool NativeRegionCodec::hasChunk32(const ChunkCoord& coord) const {
    if (!m_isOpen) return false;
    const int32_t rx = floorDiv(coord.x, REGION_SPAN);
    const int32_t rz = floorDiv(coord.z, REGION_SPAN);

    auto handle = getOrOpenRegion(rx, rz, false);
    if (!handle) return false;

    std::lock_guard<std::mutex> lock(handle->ioMutex);
    if (!handle->existsOnDisk) return false;

    uint32_t slotIdx = 0;
    if (!computeSlotIndex(coord, handle->header.minChunkY, handle->header.layerCountY, slotIdx)) {
        return false;
    }
    return handle->slots[slotIdx].fileOffset != 0 && handle->slots[slotIdx].compressedSize > 0;
}

bool NativeRegionCodec::readChunk32(const ChunkCoord& coord, ChunkVoxelData& outChunk) {
    if (!m_isOpen) return false;
    const int32_t rx = floorDiv(coord.x, REGION_SPAN);
    const int32_t rz = floorDiv(coord.z, REGION_SPAN);

    auto handle = getOrOpenRegion(rx, rz, false);
    if (!handle) return false;

    std::vector<uint8_t> compressed;
    uint32_t             uncompressedSize = 0;
    {
        std::lock_guard<std::mutex> lock(handle->ioMutex);
        if (!handle->existsOnDisk || !handle->fileOpen) return false;

        uint32_t slotIdx = 0;
        if (!computeSlotIndex(coord, handle->header.minChunkY, handle->header.layerCountY, slotIdx)) {
            return false;
        }

        const VxrSlotEntry& entry = handle->slots[slotIdx];
        if (entry.fileOffset == 0 || entry.compressedSize == 0 || entry.uncompressedSize == 0) {
            return false;
        }
        if (entry.fileOffset + entry.compressedSize > handle->fileSize) {
            log::warn("NativeRegionCodec: truncated chunk payload at (%d,%d,%d)", coord.x, coord.y, coord.z);
            return false;
        }

        compressed.resize(entry.compressedSize);
        uncompressedSize = entry.uncompressedSize;

        handle->stream.clear();
        handle->stream.seekg(static_cast<std::streamoff>(entry.fileOffset), std::ios::beg);
        handle->stream.read(reinterpret_cast<char*>(compressed.data()),
                            static_cast<std::streamsize>(compressed.size()));
        if (!handle->stream.good()) {
            log::warn("NativeRegionCodec: failed reading chunk (%d,%d,%d)", coord.x, coord.y, coord.z);
            return false;
        }
    }

    // Decompress & decode outside the per-region I/O lock so other threads can read concurrently
    std::vector<uint8_t> raw(uncompressedSize);
    mz_ulong dstLen = static_cast<mz_ulong>(uncompressedSize);
    const int zres = mz_uncompress(raw.data(), &dstLen,
                                   compressed.data(), static_cast<mz_ulong>(compressed.size()));
    if (zres != MZ_OK || dstLen != uncompressedSize) {
        log::warn("NativeRegionCodec: zlib uncompress failed (%d) for chunk (%d,%d,%d)",
                  zres, coord.x, coord.y, coord.z);
        return false;
    }

    return decodeChunkPayload(raw.data(), raw.size(), outChunk);
}

bool NativeRegionCodec::writeChunk32(const ChunkCoord& coord, const ChunkVoxelData& chunk) {
    if (!m_isOpen) return false;

    uint32_t slotIdx = 0;
    if (!computeSlotIndex(coord, REGION_MIN_CY, REGION_LAYERS_Y, slotIdx)) {
        log::warn("NativeRegionCodec: chunk Y=%d out of .vxr range [%d..%d]",
                  coord.y, REGION_MIN_CY, REGION_MIN_CY + REGION_LAYERS_Y - 1);
        return false;
    }

    // Encode + deflate outside region lock
    std::vector<uint8_t> raw;
    if (!encodeChunkPayload(chunk, raw)) {
        return false;
    }

    mz_ulong compBound = mz_compressBound(static_cast<mz_ulong>(raw.size()));
    std::vector<uint8_t> compressed(compBound);
    mz_ulong compLen = compBound;
    const int zres = mz_compress2(compressed.data(), &compLen,
                                  raw.data(), static_cast<mz_ulong>(raw.size()),
                                  MZ_DEFAULT_LEVEL);
    if (zres != MZ_OK) {
        log::error("NativeRegionCodec: mz_compress2 failed (%d) for chunk (%d,%d,%d)",
                   zres, coord.x, coord.y, coord.z);
        return false;
    }
    compressed.resize(compLen);

    const int32_t rx = floorDiv(coord.x, REGION_SPAN);
    const int32_t rz = floorDiv(coord.z, REGION_SPAN);
    auto handle = getOrOpenRegion(rx, rz, true);
    if (!handle) return false;

    std::lock_guard<std::mutex> lock(handle->ioMutex);
    if (!ensureRegionFileCreatedLocked(*handle)) {
        return false;
    }

    VxrSlotEntry& entry = handle->slots[slotIdx];
    uint64_t writeOffset = 0;
    if (entry.fileOffset >= VXR_DATA_START && compressed.size() <= entry.compressedSize) {
        // Reuse existing slot storage in-place to avoid file growth on repeated edits
        writeOffset = entry.fileOffset;
    } else {
        writeOffset = handle->fileSize;
        handle->fileSize += compressed.size();
    }

    handle->stream.clear();
    handle->stream.seekp(static_cast<std::streamoff>(writeOffset), std::ios::beg);
    handle->stream.write(reinterpret_cast<const char*>(compressed.data()),
                         static_cast<std::streamsize>(compressed.size()));

    entry.fileOffset       = writeOffset;
    entry.compressedSize   = static_cast<uint32_t>(compressed.size());
    entry.uncompressedSize = static_cast<uint32_t>(raw.size());

    const uint64_t tableEntryOff = VXR_TABLE_OFFSET + static_cast<uint64_t>(slotIdx) * sizeof(VxrSlotEntry);
    handle->stream.seekp(static_cast<std::streamoff>(tableEntryOff), std::ios::beg);
    handle->stream.write(reinterpret_cast<const char*>(&entry), sizeof(VxrSlotEntry));

    if (!handle->stream.good()) {
        log::error("NativeRegionCodec: disk write error for chunk (%d,%d,%d)", coord.x, coord.y, coord.z);
        return false;
    }
    return true;
}

std::vector<ChunkCoord> NativeRegionCodec::listStoredChunks() const {
    std::vector<ChunkCoord> result;
    if (!m_isOpen) return result;

    std::error_code ec;
    if (!std::filesystem::is_directory(m_regionsDir, ec)) {
        return result;
    }

    for (const auto& dirEntry : std::filesystem::directory_iterator(m_regionsDir, ec)) {
        if (!dirEntry.is_regular_file(ec)) continue;
        int32_t rx = 0;
        int32_t rz = 0;
        if (!parseRegionFilename(pathToUtf8(dirEntry.path().filename()), rx, rz)) {
            continue;
        }
        auto handle = getOrOpenRegion(rx, rz, false);
        if (!handle) continue;

        std::lock_guard<std::mutex> lock(handle->ioMutex);
        if (!handle->existsOnDisk) continue;

        for (uint32_t slotIdx = 0; slotIdx < REGION_SLOT_COUNT; ++slotIdx) {
            if (handle->slots[slotIdx].fileOffset == 0 || handle->slots[slotIdx].compressedSize == 0) {
                continue;
            }
            const int32_t ly = static_cast<int32_t>(slotIdx / 256u);
            const int32_t rem = static_cast<int32_t>(slotIdx % 256u);
            const int32_t lz = rem / 16;
            const int32_t lx = rem % 16;
            result.emplace_back(rx * REGION_SPAN + lx, handle->header.minChunkY + ly, rz * REGION_SPAN + lz);
        }
    }
    return result;
}

void NativeRegionCodec::flush() {
    std::vector<std::shared_ptr<RegionHandle>> handles;
    {
        std::lock_guard<std::mutex> lock(m_regionsMutex);
        handles.reserve(m_regions.size());
        for (auto& [key, h] : m_regions) {
            if (h) handles.push_back(h);
        }
    }
    for (auto& h : handles) {
        std::lock_guard<std::mutex> rlock(h->ioMutex);
        if (h->fileOpen && h->stream.is_open()) {
            h->stream.flush();
        }
    }
}

} // namespace voxel
