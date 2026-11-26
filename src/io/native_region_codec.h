#pragma once

#include "io/block_codec.h"
#include "io/world_codec.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace voxel {

// Native engine region format (.vxr V1):
//   saves/<world>/world.meta
//   saves/<world>/regions/r.<rx>.<rz>.vxr
// Each region covers 16x16 horizontal 32^3 chunk columns (512x512 blocks, matching MC Anvil!)
// across 16 vertical layers (cy in [-2..13], y in [-64..447]) = 4096 chunk slots per file.
class NativeRegionCodec final : public IVoxelWorldCodec {
public:
    static constexpr int      REGION_SPAN       = 16;
    static constexpr int      REGION_MIN_CY     = -2;
    static constexpr int      REGION_LAYERS_Y   = 16;
    static constexpr uint32_t REGION_SLOT_COUNT =
        static_cast<uint32_t>(REGION_SPAN * REGION_SPAN * REGION_LAYERS_Y);

    NativeRegionCodec() = default;
    ~NativeRegionCodec() override;

    std::string       formatId() const override { return "voxel_native"; }
    std::string       displayName() const override { return "Voxel Engine Native (.vxr)"; }
    CodecCapabilities capabilities() const override { return { true, true, false, true }; }

    bool probePath(const std::filesystem::path& path) const override;

    bool open(const std::filesystem::path& path,
              const BlockRegistry&         registry,
              WorldMetadata&               ioMeta,
              bool                         createIfMissing) override;
    void close() override;

    bool saveMetadata(const WorldMetadata& meta) override;

    bool hasChunk32(const ChunkCoord& coord) const override;
    bool readChunk32(const ChunkCoord& coord, ChunkVoxelData& outChunk) override;
    bool writeChunk32(const ChunkCoord& coord, const ChunkVoxelData& chunk) override;

    std::vector<ChunkCoord> listStoredChunks() const override;
    void flush() override;

    // Static metadata helpers (used by save browser without opening region files)
    static bool readMetadataFile(const std::filesystem::path& metaPath, WorldMetadata& outMeta);
    static bool writeMetadataFileAtomic(const std::filesystem::path& metaPath, const WorldMetadata& meta);

private:
    struct VxrHeader {
        char     magic[4]    = { 'V', 'X', 'R', '1' };
        uint32_t version     = 1;
        int32_t  minChunkY   = REGION_MIN_CY;
        uint32_t layerCountY = REGION_LAYERS_Y;
        uint8_t  reserved[48]{};
    };
    static_assert(sizeof(VxrHeader) == 64);

    struct VxrSlotEntry {
        uint64_t fileOffset       = 0;
        uint32_t compressedSize   = 0;
        uint32_t uncompressedSize = 0;
    };
    static_assert(sizeof(VxrSlotEntry) == 16);

    struct RegionKey {
        int32_t rx = 0;
        int32_t rz = 0;
        bool operator==(const RegionKey& o) const noexcept { return rx == o.rx && rz == o.rz; }
    };

    struct RegionKeyHash {
        size_t operator()(const RegionKey& k) const noexcept {
            const uint64_t a = static_cast<uint64_t>(static_cast<uint32_t>(k.rx));
            const uint64_t b = static_cast<uint64_t>(static_cast<uint32_t>(k.rz));
            return static_cast<size_t>((a << 32) ^ b);
        }
    };

    struct RegionHandle {
        mutable std::mutex                           ioMutex;
        std::filesystem::path                        filePath;
        bool                                         existsOnDisk = false;
        bool                                         fileOpen     = false;
        std::fstream                                 stream;
        uint64_t                                     fileSize     = 0;
        VxrHeader                                    header{};
        std::array<VxrSlotEntry, REGION_SLOT_COUNT>  slots{};
    };

    static bool     computeSlotIndex(const ChunkCoord& coord,
                                     int32_t           minChunkY,
                                     uint32_t          layerCountY,
                                     uint32_t&         outSlotIdx) noexcept;
    std::filesystem::path regionFilePath(int32_t rx, int32_t rz) const;
    std::shared_ptr<RegionHandle> getOrOpenRegion(int32_t rx, int32_t rz, bool createIfMissing) const;
    bool ensureRegionFileCreatedLocked(RegionHandle& handle) const;

    bool encodeChunkPayload(const ChunkVoxelData& chunk, std::vector<uint8_t>& outRaw) const;
    bool decodeChunkPayload(const uint8_t* raw, size_t rawSize, ChunkVoxelData& outChunk) const;

    std::filesystem::path m_worldDir;
    std::filesystem::path m_regionsDir;
    const BlockRegistry*  m_registry = nullptr;
    BlockMapper           m_blockMapper;
    bool                  m_isOpen   = false;

    mutable std::mutex                                                      m_regionsMutex;
    mutable std::unordered_map<RegionKey, std::shared_ptr<RegionHandle>, RegionKeyHash> m_regions;
};

} // namespace voxel
