#pragma once

#include "core/types.h"
#include "jobs/thread_pool.h"
#include "voxel/chunk.h"
#include "voxel/chunk_mesher.h"
#include "voxel/terrain_gen.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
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
    int   unloadMargin        = 2;  // Hysteresis margin to avoid thrashing at boundaries
    int   maxUploadsPerFrame  = 10;
    float uploadBudgetMs      = 2.5f;
    bool  freezeStreaming     = false;
    bool  useGreedyMeshing    = true;
};

struct WorldStats {
    uint32_t totalSlots        = 0;
    uint32_t generatingCount   = 0;
    uint32_t waitingNeighbors  = 0;
    uint32_t meshingCount      = 0;
    uint32_t pendingUpload     = 0;
    uint32_t readyGpuChunks    = 0;
    uint32_t emptySkipped      = 0;
    uint32_t uploadedLastFrame = 0;
    uint32_t unloadedLastFrame = 0;

    uint32_t workerCount       = 0;
    uint32_t poolQueuedJobs    = 0;
    uint32_t poolActiveWorkers = 0;
};

class World {
public:
    // Upload callback returns false if GPU per-frame staging budget is temporarily full
    using MeshUploadCallback   = std::function<bool(const ChunkCoord&, const ChunkMeshData&)>;
    using ChunkUnloadCallback  = std::function<void(const ChunkCoord&)>;
    using ClearGpuCallback     = std::function<void()>;

    World() = default;
    ~World();

    World(const World&) = delete;
    World& operator=(const World&) = delete;

    void init(const BlockRegistry* registry, const TerrainParams& params);
    void shutdown();

    void setStreamingCallbacks(MeshUploadCallback  onUpload,
                               ChunkUnloadCallback onUnload,
                               ClearGpuCallback    onClearGpu);

    // Resets streaming world with new terrain parameters (cancels stale in-flight work via epoch)
    void resetTerrain(const TerrainParams& params);
    // Marks all non-empty loaded chunks within render distance to rebuild meshes
    void rebuildAllMeshes();
    // Switches to single M1 diorama chunk at (0,0,0)
    void loadDemoChunk();

    // Must be called once per frame on the main thread
    void update(const glm::vec3& cameraPos, const StreamingSettings& settings);

    glm::vec3               recommendedSpawnPosition() const;
    const TerrainGenerator& generator() const { return *m_generator; }
    const WorldStats&       stats() const { return m_stats; }
    bool                    isDemoMode() const { return m_demoMode; }

private:
    struct ChunkSlot {
        ChunkState                           state       = ChunkState::QueuedGen;
        std::shared_ptr<const ChunkVoxelData> voxels;
        bool                                 hasGpuMesh  = false;
        bool                                 isEmptyMesh = false;
    };

    struct CompletedGenJob {
        uint64_t                              epoch = 0;
        ChunkCoord                            coord{};
        std::shared_ptr<const ChunkVoxelData> voxels;
    };

    struct CompletedMeshJob {
        uint64_t      epoch = 0;
        MeshingMode   mode  = MeshingMode::Greedy;
        ChunkCoord    coord{};
        ChunkMeshData mesh;
    };

    void clearWorldState();
    bool hasAllNeighborsGenerated(const ChunkCoord& coord) const;
    void submitTerrainJob(const ChunkCoord& coord, int distSq);
    void submitMeshJob(const ChunkCoord& coord, const ChunkSlot& slot, int distSq, MeshingMode mode);
    void drainCompletedGenJobs();
    void drainCompletedMeshJobs();
    void processBudgetedUploads(const StreamingSettings& settings);
    void streamAroundCamera(const glm::vec3& cameraPos, const StreamingSettings& settings);
    void refreshStats(uint32_t uploadedThisFrame, uint32_t unloadedThisFrame);

    const BlockRegistry*                   m_registry = nullptr;
    std::shared_ptr<const TerrainGenerator> m_generator;
    PriorityThreadPool                     m_threadPool;

    std::unordered_map<ChunkCoord, ChunkSlot, ChunkCoordHash> m_slots;

    std::mutex                   m_genDoneMutex;
    std::vector<CompletedGenJob> m_genDoneQueue;

    std::mutex                    m_meshDoneMutex;
    std::vector<CompletedMeshJob> m_meshDoneQueue;

    // Main-thread-only upload queue sorted/drained under frame budget
    std::deque<CompletedMeshJob> m_pendingUploads;

    MeshUploadCallback  m_onUpload;
    ChunkUnloadCallback m_onUnload;
    ClearGpuCallback    m_onClearGpu;

    uint64_t    m_worldEpoch = 1;
    bool        m_demoMode   = false;
    MeshingMode m_meshingMode = MeshingMode::Greedy;
    WorldStats  m_stats{};
};

} // namespace voxel
