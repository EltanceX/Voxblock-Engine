#pragma once

#include "core/types.h"
#include "jobs/thread_pool.h"
#include "voxel/chunk.h"
#include "voxel/chunk_mesher.h"
#include "voxel/terrain_gen.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace voxel {

class BlockRegistry;

enum class ChunkState : uint8_t {
    QueuedGen = 0,
    Generated,      // Voxels ready; waiting for 26 neighbors before meshing
    QueuedMesh,     // Snapshot submitted to worker pool
    PendingUpload,  // CPU mesh ready, waiting for main-thread frame upload budget
    Ready,          // Uploaded to GPU (or skipped as empty)
    Dirty           // Needs re-meshing
};

struct StreamingSettings {
#ifdef NDEBUG
    int   renderDistance      = 10; // Horizontal chunk radius
#else
    int   renderDistance      = 6;  // Snappy streaming radius in Debug builds
#endif
    int   unloadMargin        = 2;
    int   maxUploadsPerFrame  = 10;
    float uploadBudgetMs      = 2.5f;
    bool  freezeStreaming     = false;
    bool  useGreedyMeshing    = true;
};

enum class MeshUploadStatus : uint8_t {
    Ok = 0,
    StagingFull,
    PoolFull
};

struct VoxelBlockEdit {
    glm::ivec3 pos{ 0, 0, 0 };
    BlockId    newId = Block::Air;
};

struct VoxelBlockUndoEntry {
    glm::ivec3 pos{ 0, 0, 0 };
    BlockId    oldId = Block::Air;
    BlockId    newId = Block::Air;
};

struct WorldStats {
    uint32_t totalSlots        = 0;
    uint32_t generatingCount   = 0;
    uint32_t waitingNeighbors  = 0;
    uint32_t meshingCount      = 0;
    uint32_t pendingUpload     = 0;
    uint32_t readyGpuChunks    = 0;
    uint32_t emptySkipped      = 0;
    uint32_t dirtyOnDiskCount  = 0;
    uint32_t uploadedLastFrame = 0;
    uint32_t unloadedLastFrame = 0;
    uint32_t evictedTotal      = 0;
    bool     megaPoolFull      = false;

    uint32_t workerCount       = 0;
    uint32_t poolQueuedJobs    = 0;
    uint32_t poolActiveWorkers = 0;
};

class World {
public:
    using MeshUploadCallback    = std::function<MeshUploadStatus(const ChunkCoord&, const ChunkMeshData&)>;
    using ChunkUnloadCallback   = std::function<void(const ChunkCoord&)>;
    using ClearGpuCallback      = std::function<void()>;
    using ChunkDiskLoadCallback = std::function<bool(const ChunkCoord&, ChunkVoxelData&)>;
    using ChunkDiskSaveCallback = std::function<void(const ChunkCoord&, std::shared_ptr<const ChunkVoxelData>)>;

    World() = default;
    ~World();

    World(const World&) = delete;
    World& operator=(const World&) = delete;

    void init(const BlockRegistry* registry, const TerrainParams& params);
    void shutdown();

    void setStreamingCallbacks(MeshUploadCallback  onUpload,
                               ChunkUnloadCallback onUnload,
                               ClearGpuCallback    onClearGpu);

    void setPersistenceCallbacks(ChunkDiskLoadCallback onDiskLoad,
                                 ChunkDiskSaveCallback onDiskSave);
    void setAllowProceduralFallback(bool enabled) noexcept { m_allowProceduralFallback = enabled; }

    // Flushes all currently loaded dirty chunks into the persistence write callback and clears dirty flags.
    uint32_t flushDirtyChunksToDisk();
    // Cancels pending worker tasks and waits until active workers finish (safe before closing/switching saves).
    void waitForWorkersIdle();

    // Snapshots all currently loaded non-empty chunk voxel data (for M9 standalone export).
    std::vector<std::pair<ChunkCoord, std::shared_ptr<const ChunkVoxelData>>> snapshotLoadedChunks() const;

    // Zero-copy CoW snapshot of chunks overlapping [minChunk..maxChunk] (for Phase A4 async large-selection ops).
    std::unordered_map<ChunkCoord, std::shared_ptr<const ChunkVoxelData>, ChunkCoordHash>
    snapshotChunksInBounds(const ChunkCoord& minChunk, const ChunkCoord& maxChunk) const;

    // Submits a background task onto the World's PriorityThreadPool (runs inline if pool is inactive).
    void enqueueBackgroundTask(int32_t priority, std::function<void()> task);

    // Tracks all ChunkCoords modified via setBlock() since world open (for M9 non-destructive patch export).
    const std::unordered_set<ChunkCoord, ChunkCoordHash>& editedChunks() const noexcept { return m_editedChunks; }
    void setEditedChunks(std::vector<ChunkCoord> coords);
    void clearEditedChunks() { m_editedChunks.clear(); }

    void resetTerrain(const TerrainParams& params);
    void rebuildAllMeshes();
    void loadDemoChunk();

    // Main-thread world voxel queries & Copy-on-Write block edits (0-frame latency remesh)
    BlockId  getBlock(const glm::ivec3& worldPos) const;
    bool     setBlock(const glm::ivec3& worldPos, BlockId newId, BlockId* outOldId = nullptr);
    // Batched CoW write: at most 1 chunk clone + 1 dirty mark + 1 deduplicated remesh per affected chunk.
    // Returns number of voxels actually modified.
    uint32_t applyBlockEditsBatch(std::span<const VoxelBlockEdit>   edits,
                                  std::vector<VoxelBlockUndoEntry>* outUndoEntries = nullptr);
    // Fast surface height lookup around hintY (returns top solid block Y, or nullopt if none within scan radius).
    std::optional<int> findSurfaceY(int  wx,
                                    int  wz,
                                    int  hintY,
                                    int  maxScanDist  = 48,
                                    bool ignoreFluids = true) const;
    // Returns true if the chunk covering worldPos (clamped to world Y bounds) has generated/loaded voxels.
    bool     isPositionChunkLoaded(const glm::ivec3& worldPos) const noexcept;

    void update(const glm::vec3& cameraPos, const StreamingSettings& settings);

    glm::vec3               recommendedSpawnPosition() const;
    const TerrainGenerator& generator() const { return *m_generator; }
    const WorldStats&       stats() const { return m_stats; }
    bool                    isDemoMode() const { return m_demoMode; }

private:
    struct ChunkSlot {
        ChunkState                            state       = ChunkState::QueuedGen;
        std::shared_ptr<const ChunkVoxelData> voxels;
        bool                                  hasGpuMesh  = false;
        bool                                  isEmptyMesh = false;
        bool                                  dirtyOnDisk = false;
    };

    struct CompletedGenJob {
        uint64_t                              epoch = 0;
        ChunkCoord                            coord{};
        std::shared_ptr<const ChunkVoxelData> voxels;
    };

    struct CompletedMeshJob {
        uint64_t      epoch  = 0;
        MeshingMode   mode   = MeshingMode::Greedy;
        bool          urgent = false;
        ChunkCoord    coord{};
        ChunkMeshData mesh;
    };

    void clearWorldState();
    bool hasAllNeighborsGenerated(const ChunkCoord& coord) const;
    ChunkNeighborPointers gatherNeighborPointers(const ChunkCoord& coord) const;
    void remeshChunkImmediate(const ChunkCoord& coord, ChunkSlot& slot);
    void submitTerrainJob(const ChunkCoord& coord, int distSq);
    void submitMeshJob(const ChunkCoord& coord, const ChunkSlot& slot, int distSq, MeshingMode mode, bool urgent = false);
    void drainCompletedGenJobs();
    void drainCompletedMeshJobs();
    uint32_t evictFarthestGpuChunks(const ChunkCoord& camChunk, int incomingDistSq, bool urgent, uint32_t maxEvict);
    void processBudgetedUploads(const glm::vec3& cameraPos, const StreamingSettings& settings);
    void streamAroundCamera(const glm::vec3& cameraPos, const StreamingSettings& settings);
    void refreshStats(uint32_t uploadedThisFrame, uint32_t unloadedThisFrame);

    const BlockRegistry*                    m_registry = nullptr;
    std::shared_ptr<const TerrainGenerator> m_generator;
    PriorityThreadPool                      m_threadPool;

    std::unordered_map<ChunkCoord, ChunkSlot, ChunkCoordHash> m_slots;
    std::unordered_set<ChunkCoord, ChunkCoordHash>            m_editedChunks;

    std::mutex                   m_genDoneMutex;
    std::vector<CompletedGenJob> m_genDoneQueue;

    std::mutex                    m_meshDoneMutex;
    std::vector<CompletedMeshJob> m_meshDoneQueue;

    std::vector<CompletedMeshJob> m_pendingUploads;

    MeshUploadCallback    m_onUpload;
    ChunkUnloadCallback   m_onUnload;
    ClearGpuCallback      m_onClearGpu;
    ChunkDiskLoadCallback m_onDiskLoad;
    ChunkDiskSaveCallback m_onDiskSave;

    uint64_t    m_worldEpoch              = 1;
    bool        m_demoMode                = false;
    bool        m_allowProceduralFallback = true;
    MeshingMode m_meshingMode             = MeshingMode::Greedy;
    bool        m_megaPoolConstrained     = false;
    uint32_t    m_poolEvictCooldown       = 0;
    int         m_maxPoolRadiusSq         = std::numeric_limits<int>::max();
    uint32_t    m_evictedTotal            = 0;
    WorldStats  m_stats{};
};

} // namespace voxel
