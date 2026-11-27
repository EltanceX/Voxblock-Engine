#pragma once

#include "assets/block_registry.h"
#include "io/sc_block_map.h"
#include "io/sc_project_xml.h"
#include "io/sc_region.h"
#include "io/world_codec.h"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace voxel {

struct SurvivalcraftSaveInfo {
    std::filesystem::path path;             // World directory OR .scworld file
    std::string           entryName;        // Folder name or .scworld filename
    std::string           worldName;        // From Project.xml GameInfo/WorldName
    std::string           version;          // e.g. "2.4"
    std::string           apiVersion;       // e.g. "1.9.5.1"
    std::string           gameMode;         // e.g. "Survival", "Creative"
    uint32_t              regionCount  = 0;
    bool                  isScWorldZip = false;
    glm::vec3             spawnPos     = { 0.0f, 80.0f, 0.0f };
};

struct ScExportOptions {
    std::string exportWorldName = "VoxelEngine_SC";
    std::string gameMode        = "Creative"; // "Creative" or "Survival"
    int32_t     yOffset         = 0;          // 0: direct y=[0..255]; +64: shift [-64..191] -> [0..255]
    bool        packAsScWorld   = false;      // If true, dstPath is written as a .scworld ZIP archive
};

// Survivalcraft 2.4 (API 1.9.5.1) world codec supporting both directory saves
// (Project.xml + Regions/Region rx,rz.dat) and single-file .scworld ZIP archives.
class SurvivalcraftCodec final : public IVoxelWorldCodec {
public:
    using ChunkLookupFn = std::function<bool(const ChunkCoord&, ChunkVoxelData&)>;

    static constexpr int ENGINE_MIN_CY = 0; // y = 0
    static constexpr int ENGINE_MAX_CY = 7; // y = 255 (8 vertical 32-high layers)

    SurvivalcraftCodec() = default;
    ~SurvivalcraftCodec() override;

    std::string       formatId() const override { return "survivalcraft_23"; }
    std::string       displayName() const override { return "Survivalcraft 2.4 (Regions & .scworld)"; }
    CodecCapabilities capabilities() const override { return { true, true, true, true }; }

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

    // Metadata & save discovery helpers (supports both world directories and .scworld files)
    static bool readSaveMetadata(const std::filesystem::path& scPath,
                                 WorldMetadata&               outMeta,
                                 ScProjectMeta*               outScMeta      = nullptr,
                                 uint32_t*                    outRegionCount = nullptr);

    static std::vector<SurvivalcraftSaveInfo> scanSurvivalcraftSaves(const std::filesystem::path& scSavesRoot);

    // 8-thread bulk importer: converts Survivalcraft directory or .scworld -> engine native .vxr save,
    // recording sourceArchiveDir in world.meta for non-destructive Patch Export.
    static bool importSaveToNative(const std::filesystem::path& scSourcePath,
                                   const std::filesystem::path& dstNativeDir,
                                   const BlockRegistry&         registry,
                                   WorldMetadata&               outMeta,
                                   ImportExportStats&           outStats);

    // Mode A: Standalone new Survivalcraft 2.4 export (directory or .scworld).
    static bool exportStandaloneSave(const std::vector<ChunkCoord>& chunkCoords,
                                     const ChunkLookupFn&           readChunk,
                                     const WorldMetadata&           meta,
                                     const ScExportOptions&         options,
                                     const std::filesystem::path&   dstPath,
                                     ImportExportStats&             outStats);

    // Mode B: Non-destructive voxel-diff patch export (directory or .scworld).
    // Never modifies srcScPath; preserves entities, inventories, wiring, shafts & untouched 32-bit cells.
    static bool exportPatchSave(const std::filesystem::path&   srcScPath,
                                const std::filesystem::path&   dstPath,
                                const std::vector<ChunkCoord>& editedChunks,
                                const ChunkLookupFn&           readChunk,
                                const ScExportOptions&         options,
                                ImportExportStats&             outStats);

private:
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

    struct ScRegionCacheEntry {
        bool               existsOnDisk = false;
        ScRegionFileBuffer buffer;
    };

    std::shared_ptr<const ScRegionCacheEntry> getRegion(int32_t rx, int32_t rz) const;
    std::shared_ptr<const ScChunk16>          getColumnCached(int32_t scX, int32_t scZ) const;

    std::filesystem::path m_sourcePath;
    std::filesystem::path m_worldDir;
    std::filesystem::path m_regionsDir;
    std::filesystem::path m_tempUnpackDir; // Non-empty when opened directly from a .scworld archive
    ScBlockMap            m_blockMap;
    bool                  m_isOpen = false;

    mutable std::mutex                                                                        m_regionsMutex;
    mutable std::unordered_map<RegionKey, std::shared_ptr<ScRegionCacheEntry>, RegionKeyHash> m_regions;

    static constexpr size_t MAX_COLUMN_CACHE = 128u;
    mutable std::mutex                                                                         m_colCacheMutex;
    mutable std::unordered_map<ScChunkCoord2D, std::shared_ptr<const ScChunk16>, ScChunkCoord2DHash> m_colCache;
    mutable std::deque<ScChunkCoord2D>                                                         m_colCacheOrder;
};

} // namespace voxel
