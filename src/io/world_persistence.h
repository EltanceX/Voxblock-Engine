#pragma once

#include "core/types.h"
#include "io/codec_registry.h"
#include "io/world_codec.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace voxel {

class BlockRegistry;
struct ChunkVoxelData;

struct PersistenceStats {
    bool     isOpen              = false;
    uint32_t queuedWrites        = 0;
    uint64_t totalChunksLoaded   = 0;
    uint64_t totalChunksSaved    = 0;
    float    secondsSinceSave    = 0.0f;
};

struct SavedWorldEntry {
    std::filesystem::path directory;
    std::string           folderName;
    std::string           formatId;
    WorldMetadata         metadata;
};

// Asynchronous background chunk persistence with linearizable read-your-own-writes consistency.
// Worker threads call tryLoadChunk() concurrently while the main thread enqueues dirty snapshots.
class WorldPersistence {
public:
    WorldPersistence() = default;
    ~WorldPersistence();

    WorldPersistence(const WorldPersistence&) = delete;
    WorldPersistence& operator=(const WorldPersistence&) = delete;

    bool openWorld(const std::filesystem::path&      worldDir,
                   const BlockRegistry&              registry,
                   WorldMetadata&                    ioMeta,
                   bool                              createIfMissing,
                   std::unique_ptr<IVoxelWorldCodec> codec = nullptr);

    void closeWorld(const WorldMetadata* finalMeta = nullptr);

    // Thread-safe: checks pending/in-flight write queues first (read-your-own-writes), then disk codec.
    bool tryLoadChunk(const ChunkCoord& coord, ChunkVoxelData& outChunk);

    // Non-blocking: enqueues immutable chunk snapshot for background compression & write.
    void enqueueChunkSave(const ChunkCoord& coord, std::shared_ptr<const ChunkVoxelData> voxels);

    bool saveMetadataNow(const WorldMetadata& meta);
    void flushAllSync();
    std::vector<ChunkCoord> listStoredChunks();

    static std::vector<ChunkCoord> loadEditedChunkList(const std::filesystem::path& worldDir);
    static bool saveEditedChunkList(const std::filesystem::path&                        worldDir,
                                    const std::unordered_set<ChunkCoord, ChunkCoordHash>& edited);

    bool                         isOpen() const noexcept { return m_isOpen.load(std::memory_order_acquire); }
    const std::filesystem::path& worldDir() const noexcept { return m_worldDir; }
    const WorldMetadata&         metadata() const noexcept { return m_metadata; }
    std::string                  activeFormatId() const;
    std::string                  activeFormatDisplayName() const;
    PersistenceStats             stats() const;

    static std::vector<SavedWorldEntry> scanSavesDirectory(const std::filesystem::path& savesRoot,
                                                           const WorldCodecRegistry&    codecs);

private:
    void ioThreadMain();

    std::unique_ptr<IVoxelWorldCodec> m_codec;
    std::filesystem::path             m_worldDir;
    WorldMetadata                     m_metadata{};
    std::atomic<bool>                 m_isOpen{ false };

    mutable std::mutex                                                            m_queueMutex;
    std::condition_variable                                                       m_queueCv;
    std::condition_variable                                                       m_flushCv;
    std::unordered_map<ChunkCoord, std::shared_ptr<const ChunkVoxelData>, ChunkCoordHash> m_pendingWrites;
    std::deque<ChunkCoord>                                                        m_pendingOrder;
    bool                                                                          m_hasInFlight = false;
    ChunkCoord                                                                    m_inFlightCoord{};
    std::shared_ptr<const ChunkVoxelData>                                         m_inFlightData;
    bool                                                                          m_stopRequested = false;
    std::thread                                                                   m_ioThread;

    std::atomic<uint64_t>                 m_totalLoaded{ 0 };
    std::atomic<uint64_t>                 m_totalSaved{ 0 };
    std::chrono::steady_clock::time_point m_lastSaveTime = std::chrono::steady_clock::now();
};

} // namespace voxel
