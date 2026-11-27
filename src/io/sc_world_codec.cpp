#include "io/sc_world_codec.h"
#include "core/log.h"
#include "io/native_region_codec.h"
#include "voxel/chunk.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <set>
#include <thread>
#include <unordered_set>

namespace voxel {

namespace {

std::atomic<uint64_t> g_tempDirSeq{ 1 };

std::filesystem::path makeUniqueTempDir(std::string_view prefix) {
    std::error_code ec;
    std::filesystem::path base = std::filesystem::temp_directory_path(ec);
    if (ec || base.empty()) {
        base = std::filesystem::current_path(ec);
    }
    const auto nowTicks = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const uint64_t seq = g_tempDirSeq.fetch_add(1, std::memory_order_relaxed);
    const std::string dirName =
        std::string(prefix) + "_" + std::to_string(nowTicks) + "_" + std::to_string(seq);
    return base / pathFromUtf8(dirName);
}

class ScopedTempDir {
public:
    ScopedTempDir() = default;
    explicit ScopedTempDir(std::filesystem::path dir) : m_dir(std::move(dir)) {}
    ~ScopedTempDir() { cleanup(); }

    ScopedTempDir(const ScopedTempDir&)            = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    void reset(std::filesystem::path dir) {
        cleanup();
        m_dir = std::move(dir);
    }

    const std::filesystem::path& path() const noexcept { return m_dir; }

    void cleanup() {
        if (!m_dir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(m_dir, ec);
            m_dir.clear();
        }
    }

private:
    std::filesystem::path m_dir;
};

uint32_t countRegionFilesInDir(const std::filesystem::path& regionsDir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(regionsDir, ec)) return 0;
    uint32_t count = 0;
    for (const auto& ent : std::filesystem::directory_iterator(regionsDir, ec)) {
        if (ec) break;
        if (!ent.is_regular_file(ec)) continue;
        int32_t rx = 0, rz = 0;
        if (parseScRegionFileName(pathToUtf8(ent.path().filename()), rx, rz)) {
            ++count;
        }
    }
    return count;
}

void fillWorldMetadataFromSc(const ScProjectMeta& scMeta, WorldMetadata& outMeta) {
    outMeta.worldName                = scMeta.worldName.empty() ? "Survivalcraft World" : scMeta.worldName;
    outMeta.sourceFormat             = "survivalcraft_23";
    outMeta.terrainParams.seed       = scMeta.worldSeed;
    outMeta.terrainParams.seaLevel   = std::clamp(scMeta.terrainLevel, 16, 128);
    outMeta.allowProceduralFallback  = false;

    const glm::vec3 baseSpawn = scMeta.hasGlobalSpawnPos ? scMeta.globalSpawnPos : scMeta.playerPos;
    outMeta.spawnPos          = baseSpawn + glm::vec3(0.0f, 1.8f, 0.0f);

    if (scMeta.hasPlayerPos) {
        outMeta.playerPos          = scMeta.playerPos + glm::vec3(0.0f, 1.8f, 0.0f);
        outMeta.playerYawDeg       = scMeta.hasPlayerRotation ? scMeta.playerYawDeg : 45.0f;
        outMeta.playerPitchDeg     = -12.0f;
        outMeta.hasPlayerTransform = true;
    } else if (scMeta.hasGlobalSpawnPos) {
        outMeta.playerPos          = outMeta.spawnPos;
        outMeta.playerYawDeg       = 45.0f;
        outMeta.playerPitchDeg     = -16.0f;
        outMeta.hasPlayerTransform = true;
    }
}

struct ScDecodeStats {
    uint64_t                                 mapped   = 0;
    uint64_t                                 unmapped = 0;
    std::unordered_map<uint16_t, uint64_t>   unmappedCounts;
};

void copyScColumnIntoEngineLayers(const ScChunk16&             scCol,
                                  int                          sx,
                                  int                          sz,
                                  const ScBlockMap&            blockMap,
                                  std::vector<ChunkVoxelData>& layerChunks,
                                  std::array<bool, 8>&         layerTouched,
                                  ScDecodeStats*               stats) {
    const int baseX = sx * SC_CHUNK_X;
    const int baseZ = sz * SC_CHUNK_Z;

    for (int cy = 0; cy < 8; ++cy) {
        ChunkVoxelData& dst = layerChunks[static_cast<size_t>(cy)];
        const int yStart = cy * CHUNK_SIZE;
        bool touched = false;

        for (int ly = 0; ly < CHUNK_SIZE; ++ly) {
            const int scY = yStart + ly;
            for (int lz = 0; lz < SC_CHUNK_Z; ++lz) {
                for (int lx = 0; lx < SC_CHUNK_X; ++lx) {
                    const uint32_t cell = scCol.getCell(lx, scY, lz);
                    const uint16_t cid  = scExtractContents(cell);
                    if (cid == ScBlock::Air) continue;

                    bool mapped = false;
                    const BlockId bid = blockMap.fromScContents(cid, &mapped);
                    if (stats) {
                        if (mapped) {
                            stats->mapped++;
                        } else {
                            stats->unmapped++;
                            stats->unmappedCounts[cid]++;
                        }
                    }
                    if (bid != Block::Air) {
                        dst.set(baseX + lx, ly, baseZ + lz, bid);
                        touched = true;
                    }
                }
            }
        }
        if (touched) {
            layerTouched[static_cast<size_t>(cy)] = true;
        }
    }
}

bool copyDirectoryRecursiveSkippingTemp(const std::filesystem::path& srcDir,
                                        const std::filesystem::path& dstDir) {
    std::error_code ec;
    std::filesystem::remove_all(dstDir, ec);
    ec.clear();
    std::filesystem::create_directories(dstDir, ec);
    if (ec) return false;

    for (const auto& entry : std::filesystem::recursive_directory_iterator(srcDir, ec)) {
        if (ec) return false;
        const std::filesystem::path rel = std::filesystem::relative(entry.path(), srcDir, ec);
        if (ec) return false;
        const std::filesystem::path target = dstDir / rel;

        if (entry.is_directory(ec)) {
            std::filesystem::create_directories(target, ec);
            if (ec) return false;
        } else if (entry.is_regular_file(ec)) {
            const std::string ext = pathToUtf8(entry.path().extension());
            if (ext == ".tmp" || ext == ".bak" || ext == ".snapshot") continue;
            if (target.has_parent_path()) {
                std::filesystem::create_directories(target.parent_path(), ec);
            }
            std::filesystem::copy_file(entry.path(), target, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) return false;
        }
    }
    return true;
}

struct ColumnKey2D {
    int32_t cx = 0;
    int32_t cz = 0;
    bool operator==(const ColumnKey2D& o) const noexcept { return cx == o.cx && cz == o.cz; }
    bool operator<(const ColumnKey2D& o) const noexcept {
        return (cx != o.cx) ? (cx < o.cx) : (cz < o.cz);
    }
};

struct RegionKey2D {
    int32_t rx = 0;
    int32_t rz = 0;
    bool operator==(const RegionKey2D& o) const noexcept { return rx == o.rx && rz == o.rz; }
    bool operator<(const RegionKey2D& o) const noexcept {
        return (rx != o.rx) ? (rx < o.rx) : (rz < o.rz);
    }
};

} // namespace

SurvivalcraftCodec::~SurvivalcraftCodec() {
    close();
}

bool SurvivalcraftCodec::probePath(const std::filesystem::path& path) const {
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        return std::filesystem::is_regular_file(path / "Project.xml", ec) &&
               std::filesystem::is_directory(path / "Regions", ec);
    }
    if (isScWorldArchiveFile(path)) {
        ScProjectMeta tmpMeta;
        return peekScWorldArchiveMeta(path, tmpMeta);
    }
    return false;
}

bool SurvivalcraftCodec::readSaveMetadata(const std::filesystem::path& scPath,
                                          WorldMetadata&               outMeta,
                                          ScProjectMeta*               outScMeta,
                                          uint32_t*                    outRegionCount) {
    ScProjectMeta scMeta{};
    uint32_t regionCount = 0;

    if (isScWorldArchiveFile(scPath)) {
        if (!peekScWorldArchiveMeta(scPath, scMeta, &regionCount)) {
            return false;
        }
    } else {
        std::error_code ec;
        if (!std::filesystem::is_directory(scPath, ec)) return false;
        if (!loadScProjectXml(scPath / "Project.xml", scMeta)) {
            return false;
        }
        regionCount = countRegionFilesInDir(scPath / "Regions");
    }

    fillWorldMetadataFromSc(scMeta, outMeta);
    if (outScMeta) *outScMeta = scMeta;
    if (outRegionCount) *outRegionCount = regionCount;
    return true;
}

std::vector<SurvivalcraftSaveInfo> SurvivalcraftCodec::scanSurvivalcraftSaves(
    const std::filesystem::path& scSavesRoot) {
    std::vector<SurvivalcraftSaveInfo> results;
    std::error_code ec;
    if (!std::filesystem::is_directory(scSavesRoot, ec)) {
        return results;
    }

    for (const auto& entry : std::filesystem::directory_iterator(scSavesRoot, ec)) {
        if (ec) break;
        const std::filesystem::path p = entry.path();
        const bool isZip = isScWorldArchiveFile(p);
        const bool isDir = !isZip && entry.is_directory(ec);
        if (!isZip && !isDir) continue;

        WorldMetadata meta{};
        ScProjectMeta scMeta{};
        uint32_t regCount = 0;
        if (!readSaveMetadata(p, meta, &scMeta, &regCount)) continue;

        SurvivalcraftSaveInfo info{};
        info.path         = p;
        info.entryName    = pathToUtf8(p.filename());
        info.worldName    = scMeta.worldName.empty() ? info.entryName : scMeta.worldName;
        info.version      = scMeta.version;
        info.apiVersion   = scMeta.apiVersion;
        info.gameMode     = scMeta.gameMode;
        info.regionCount  = regCount;
        info.isScWorldZip = isZip;
        info.spawnPos     = meta.spawnPos;
        results.push_back(std::move(info));
    }

    std::sort(results.begin(), results.end(),
              [](const SurvivalcraftSaveInfo& a, const SurvivalcraftSaveInfo& b) {
                  if (a.worldName != b.worldName) return a.worldName < b.worldName;
                  return a.entryName < b.entryName;
              });
    return results;
}

bool SurvivalcraftCodec::open(const std::filesystem::path& path,
                              const BlockRegistry&         /*registry*/,
                              WorldMetadata&               ioMeta,
                              bool                         /*createIfMissing*/) {
    close();

    std::filesystem::path effectiveDir;
    if (isScWorldArchiveFile(path)) {
        m_tempUnpackDir = makeUniqueTempDir("voxel_sc_ro");
        if (!unpackScWorldArchive(path, m_tempUnpackDir)) {
            std::error_code ec;
            std::filesystem::remove_all(m_tempUnpackDir, ec);
            m_tempUnpackDir.clear();
            return false;
        }
        effectiveDir = m_tempUnpackDir;
    } else {
        effectiveDir = path;
    }

    ScProjectMeta scMeta{};
    if (!loadScProjectXml(effectiveDir / "Project.xml", scMeta)) {
        log::error("SurvivalcraftCodec::open failed to parse Project.xml in %s", pathToUtf8(effectiveDir).c_str());
        close();
        return false;
    }

    fillWorldMetadataFromSc(scMeta, ioMeta);
    m_sourcePath = path;
    m_worldDir   = effectiveDir;
    m_regionsDir = effectiveDir / "Regions";
    m_isOpen     = true;

    log::info("SurvivalcraftCodec opened '%s' (ver=%s API=%s, seed=%d, regions=%u) at %s",
              ioMeta.worldName.c_str(),
              scMeta.version.c_str(),
              scMeta.apiVersion.c_str(),
              scMeta.worldSeed,
              countRegionFilesInDir(m_regionsDir),
              pathToUtf8(path).c_str());
    return true;
}

void SurvivalcraftCodec::close() {
    {
        std::lock_guard<std::mutex> lock(m_regionsMutex);
        m_regions.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_colCacheMutex);
        m_colCache.clear();
        m_colCacheOrder.clear();
    }
    if (!m_tempUnpackDir.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(m_tempUnpackDir, ec);
        m_tempUnpackDir.clear();
    }
    m_sourcePath.clear();
    m_worldDir.clear();
    m_regionsDir.clear();
    m_isOpen = false;
}

bool SurvivalcraftCodec::saveMetadata(const WorldMetadata& /*meta*/) {
    return false; // Use exportStandaloneSave / exportPatchSave for writing Survivalcraft saves
}

std::shared_ptr<const SurvivalcraftCodec::ScRegionCacheEntry> SurvivalcraftCodec::getRegion(
    int32_t rx, int32_t rz) const {
    const RegionKey key{ rx, rz };
    {
        std::lock_guard<std::mutex> lock(m_regionsMutex);
        auto it = m_regions.find(key);
        if (it != m_regions.end()) {
            return it->second;
        }
    }

    auto entry = std::make_shared<ScRegionCacheEntry>();
    const std::filesystem::path regPath = m_regionsDir / pathFromUtf8(scRegionFileName(rx, rz));
    std::error_code ec;
    if (std::filesystem::is_regular_file(regPath, ec)) {
        if (entry->buffer.load(regPath)) {
            entry->existsOnDisk = true;
        }
    }

    std::lock_guard<std::mutex> lock(m_regionsMutex);
    auto [it, inserted] = m_regions.emplace(key, std::move(entry));
    return it->second;
}

std::shared_ptr<const ScChunk16> SurvivalcraftCodec::getColumnCached(int32_t scX, int32_t scZ) const {
    const ScChunkCoord2D key{ scX, scZ };
    {
        std::lock_guard<std::mutex> lock(m_colCacheMutex);
        auto it = m_colCache.find(key);
        if (it != m_colCache.end()) {
            return it->second;
        }
    }

    const int32_t rx = floorDiv(scX, SC_REGION_CHUNKS);
    const int32_t rz = floorDiv(scZ, SC_REGION_CHUNKS);
    auto region = getRegion(rx, rz);
    if (!region || !region->existsOnDisk) return nullptr;

    const int lx = floorMod(scX, SC_REGION_CHUNKS);
    const int lz = floorMod(scZ, SC_REGION_CHUNKS);
    if (!region->buffer.hasChunk(lx, lz)) return nullptr;

    auto col = std::make_shared<ScChunk16>();
    if (!region->buffer.readChunk(lx, lz, *col)) {
        return nullptr;
    }

    std::lock_guard<std::mutex> lock(m_colCacheMutex);
    auto [it, inserted] = m_colCache.emplace(key, col);
    if (inserted) {
        m_colCacheOrder.push_back(key);
        while (m_colCacheOrder.size() > MAX_COLUMN_CACHE) {
            const ScChunkCoord2D evictKey = m_colCacheOrder.front();
            m_colCacheOrder.pop_front();
            m_colCache.erase(evictKey);
        }
    }
    return it->second;
}

bool SurvivalcraftCodec::hasChunk32(const ChunkCoord& coord) const {
    if (!m_isOpen || coord.y < ENGINE_MIN_CY || coord.y > ENGINE_MAX_CY) {
        return false;
    }

    // 1 SC region = 16x16 SC columns = 8x8 engine 32-wide columns (no cross-region split)
    const int32_t rx = floorDiv(coord.x, 8);
    const int32_t rz = floorDiv(coord.z, 8);
    auto region = getRegion(rx, rz);
    if (!region || !region->existsOnDisk) return false;

    const int baseScX = floorMod(coord.x, 8) * 2;
    const int baseScZ = floorMod(coord.z, 8) * 2;
    for (int sz = 0; sz < 2; ++sz) {
        for (int sx = 0; sx < 2; ++sx) {
            if (region->buffer.hasChunk(baseScX + sx, baseScZ + sz)) {
                return true;
            }
        }
    }
    return false;
}

bool SurvivalcraftCodec::readChunk32(const ChunkCoord& coord, ChunkVoxelData& outChunk) {
    if (!m_isOpen || coord.y < ENGINE_MIN_CY || coord.y > ENGINE_MAX_CY) {
        return false;
    }

    outChunk.clear();
    bool anyLoaded = false;
    const int yStart = coord.y * CHUNK_SIZE;

    for (int sz = 0; sz < 2; ++sz) {
        for (int sx = 0; sx < 2; ++sx) {
            const int32_t scX = coord.x * 2 + sx;
            const int32_t scZ = coord.z * 2 + sz;
            auto col = getColumnCached(scX, scZ);
            if (!col) continue;
            anyLoaded = true;

            const int baseX = sx * SC_CHUNK_X;
            const int baseZ = sz * SC_CHUNK_Z;
            for (int ly = 0; ly < CHUNK_SIZE; ++ly) {
                const int scY = yStart + ly;
                for (int lz = 0; lz < SC_CHUNK_Z; ++lz) {
                    for (int lx = 0; lx < SC_CHUNK_X; ++lx) {
                        const uint32_t cell = col->getCell(lx, scY, lz);
                        const uint16_t cid  = scExtractContents(cell);
                        if (cid == ScBlock::Air) continue;
                        const BlockId bid = m_blockMap.fromScContents(cid);
                        if (bid != Block::Air) {
                            outChunk.set(baseX + lx, ly, baseZ + lz, bid);
                        }
                    }
                }
            }
        }
    }
    return anyLoaded;
}

bool SurvivalcraftCodec::writeChunk32(const ChunkCoord& /*coord*/, const ChunkVoxelData& /*chunk*/) {
    return false; // Use exportStandaloneSave / exportPatchSave
}

std::vector<ChunkCoord> SurvivalcraftCodec::listStoredChunks() const {
    std::vector<ChunkCoord> out;
    if (!m_isOpen) return out;

    std::error_code ec;
    if (!std::filesystem::is_directory(m_regionsDir, ec)) return out;

    for (const auto& entry : std::filesystem::directory_iterator(m_regionsDir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        int32_t rx = 0, rz = 0;
        if (!parseScRegionFileName(pathToUtf8(entry.path().filename()), rx, rz)) continue;

        auto region = getRegion(rx, rz);
        if (!region || !region->existsOnDisk) continue;

        for (int czLocal = 0; czLocal < 8; ++czLocal) {
            for (int cxLocal = 0; cxLocal < 8; ++cxLocal) {
                bool present = false;
                for (int sz = 0; sz < 2 && !present; ++sz) {
                    for (int sx = 0; sx < 2 && !present; ++sx) {
                        if (region->buffer.hasChunk(cxLocal * 2 + sx, czLocal * 2 + sz)) {
                            present = true;
                        }
                    }
                }
                if (present) {
                    for (int cy = ENGINE_MIN_CY; cy <= ENGINE_MAX_CY; ++cy) {
                        out.emplace_back(rx * 8 + cxLocal, cy, rz * 8 + czLocal);
                    }
                }
            }
        }
    }
    return out;
}

void SurvivalcraftCodec::flush() {}

bool SurvivalcraftCodec::importSaveToNative(const std::filesystem::path& scSourcePath,
                                            const std::filesystem::path& dstNativeDir,
                                            const BlockRegistry&         registry,
                                            WorldMetadata&               outMeta,
                                            ImportExportStats&           outStats) {
    using Clock = std::chrono::steady_clock;
    const auto tStart = Clock::now();
    outStats = {};

    // Unpack .scworld into scoped temp dir if needed (never modifies original archive!)
    ScopedTempDir scopedTemp;
    std::filesystem::path workingSrcDir = scSourcePath;
    if (isScWorldArchiveFile(scSourcePath)) {
        scopedTemp.reset(makeUniqueTempDir("voxel_sc_import"));
        if (!unpackScWorldArchive(scSourcePath, scopedTemp.path())) {
            log::error("SC importSaveToNative: failed unpacking %s", pathToUtf8(scSourcePath).c_str());
            return false;
        }
        workingSrcDir = scopedTemp.path();
    }

    ScProjectMeta scMeta{};
    if (!loadScProjectXml(workingSrcDir / "Project.xml", scMeta)) {
        log::error("SC importSaveToNative: failed reading Project.xml in %s", pathToUtf8(workingSrcDir).c_str());
        return false;
    }
    fillWorldMetadataFromSc(scMeta, outMeta);

    // Prepare clean destination native .vxr directory
    std::error_code ec;
    std::filesystem::remove_all(dstNativeDir / "regions", ec);
    std::filesystem::create_directories(dstNativeDir / "regions", ec);

    WorldMetadata nativeMeta = outMeta;
    nativeMeta.sourceFormat            = "voxel_native";
    nativeMeta.sourceArchiveDir        = scSourcePath; // Preserves original dir OR .scworld path for Patch Export
    nativeMeta.allowProceduralFallback = false;

    NativeRegionCodec dstCodec;
    if (!dstCodec.open(dstNativeDir, registry, nativeMeta, true)) {
        log::error("SC importSaveToNative: failed creating native .vxr at %s", pathToUtf8(dstNativeDir).c_str());
        return false;
    }

    const std::filesystem::path regionsDir = workingSrcDir / "Regions";
    struct RegFileItem {
        std::filesystem::path path;
        int32_t               rx = 0;
        int32_t               rz = 0;
    };
    std::vector<RegFileItem> regFiles;
    if (std::filesystem::is_directory(regionsDir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(regionsDir, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            int32_t rx = 0, rz = 0;
            if (parseScRegionFileName(pathToUtf8(entry.path().filename()), rx, rz)) {
                regFiles.push_back({ entry.path(), rx, rz });
            }
        }
    }

    log::info("Importing Survivalcraft save '%s' (ver=%s, %zu region file(s)) -> %s",
              nativeMeta.worldName.c_str(), scMeta.version.c_str(),
              regFiles.size(), pathToUtf8(dstNativeDir).c_str());

    const ScBlockMap blockMap;
    const unsigned int hwThreads  = std::max(1u, std::thread::hardware_concurrency());
    const unsigned int numWorkers = std::min(hwThreads, 8u);

    std::unordered_map<uint16_t, uint64_t> globalUnmapped;
    uint32_t totalChunksWritten = 0;
    uint32_t totalSkipped       = 0;
    uint64_t totalMapped        = 0;
    uint64_t totalUnmapped      = 0;

    for (const auto& rf : regFiles) {
        ScRegionFileBuffer regBuf;
        if (!regBuf.load(rf.path)) {
            log::warn("SC importSaveToNative: skipped unreadable %s", pathToUtf8(rf.path).c_str());
            continue;
        }

        struct ColWork {
            int cxLocal = 0; // 0..7
            int czLocal = 0; // 0..7
        };
        std::vector<ColWork> columns;
        columns.reserve(64);
        for (int cz = 0; cz < 8; ++cz) {
            for (int cx = 0; cx < 8; ++cx) {
                bool any = false;
                for (int sz = 0; sz < 2 && !any; ++sz) {
                    for (int sx = 0; sx < 2 && !any; ++sx) {
                        if (regBuf.hasChunk(cx * 2 + sx, cz * 2 + sz)) {
                            any = true;
                        }
                    }
                }
                if (any) {
                    columns.push_back({ cx, cz });
                }
            }
        }
        if (columns.empty()) continue;

        std::atomic<size_t> nextCol{ 0 };
        struct WorkerResult {
            uint32_t      chunksWritten = 0;
            uint32_t      skipped       = 0;
            ScDecodeStats stats;
        };
        std::vector<WorkerResult> workerResults(numWorkers);
        std::vector<std::thread>  threads;
        threads.reserve(numWorkers);

        for (unsigned int w = 0; w < numWorkers; ++w) {
            threads.emplace_back([&, w]() {
                auto& res = workerResults[w];
                std::vector<ChunkVoxelData> layerChunks(8);
                ScChunk16 scCol;

                while (true) {
                    const size_t idx = nextCol.fetch_add(1, std::memory_order_relaxed);
                    if (idx >= columns.size()) break;

                    const int cxLocal = columns[idx].cxLocal;
                    const int czLocal = columns[idx].czLocal;
                    for (auto& ch : layerChunks) ch.clear();
                    std::array<bool, 8> layerTouched{};

                    bool anyValidScCol = false;
                    for (int sz = 0; sz < 2; ++sz) {
                        for (int sx = 0; sx < 2; ++sx) {
                            const int lx = cxLocal * 2 + sx;
                            const int lz = czLocal * 2 + sz;
                            if (!regBuf.hasChunk(lx, lz)) continue;
                            if (!regBuf.readChunk(lx, lz, scCol)) continue;
                            anyValidScCol = true;
                            copyScColumnIntoEngineLayers(scCol, sx, sz, blockMap,
                                                         layerChunks, layerTouched, &res.stats);
                        }
                    }

                    if (!anyValidScCol) {
                        res.skipped++;
                        continue;
                    }

                    const int worldCx = rf.rx * 8 + cxLocal;
                    const int worldCz = rf.rz * 8 + czLocal;
                    for (int cy = 0; cy < 8; ++cy) {
                        const auto& ch = layerChunks[static_cast<size_t>(cy)];
                        if (!layerTouched[static_cast<size_t>(cy)] || ch.nonAirCount == 0) continue;
                        if (dstCodec.writeChunk32(ChunkCoord{ worldCx, cy, worldCz }, ch)) {
                            res.chunksWritten++;
                        }
                    }
                }
            });
        }

        for (auto& t : threads) t.join();

        for (const auto& wr : workerResults) {
            totalChunksWritten += wr.chunksWritten;
            totalSkipped       += wr.skipped;
            totalMapped        += wr.stats.mapped;
            totalUnmapped      += wr.stats.unmapped;
            for (const auto& [cid, cnt] : wr.stats.unmappedCounts) {
                globalUnmapped[cid] += cnt;
            }
        }
    }

    dstCodec.saveMetadata(nativeMeta);
    dstCodec.flush();
    dstCodec.close();

    outMeta                    = nativeMeta;
    outStats.chunksProcessed   = totalChunksWritten;
    outStats.chunksSkipped     = totalSkipped;
    outStats.blocksMapped      = totalMapped;
    outStats.blocksUnmapped    = totalUnmapped;
    outStats.elapsedMs         = std::chrono::duration<float, std::milli>(Clock::now() - tStart).count();

    std::vector<std::pair<std::string, uint64_t>> unmappedVec;
    unmappedVec.reserve(globalUnmapped.size());
    for (const auto& [cid, cnt] : globalUnmapped) {
        unmappedVec.emplace_back(blockMap.formatScBlockId(cid), cnt);
    }
    std::sort(unmappedVec.begin(), unmappedVec.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    if (unmappedVec.size() > 10u) unmappedVec.resize(10u);
    outStats.topUnmappedNames = std::move(unmappedVec);

    const double denom = static_cast<double>(totalMapped + totalUnmapped);
    const double pct   = (denom > 0.0) ? (100.0 * static_cast<double>(totalMapped) / denom) : 100.0;
    log::info("Survivalcraft import complete in %.1f ms: %u 32^3 chunks written, %llu blocks (%.2f%% mapped)",
              outStats.elapsedMs, outStats.chunksProcessed,
              static_cast<unsigned long long>(totalMapped + totalUnmapped), pct);
    return true;
}

bool SurvivalcraftCodec::exportStandaloneSave(const std::vector<ChunkCoord>& chunkCoords,
                                              const ChunkLookupFn&           readChunk,
                                              const WorldMetadata&           meta,
                                              const ScExportOptions&         options,
                                              const std::filesystem::path&   dstPath,
                                              ImportExportStats&             outStats) {
    using Clock = std::chrono::steady_clock;
    const auto tStart = Clock::now();
    outStats = {};

    if (!readChunk || chunkCoords.empty()) {
        log::error("SC exportStandaloneSave: no chunks to export");
        return false;
    }

    // Group engine chunks by horizontal column (cx, cz)
    std::map<ColumnKey2D, std::vector<int32_t>> columnLayers;
    for (const auto& c : chunkCoords) {
        // Only keep layers that intersect SC y in [0..255] after yOffset
        const int scYMin = c.y * CHUNK_SIZE + options.yOffset;
        const int scYMax = scYMin + CHUNK_SIZE - 1;
        if (scYMax < 0 || scYMin >= SC_CHUNK_Y) continue;
        columnLayers[{ c.x, c.z }].push_back(c.y);
    }

    if (columnLayers.empty()) {
        log::error("SC exportStandaloneSave: no chunks intersect Survivalcraft Y=[0..255]");
        return false;
    }

    // Determine working output directory (temp dir if packing as .scworld)
    ScopedTempDir scopedTemp;
    std::filesystem::path workDir = dstPath;
    if (options.packAsScWorld) {
        scopedTemp.reset(makeUniqueTempDir("voxel_sc_standalone"));
        workDir = scopedTemp.path();
    } else {
        std::error_code ec;
        std::filesystem::remove_all(workDir, ec);
    }

    std::error_code ec;
    const std::filesystem::path regionsDir = workDir / "Regions";
    std::filesystem::create_directories(regionsDir, ec);
    if (ec) {
        log::error("SC exportStandaloneSave: failed creating %s", pathToUtf8(regionsDir).c_str());
        return false;
    }

    // Compute approximate horizontal centroid so we pick a safe spawn inside exported terrain
    double sumWorldX = 0.0;
    double sumWorldZ = 0.0;
    for (const auto& [colKey, _] : columnLayers) {
        sumWorldX += static_cast<double>(colKey.cx * CHUNK_SIZE + CHUNK_SIZE / 2);
        sumWorldZ += static_cast<double>(colKey.cz * CHUNK_SIZE + CHUNK_SIZE / 2);
    }
    const double centerX = sumWorldX / static_cast<double>(columnLayers.size());
    const double centerZ = sumWorldZ / static_cast<double>(columnLayers.size());

    const ScBlockMap blockMap;
    std::map<RegionKey2D, ScRegionFileBuffer> regionBuffers;

    uint32_t scColsWritten = 0;
    uint64_t nonAirWritten = 0;

    bool   foundBestSpawn  = false;
    double bestSpawnDistSq = 1e30;
    glm::vec3 bestSpawnPos = { static_cast<float>(centerX), 96.0f, static_cast<float>(centerZ) };

    // Reuse a 32x256x32 block staging buffer per engine column (256 KB on heap)
    std::vector<BlockId> colBlocks(static_cast<size_t>(CHUNK_SIZE * SC_CHUNK_Y * CHUNK_SIZE), Block::Air);
    ScChunk16 scChunk;

    auto colBlockIdx = [](int x, int scY, int z) noexcept -> size_t {
        return static_cast<size_t>((scY * CHUNK_SIZE + z) * CHUNK_SIZE + x);
    };

    ChunkVoxelData engineChunk;
    for (const auto& [colKey, cyList] : columnLayers) {
        std::fill(colBlocks.begin(), colBlocks.end(), Block::Air);
        bool anyVoxel = false;

        for (int32_t cy : cyList) {
            if (!readChunk(ChunkCoord{ colKey.cx, cy, colKey.cz }, engineChunk)) continue;
            if (engineChunk.nonAirCount == 0) continue;

            for (int ly = 0; ly < CHUNK_SIZE; ++ly) {
                const int scY = cy * CHUNK_SIZE + ly + options.yOffset;
                if (scY < 0 || scY >= SC_CHUNK_Y) continue;
                for (int lz = 0; lz < CHUNK_SIZE; ++lz) {
                    for (int lx = 0; lx < CHUNK_SIZE; ++lx) {
                        const BlockId bid = engineChunk.get(lx, ly, lz);
                        if (bid != Block::Air) {
                            colBlocks[colBlockIdx(lx, scY, lz)] = bid;
                            anyVoxel = true;
                        }
                    }
                }
            }
        }

        if (!anyVoxel) {
            outStats.chunksSkipped++;
            continue;
        }

        const int32_t rx = floorDiv(colKey.cx, 8);
        const int32_t rz = floorDiv(colKey.cz, 8);
        ScRegionFileBuffer& regBuf = regionBuffers[{ rx, rz }];

        const int baseLocalX = floorMod(colKey.cx, 8) * 2;
        const int baseLocalZ = floorMod(colKey.cz, 8) * 2;

        for (int sz = 0; sz < 2; ++sz) {
            for (int sx = 0; sx < 2; ++sx) {
                scChunk.reset();
                const int ox = sx * SC_CHUNK_X;
                const int oz = sz * SC_CHUNK_Z;

                int colHighestY = 0;
                for (int lz = 0; lz < SC_CHUNK_Z; ++lz) {
                    for (int lx = 0; lx < SC_CHUNK_X; ++lx) {
                        // Iterate top-down so we always know the block directly above for Fluid IsTop
                        BlockId above = Block::Air;
                        for (int scY = SC_CHUNK_Y - 1; scY >= 0; --scY) {
                            BlockId cur = colBlocks[colBlockIdx(ox + lx, scY, oz + lz)];
                            if (scY == 0) {
                                // Guarantee solid Bedrock floor at y=0
                                scChunk.setCell(lx, 0, lz, scMakeCellValue(ScBlock::Bedrock));
                                ++nonAirWritten;
                            } else if (cur != Block::Air) {
                                scChunk.setCell(lx, scY, lz, blockMap.toScCell(cur, above));
                                ++nonAirWritten;
                                if (scY > colHighestY && lx == 8 && lz == 8) {
                                    colHighestY = scY;
                                }
                            }
                            above = cur;
                        }
                    }
                }

                if (regBuf.writeChunk(baseLocalX + sx, baseLocalZ + sz, scChunk)) {
                    ++scColsWritten;
                }

                // Track closest exported column to centroid for safe GlobalSpawnPosition
                const double wx = static_cast<double>((colKey.cx * 2 + sx) * SC_CHUNK_X + 8);
                const double wz = static_cast<double>((colKey.cz * 2 + sz) * SC_CHUNK_Z + 8);
                const double d2 = (wx - centerX) * (wx - centerX) + (wz - centerZ) * (wz - centerZ);
                if (colHighestY > 1 && (!foundBestSpawn || d2 < bestSpawnDistSq)) {
                    foundBestSpawn  = true;
                    bestSpawnDistSq = d2;
                    bestSpawnPos    = {
                        static_cast<float>(wx) + 0.5f,
                        static_cast<float>(std::min(colHighestY + 2, SC_CHUNK_Y - 2)),
                        static_cast<float>(wz) + 0.5f
                    };
                }
            }
        }
    }

    // Write all Region files atomically
    for (const auto& [rk, regBuf] : regionBuffers) {
        if (regBuf.chunkCount() == 0) continue;
        const std::filesystem::path regPath = regionsDir / pathFromUtf8(scRegionFileName(rk.rx, rk.rz));
        if (!regBuf.saveAtomic(regPath)) {
            log::error("SC exportStandaloneSave: failed writing %s", pathToUtf8(regPath).c_str());
            return false;
        }
    }

    ScStandaloneProjectParams xmlParams{};
    xmlParams.worldName    = options.exportWorldName.empty() ? meta.worldName : options.exportWorldName;
    xmlParams.gameMode     = options.gameMode.empty() ? "Creative" : options.gameMode;
    xmlParams.worldSeed    = meta.terrainParams.seed;
    xmlParams.terrainLevel = std::clamp(meta.terrainParams.seaLevel + options.yOffset, 16, 128);
    xmlParams.spawnPos     = bestSpawnPos;

    if (!writeStandaloneScProjectXml(workDir / "Project.xml", xmlParams)) {
        log::error("SC exportStandaloneSave: failed writing Project.xml");
        return false;
    }

    if (options.packAsScWorld) {
        if (!packScWorldArchive(workDir, dstPath)) {
            log::error("SC exportStandaloneSave: failed packing .scworld to %s", pathToUtf8(dstPath).c_str());
            return false;
        }
    }

    outStats.chunksProcessed = scColsWritten;
    outStats.blocksMapped    = nonAirWritten;
    outStats.elapsedMs       = std::chrono::duration<float, std::milli>(Clock::now() - tStart).count();

    log::info("SC Standalone export OK in %.1f ms: %u SC cols (%zu regions), %llu blocks -> %s",
              outStats.elapsedMs, scColsWritten, regionBuffers.size(),
              static_cast<unsigned long long>(nonAirWritten), pathToUtf8(dstPath).c_str());
    return true;
}

bool SurvivalcraftCodec::exportPatchSave(const std::filesystem::path&   srcScPath,
                                         const std::filesystem::path&   dstPath,
                                         const std::vector<ChunkCoord>& editedChunks,
                                         const ChunkLookupFn&           readChunk,
                                         const ScExportOptions&         options,
                                         ImportExportStats&             outStats) {
    using Clock = std::chrono::steady_clock;
    const auto tStart = Clock::now();
    outStats = {};

    if (!readChunk) {
        log::error("SC exportPatchSave: null readChunk callback");
        return false;
    }

    // Safety guard: never overwrite original source save in place
    std::error_code ec;
    if (std::filesystem::exists(dstPath, ec) && std::filesystem::exists(srcScPath, ec)) {
        if (std::filesystem::equivalent(srcScPath, dstPath, ec)) {
            log::error("SC exportPatchSave: refusing to overwrite source archive in-place!");
            return false;
        }
    }

    // Prepare working destination directory by copying/unpacking original SC save
    ScopedTempDir scopedTemp;
    std::filesystem::path workDir = dstPath;
    if (options.packAsScWorld) {
        scopedTemp.reset(makeUniqueTempDir("voxel_sc_patch"));
        workDir = scopedTemp.path();
    }

    if (isScWorldArchiveFile(srcScPath)) {
        std::filesystem::remove_all(workDir, ec);
        if (!unpackScWorldArchive(srcScPath, workDir)) {
            log::error("SC exportPatchSave: failed unpacking source .scworld %s", pathToUtf8(srcScPath).c_str());
            return false;
        }
    } else {
        if (!copyDirectoryRecursiveSkippingTemp(srcScPath, workDir)) {
            log::error("SC exportPatchSave: failed copying %s -> %s",
                       pathToUtf8(srcScPath).c_str(), pathToUtf8(workDir).c_str());
            return false;
        }
    }

    // Patch WorldName in Project.xml while keeping all other XML data 100% intact
    if (!options.exportWorldName.empty()) {
        const std::filesystem::path projXml = workDir / "Project.xml";
        if (!patchScProjectXmlFile(projXml, projXml, options.exportWorldName)) {
            log::error("SC exportPatchSave: failed patching Project.xml");
            return false;
        }
    }

    // Group edited chunks by region -> engine column (cx, cz) -> set of edited cy in [0..7]
    std::map<RegionKey2D, std::map<ColumnKey2D, std::set<int32_t>>> editsByRegion;
    for (const auto& c : editedChunks) {
        if (c.y < ENGINE_MIN_CY || c.y > ENGINE_MAX_CY) continue;
        const RegionKey2D rk{ floorDiv(c.x, 8), floorDiv(c.z, 8) };
        editsByRegion[rk][{ c.x, c.z }].insert(c.y);
    }

    const ScBlockMap blockMap;
    const std::filesystem::path regionsDir = workDir / "Regions";
    std::filesystem::create_directories(regionsDir, ec);

    uint32_t scColsPatched = 0;
    uint64_t voxelEdits    = 0;

    ChunkVoxelData curChunk;
    ChunkVoxelData aboveChunk;
    ScChunk16      scCol;

    for (const auto& [rk, colsMap] : editsByRegion) {
        const std::filesystem::path regPath = regionsDir / pathFromUtf8(scRegionFileName(rk.rx, rk.rz));
        ScRegionFileBuffer regBuf;
        if (std::filesystem::is_regular_file(regPath, ec)) {
            if (!regBuf.load(regPath)) {
                log::error("SC exportPatchSave: failed loading region %s", pathToUtf8(regPath).c_str());
                return false;
            }
        }

        bool regionDirty = false;

        for (const auto& [colKey, cySet] : colsMap) {
            const int baseLocalX = floorMod(colKey.cx, 8) * 2;
            const int baseLocalZ = floorMod(colKey.cz, 8) * 2;

            // Load existing 2x2 SC columns (or fresh empty columns if player built outside original regions)
            std::array<ScChunk16, 4> scCols;
            std::array<bool, 4>      colDirty{};
            for (int sz = 0; sz < 2; ++sz) {
                for (int sx = 0; sx < 2; ++sx) {
                    const size_t q = static_cast<size_t>(sz * 2 + sx);
                    const int lx = baseLocalX + sx;
                    const int lz = baseLocalZ + sz;
                    if (regBuf.hasChunk(lx, lz)) {
                        if (!regBuf.readChunk(lx, lz, scCols[q])) {
                            scCols[q].reset();
                        }
                    } else {
                        scCols[q].reset();
                    }
                }
            }

            // Apply voxel-level diff for each edited 32-high layer
            for (int32_t cy : cySet) {
                if (!readChunk(ChunkCoord{ colKey.cx, cy, colKey.cz }, curChunk)) {
                    continue;
                }
                const bool hasAboveChunk = (cy + 1 <= ENGINE_MAX_CY) &&
                                           readChunk(ChunkCoord{ colKey.cx, cy + 1, colKey.cz }, aboveChunk);

                const int yStart = cy * CHUNK_SIZE;
                for (int sz = 0; sz < 2; ++sz) {
                    for (int sx = 0; sx < 2; ++sx) {
                        const size_t q = static_cast<size_t>(sz * 2 + sx);
                        ScChunk16& dstCol = scCols[q];
                        const int ox = sx * SC_CHUNK_X;
                        const int oz = sz * SC_CHUNK_Z;

                        for (int ly = 0; ly < CHUNK_SIZE; ++ly) {
                            const int scY = yStart + ly;
                            for (int lz = 0; lz < SC_CHUNK_Z; ++lz) {
                                for (int lx = 0; lx < SC_CHUNK_X; ++lx) {
                                    const uint32_t origCell = dstCol.getCell(lx, scY, lz);
                                    const BlockId  origBid  = blockMap.fromScCell(origCell);
                                    const BlockId  curBid   = curChunk.get(ox + lx, ly, oz + lz);

                                    if (curBid == origBid) {
                                        continue; // Unchanged: preserve original 32-bit cell (data/stairs/wiring) 100%!
                                    }

                                    // Determine block directly above for Fluid IsTop bit
                                    BlockId aboveBid = Block::Air;
                                    if (ly + 1 < CHUNK_SIZE) {
                                        aboveBid = curChunk.get(ox + lx, ly + 1, oz + lz);
                                    } else if (hasAboveChunk) {
                                        aboveBid = aboveChunk.get(ox + lx, 0, oz + lz);
                                    } else if (scY + 1 < SC_CHUNK_Y) {
                                        aboveBid = blockMap.fromScCell(dstCol.getCell(lx, scY + 1, lz));
                                    }

                                    const uint32_t newCell = blockMap.toScCell(curBid, aboveBid);
                                    dstCol.setCell(lx, scY, lz, newCell);
                                    colDirty[q] = true;
                                    ++voxelEdits;

                                    // Keep fluid IsTop bit consistent for fluid cell directly below
                                    if (scY > 0) {
                                        const uint32_t belowCell = dstCol.getCell(lx, scY - 1, lz);
                                        const uint16_t belowCid  = scExtractContents(belowCell);
                                        if (scIsFluidContents(belowCid)) {
                                            const uint16_t newCid = scExtractContents(newCell);
                                            const bool belowIsTop = (newCid != belowCid);
                                            const uint32_t belowData = scExtractData(belowCell);
                                            const uint32_t newBelowData = scMakeFluidData(belowData & 0xFu, belowIsTop);
                                            dstCol.setCell(lx, scY - 1, lz, scMakeCellValue(belowCid, 0, newBelowData));
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            for (int sz = 0; sz < 2; ++sz) {
                for (int sx = 0; sx < 2; ++sx) {
                    const size_t q = static_cast<size_t>(sz * 2 + sx);
                    if (!colDirty[q]) continue;
                    if (regBuf.writeChunk(baseLocalX + sx, baseLocalZ + sz, scCols[q])) {
                        regionDirty = true;
                        ++scColsPatched;
                    }
                }
            }
        }

        if (regionDirty) {
            if (!regBuf.saveAtomic(regPath)) {
                log::error("SC exportPatchSave: failed writing patched region %s", pathToUtf8(regPath).c_str());
                return false;
            }
        }
    }

    if (options.packAsScWorld) {
        if (!packScWorldArchive(workDir, dstPath)) {
            log::error("SC exportPatchSave: failed packing patched .scworld to %s", pathToUtf8(dstPath).c_str());
            return false;
        }
    }

    outStats.chunksProcessed = scColsPatched;
    outStats.blocksMapped    = voxelEdits;
    outStats.elapsedMs       = std::chrono::duration<float, std::milli>(Clock::now() - tStart).count();

    log::info("SC Patch export OK in %.1f ms: %u SC cols patched, %llu voxel edits applied -> %s",
              outStats.elapsedMs, scColsPatched,
              static_cast<unsigned long long>(voxelEdits), pathToUtf8(dstPath).c_str());
    return true;
}

} // namespace voxel
