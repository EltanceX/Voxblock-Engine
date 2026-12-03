#pragma once

#include "assets/block_registry.h"
#include "io/nbt.h"
#include "io/world_codec.h"
#include "voxel/block_model.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace voxel {

struct MinecraftSaveInfo {
    std::filesystem::path directory;
    std::string           folderName;
    std::string           levelName;
    int32_t               dataVersion  = 0;
    uint32_t              regionCount  = 0;
    glm::vec3             spawnPos     = { 0.0f, 80.0f, 0.0f };
    int64_t               lastPlayedMs = 0;
};

// Minecraft Java Edition 1.18 - 1.21 Anvil (.mca + level.dat) codec.
// Supports reading/importing (M8) as well as standalone & non-destructive patch export (M9).
class MinecraftAnvilCodec final : public IVoxelWorldCodec {
public:
    using ChunkLookupFn = std::function<bool(const ChunkCoord&, ChunkVoxelData&)>;

    static constexpr int32_t MC_1_20_1_DATA_VERSION = 3465;
    static constexpr int32_t MC_ANVIL_VERSION       = 19133;
    static constexpr int     MC_REGION_CHUNKS       = 32; // 32x32 16-wide MC columns = 512x512 blocks
    static constexpr int     ENGINE_MIN_CY          = -2; // y = -64 (secY = -4)
    static constexpr int     ENGINE_MAX_CY          = 9;  // y = 319 (secY = 19)

    MinecraftAnvilCodec() = default;
    ~MinecraftAnvilCodec() override;

    std::string       formatId() const override { return "minecraft_anvil"; }
    std::string       displayName() const override { return "Minecraft Java Anvil 1.18-1.21 (.mca)"; }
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

    // Helpers for scanning MC saves & smart blockstate mapping
    static bool readLevelDatMetadata(const std::filesystem::path& mcSaveDir,
                                     WorldMetadata&               outMeta,
                                     int32_t*                     outDataVersion = nullptr);

    static std::vector<MinecraftSaveInfo> scanMinecraftSaves(const std::filesystem::path& mcSavesRoot);

    static BlockId mapMinecraftBlockState(std::string_view     mcName,
                                          const NbtValue*      properties,
                                          const BlockRegistry& registry,
                                          bool*                outMapped = nullptr);

    // Translates an engine BlockId (engine:*) to a canonical Minecraft 1.20.1 (DV 3465) blockstate name (minecraft:*).
    static std::string toMinecraftBlockName(BlockId id, const BlockRegistry& registry);

    // Phase B3: Returns true if canonical MC 1.20.1 export Properties depend on 6 surrounding neighbors
    // (stairs corner shape, fence/wall/pane connections, fence_gate in_wall).
    static bool needsDynamicExportNeighbors(BlockId id, const BlockRegistry& registry) noexcept;

    // Phase B3: Full MC 1.20.1 bidirectional blockstate export (base name + NBT Properties compound,
    // or canonical bracketed string for .schem). When optNeighbors is supplied, dynamic neighbor properties
    // (stairs[shape], fence/pane[north/east/south/west], wall[north/east/south/west/up], fence_gate[in_wall])
    // are computed to match vanilla Minecraft 1.20.1 exactly.
    static void        toMinecraftBlockState(BlockId                    id,
                                             const BlockRegistry&       registry,
                                             std::string&               outMcName,
                                             NbtCompound&               outProperties,
                                             const BlockModelNeighbors* optNeighbors = nullptr);
    static std::string formatMinecraftBlockStateString(std::string_view   mcName,
                                                       const NbtCompound& properties);
    static std::string toMinecraftBlockStateString(BlockId                    id,
                                                   const BlockRegistry&       registry,
                                                   const BlockModelNeighbors* optNeighbors = nullptr);

    // Fast multithreaded bulk importer: converts all region/*.mca into engine native .vxr save,
    // preserving sourceArchiveDir in world.meta for M9 non-destructive patch export.
    static bool importSaveToNative(const std::filesystem::path& mcSaveDir,
                                   const std::filesystem::path& dstNativeDir,
                                   const BlockRegistry&         registry,
                                   WorldMetadata&               outMeta,
                                   ImportExportStats&           outStats);

    // M9 Mode A: Standalone new MC 1.20.1 save export (DataVersion=3465, Status="minecraft:full", isLightOn=0).
    static bool exportStandaloneSave(const std::vector<ChunkCoord>& chunkCoords,
                                     const ChunkLookupFn&           readChunk,
                                     const BlockRegistry&           registry,
                                     const WorldMetadata&           meta,
                                     const std::string&             exportLevelName,
                                     const std::filesystem::path&   dstMcSaveDir,
                                     ImportExportStats&             outStats);

    // M9 Mode B: Non-destructive patch export. Copies srcMcSaveDir -> dstMcSaveDir (never modifies source!),
    // performs voxel-level diff patching on edited chunks to preserve original stairs/chests/entities/biomes.
    static bool exportPatchSave(const std::filesystem::path&   srcMcSaveDir,
                                const std::filesystem::path&   dstMcSaveDir,
                                const std::vector<ChunkCoord>& editedChunks,
                                const ChunkLookupFn&           readChunk,
                                const BlockRegistry&           registry,
                                const std::string&             exportLevelName,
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

    struct McaRegionCache {
        bool                 existsOnDisk = false;
        std::vector<uint8_t> rawFile; // Whole .mca read-only in memory (typically 1-8 MB)
    };

    std::shared_ptr<const McaRegionCache> getRegion(int32_t rx, int32_t rz) const;

    std::filesystem::path m_mcSaveDir;
    std::filesystem::path m_regionDir;
    const BlockRegistry*  m_registry = nullptr;
    bool                  m_isOpen   = false;

    mutable std::mutex                                                                    m_regionsMutex;
    mutable std::unordered_map<RegionKey, std::shared_ptr<McaRegionCache>, RegionKeyHash> m_regions;
};

} // namespace voxel
