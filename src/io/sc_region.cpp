#include "io/sc_region.h"
#include "core/log.h"
#include "io/sc_block_map.h"
#include "io/world_codec.h"

#pragma warning(push, 0)
#include <miniz/miniz.h>
#pragma warning(pop)

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <fstream>

namespace voxel {

namespace {

constexpr size_t SC_WORST_CASE_UNCOMPRESSED = 262400u; // 256B shafts + worst-case RLE

inline uint32_t readLE32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0])
         | (static_cast<uint32_t>(p[1]) << 8)
         | (static_cast<uint32_t>(p[2]) << 16)
         | (static_cast<uint32_t>(p[3]) << 24);
}

inline void writeLE32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline void appendLE32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

bool rawDeflateCompress(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& outDst) {
    outDst.clear();
    if (!src || srcSize == 0) return false;

    mz_stream strm{};
    strm.next_in  = src;
    strm.avail_in = static_cast<unsigned int>(srcSize);

    // Negative windowBits = raw RFC 1951 deflate (matches C# DeflateStream, no zlib header/adler32)
    if (mz_deflateInit2(&strm, MZ_BEST_SPEED, MZ_DEFLATED, -MZ_DEFAULT_WINDOW_BITS, 9, MZ_DEFAULT_STRATEGY) != MZ_OK) {
        return false;
    }

    size_t bound = static_cast<size_t>(mz_deflateBound(&strm, static_cast<mz_ulong>(srcSize)));
    if (bound < 256u) bound = 256u;
    outDst.resize(bound);

    int status = MZ_OK;
    while (status == MZ_OK) {
        if (strm.total_out >= outDst.size()) {
            outDst.resize(outDst.size() * 2u);
        }
        strm.next_out  = outDst.data() + strm.total_out;
        strm.avail_out = static_cast<unsigned int>(outDst.size() - strm.total_out);
        status         = mz_deflate(&strm, MZ_FINISH);
        if (status == MZ_STREAM_END) {
            break;
        }
        if (status != MZ_OK && status != MZ_BUF_ERROR) {
            mz_deflateEnd(&strm);
            outDst.clear();
            return false;
        }
    }

    outDst.resize(static_cast<size_t>(strm.total_out));
    mz_deflateEnd(&strm);
    return status == MZ_STREAM_END;
}

bool rawDeflateDecompress(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& outDst) {
    outDst.clear();
    if (!src || srcSize == 0) return false;

    mz_stream strm{};
    strm.next_in  = src;
    strm.avail_in = static_cast<unsigned int>(srcSize);

    // Negative windowBits = raw RFC 1951 deflate (matches C# DeflateStream)
    if (mz_inflateInit2(&strm, -MZ_DEFAULT_WINDOW_BITS) != MZ_OK) {
        return false;
    }

    outDst.resize(std::max<size_t>(srcSize * 4u, 8192u));

    int status = MZ_OK;
    while (status == MZ_OK) {
        if (strm.total_out >= outDst.size()) {
            const size_t nextCap = outDst.size() * 2u;
            if (nextCap > 4u * 1024u * 1024u) { // Safety guard: uncompressed chunk <= 262400B
                mz_inflateEnd(&strm);
                outDst.clear();
                return false;
            }
            outDst.resize(nextCap);
        }
        strm.next_out  = outDst.data() + strm.total_out;
        strm.avail_out = static_cast<unsigned int>(outDst.size() - strm.total_out);
        status         = mz_inflate(&strm, MZ_NO_FLUSH);
        if (status == MZ_STREAM_END) {
            break;
        }
        if (status != MZ_OK && status != MZ_BUF_ERROR) {
            mz_inflateEnd(&strm);
            outDst.clear();
            return false;
        }
        if (status == MZ_BUF_ERROR && strm.avail_out > 0) {
            mz_inflateEnd(&strm);
            outDst.clear();
            return false;
        }
    }

    outDst.resize(static_cast<size_t>(strm.total_out));
    mz_inflateEnd(&strm);
    return status == MZ_STREAM_END;
}

void writeRleRun(std::vector<uint8_t>& buf, uint32_t cellValNoLight, uint32_t count) {
    if (count < 16u) {
        const uint32_t packed = cellValNoLight | ((count - 1u) << SC_LIGHT_SHIFT);
        appendLE32(buf, packed);
    } else {
        // count in [16..271]
        const uint32_t packed = cellValNoLight | (15u << SC_LIGHT_SHIFT);
        appendLE32(buf, packed);
        buf.push_back(static_cast<uint8_t>(count - 16u));
    }
}

bool readFileBytes(const std::filesystem::path& path, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return false;
    const std::streamoff sz = ifs.tellg();
    if (sz <= 0) return false;
    outBytes.resize(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    ifs.read(reinterpret_cast<char*>(outBytes.data()), sz);
    return ifs.good();
}

bool writeFileBytesAtomic(const std::filesystem::path& path, const void* data, size_t size) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    std::filesystem::path tmpPath = path;
    tmpPath += ".tmp";

    {
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            log::error("Failed to open temp file for writing: %s", pathToUtf8(tmpPath).c_str());
            return false;
        }
        if (size > 0) {
            ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        }
        ofs.flush();
        if (!ofs.good()) {
            log::error("Failed writing binary file: %s", pathToUtf8(tmpPath).c_str());
            return false;
        }
    }

    std::filesystem::rename(tmpPath, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(tmpPath, path, ec);
        if (ec) {
            log::error("Failed atomic rename %s -> %s: %s",
                       pathToUtf8(tmpPath).c_str(),
                       pathToUtf8(path).c_str(),
                       ec.message().c_str());
            std::filesystem::remove(tmpPath, ec);
            return false;
        }
    }
    return true;
}

std::string toLowerAscii(std::string_view s) {
    std::string out(s.size(), '\0');
    for (size_t i = 0; i < s.size(); ++i) {
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
    }
    return out;
}

bool isSafeRelativeZipPath(std::string_view p) {
    if (p.empty()) return false;
    if (p.front() == '/' || p.front() == '\\') return false;
    if (p.size() >= 2 && p[1] == ':') return false; // Drive letter
    size_t start = 0;
    while (start < p.size()) {
        size_t slash = p.find_first_of("/\\", start);
        if (slash == std::string_view::npos) slash = p.size();
        const std::string_view part = p.substr(start, slash - start);
        if (part == "..") return false;
        start = slash + 1;
    }
    return true;
}

} // namespace

bool compressScChunk16(const ScChunk16& chunk, std::vector<uint8_t>& outDeflated) {
    if (chunk.cells.size() != SC_CHUNK_CELLS) {
        return false;
    }
    std::vector<uint8_t> raw;
    raw.reserve(16384u);

    // 1. Shafts (256 bytes: outer x=0..15, inner z=0..15)
    for (int x = 0; x < SC_CHUNK_X; ++x) {
        for (int z = 0; z < SC_CHUNK_Z; ++z) {
            raw.push_back(chunk.getShaftByte(x, z));
        }
    }

    // 2. RLE cells (outer y=0..255, middle z=0..15, inner x=0..15 — matches TerrainSerializer23.cs)
    uint32_t runCount = 0;
    uint32_t runVal   = 0;
    for (int y = 0; y < SC_CHUNK_Y; ++y) {
        for (int z = 0; z < SC_CHUNK_Z; ++z) {
            for (int x = 0; x < SC_CHUNK_X; ++x) {
                const uint32_t val = scClearLight(chunk.getCell(x, y, z));
                if (runCount == 0u) {
                    runVal   = val;
                    runCount = 1u;
                    continue;
                }
                if (val != runVal) {
                    writeRleRun(raw, runVal, runCount);
                    runVal   = val;
                    runCount = 1u;
                    continue;
                }
                ++runCount;
                if (runCount == 271u) {
                    writeRleRun(raw, runVal, runCount);
                    runCount = 0u;
                }
            }
        }
    }
    if (runCount > 0u) {
        writeRleRun(raw, runVal, runCount);
    }

    if (raw.size() > SC_WORST_CASE_UNCOMPRESSED) {
        log::error("SC chunk RLE buffer exceeded worst-case size (%zu bytes)", raw.size());
        return false;
    }

    return rawDeflateCompress(raw.data(), raw.size(), outDeflated);
}

bool decompressScChunk16(const uint8_t* deflatedData, size_t deflatedSize, ScChunk16& outChunk) {
    std::vector<uint8_t> raw;
    if (!rawDeflateDecompress(deflatedData, deflatedSize, raw)) {
        return false;
    }
    if (raw.size() < SC_CHUNK_SHAFTS) {
        return false;
    }
    if (outChunk.cells.size() != SC_CHUNK_CELLS) {
        outChunk.cells.assign(SC_CHUNK_CELLS, 0u);
    }

    size_t cursor = 0;
    // 1. Shafts (256 bytes: outer x=0..15, inner z=0..15)
    for (int x = 0; x < SC_CHUNK_X; ++x) {
        for (int z = 0; z < SC_CHUNK_Z; ++z) {
            outChunk.shafts[static_cast<size_t>(x * SC_CHUNK_Z + z)] = raw[cursor++];
        }
    }

    // 2. RLE cells (outer y=0..255, middle z=0..15, inner x=0..15)
    int x = 0;
    int y = 0;
    int z = 0;
    while (cursor < raw.size()) {
        if (cursor + 4u > raw.size()) {
            return false;
        }
        const uint32_t packed  = readLE32(raw.data() + cursor);
        const uint32_t runCode = scExtractLight(packed);
        const uint32_t cellVal = scClearLight(packed);
        uint32_t count = 0;
        if (runCode < 15u) {
            count = runCode + 1u;
            cursor += 4u;
        } else {
            if (cursor + 5u > raw.size()) {
                return false;
            }
            count = static_cast<uint32_t>(raw[cursor + 4u]) + 16u;
            cursor += 5u;
        }

        for (uint32_t k = 0; k < count; ++k) {
            if (y >= SC_CHUNK_Y) {
                return false; // Overflow past 65536 cells
            }
            outChunk.setCell(x, y, z, cellVal);
            ++x;
            if (x >= SC_CHUNK_X) {
                x = 0;
                ++z;
                if (z >= SC_CHUNK_Z) {
                    z = 0;
                    ++y;
                }
            }
        }
    }

    return (x == 0 && z == 0 && y == SC_CHUNK_Y);
}

std::string scRegionFileName(int32_t rx, int32_t rz) {
    return "Region " + std::to_string(rx) + "," + std::to_string(rz) + ".dat";
}

bool parseScRegionFileName(std::string_view fileName, int32_t& outRx, int32_t& outRz) {
    // Expected: "Region <rx>,<rz>.dat"
    constexpr std::string_view kPrefix = "Region ";
    constexpr std::string_view kSuffix = ".dat";
    if (fileName.size() <= kPrefix.size() + kSuffix.size()) return false;
    if (fileName.substr(0, kPrefix.size()) != kPrefix) return false;
    if (toLowerAscii(fileName.substr(fileName.size() - kSuffix.size())) != kSuffix) return false;

    const std::string_view body = fileName.substr(kPrefix.size(), fileName.size() - kPrefix.size() - kSuffix.size());
    const size_t comma = body.find(',');
    if (comma == std::string_view::npos) return false;

    const std::string_view sx = body.substr(0, comma);
    const std::string_view sz = body.substr(comma + 1);
    int32_t rx = 0, rz = 0;
    const auto [px, ex] = std::from_chars(sx.data(), sx.data() + sx.size(), rx);
    const auto [pz, ez] = std::from_chars(sz.data(), sz.data() + sz.size(), rz);
    if (ex != std::errc{} || px != sx.data() + sx.size()) return false;
    if (ez != std::errc{} || pz != sz.data() + sz.size()) return false;

    outRx = rx;
    outRz = rz;
    return true;
}

bool readScRegionDirectory(const std::filesystem::path&                     regionPath,
                           std::array<ScRegionDirEntry, SC_REGION_ENTRIES>& outEntries) {
    std::ifstream ifs(regionPath, std::ios::binary);
    if (!ifs.is_open()) return false;

    uint8_t header[SC_REGION_DATA_OFFSET];
    ifs.read(reinterpret_cast<char*>(header), sizeof(header));
    if (!ifs.good()) return false;

    if (readLE32(header) != SC_REGION_MAGIC) {
        return false;
    }

    for (size_t i = 0; i < SC_REGION_ENTRIES; ++i) {
        const size_t off = 4u + i * 8u;
        const int32_t entryOffset = static_cast<int32_t>(readLE32(header + off));
        const int32_t entrySize   = static_cast<int32_t>(readLE32(header + off + 4u));
        if (entrySize < 0 || entrySize > SC_REGION_MAX_ENTRY) {
            return false;
        }
        outEntries[i] = { entryOffset, entrySize };
    }
    return true;
}

bool listScChunksInRegionFile(const std::filesystem::path& regionPath,
                              int32_t                      rx,
                              int32_t                      rz,
                              std::vector<ScChunkCoord2D>& outCoords) {
    std::array<ScRegionDirEntry, SC_REGION_ENTRIES> entries{};
    if (!readScRegionDirectory(regionPath, entries)) {
        return false;
    }

    for (int lz = 0; lz < SC_REGION_CHUNKS; ++lz) {
        for (int lx = 0; lx < SC_REGION_CHUNKS; ++lx) {
            const auto& e = entries[static_cast<size_t>(lx + SC_REGION_CHUNKS * lz)];
            if (e.offset > 0 && e.size > 0) {
                outCoords.push_back({ rx * SC_REGION_CHUNKS + lx, rz * SC_REGION_CHUNKS + lz });
            }
        }
    }
    return true;
}

bool readScChunkFromRegionFile(const std::filesystem::path& regionPath,
                               int                          localX,
                               int                          localZ,
                               ScChunk16&                   outChunk) {
    if (localX < 0 || localX >= SC_REGION_CHUNKS || localZ < 0 || localZ >= SC_REGION_CHUNKS) {
        return false;
    }

    std::ifstream ifs(regionPath, std::ios::binary);
    if (!ifs.is_open()) return false;

    uint8_t magicBuf[4];
    ifs.read(reinterpret_cast<char*>(magicBuf), 4);
    if (!ifs.good() || readLE32(magicBuf) != SC_REGION_MAGIC) {
        return false;
    }

    const size_t entryIdx = static_cast<size_t>(localX + SC_REGION_CHUNKS * localZ);
    ifs.seekg(static_cast<std::streamoff>(4u + entryIdx * 8u), std::ios::beg);
    uint8_t dirBuf[8];
    ifs.read(reinterpret_cast<char*>(dirBuf), 8);
    if (!ifs.good()) return false;

    const int32_t offset = static_cast<int32_t>(readLE32(dirBuf));
    const int32_t size   = static_cast<int32_t>(readLE32(dirBuf + 4));
    if (offset < SC_REGION_DATA_OFFSET || size <= 0 || size > SC_REGION_MAX_ENTRY) {
        return false;
    }

    ifs.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    uint8_t chunkMagic[4];
    ifs.read(reinterpret_cast<char*>(chunkMagic), 4);
    if (!ifs.good() || readLE32(chunkMagic) != SC_REGION_CHUNK_MAGIC) {
        return false;
    }

    std::vector<uint8_t> compressed(static_cast<size_t>(size));
    ifs.read(reinterpret_cast<char*>(compressed.data()), static_cast<std::streamsize>(size));
    if (!ifs.good()) return false;

    return decompressScChunk16(compressed.data(), compressed.size(), outChunk);
}

bool ScRegionFileBuffer::load(const std::filesystem::path& regionPath) {
    for (auto& slot : m_compressedChunks) {
        slot.clear();
    }

    std::vector<uint8_t> fileBytes;
    if (!readFileBytes(regionPath, fileBytes)) {
        return false;
    }
    if (fileBytes.size() < static_cast<size_t>(SC_REGION_DATA_OFFSET)) {
        return false;
    }
    if (readLE32(fileBytes.data()) != SC_REGION_MAGIC) {
        log::error("Invalid SC region magic in %s", pathToUtf8(regionPath).c_str());
        return false;
    }

    for (size_t i = 0; i < SC_REGION_ENTRIES; ++i) {
        const size_t off          = 4u + i * 8u;
        const int32_t entryOffset = static_cast<int32_t>(readLE32(fileBytes.data() + off));
        const int32_t entrySize   = static_cast<int32_t>(readLE32(fileBytes.data() + off + 4u));
        if (entryOffset <= 0 || entrySize == 0) {
            continue;
        }
        if (entryOffset < SC_REGION_DATA_OFFSET || entrySize < 0 || entrySize > SC_REGION_MAX_ENTRY) {
            log::error("Corrupt SC region directory entry %zu in %s", i, pathToUtf8(regionPath).c_str());
            return false;
        }
        const size_t chunkPos = static_cast<size_t>(entryOffset);
        const size_t chunkEnd = chunkPos + 4u + static_cast<size_t>(entrySize);
        if (chunkEnd > fileBytes.size()) {
            log::error("Truncated SC region chunk %zu in %s", i, pathToUtf8(regionPath).c_str());
            return false;
        }
        if (readLE32(fileBytes.data() + chunkPos) != SC_REGION_CHUNK_MAGIC) {
            log::error("Invalid SC chunk magic at entry %zu in %s", i, pathToUtf8(regionPath).c_str());
            return false;
        }
        m_compressedChunks[i].assign(fileBytes.begin() + static_cast<ptrdiff_t>(chunkPos + 4u),
                                     fileBytes.begin() + static_cast<ptrdiff_t>(chunkEnd));
    }
    return true;
}

bool ScRegionFileBuffer::saveAtomic(const std::filesystem::path& regionPath) const {
    std::array<ScRegionDirEntry, SC_REGION_ENTRIES> entries{};
    int64_t nextOffset = SC_REGION_DATA_OFFSET;

    for (size_t i = 0; i < SC_REGION_ENTRIES; ++i) {
        const auto& payload = m_compressedChunks[i];
        if (payload.empty()) continue;
        if (payload.size() > static_cast<size_t>(SC_REGION_MAX_ENTRY)) {
            log::error("SC chunk compressed size (%zu) exceeds limit", payload.size());
            return false;
        }
        entries[i].offset = static_cast<int32_t>(nextOffset);
        entries[i].size   = static_cast<int32_t>(payload.size());
        nextOffset += static_cast<int64_t>(payload.size()) + 4 + SC_REGION_EXTRA_SPACE;
    }

    if (nextOffset > SC_REGION_MAX_FILE) {
        log::error("SC region file size (%lld) exceeds 256 MB limit", static_cast<long long>(nextOffset));
        return false;
    }

    std::vector<uint8_t> out(static_cast<size_t>(nextOffset), 0u);
    writeLE32(out.data(), SC_REGION_MAGIC);

    for (size_t i = 0; i < SC_REGION_ENTRIES; ++i) {
        const size_t dirOff = 4u + i * 8u;
        writeLE32(out.data() + dirOff, static_cast<uint32_t>(entries[i].offset));
        writeLE32(out.data() + dirOff + 4u, static_cast<uint32_t>(entries[i].size));

        if (entries[i].offset > 0 && entries[i].size > 0) {
            const size_t dst = static_cast<size_t>(entries[i].offset);
            writeLE32(out.data() + dst, SC_REGION_CHUNK_MAGIC);
            std::memcpy(out.data() + dst + 4u, m_compressedChunks[i].data(), m_compressedChunks[i].size());
        }
    }

    return writeFileBytesAtomic(regionPath, out.data(), out.size());
}

bool ScRegionFileBuffer::hasChunk(int localX, int localZ) const noexcept {
    if (localX < 0 || localX >= SC_REGION_CHUNKS || localZ < 0 || localZ >= SC_REGION_CHUNKS) {
        return false;
    }
    return !m_compressedChunks[entryIndex(localX, localZ)].empty();
}

bool ScRegionFileBuffer::readChunk(int localX, int localZ, ScChunk16& outChunk) const {
    if (!hasChunk(localX, localZ)) return false;
    const auto& payload = m_compressedChunks[entryIndex(localX, localZ)];
    return decompressScChunk16(payload.data(), payload.size(), outChunk);
}

bool ScRegionFileBuffer::writeChunk(int localX, int localZ, const ScChunk16& chunk) {
    if (localX < 0 || localX >= SC_REGION_CHUNKS || localZ < 0 || localZ >= SC_REGION_CHUNKS) {
        return false;
    }
    std::vector<uint8_t> compressed;
    if (!compressScChunk16(chunk, compressed)) {
        return false;
    }
    m_compressedChunks[entryIndex(localX, localZ)] = std::move(compressed);
    return true;
}

uint32_t ScRegionFileBuffer::chunkCount() const noexcept {
    uint32_t count = 0;
    for (const auto& slot : m_compressedChunks) {
        if (!slot.empty()) ++count;
    }
    return count;
}

bool isScWorldArchiveFile(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return false;
    const std::string ext = toLowerAscii(pathToUtf8(path.extension()));
    return ext == ".scworld";
}

bool peekScWorldArchiveMeta(const std::filesystem::path& scworldPath,
                            ScProjectMeta&               outMeta,
                            uint32_t*                    outRegionCount) {
    if (outRegionCount) *outRegionCount = 0;
    std::vector<uint8_t> zipBytes;
    if (!readFileBytes(scworldPath, zipBytes)) {
        return false;
    }

    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, zipBytes.data(), zipBytes.size(), 0)) {
        return false;
    }

    const mz_uint numFiles = mz_zip_reader_get_num_files(&zip);
    int projectIdx = -1;
    uint32_t regionCount = 0;

    for (mz_uint i = 0; i < numFiles; ++i) {
        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&zip, i, &st) || st.m_is_directory) continue;

        std::string name(st.m_filename);
        std::replace(name.begin(), name.end(), '\\', '/');
        const size_t slash = name.find_last_of('/');
        const std::string base = (slash == std::string::npos) ? name : name.substr(slash + 1);

        if (projectIdx < 0 && toLowerAscii(base) == "project.xml") {
            projectIdx = static_cast<int>(i);
        } else {
            int32_t rx = 0, rz = 0;
            if (parseScRegionFileName(base, rx, rz)) {
                ++regionCount;
            }
        }
    }

    if (outRegionCount) *outRegionCount = regionCount;

    if (projectIdx < 0) {
        mz_zip_reader_end(&zip);
        return false;
    }

    size_t xmlSize = 0;
    void*  xmlPtr  = mz_zip_reader_extract_to_heap(&zip, static_cast<mz_uint>(projectIdx), &xmlSize, 0);
    mz_zip_reader_end(&zip);
    if (!xmlPtr || xmlSize == 0) {
        if (xmlPtr) mz_free(xmlPtr);
        return false;
    }

    const bool ok = parseScProjectXml(std::string_view(static_cast<const char*>(xmlPtr), xmlSize), outMeta);
    mz_free(xmlPtr);
    return ok;
}

bool unpackScWorldArchive(const std::filesystem::path& scworldPath,
                          const std::filesystem::path& destWorldDir) {
    std::vector<uint8_t> zipBytes;
    if (!readFileBytes(scworldPath, zipBytes)) {
        log::error("Failed to read .scworld archive: %s", pathToUtf8(scworldPath).c_str());
        return false;
    }

    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, zipBytes.data(), zipBytes.size(), 0)) {
        log::error("Invalid ZIP structure in .scworld archive: %s", pathToUtf8(scworldPath).c_str());
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(destWorldDir, ec);

    const mz_uint numFiles = mz_zip_reader_get_num_files(&zip);
    bool extractedProjectXml = false;

    for (mz_uint i = 0; i < numFiles; ++i) {
        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
        if (st.m_is_directory || st.m_uncomp_size == 0) continue;

        std::string entryName(st.m_filename);
        std::replace(entryName.begin(), entryName.end(), '\\', '/');
        if (!isSafeRelativeZipPath(entryName)) {
            log::warn("Skipping unsafe ZIP path in .scworld: %s", entryName.c_str());
            continue;
        }

        const size_t slash = entryName.find_last_of('/');
        const std::string baseName = (slash == std::string::npos) ? entryName : entryName.substr(slash + 1);

        // Matches WorldsManager.UnpackWorld: any file starting with "Region" goes under Regions/
        std::filesystem::path outPath;
        if (baseName.rfind("Region", 0) == 0 && entryName.rfind("EmbeddedContent/", 0) != 0) {
            outPath = destWorldDir / "Regions" / pathFromUtf8(baseName);
        } else {
            outPath = destWorldDir / pathFromUtf8(entryName);
        }

        size_t extractedSize = 0;
        void*  extractedPtr  = mz_zip_reader_extract_to_heap(&zip, i, &extractedSize, 0);
        if (!extractedPtr) {
            log::error("Failed extracting '%s' from %s", entryName.c_str(), pathToUtf8(scworldPath).c_str());
            mz_zip_reader_end(&zip);
            return false;
        }

        const bool wrote = writeFileBytesAtomic(outPath, extractedPtr, extractedSize);
        mz_free(extractedPtr);
        if (!wrote) {
            mz_zip_reader_end(&zip);
            return false;
        }

        if (toLowerAscii(baseName) == "project.xml") {
            extractedProjectXml = true;
        }
    }

    mz_zip_reader_end(&zip);
    if (!extractedProjectXml) {
        log::error(".scworld archive missing Project.xml: %s", pathToUtf8(scworldPath).c_str());
        return false;
    }
    return true;
}

bool packScWorldArchive(const std::filesystem::path& srcWorldDir,
                        const std::filesystem::path& outScworldPath) {
    std::error_code ec;
    if (!std::filesystem::is_directory(srcWorldDir, ec)) {
        log::error("packScWorldArchive: source directory missing: %s", pathToUtf8(srcWorldDir).c_str());
        return false;
    }

    mz_zip_archive zip{};
    if (!mz_zip_writer_init_heap(&zip, 0, 0)) {
        log::error("packScWorldArchive: mz_zip_writer_init_heap failed");
        return false;
    }

    uint32_t fileCount = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(srcWorldDir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;

        const std::string ext = toLowerAscii(pathToUtf8(entry.path().extension()));
        if (ext == ".tmp" || ext == ".bak" || ext == ".snapshot") continue;

        const std::filesystem::path relPath = std::filesystem::relative(entry.path(), srcWorldDir, ec);
        if (ec) continue;

        std::string zipEntryName = pathToUtf8(relPath);
        std::replace(zipEntryName.begin(), zipEntryName.end(), '\\', '/');
        const std::string baseName = pathToUtf8(entry.path().filename());
        if (baseName.rfind("Region", 0) == 0 && zipEntryName.rfind("EmbeddedContent/", 0) != 0) {
            zipEntryName = "Regions/" + baseName;
        }

        std::vector<uint8_t> bytes;
        if (!readFileBytes(entry.path(), bytes)) {
            log::error("packScWorldArchive: failed reading %s", pathToUtf8(entry.path()).c_str());
            mz_zip_writer_end(&zip);
            return false;
        }

        if (!mz_zip_writer_add_mem(&zip, zipEntryName.c_str(), bytes.data(), bytes.size(),
                                   static_cast<mz_uint>(MZ_DEFAULT_LEVEL))) {
            log::error("packScWorldArchive: failed adding '%s' to ZIP", zipEntryName.c_str());
            mz_zip_writer_end(&zip);
            return false;
        }
        ++fileCount;
    }

    if (fileCount == 0) {
        log::error("packScWorldArchive: no files found in %s", pathToUtf8(srcWorldDir).c_str());
        mz_zip_writer_end(&zip);
        return false;
    }

    void*  outZipBuf  = nullptr;
    size_t outZipSize = 0;
    if (!mz_zip_writer_finalize_heap_archive(&zip, &outZipBuf, &outZipSize)) {
        log::error("packScWorldArchive: failed finalizing ZIP archive");
        mz_zip_writer_end(&zip);
        return false;
    }
    mz_zip_writer_end(&zip);

    const bool wrote = writeFileBytesAtomic(outScworldPath, outZipBuf, outZipSize);
    mz_free(outZipBuf);
    return wrote;
}

} // namespace voxel
