#pragma once

#include "core/types.h"
#include "io/sc_project_xml.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace voxel {

constexpr int      SC_CHUNK_X            = 16;
constexpr int      SC_CHUNK_Y            = 256;
constexpr int      SC_CHUNK_Z            = 16;
constexpr size_t   SC_CHUNK_SHAFTS       = static_cast<size_t>(SC_CHUNK_X * SC_CHUNK_Z);               // 256
constexpr size_t   SC_CHUNK_CELLS        = static_cast<size_t>(SC_CHUNK_X * SC_CHUNK_Y * SC_CHUNK_Z);  // 65536
constexpr int      SC_REGION_CHUNKS      = 16;
constexpr size_t   SC_REGION_ENTRIES     = static_cast<size_t>(SC_REGION_CHUNKS * SC_REGION_CHUNKS);   // 256
constexpr uint32_t SC_REGION_MAGIC       = 0x314E4752u; // FourCC "RGN1"
constexpr uint32_t SC_REGION_CHUNK_MAGIC = 0x314B4843u; // FourCC "CHK1"
constexpr int32_t  SC_REGION_DATA_OFFSET = 2052;        // 4B magic + 256 * 8B directory
constexpr int32_t  SC_REGION_EXTRA_SPACE = 1024;        // Matches RegionFileStorage::ExtraSpaceBytes
constexpr int32_t  SC_REGION_MAX_ENTRY   = 1048576;     // 1 MB per compressed chunk
constexpr int32_t  SC_REGION_MAX_FILE    = 268435456;   // 256 MB per region file

struct ScChunkCoord2D {
    int32_t x = 0;
    int32_t z = 0;

    bool operator==(const ScChunkCoord2D& o) const noexcept {
        return x == o.x && z == o.z;
    }
};

struct ScChunkCoord2DHash {
    size_t operator()(const ScChunkCoord2D& c) const noexcept {
        const uint64_t ux = static_cast<uint64_t>(static_cast<uint32_t>(c.x));
        const uint64_t uz = static_cast<uint64_t>(static_cast<uint32_t>(c.z));
        uint64_t h = (ux << 32) ^ uz;
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdULL;
        h ^= h >> 33;
        return static_cast<size_t>(h);
    }
};

// Survivalcraft 2.4 16x256x16 terrain chunk (matches TerrainChunk::Cells and Shafts layout).
// Cells are heap-backed (256 KB) so ScChunk16 is safe to allocate on worker thread stacks.
struct ScChunk16 {
    // Indexed by [x * 16 + z]: high 4 bits = temperature (0..15), low 4 bits = humidity (0..15)
    std::array<uint8_t, SC_CHUNK_SHAFTS> shafts{};
    // Indexed by [y + x * 256 + z * 4096], always SC_CHUNK_CELLS (65536) elements
    std::vector<uint32_t>                cells;

    ScChunk16() : cells(SC_CHUNK_CELLS, 0u) {
        shafts.fill(0x88u); // Temperate default: temperature=8, humidity=8
    }

    void reset() {
        shafts.fill(0x88u);
        cells.assign(SC_CHUNK_CELLS, 0u);
    }

    [[nodiscard]] static constexpr size_t cellIndex(int x, int y, int z) noexcept {
        return static_cast<size_t>(y + x * SC_CHUNK_Y + z * SC_CHUNK_Y * SC_CHUNK_X);
    }

    [[nodiscard]] uint32_t getCell(int x, int y, int z) const noexcept {
        return cells[cellIndex(x, y, z)];
    }

    void setCell(int x, int y, int z, uint32_t value) noexcept {
        cells[cellIndex(x, y, z)] = value;
    }

    [[nodiscard]] uint8_t getShaftByte(int x, int z) const noexcept {
        return shafts[static_cast<size_t>(x * SC_CHUNK_Z + z)];
    }

    void setShaft(int x, int z, uint8_t temperature, uint8_t humidity) noexcept {
        shafts[static_cast<size_t>(x * SC_CHUNK_Z + z)] =
            static_cast<uint8_t>(((temperature & 0xFu) << 4) | (humidity & 0xFu));
    }
};

struct ScRegionDirEntry {
    int32_t offset = 0;
    int32_t size   = 0;
};

// Chunk-level RLE + Raw Deflate (RFC 1951, no zlib header) codec
bool compressScChunk16(const ScChunk16& chunk, std::vector<uint8_t>& outDeflated);
bool decompressScChunk16(const uint8_t* deflatedData, size_t deflatedSize, ScChunk16& outChunk);

// Region filename utilities ("Region {rx},{rz}.dat")
std::string scRegionFileName(int32_t rx, int32_t rz);
bool        parseScRegionFileName(std::string_view fileName, int32_t& outRx, int32_t& outRz);

// Direct region file queries (UTF-8 path safe)
bool readScRegionDirectory(const std::filesystem::path&             regionPath,
                           std::array<ScRegionDirEntry, SC_REGION_ENTRIES>& outEntries);
bool listScChunksInRegionFile(const std::filesystem::path& regionPath,
                              int32_t                      rx,
                              int32_t                      rz,
                              std::vector<ScChunkCoord2D>& outCoords);
bool readScChunkFromRegionFile(const std::filesystem::path& regionPath,
                               int                          localX,
                               int                          localZ,
                               ScChunk16&                   outChunk);

// In-memory RGN1 container supporting lossless chunk patching (untouched chunks stay byte-identical)
class ScRegionFileBuffer {
public:
    bool load(const std::filesystem::path& regionPath);
    bool saveAtomic(const std::filesystem::path& regionPath) const;

    [[nodiscard]] bool hasChunk(int localX, int localZ) const noexcept;
    bool               readChunk(int localX, int localZ, ScChunk16& outChunk) const;
    bool               writeChunk(int localX, int localZ, const ScChunk16& chunk);
    [[nodiscard]] uint32_t chunkCount() const noexcept;

private:
    static constexpr size_t entryIndex(int localX, int localZ) noexcept {
        return static_cast<size_t>(localX + SC_REGION_CHUNKS * localZ);
    }

    std::array<std::vector<uint8_t>, SC_REGION_ENTRIES> m_compressedChunks;
};

// .scworld single-file ZIP archive helpers (compatible with WorldsManager.PackWorld / UnpackWorld)
bool isScWorldArchiveFile(const std::filesystem::path& path);
bool peekScWorldArchiveMeta(const std::filesystem::path& scworldPath,
                            ScProjectMeta&               outMeta,
                            uint32_t*                    outRegionCount = nullptr);
bool unpackScWorldArchive(const std::filesystem::path& scworldPath,
                          const std::filesystem::path& destWorldDir);
bool packScWorldArchive(const std::filesystem::path& srcWorldDir,
                        const std::filesystem::path& outScworldPath);

} // namespace voxel
