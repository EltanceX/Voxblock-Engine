#pragma once

#include "app/camera.h"
#include "core/debug_lines.h"
#include "core/types.h"
#include "render/gpu_chunk_pool.h"
#include "render/held_item_mesh.h"
#include "render/icon_atlas.h"
#include "render/texture_array.h"
#include "render/vk_buffer.h"
#include "render/vk_context.h"
#include "render/vk_swapchain.h"
#include "voxel/editor/voxel_buffer.h"

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace voxel {

class Window;
class BlockRegistry;
class ItemRegistry;
struct TexturePackData;
struct ChunkMeshData;

struct SkySettings {
    glm::vec4 zenithColor      = { 0.16f, 0.43f, 0.85f, 1.0f };
    glm::vec4 horizonColor     = { 0.67f, 0.84f, 0.98f, 1.0f };
    glm::vec4 groundColor      = { 0.25f, 0.30f, 0.36f, 1.0f };
    float     horizonSharpness = 0.65f;
};

struct RenderSettings {
    bool      useGpuIndirect       = true; // M6: Compute culling + vkCmdDrawIndexedIndirectCount
    bool      wireframe            = false;
    bool      enableFrustumCulling = true;
    bool      freezeFrustum        = false;
    bool      showGreedyBorders    = false;
    bool      showGreedyHeatmap    = false;
    glm::vec3 greedyBorderColor    = { 0.10f, 0.95f, 1.00f };
    float     greedyBorderWidthPx  = 1.25f;
    bool      enableAO             = true;
    float     aoStrength           = 1.0f;
    bool      renderWater          = true;
    bool      enableOIT            = true; // MC 26.3-style Depth-Bounds + 16-Bin Transmittance OIT
    bool      enableFog            = true;
    float     fogStart             = 110.0f;
    float     fogEnd               = 210.0f;
    float     sunAzimuthDeg        = 42.0f;
    float     sunElevationDeg      = 56.0f;
    float     ambientStrength      = 0.32f;
};

struct RenderFrameStats {
    uint64_t frameIndex         = 0;
    uint32_t gpuChunks          = 0;
    uint32_t visibleChunks      = 0;
    uint32_t culledChunks       = 0;
    uint32_t drawCalls          = 0; // CPU-submitted Vulkan draw commands
    uint32_t gpuOpaqueDraws     = 0; // Indirect sub-draws emitted by compute shader
    uint32_t gpuWaterDraws      = 0;
    uint32_t opaqueTriangles    = 0;
    uint32_t waterTriangles     = 0;
    uint32_t stagedBytesLast    = 0;
    bool     usingGpuIndirect   = true;
    bool     oitActive          = false;
    bool     oitFloat32Bounds   = false;
    uint64_t poolUsedBytes      = 0;
    uint64_t poolCapacityBytes  = 0;
    uint32_t poolAllocations    = 0;
    uint32_t highWaterSlot      = 0;
};

enum class ChunkUploadResult : uint8_t {
    Ok = 0,
    StagingFull, // Per-frame staging buffer full (retry next frame, do NOT evict)
    PoolFull     // Mega-Buffer VRAM or MAX_GPU_CHUNKS full (World should evict farthest GPU chunks)
};

struct HeldItemRenderParams {
    bool      visible     = false;
    glm::mat4 modelMatrix = glm::mat4(1.0f); // Camera-space model transform (pose + bob + equip + swing)
    float     fovYDeg     = 56.0f;
};

struct GhostVoxelRenderParams {
    bool       visible    = false;
    glm::ivec3 origin{ 0, 0, 0 };
    int        stackCount = 1;
    glm::ivec3 stackStep{ 0, 0, 0 };
    float      opacity    = 0.72f;
    glm::vec3  tintColor{ 0.28f, 0.86f, 1.00f };
};

class Renderer {
public:
    static constexpr uint32_t     MAX_FRAMES_IN_FLIGHT     = 2;
    static constexpr VkDeviceSize FRAME_STAGING_BYTES      = 16u * 1024u * 1024u; // 16 MB per frame slot
    static constexpr uint32_t     MAX_DEBUG_LINE_VERTICES  = 65536u;              // Up to 32768 3D line segments/frame (Axiom selections, gizmos, splines)
    static constexpr uint32_t     MAX_HELD_ITEM_VERTICES   = 32768u;              // Up to 5461 quads (cubes & 1px sprites)
    static constexpr uint32_t     MAX_GHOST_VOXEL_VERTICES = 131072u;             // Up to 21845 exposed ghost quads/preview

    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool init(Window& window,
              const std::string& shaderDir,
              bool enableValidation,
              bool vsync,
              uint32_t vramPoolMB = 0);
    void shutdown();

    bool uploadTexturePack(const TexturePackData& packData);
    bool uploadIconAtlas(const BlockRegistry&   blocks,
                         const TexturePackData& packData,
                         const ItemRegistry&    items);
    // Updates the cached first-person held item mesh (zero GPU stall; uploaded lazily per frame slot).
    void setHeldItemMesh(const HeldItemMesh& mesh);
    // Updates the cached Phase A2 holographic ghost preview mesh (zero GPU stall; uploaded lazily per frame slot).
    void setGhostVoxelMesh(const GhostVoxelMesh& mesh);

    // Waits on the current frame fence, reads back GPU cull stats, frees deferred Mega-Buffer slices,
    // and readies per-frame staging. Must be called before World::update() uploads streaming chunks.
    bool beginFrame();

    // Enqueues chunk upload into the active frame's mapped staging ring buffer (zero GPU stall).
    ChunkUploadResult uploadChunkMesh(const ChunkCoord& coord, const ChunkMeshData& meshData);
    void removeChunkMesh(const ChunkCoord& coord);
    void clearChunkMeshes();

    void setVsync(bool enabled);
    bool vsync() const { return m_vsync; }

    bool renderFrame(float elapsedSeconds,
                     const glm::mat4& viewProj,
                     const glm::vec3& cameraPos,
                     const SkySettings& sky,
                     const RenderSettings& renderSettings,
                     std::span<const DebugLineVertex> debugLines,
                     std::span<const DebugLineVertex> overlayDebugLines,
                     const HeldItemRenderParams& heldItem,
                     const GhostVoxelRenderParams& ghostVoxel,
                     const std::function<void(VkCommandBuffer)>& overlayDraw);

    const VulkanContext&    context() const { return m_context; }
    const VulkanSwapchain&  swapchain() const { return m_swapchain; }
    const TextureArray&     textureArray() const { return m_textureArray; }
    const IconAtlas&        iconAtlas() const { return m_iconAtlas; }
    const RenderFrameStats& stats() const { return m_stats; }

private:
    struct GpuCullReadback {
        uint32_t opaqueDrawCount = 0;
        uint32_t waterDrawCount  = 0;
        uint32_t visibleChunks   = 0;
        uint32_t culledChunks    = 0;
        uint32_t opaqueTriangles = 0;
        uint32_t waterTriangles  = 0;
    };
    static_assert(sizeof(GpuCullReadback) == 24);

    struct FrameData {
        VkCommandPool                commandPool             = VK_NULL_HANDLE;
        VkCommandBuffer              commandBuffer           = VK_NULL_HANDLE;
        VkSemaphore                  imageAvailableSemaphore = VK_NULL_HANDLE;
        VkFence                      inFlightFence           = VK_NULL_HANDLE;

        AllocatedBuffer              frameUbo{};
        VkDescriptorSet              descriptorSet           = VK_NULL_HANDLE;

        AllocatedBuffer              cullUbo{};
        AllocatedBuffer              opaqueIndirectBuf{};
        AllocatedBuffer              waterIndirectBuf{};
        AllocatedBuffer              drawCountBuf{};
        AllocatedBuffer              countReadbackBuf{};
        VkDescriptorSet              cullDescriptorSet       = VK_NULL_HANDLE;
        bool                         hasValidReadback        = false;

        AllocatedBuffer              stagingBuffer{};
        VkDeviceSize                 stagingCursor           = 0;
        std::vector<VkBufferCopy>    stagedVertexCopies;
        bool                         stagedSubmitted         = true;
        std::vector<MegaBufferSlice> pendingVirtualFrees;

        AllocatedBuffer              debugLineBuf{};
        AllocatedBuffer              heldItemBuf{};
        uint64_t                     uploadedHeldItemRev     = 0;
        AllocatedBuffer              ghostVoxelBuf{};
        uint64_t                     uploadedGhostVoxelRev   = 0;
    };

    struct OitImage {
        VkImage       image      = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkImageView   view       = VK_NULL_HANDLE;
    };

    bool createFrameSyncObjects();
    void destroyFrameSyncObjects();
    bool createPresentSemaphores();
    void destroyPresentSemaphores();
    bool createDescriptors();
    void destroyDescriptors();
    bool createOitResources();
    void destroyOitResources();
    void updateOitDescriptorBindings();
    bool createSharedIndexBuffer();
    bool createSkyPipeline(const std::string& shaderDir);
    void destroySkyPipeline();
    bool createVoxelPipelines(const std::string& shaderDir);
    void destroyVoxelPipelines();
    bool createOitPipelines(const std::string& shaderDir);
    void destroyOitPipelines();
    bool createCullPipeline(const std::string& shaderDir);
    void destroyCullPipeline();
    bool createDebugLinePipeline(const std::string& shaderDir);
    void destroyDebugLinePipeline();
    bool createHeldItemPipelines(const std::string& shaderDir);
    void destroyHeldItemPipelines();
    bool createGhostVoxelPipeline(const std::string& shaderDir);
    void destroyGhostVoxelPipeline();
    bool handleSwapchainRecreate();
    void updateDescriptorTextureBindings();
    void deferFreeSlice(MegaBufferSlice& slice);

    Window*           m_window = nullptr;
    VulkanContext     m_context;
    VulkanSwapchain   m_swapchain;
    ImmediateUploader m_uploader;
    GpuChunkPool      m_chunkPool;
    TextureArray      m_textureArray;
    IconAtlas         m_iconAtlas;
    std::string       m_shaderDir;
    bool              m_vsync          = true;
    bool              m_swapchainDirty = false;
    bool              m_framePrepared  = false;

    std::array<FrameData, MAX_FRAMES_IN_FLIGHT> m_frames{};
    std::vector<VkSemaphore>                    m_renderFinishedSemaphores;

    VkDescriptorSetLayout m_globalSetLayout      = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_cullSetLayout        = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_oitPass2SetLayout    = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_oitPass3SetLayout    = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_oitPass4SetLayout    = VK_NULL_HANDLE;
    VkDescriptorPool      m_descriptorPool       = VK_NULL_HANDLE;
    VkDescriptorSet       m_oitPass2Set          = VK_NULL_HANDLE;
    VkDescriptorSet       m_oitPass3Set          = VK_NULL_HANDLE;
    VkDescriptorSet       m_oitPass4Set          = VK_NULL_HANDLE;
    VkSampler             m_oitSampler           = VK_NULL_HANDLE;

    VkFormat                m_oitDepthBoundsFormat = VK_FORMAT_R32G32_SFLOAT;
    OitImage                m_oitDepthBounds{};
    std::array<OitImage, 4> m_oitTransBins{};
    OitImage                m_oitColorAccum{};
    bool                    m_oitReady             = false;

    AllocatedBuffer m_sharedIndexBuffer{};
    uint32_t        m_maxIndexedQuads = 0;

    VkPipelineLayout m_skyPipelineLayout       = VK_NULL_HANDLE;
    VkPipeline       m_skyPipeline             = VK_NULL_HANDLE;

    VkPipelineLayout m_voxelPipelineLayout     = VK_NULL_HANDLE;
    VkPipeline       m_voxelOpaquePipeline     = VK_NULL_HANDLE;
    VkPipeline       m_voxelWireframePipeline  = VK_NULL_HANDLE;
    VkPipeline       m_voxelWaterPipeline      = VK_NULL_HANDLE;

    VkPipeline       m_oitDepthBoundsPipeline        = VK_NULL_HANDLE;
    VkPipelineLayout m_oitTransmittancePipelineLayout = VK_NULL_HANDLE;
    VkPipeline       m_oitTransmittancePipeline      = VK_NULL_HANDLE;
    VkPipelineLayout m_oitAccumulatePipelineLayout   = VK_NULL_HANDLE;
    VkPipeline       m_oitAccumulatePipeline         = VK_NULL_HANDLE;
    VkPipelineLayout m_oitCompositePipelineLayout    = VK_NULL_HANDLE;
    VkPipeline       m_oitCompositePipeline          = VK_NULL_HANDLE;

    VkPipelineLayout m_cullPipelineLayout      = VK_NULL_HANDLE;
    VkPipeline       m_cullPipeline            = VK_NULL_HANDLE;

    VkPipelineLayout m_debugLinePipelineLayout    = VK_NULL_HANDLE;
    VkPipeline       m_debugLinePipeline          = VK_NULL_HANDLE;
    VkPipeline       m_debugLineOverlayPipeline   = VK_NULL_HANDLE;

    VkPipelineLayout m_heldItemPipelineLayout      = VK_NULL_HANDLE;
    VkPipeline       m_heldItemOpaquePipeline      = VK_NULL_HANDLE;
    VkPipeline       m_heldItemTransparentPipeline = VK_NULL_HANDLE;

    VkPipelineLayout m_ghostVoxelPipelineLayout    = VK_NULL_HANDLE;
    VkPipeline       m_ghostVoxelPipeline          = VK_NULL_HANDLE;

    std::vector<HeldItemVertex> m_heldItemVertices;
    bool                        m_heldItemIsTransparent = false;
    uint64_t                    m_heldItemMeshRevision  = 1;

    std::vector<GhostVoxelVertex> m_ghostVoxelVertices;
    uint64_t                      m_ghostVoxelMeshRevision = 1;

    // Reusable per-frame scratch vectors (zero per-frame heap alloc)
    std::vector<uint32_t>     m_dirtyMetaSlotsScratch;
    std::vector<VkBufferCopy> m_stagedMetaCopiesScratch;
    std::vector<uint32_t>     m_cpuVisibleSlotsScratch;

    Frustum         m_frozenFrustum{};
    bool            m_hasFrozenFrustum = false;
    GpuCullReadback m_lastGpuCullStats{};

    uint32_t         m_currentFrame = 0;
    RenderFrameStats m_stats{};
};

} // namespace voxel
