#include "io/world_persistence.h"
#include "io/native_region_codec.h"
#include "core/log.h"
#include "voxel/chunk.h"

#include <algorithm>
#include <fstream>

namespace voxel {

WorldPersistence::~WorldPersistence() {
    closeWorld(nullptr);
}

bool WorldPersistence::openWorld(const std::filesystem::path&      worldDir,
                                 const BlockRegistry&              registry,
                                 WorldMetadata&                    ioMeta,
                                 bool                              createIfMissing,
                                 std::unique_ptr<IVoxelWorldCodec> codec) {
    closeWorld(nullptr);

    if (!codec) {
        codec = std::make_unique<NativeRegionCodec>();
    }

    if (!codec->open(worldDir, registry, ioMeta, createIfMissing)) {
        return false;
    }

    m_codec    = std::move(codec);
    m_worldDir = worldDir;
    m_metadata = ioMeta;
    m_totalLoaded.store(0, std::memory_order_relaxed);
    m_totalSaved.store(0, std::memory_order_relaxed);
    m_lastSaveTime = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_pendingWrites.clear();
        m_pendingOrder.clear();
        m_hasInFlight   = false;
        m_inFlightData.reset();
        m_stopRequested = false;
    }

    m_isOpen.store(true, std::memory_order_release);
    m_ioThread = std::thread(&WorldPersistence::ioThreadMain, this);
    return true;
}

void WorldPersistence::closeWorld(const WorldMetadata* finalMeta) {
    if (!m_isOpen.load(std::memory_order_acquire) && !m_ioThread.joinable()) {
        return;
    }

    // Drain every pending dirty chunk write synchronously before shutting down I/O thread
    flushAllSync();

    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_stopRequested = true;
    }
    m_queueCv.notify_all();

    if (m_ioThread.joinable()) {
        m_ioThread.join();
    }

    if (m_codec) {
        if (finalMeta) {
            m_metadata = *finalMeta;
            m_codec->saveMetadata(m_metadata);
        }
        m_codec->flush();
        m_codec->close();
        m_codec.reset();
    }

    m_isOpen.store(false, std::memory_order_release);
}

bool WorldPersistence::tryLoadChunk(const ChunkCoord& coord, ChunkVoxelData& outChunk) {
    if (!m_isOpen.load(std::memory_order_acquire)) {
        return false;
    }

    // 1. Check in-memory pending & in-flight write queues first (linearizable read-your-own-writes)
    std::shared_ptr<const ChunkVoxelData> buffered;
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        auto it = m_pendingWrites.find(coord);
        if (it != m_pendingWrites.end()) {
            buffered = it->second;
        } else if (m_hasInFlight && m_inFlightCoord == coord && m_inFlightData) {
            buffered = m_inFlightData;
        }
    }
    if (buffered) {
        outChunk = *buffered;
        m_totalLoaded.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    // 2. Read from underlying codec (thread-safe per-region locking)
    if (m_codec && m_codec->readChunk32(coord, outChunk)) {
        m_totalLoaded.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

void WorldPersistence::enqueueChunkSave(const ChunkCoord& coord, std::shared_ptr<const ChunkVoxelData> voxels) {
    if (!m_isOpen.load(std::memory_order_acquire) || !voxels) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        auto it = m_pendingWrites.find(coord);
        if (it != m_pendingWrites.end()) {
            // Coalesce repeated edits to the same chunk — always keep latest snapshot
            it->second = std::move(voxels);
        } else {
            m_pendingWrites.emplace(coord, std::move(voxels));
            m_pendingOrder.push_back(coord);
        }
    }
    m_queueCv.notify_one();
}

bool WorldPersistence::saveMetadataNow(const WorldMetadata& meta) {
    if (!m_isOpen.load(std::memory_order_acquire) || !m_codec) {
        return false;
    }
    m_metadata = meta;
    m_metadata.lastPlayedTs = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const bool ok = m_codec->saveMetadata(m_metadata);
    if (ok) {
        m_lastSaveTime = std::chrono::steady_clock::now();
    }
    return ok;
}

void WorldPersistence::flushAllSync() {
    if (!m_isOpen.load(std::memory_order_acquire)) {
        return;
    }

    {
        std::unique_lock<std::mutex> lock(m_queueMutex);
        m_flushCv.wait(lock, [this]() {
            return m_pendingOrder.empty() && !m_hasInFlight;
        });
    }

    if (m_codec) {
        m_codec->flush();
    }
    m_lastSaveTime = std::chrono::steady_clock::now();
}

std::vector<ChunkCoord> WorldPersistence::listStoredChunks() {
    if (!m_isOpen.load(std::memory_order_acquire) || !m_codec) {
        return {};
    }
    flushAllSync();
    return m_codec->listStoredChunks();
}

std::vector<ChunkCoord> WorldPersistence::loadEditedChunkList(const std::filesystem::path& worldDir) {
    std::vector<ChunkCoord> out;
    std::ifstream in(worldDir / "edited_chunks.txt", std::ios::binary);
    if (!in.is_open()) return out;

    int cx = 0, cy = 0, cz = 0;
    while (in >> cx >> cy >> cz) {
        out.emplace_back(cx, cy, cz);
    }
    return out;
}

bool WorldPersistence::saveEditedChunkList(const std::filesystem::path&                        worldDir,
                                           const std::unordered_set<ChunkCoord, ChunkCoordHash>& edited) {
    if (worldDir.empty()) return false;
    const std::filesystem::path dst = worldDir / "edited_chunks.txt";
    std::error_code ec;
    if (edited.empty()) {
        std::filesystem::remove(dst, ec);
        return true;
    }

    const std::filesystem::path tmp = worldDir / "edited_chunks.txt.tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;
        for (const auto& c : edited) {
            out << c.x << ' ' << c.y << ' ' << c.z << '\n';
        }
        out.flush();
        if (!out.good()) return false;
    }

    std::filesystem::rename(tmp, dst, ec);
    if (ec) {
        std::error_code rmEc;
        std::filesystem::remove(dst, rmEc);
        ec.clear();
        std::filesystem::rename(tmp, dst, ec);
        return !ec;
    }
    return true;
}

void WorldPersistence::ioThreadMain() {
    while (true) {
        ChunkCoord                            coord{};
        std::shared_ptr<const ChunkVoxelData> data;
        bool                                  drainedBatch = false;

        {
            std::unique_lock<std::mutex> lock(m_queueMutex);
            m_queueCv.wait(lock, [this]() {
                return m_stopRequested || !m_pendingOrder.empty();
            });

            if (m_pendingOrder.empty()) {
                if (m_stopRequested) {
                    break;
                }
                continue;
            }

            coord = m_pendingOrder.front();
            m_pendingOrder.pop_front();
            auto it = m_pendingWrites.find(coord);
            if (it != m_pendingWrites.end()) {
                data = std::move(it->second);
                m_pendingWrites.erase(it);
            }
            if (!data) {
                continue;
            }

            m_hasInFlight   = true;
            m_inFlightCoord = coord;
            m_inFlightData  = data;
        }

        if (m_codec) {
            if (m_codec->writeChunk32(coord, *data)) {
                m_totalSaved.fetch_add(1, std::memory_order_relaxed);
            }
        }

        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            m_hasInFlight = false;
            m_inFlightData.reset();
            drainedBatch = m_pendingOrder.empty();
            if (drainedBatch) {
                m_flushCv.notify_all();
            }
        }

        if (drainedBatch && m_codec) {
            m_codec->flush();
            m_lastSaveTime = std::chrono::steady_clock::now();
        }
    }
}

std::string WorldPersistence::activeFormatId() const {
    return m_codec ? m_codec->formatId() : std::string{};
}

std::string WorldPersistence::activeFormatDisplayName() const {
    return m_codec ? m_codec->displayName() : std::string("None");
}

PersistenceStats WorldPersistence::stats() const {
    PersistenceStats s{};
    s.isOpen            = m_isOpen.load(std::memory_order_acquire);
    s.totalChunksLoaded = m_totalLoaded.load(std::memory_order_relaxed);
    s.totalChunksSaved  = m_totalSaved.load(std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        s.queuedWrites = static_cast<uint32_t>(m_pendingWrites.size() + (m_hasInFlight ? 1u : 0u));
    }

    if (s.isOpen) {
        s.secondsSinceSave = std::chrono::duration<float>(
            std::chrono::steady_clock::now() - m_lastSaveTime).count();
    }
    return s;
}

std::vector<SavedWorldEntry> WorldPersistence::scanSavesDirectory(const std::filesystem::path& savesRoot,
                                                                  const WorldCodecRegistry&    codecs) {
    std::vector<SavedWorldEntry> entries;
    std::error_code ec;
    if (!std::filesystem::is_directory(savesRoot, ec)) {
        return entries;
    }

    for (const auto& dirEntry : std::filesystem::directory_iterator(savesRoot, ec)) {
        if (!dirEntry.is_directory(ec)) continue;
        auto codec = codecs.createForPath(dirEntry.path());
        if (!codec) continue;

        SavedWorldEntry item{};
        item.directory  = dirEntry.path();
        item.folderName = pathToUtf8(dirEntry.path().filename());
        item.formatId   = codec->formatId();
        item.metadata.worldName = item.folderName;

        if (item.formatId == "voxel_native") {
            NativeRegionCodec::readMetadataFile(dirEntry.path() / "world.meta", item.metadata);
        }
        entries.push_back(std::move(item));
    }

    std::sort(entries.begin(), entries.end(), [](const SavedWorldEntry& a, const SavedWorldEntry& b) {
        if (a.metadata.lastPlayedTs != b.metadata.lastPlayedTs) {
            return a.metadata.lastPlayedTs > b.metadata.lastPlayedTs;
        }
        return a.folderName < b.folderName;
    });
    return entries;
}

} // namespace voxel
