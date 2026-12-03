#include "render/renderer.h"
#include "render/vk_pipeline.h"
#include "app/window.h"
#include "assets/texture_pack.h"
#include "core/log.h"
#include "io/world_codec.h"
#include "voxel/chunk_mesher.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace voxel {

namespace {

constexpr uint32_t SHARED_INDEX_MAX_QUADS = 98304;

struct SkyPushConstants {
    glm::vec4 zenithColor;
    glm::vec4 horizonColor;
    glm::vec4 groundColor;
    glm::vec4 params;
};

struct FrameUniformData {
    glm::mat4 viewProj;
    glm::vec4 cameraPos;    // xyz = pos, w = elapsed time
    glm::vec4 sunDir;       // xyz = normalized sun dir, w = ambientStrength
    glm::vec4 fogColor;     // rgb = fog color, w = fogStart
    glm::vec4 fogParams;    // x = fogEnd, y = aoStrength, z = enableFog, w = debugFlags
    glm::vec4 debugOverlay; // rgb = greedy border color, w = border thickness (px)
};

struct CullUniformData {
    glm::vec4  planes[6];
    glm::uvec4 params; // x = highWaterSlot, y = enableCulling, z = renderWater, w = maxDraws
};
static_assert(sizeof(CullUniformData) == 112);

struct DebugLinePushConstants {
    glm::mat4 viewProj;
};
static_assert(sizeof(DebugLinePushConstants) == 64);

struct HeldItemPushConstants {
    glm::mat4 mvp;
    glm::vec4 light0Model;
    glm::vec4 light1Model;
};
static_assert(sizeof(HeldItemPushConstants) == 96);

struct GhostVoxelPushConstants {
    glm::vec4 originAndAlpha;
    glm::vec4 tintAndTime;
};
static_assert(sizeof(GhostVoxelPushConstants) == 32);

inline VkDeviceSize alignUp(VkDeviceSize value, VkDeviceSize alignment) noexcept {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

void transitionImageLayout(VkCommandBuffer       cmd,
                           VkImage               image,
                           VkImageAspectFlags    aspectMask,
                           VkImageLayout         oldLayout,
                           VkImageLayout         newLayout,
                           VkPipelineStageFlags2 srcStage,
                           VkAccessFlags2        srcAccess,
                           VkPipelineStageFlags2 dstStage,
                           VkAccessFlags2        dstAccess) {
    VkImageMemoryBarrier2 barrier{};
    barrier.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask                    = srcStage;
    barrier.srcAccessMask                   = srcAccess;
    barrier.dstStageMask                    = dstStage;
    barrier.dstAccessMask                   = dstAccess;
    barrier.oldLayout                       = oldLayout;
    barrier.newLayout                       = newLayout;
    barrier.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
    barrier.image                           = image;
    barrier.subresourceRange.aspectMask     = aspectMask;
    barrier.subresourceRange.baseMipLevel   = 0;
    barrier.subresourceRange.levelCount     = 1;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount     = 1;

    VkDependencyInfo dep{};
    dep.sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers    = &barrier;

    vkCmdPipelineBarrier2(cmd, &dep);
}

glm::vec3 computeSunDirection(float azimuthDeg, float elevationDeg) {
    const float az    = glm::radians(azimuthDeg);
    const float el    = glm::radians(elevationDeg);
    const float cosEl = std::cos(el);
    return glm::normalize(glm::vec3(std::cos(az) * cosEl, std::sin(el), std::sin(az) * cosEl));
}

} // namespace

Renderer::~Renderer() {
    shutdown();
}

bool Renderer::init(Window&            window,
                    const std::string& shaderDir,
                    bool               enableValidation,
                    bool               vsync,
                    uint32_t           vramPoolMB) {
    m_window    = &window;
    m_shaderDir = shaderDir;
    m_vsync     = vsync;

    if (!m_context.init(window.handle(), enableValidation)) {
        return false;
    }

    uint32_t fbWidth  = 0;
    uint32_t fbHeight = 0;
    window.getFramebufferSize(fbWidth, fbHeight);
    if (fbWidth == 0 || fbHeight == 0) {
        fbWidth  = 1280;
        fbHeight = 720;
    }

    if (!m_swapchain.init(m_context, fbWidth, fbHeight, m_vsync)) {
        shutdown();
        return false;
    }

    if (!m_uploader.init(m_context) ||
        !m_chunkPool.init(m_context, m_uploader, vramPoolMB) ||
        !createFrameSyncObjects() ||
        !createPresentSemaphores() ||
        !createDescriptors() ||
        !createOitResources() ||
        !createSharedIndexBuffer() ||
        !createSkyPipeline(m_shaderDir) ||
        !createVoxelPipelines(m_shaderDir) ||
        !createOitPipelines(m_shaderDir) ||
        !createCullPipeline(m_shaderDir) ||
        !createDebugLinePipeline(m_shaderDir) ||
        !createHeldItemPipelines(m_shaderDir) ||
        !createGhostVoxelPipeline(m_shaderDir)) {
        shutdown();
        return false;
    }

    return true;
}

void Renderer::shutdown() {
    m_context.waitIdle();

    for (auto& frame : m_frames) {
        frame.pendingVirtualFrees.clear();
        frame.stagedVertexCopies.clear();
    }

    destroyGhostVoxelPipeline();
    destroyHeldItemPipelines();
    destroyDebugLinePipeline();
    destroyCullPipeline();
    destroyOitPipelines();
    destroyVoxelPipelines();
    destroySkyPipeline();
    destroyBuffer(m_context.allocator(), m_sharedIndexBuffer);
    destroyOitResources();
    m_iconAtlas.shutdown();
    m_textureArray.shutdown();
    destroyDescriptors();
    destroyPresentSemaphores();
    destroyFrameSyncObjects();
    m_chunkPool.shutdown();
    m_uploader.shutdown();
    m_swapchain.shutdown();
    m_context.shutdown();
    m_window           = nullptr;
    m_framePrepared    = false;
    m_lastGpuCullStats = {};
}

bool Renderer::uploadTexturePack(const TexturePackData& packData) {
    m_context.waitIdle();
    if (!m_textureArray.init(m_context, m_uploader, packData)) {
        return false;
    }
    updateDescriptorTextureBindings();
    return true;
}

bool Renderer::uploadIconAtlas(const BlockRegistry&   blocks,
                               const TexturePackData& packData,
                               const ItemRegistry&    items) {
    m_context.waitIdle();
    return m_iconAtlas.init(m_context, m_uploader, blocks, packData, items);
}

void Renderer::setHeldItemMesh(const HeldItemMesh& mesh) {
    const size_t clampedCount = (std::min<size_t>(mesh.vertices.size(), MAX_HELD_ITEM_VERTICES) / 3u) * 3u;
    m_heldItemVertices.assign(mesh.vertices.begin(), mesh.vertices.begin() + static_cast<ptrdiff_t>(clampedCount));
    m_heldItemIsTransparent = mesh.isTransparent;
    ++m_heldItemMeshRevision;
}

void Renderer::setGhostVoxelMesh(const GhostVoxelMesh& mesh) {
    const size_t clampedCount = (std::min<size_t>(mesh.vertices.size(), MAX_GHOST_VOXEL_VERTICES) / 3u) * 3u;
    m_ghostVoxelVertices.assign(mesh.vertices.begin(), mesh.vertices.begin() + static_cast<ptrdiff_t>(clampedCount));
    ++m_ghostVoxelMeshRevision;
}

void Renderer::deferFreeSlice(MegaBufferSlice& slice) {
    if (slice.valid()) {
        m_frames[m_currentFrame].pendingVirtualFrees.push_back(slice);
        slice = {};
    }
}

bool Renderer::beginFrame() {
    if (m_window->consumeResizedFlag() || m_swapchainDirty) {
        if (!handleSwapchainRecreate()) {
            return false;
        }
    }

    FrameData& frame = m_frames[m_currentFrame];
    VkDevice   dev   = m_context.device();

    if (vkWaitForFences(dev, 1, &frame.inFlightFence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
        log::error("vkWaitForFences failed");
        return false;
    }

    // Read back exact GPU-computed culling & triangle counters from 2 frames ago (zero GPU stall)
    if (frame.hasValidReadback && frame.countReadbackBuf.mapped) {
        vmaInvalidateAllocation(m_context.allocator(),
                                frame.countReadbackBuf.allocation, 0, sizeof(GpuCullReadback));
        std::memcpy(&m_lastGpuCullStats, frame.countReadbackBuf.mapped, sizeof(GpuCullReadback));
    }

    // Release Mega-Buffer virtual slices retired during this frame slot 2 frames ago
    for (auto& slice : frame.pendingVirtualFrees) {
        m_chunkPool.freeSliceImmediate(slice);
    }
    frame.pendingVirtualFrees.clear();

    // Only reset staging cursor if the previous batch of copies was actually submitted
    if (frame.stagedSubmitted) {
        frame.stagingCursor = 0;
        frame.stagedVertexCopies.clear();
        frame.stagedSubmitted = false;
    }

    m_framePrepared = true;
    return true;
}

ChunkUploadResult Renderer::uploadChunkMesh(const ChunkCoord& coord, const ChunkMeshData& meshData) {
    if (meshData.empty()) {
        removeChunkMesh(coord);
        return ChunkUploadResult::Ok;
    }

    const uint32_t rawOpaqueQuads = static_cast<uint32_t>(meshData.opaqueVertices.size() / 4);
    const uint32_t rawWaterQuads  = static_cast<uint32_t>(meshData.waterVertices.size() / 4);
    if (rawOpaqueQuads > m_maxIndexedQuads || rawWaterQuads > m_maxIndexedQuads) {
        log::warn("Chunk mesh quad count (opaque=%u, water=%u) exceeds shared index capacity (%u); clamping",
                  rawOpaqueQuads, rawWaterQuads, m_maxIndexedQuads);
    }

    const uint32_t     opaqueQuads = std::min(rawOpaqueQuads, m_maxIndexedQuads);
    const uint32_t     waterQuads  = std::min(rawWaterQuads, m_maxIndexedQuads);
    const VkDeviceSize opaqueBytes = static_cast<VkDeviceSize>(opaqueQuads) * 4u * sizeof(PackedVoxelVertex);
    const VkDeviceSize waterBytes  = static_cast<VkDeviceSize>(waterQuads) * 4u * sizeof(PackedVoxelVertex);

    // Reserve space at end of staging buffer for per-frame ChunkGpuMeta flush
    const VkDeviceSize metaReserve      = m_chunkPool.metaBufferSize();
    const VkDeviceSize maxVertexStaging = (FRAME_STAGING_BYTES > metaReserve)
        ? (FRAME_STAGING_BYTES - metaReserve)
        : 0u;

    if (m_framePrepared) {
        FrameData& frame = m_frames[m_currentFrame];
        const VkDeviceSize alignedCursor = alignUp(frame.stagingCursor, 16);
        const VkDeviceSize totalNeeded   = alignUp(opaqueBytes, 16) + alignUp(waterBytes, 16);
        if (alignedCursor + totalNeeded > maxVertexStaging) {
            return ChunkUploadResult::StagingFull; // Per-frame staging budget full; World retries next frame
        }

        MegaBufferSlice newOpaque{};
        MegaBufferSlice newWater{};
        if (!m_chunkPool.allocateSlice(opaqueBytes, opaqueQuads, newOpaque)) {
            return ChunkUploadResult::PoolFull;
        }
        if (!m_chunkPool.allocateSlice(waterBytes, waterQuads, newWater)) {
            m_chunkPool.freeSliceImmediate(newOpaque);
            return ChunkUploadResult::PoolFull;
        }

        MegaBufferSlice oldOpaque{};
        MegaBufferSlice oldWater{};
        uint32_t        slotIndex = 0;
        if (!m_chunkPool.upsertChunk(coord, newOpaque, newWater, oldOpaque, oldWater, slotIndex)) {
            m_chunkPool.freeSliceImmediate(newOpaque);
            m_chunkPool.freeSliceImmediate(newWater);
            return ChunkUploadResult::PoolFull;
        }

        deferFreeSlice(oldOpaque);
        deferFreeSlice(oldWater);

        auto stageSlice = [&](const std::vector<PackedVoxelVertex>& verts,
                              VkDeviceSize                          byteSize,
                              const MegaBufferSlice&                slice) {
            if (!slice.valid() || byteSize == 0) return;
            const VkDeviceSize srcOff = alignUp(frame.stagingCursor, 16);
            std::memcpy(static_cast<uint8_t*>(frame.stagingBuffer.mapped) + srcOff,
                        verts.data(), static_cast<size_t>(byteSize));
            frame.stagingCursor = srcOff + byteSize;

            VkBufferCopy copy{};
            copy.srcOffset = srcOff;
            copy.dstOffset = slice.byteOffset;
            copy.size      = byteSize;
            frame.stagedVertexCopies.push_back(copy);
        };

        stageSlice(meshData.opaqueVertices, opaqueBytes, newOpaque);
        stageSlice(meshData.waterVertices, waterBytes, newWater);
        return ChunkUploadResult::Ok;
    }

    // Immediate fallback path (used only outside active frame loop)
    MegaBufferSlice newOpaque{};
    MegaBufferSlice newWater{};
    if (!m_chunkPool.allocateSlice(opaqueBytes, opaqueQuads, newOpaque)) {
        return ChunkUploadResult::PoolFull;
    }
    if (!m_chunkPool.allocateSlice(waterBytes, waterQuads, newWater)) {
        m_chunkPool.freeSliceImmediate(newOpaque);
        return ChunkUploadResult::PoolFull;
    }

    bool ok = true;
    if (newOpaque.valid() && opaqueBytes > 0) {
        ok = m_uploader.uploadBufferData(meshData.opaqueVertices.data(), opaqueBytes,
                                         m_chunkPool.megaVertexBuffer(), newOpaque.byteOffset);
    }
    if (ok && newWater.valid() && waterBytes > 0) {
        ok = m_uploader.uploadBufferData(meshData.waterVertices.data(), waterBytes,
                                         m_chunkPool.megaVertexBuffer(), newWater.byteOffset);
    }
    if (!ok) {
        m_chunkPool.freeSliceImmediate(newOpaque);
        m_chunkPool.freeSliceImmediate(newWater);
        return ChunkUploadResult::StagingFull;
    }

    MegaBufferSlice oldOpaque{};
    MegaBufferSlice oldWater{};
    uint32_t        slotIndex = 0;
    if (!m_chunkPool.upsertChunk(coord, newOpaque, newWater, oldOpaque, oldWater, slotIndex)) {
        m_chunkPool.freeSliceImmediate(newOpaque);
        m_chunkPool.freeSliceImmediate(newWater);
        return ChunkUploadResult::PoolFull;
    }

    deferFreeSlice(oldOpaque);
    deferFreeSlice(oldWater);
    return ChunkUploadResult::Ok;
}

void Renderer::removeChunkMesh(const ChunkCoord& coord) {
    MegaBufferSlice oldOpaque{};
    MegaBufferSlice oldWater{};
    if (m_chunkPool.removeChunk(coord, oldOpaque, oldWater)) {
        deferFreeSlice(oldOpaque);
        deferFreeSlice(oldWater);
    }
}

void Renderer::clearChunkMeshes() {
    m_chunkPool.clearAll(m_frames[m_currentFrame].pendingVirtualFrees);
    m_lastGpuCullStats = {};
}

void Renderer::setVsync(bool enabled) {
    if (m_vsync != enabled) {
        m_vsync          = enabled;
        m_swapchainDirty = true;
    }
}

bool Renderer::createFrameSyncObjects() {
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = m_context.graphicsQueueFamily();

    VkSemaphoreCreateInfo semInfo{};
    semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    const VkDeviceSize indirectBytes =
        static_cast<VkDeviceSize>(m_chunkPool.maxSlots()) * sizeof(VkDrawIndexedIndirectCommand);
    constexpr VkDeviceSize countBytes = 32; // >= sizeof(GpuCullReadback) (24 bytes), 4-byte aligned

    for (auto& frame : m_frames) {
        if (vkCreateCommandPool(m_context.device(), &poolInfo, nullptr, &frame.commandPool) != VK_SUCCESS) {
            log::error("Failed to create frame command pool");
            return false;
        }

        VkCommandBufferAllocateInfo allocInfo{};
        allocInfo.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocInfo.commandPool        = frame.commandPool;
        allocInfo.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;

        if (vkAllocateCommandBuffers(m_context.device(), &allocInfo, &frame.commandBuffer) != VK_SUCCESS) {
            log::error("Failed to allocate frame command buffer");
            return false;
        }

        if (vkCreateSemaphore(m_context.device(), &semInfo, nullptr, &frame.imageAvailableSemaphore) != VK_SUCCESS ||
            vkCreateFence(m_context.device(), &fenceInfo, nullptr, &frame.inFlightFence) != VK_SUCCESS) {
            log::error("Failed to create frame synchronization primitives");
            return false;
        }

        frame.frameUbo = createBuffer(
            m_context.allocator(), sizeof(FrameUniformData),
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            VMA_MEMORY_USAGE_AUTO,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        if (!frame.frameUbo.buffer) {
            log::error("Failed to create per-frame UBO");
            return false;
        }

        frame.cullUbo = createBuffer(
            m_context.allocator(), sizeof(CullUniformData),
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            VMA_MEMORY_USAGE_AUTO,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        if (!frame.cullUbo.buffer) {
            log::error("Failed to create per-frame Cull UBO");
            return false;
        }

        frame.opaqueIndirectBuf = createBuffer(
            m_context.allocator(), indirectBytes,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0);
        frame.waterIndirectBuf = createBuffer(
            m_context.allocator(), indirectBytes,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0);
        frame.drawCountBuf = createBuffer(
            m_context.allocator(), countBytes,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, 0);
        frame.countReadbackBuf = createBuffer(
            m_context.allocator(), countBytes,
            VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_MEMORY_USAGE_AUTO,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);

        if (!frame.opaqueIndirectBuf.buffer || !frame.waterIndirectBuf.buffer ||
            !frame.drawCountBuf.buffer || !frame.countReadbackBuf.buffer || !frame.countReadbackBuf.mapped) {
            log::error("Failed to create per-frame indirect draw buffers");
            return false;
        }
        std::memset(frame.countReadbackBuf.mapped, 0, static_cast<size_t>(countBytes));
        frame.hasValidReadback = false;

        frame.stagingBuffer = createBuffer(
            m_context.allocator(), FRAME_STAGING_BYTES,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VMA_MEMORY_USAGE_AUTO,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        if (!frame.stagingBuffer.buffer || !frame.stagingBuffer.mapped) {
            log::error("Failed to create per-frame staging buffer (%.1f MB)",
                       static_cast<double>(FRAME_STAGING_BYTES) / (1024.0 * 1024.0));
            return false;
        }
        frame.stagingCursor   = 0;
        frame.stagedSubmitted = true;

        frame.debugLineBuf = createBuffer(
            m_context.allocator(),
            static_cast<VkDeviceSize>(MAX_DEBUG_LINE_VERTICES) * sizeof(DebugLineVertex),
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
            VMA_MEMORY_USAGE_AUTO,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        if (!frame.debugLineBuf.buffer || !frame.debugLineBuf.mapped) {
            log::error("Failed to create per-frame dynamic debug line vertex buffer");
            return false;
        }

        frame.heldItemBuf = createBuffer(
            m_context.allocator(),
            static_cast<VkDeviceSize>(MAX_HELD_ITEM_VERTICES) * sizeof(HeldItemVertex),
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
            VMA_MEMORY_USAGE_AUTO,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        if (!frame.heldItemBuf.buffer || !frame.heldItemBuf.mapped) {
            log::error("Failed to create per-frame held item vertex buffer");
            return false;
        }
        frame.uploadedHeldItemRev = 0;

        frame.ghostVoxelBuf = createBuffer(
            m_context.allocator(),
            static_cast<VkDeviceSize>(MAX_GHOST_VOXEL_VERTICES) * sizeof(GhostVoxelVertex),
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
            VMA_MEMORY_USAGE_AUTO,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        if (!frame.ghostVoxelBuf.buffer || !frame.ghostVoxelBuf.mapped) {
            log::error("Failed to create per-frame ghost voxel preview vertex buffer");
            return false;
        }
        frame.uploadedGhostVoxelRev = 0;
    }
    return true;
}

void Renderer::destroyFrameSyncObjects() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    for (auto& frame : m_frames) {
        destroyBuffer(m_context.allocator(), frame.ghostVoxelBuf);
        destroyBuffer(m_context.allocator(), frame.heldItemBuf);
        destroyBuffer(m_context.allocator(), frame.debugLineBuf);
        destroyBuffer(m_context.allocator(), frame.stagingBuffer);
        destroyBuffer(m_context.allocator(), frame.countReadbackBuf);
        destroyBuffer(m_context.allocator(), frame.drawCountBuf);
        destroyBuffer(m_context.allocator(), frame.waterIndirectBuf);
        destroyBuffer(m_context.allocator(), frame.opaqueIndirectBuf);
        destroyBuffer(m_context.allocator(), frame.cullUbo);
        destroyBuffer(m_context.allocator(), frame.frameUbo);
        if (frame.inFlightFence != VK_NULL_HANDLE) {
            vkDestroyFence(dev, frame.inFlightFence, nullptr);
            frame.inFlightFence = VK_NULL_HANDLE;
        }
        if (frame.imageAvailableSemaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(dev, frame.imageAvailableSemaphore, nullptr);
            frame.imageAvailableSemaphore = VK_NULL_HANDLE;
        }
        if (frame.commandPool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(dev, frame.commandPool, nullptr);
            frame.commandPool   = VK_NULL_HANDLE;
            frame.commandBuffer = VK_NULL_HANDLE;
        }
    }
}

bool Renderer::createPresentSemaphores() {
    destroyPresentSemaphores();

    VkSemaphoreCreateInfo semInfo{};
    semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    m_renderFinishedSemaphores.resize(m_swapchain.imageCount(), VK_NULL_HANDLE);
    for (auto& sem : m_renderFinishedSemaphores) {
        if (vkCreateSemaphore(m_context.device(), &semInfo, nullptr, &sem) != VK_SUCCESS) {
            log::error("Failed to create present semaphore");
            return false;
        }
    }
    return true;
}

void Renderer::destroyPresentSemaphores() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    for (auto& sem : m_renderFinishedSemaphores) {
        if (sem != VK_NULL_HANDLE) {
            vkDestroySemaphore(dev, sem, nullptr);
        }
    }
    m_renderFinishedSemaphores.clear();
}

bool Renderer::createDescriptors() {
    // 1. Graphics Global Set 0: binding 0 = FrameUBO, binding 1 = Texture2DArray, binding 2 = ChunkMeta SSBO
    const VkDescriptorSetLayoutBinding globalBindings[3] = {
        { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
        { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr }
    };
    VkDescriptorSetLayoutCreateInfo globalLayoutInfo{};
    globalLayoutInfo.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    globalLayoutInfo.bindingCount = 3;
    globalLayoutInfo.pBindings    = globalBindings;

    if (vkCreateDescriptorSetLayout(m_context.device(), &globalLayoutInfo, nullptr, &m_globalSetLayout) != VK_SUCCESS) {
        log::error("Failed to create global descriptor set layout");
        return false;
    }

    // 2. Compute Culling Set 0:
    //    0 = CullUBO, 1 = ChunkMeta SSBO, 2 = OpaqueCmds SSBO, 3 = WaterCmds SSBO, 4 = DrawCount SSBO
    const VkDescriptorSetLayoutBinding cullBindings[5] = {
        { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }
    };
    VkDescriptorSetLayoutCreateInfo cullLayoutInfo{};
    cullLayoutInfo.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    cullLayoutInfo.bindingCount = 5;
    cullLayoutInfo.pBindings    = cullBindings;

    if (vkCreateDescriptorSetLayout(m_context.device(), &cullLayoutInfo, nullptr, &m_cullSetLayout) != VK_SUCCESS) {
        log::error("Failed to create compute culling descriptor set layout");
        return false;
    }

    // 2b. OIT Per-Pass Descriptor Set Layouts (strictly separated so no bound descriptor ever aliases an active attachment)
    //     Pass 2 Set: binding 0 = uOitDepthBounds
    //     Pass 3 Set: binding 0 = uOitDepthBounds, bindings 1..4 = uOitTransBins[0..3]
    //     Pass 4 Set: bindings 0..3 = uOitTransBins[0..3], binding 4 = uOitColorAccum
    {
        const VkDescriptorSetLayoutBinding pass2Binding{
            0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr
        };
        VkDescriptorSetLayoutCreateInfo pass2Info{};
        pass2Info.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        pass2Info.bindingCount = 1;
        pass2Info.pBindings    = &pass2Binding;
        if (vkCreateDescriptorSetLayout(m_context.device(), &pass2Info, nullptr, &m_oitPass2SetLayout) != VK_SUCCESS) {
            log::error("Failed to create OIT Pass 2 descriptor set layout");
            return false;
        }

        const VkDescriptorSetLayoutBinding pass34Bindings[5] = {
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            { 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr }
        };
        VkDescriptorSetLayoutCreateInfo pass34Info{};
        pass34Info.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        pass34Info.bindingCount = 5;
        pass34Info.pBindings    = pass34Bindings;
        if (vkCreateDescriptorSetLayout(m_context.device(), &pass34Info, nullptr, &m_oitPass3SetLayout) != VK_SUCCESS ||
            vkCreateDescriptorSetLayout(m_context.device(), &pass34Info, nullptr, &m_oitPass4SetLayout) != VK_SUCCESS) {
            log::error("Failed to create OIT Pass 3/4 descriptor set layouts");
            return false;
        }

        VkSamplerCreateInfo samplerInfo{};
        samplerInfo.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        samplerInfo.magFilter    = VK_FILTER_NEAREST;
        samplerInfo.minFilter    = VK_FILTER_NEAREST;
        samplerInfo.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.minLod       = 0.0f;
        samplerInfo.maxLod       = 0.0f;
        if (vkCreateSampler(m_context.device(), &samplerInfo, nullptr, &m_oitSampler) != VK_SUCCESS) {
            log::error("Failed to create OIT nearest sampler");
            return false;
        }
    }

    // 3. Descriptor Pool for Graphics Global Sets, Compute Cull Sets, and OIT Pass 2/3/4 Sets
    const VkDescriptorPoolSize poolSizes[3] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, MAX_FRAMES_IN_FLIGHT * 2u },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MAX_FRAMES_IN_FLIGHT + 11u },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, MAX_FRAMES_IN_FLIGHT * 5u }
    };
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets       = MAX_FRAMES_IN_FLIGHT * 2u + 3u;
    poolInfo.poolSizeCount = 3;
    poolInfo.pPoolSizes    = poolSizes;

    if (vkCreateDescriptorPool(m_context.device(), &poolInfo, nullptr, &m_descriptorPool) != VK_SUCCESS) {
        log::error("Failed to create descriptor pool");
        return false;
    }

    // Allocate OIT Pass 2 / 3 / 4 Descriptor Sets
    {
        const VkDescriptorSetLayout oitLayouts[3] = {
            m_oitPass2SetLayout, m_oitPass3SetLayout, m_oitPass4SetLayout
        };
        VkDescriptorSetAllocateInfo oitAlloc{};
        oitAlloc.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        oitAlloc.descriptorPool     = m_descriptorPool;
        oitAlloc.descriptorSetCount = 3;
        oitAlloc.pSetLayouts        = oitLayouts;
        VkDescriptorSet oitSets[3]{};
        if (vkAllocateDescriptorSets(m_context.device(), &oitAlloc, oitSets) != VK_SUCCESS) {
            log::error("Failed to allocate OIT descriptor sets");
            return false;
        }
        m_oitPass2Set = oitSets[0];
        m_oitPass3Set = oitSets[1];
        m_oitPass4Set = oitSets[2];
    }

    // Allocate Graphics Global Sets
    std::array<VkDescriptorSetLayout, MAX_FRAMES_IN_FLIGHT> globalLayouts{};
    globalLayouts.fill(m_globalSetLayout);
    VkDescriptorSetAllocateInfo globalAlloc{};
    globalAlloc.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    globalAlloc.descriptorPool     = m_descriptorPool;
    globalAlloc.descriptorSetCount = MAX_FRAMES_IN_FLIGHT;
    globalAlloc.pSetLayouts        = globalLayouts.data();

    std::array<VkDescriptorSet, MAX_FRAMES_IN_FLIGHT> globalSets{};
    if (vkAllocateDescriptorSets(m_context.device(), &globalAlloc, globalSets.data()) != VK_SUCCESS) {
        log::error("Failed to allocate global descriptor sets");
        return false;
    }

    // Allocate Compute Cull Sets
    std::array<VkDescriptorSetLayout, MAX_FRAMES_IN_FLIGHT> cullLayouts{};
    cullLayouts.fill(m_cullSetLayout);
    VkDescriptorSetAllocateInfo cullAlloc{};
    cullAlloc.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    cullAlloc.descriptorPool     = m_descriptorPool;
    cullAlloc.descriptorSetCount = MAX_FRAMES_IN_FLIGHT;
    cullAlloc.pSetLayouts        = cullLayouts.data();

    std::array<VkDescriptorSet, MAX_FRAMES_IN_FLIGHT> cullSets{};
    if (vkAllocateDescriptorSets(m_context.device(), &cullAlloc, cullSets.data()) != VK_SUCCESS) {
        log::error("Failed to allocate compute culling descriptor sets");
        return false;
    }

    const VkDescriptorBufferInfo metaBufInfo{
        m_chunkPool.metaBuffer(), 0, m_chunkPool.metaBufferSize()
    };

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        m_frames[i].descriptorSet     = globalSets[i];
        m_frames[i].cullDescriptorSet = cullSets[i];

        const VkDescriptorBufferInfo frameUboInfo{ m_frames[i].frameUbo.buffer, 0, sizeof(FrameUniformData) };
        const VkDescriptorBufferInfo cullUboInfo{ m_frames[i].cullUbo.buffer, 0, sizeof(CullUniformData) };
        const VkDescriptorBufferInfo opaqueCmdInfo{ m_frames[i].opaqueIndirectBuf.buffer, 0, m_frames[i].opaqueIndirectBuf.size };
        const VkDescriptorBufferInfo waterCmdInfo{ m_frames[i].waterIndirectBuf.buffer, 0, m_frames[i].waterIndirectBuf.size };
        const VkDescriptorBufferInfo drawCountInfo{ m_frames[i].drawCountBuf.buffer, 0, m_frames[i].drawCountBuf.size };

        std::array<VkWriteDescriptorSet, 7> writes{};
        // Graphics Global Set 0
        writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_frames[i].descriptorSet, 0, 0, 1,
                      VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &frameUboInfo, nullptr };
        writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_frames[i].descriptorSet, 2, 0, 1,
                      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &metaBufInfo, nullptr };
        // Compute Cull Set 0
        writes[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_frames[i].cullDescriptorSet, 0, 0, 1,
                      VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &cullUboInfo, nullptr };
        writes[3] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_frames[i].cullDescriptorSet, 1, 0, 1,
                      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &metaBufInfo, nullptr };
        writes[4] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_frames[i].cullDescriptorSet, 2, 0, 1,
                      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &opaqueCmdInfo, nullptr };
        writes[5] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_frames[i].cullDescriptorSet, 3, 0, 1,
                      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &waterCmdInfo, nullptr };
        writes[6] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_frames[i].cullDescriptorSet, 4, 0, 1,
                      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &drawCountInfo, nullptr };

        vkUpdateDescriptorSets(m_context.device(), static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    }

    return true;
}

void Renderer::updateDescriptorTextureBindings() {
    if (m_textureArray.imageView() == VK_NULL_HANDLE || m_textureArray.sampler() == VK_NULL_HANDLE) {
        return;
    }

    VkDescriptorImageInfo imgInfo{};
    imgInfo.sampler     = m_textureArray.sampler();
    imgInfo.imageView   = m_textureArray.imageView();
    imgInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        VkWriteDescriptorSet write{};
        write.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet          = m_frames[i].descriptorSet;
        write.dstBinding      = 1;
        write.descriptorCount = 1;
        write.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo      = &imgInfo;
        vkUpdateDescriptorSets(m_context.device(), 1, &write, 0, nullptr);
    }
}

void Renderer::destroyDescriptors() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    if (m_oitSampler != VK_NULL_HANDLE) {
        vkDestroySampler(dev, m_oitSampler, nullptr);
        m_oitSampler = VK_NULL_HANDLE;
    }
    if (m_descriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(dev, m_descriptorPool, nullptr);
        m_descriptorPool = VK_NULL_HANDLE;
    }
    if (m_oitPass4SetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(dev, m_oitPass4SetLayout, nullptr);
        m_oitPass4SetLayout = VK_NULL_HANDLE;
    }
    if (m_oitPass3SetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(dev, m_oitPass3SetLayout, nullptr);
        m_oitPass3SetLayout = VK_NULL_HANDLE;
    }
    if (m_oitPass2SetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(dev, m_oitPass2SetLayout, nullptr);
        m_oitPass2SetLayout = VK_NULL_HANDLE;
    }
    if (m_cullSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(dev, m_cullSetLayout, nullptr);
        m_cullSetLayout = VK_NULL_HANDLE;
    }
    if (m_globalSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(dev, m_globalSetLayout, nullptr);
        m_globalSetLayout = VK_NULL_HANDLE;
    }
    m_oitPass2Set = VK_NULL_HANDLE;
    m_oitPass3Set = VK_NULL_HANDLE;
    m_oitPass4Set = VK_NULL_HANDLE;
    for (auto& frame : m_frames) {
        frame.descriptorSet     = VK_NULL_HANDLE;
        frame.cullDescriptorSet = VK_NULL_HANDLE;
    }
}

bool Renderer::createOitResources() {
    destroyOitResources();

    const VkExtent2D ext = m_swapchain.extent();
    if (ext.width == 0u || ext.height == 0u) {
        return true;
    }

    // Probe RG32F color-attachment blend support; fall back to mandatory RG16F on devices without FP32 blend.
    VkFormatProperties fmtProps{};
    vkGetPhysicalDeviceFormatProperties(m_context.physicalDevice(), VK_FORMAT_R32G32_SFLOAT, &fmtProps);
    const VkFormatFeatureFlags requiredFeatures =
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    m_oitDepthBoundsFormat = ((fmtProps.optimalTilingFeatures & requiredFeatures) == requiredFeatures)
        ? VK_FORMAT_R32G32_SFLOAT
        : VK_FORMAT_R16G16_SFLOAT;

    auto createOitImage = [&](VkFormat format, OitImage& outImg) -> bool {
        VkImageCreateInfo imgInfo{};
        imgInfo.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imgInfo.imageType     = VK_IMAGE_TYPE_2D;
        imgInfo.format        = format;
        imgInfo.extent        = { ext.width, ext.height, 1 };
        imgInfo.mipLevels     = 1;
        imgInfo.arrayLayers   = 1;
        imgInfo.samples       = VK_SAMPLE_COUNT_1_BIT;
        imgInfo.tiling        = VK_IMAGE_TILING_OPTIMAL;
        imgInfo.usage         = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        imgInfo.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
        imgInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage         = VMA_MEMORY_USAGE_AUTO;
        allocInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

        if (vmaCreateImage(m_context.allocator(), &imgInfo, &allocInfo,
                           &outImg.image, &outImg.allocation, nullptr) != VK_SUCCESS) {
            log::error("Failed to create OIT offscreen image (format=%d, %ux%u)",
                       static_cast<int>(format), ext.width, ext.height);
            return false;
        }

        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image                           = outImg.image;
        viewInfo.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format                          = format;
        viewInfo.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel   = 0;
        viewInfo.subresourceRange.levelCount     = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount     = 1;

        if (vkCreateImageView(m_context.device(), &viewInfo, nullptr, &outImg.view) != VK_SUCCESS) {
            log::error("Failed to create OIT image view");
            vmaDestroyImage(m_context.allocator(), outImg.image, outImg.allocation);
            outImg = {};
            return false;
        }
        return true;
    };

    if (!createOitImage(m_oitDepthBoundsFormat, m_oitDepthBounds)) {
        destroyOitResources();
        return false;
    }
    for (auto& binImg : m_oitTransBins) {
        if (!createOitImage(VK_FORMAT_R16G16B16A16_SFLOAT, binImg)) {
            destroyOitResources();
            return false;
        }
    }
    if (!createOitImage(VK_FORMAT_R16G16B16A16_SFLOAT, m_oitColorAccum)) {
        destroyOitResources();
        return false;
    }

    updateOitDescriptorBindings();
    m_oitReady = true;
    log::info("OIT offscreen targets ready: %ux%u (DepthBounds=%s, 16 Depth-Bins in 4xRGBA16F, ColorAccum=RGBA16F)",
              ext.width, ext.height,
              m_oitDepthBoundsFormat == VK_FORMAT_R32G32_SFLOAT ? "RG32F" : "RG16F");
    return true;
}

void Renderer::destroyOitResources() {
    m_oitReady = false;
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    auto destroyImg = [&](OitImage& img) {
        if (img.view != VK_NULL_HANDLE) {
            vkDestroyImageView(dev, img.view, nullptr);
            img.view = VK_NULL_HANDLE;
        }
        if (img.image != VK_NULL_HANDLE) {
            vmaDestroyImage(m_context.allocator(), img.image, img.allocation);
            img.image      = VK_NULL_HANDLE;
            img.allocation = VK_NULL_HANDLE;
        }
    };

    destroyImg(m_oitColorAccum);
    for (auto& binImg : m_oitTransBins) {
        destroyImg(binImg);
    }
    destroyImg(m_oitDepthBounds);
}

void Renderer::updateOitDescriptorBindings() {
    if (m_oitSampler == VK_NULL_HANDLE || m_oitDepthBounds.view == VK_NULL_HANDLE ||
        m_oitColorAccum.view == VK_NULL_HANDLE || m_oitPass2Set == VK_NULL_HANDLE ||
        m_oitPass3Set == VK_NULL_HANDLE || m_oitPass4Set == VK_NULL_HANDLE) {
        return;
    }

    const VkDescriptorImageInfo boundsInfo{
        m_oitSampler, m_oitDepthBounds.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
    };
    std::array<VkDescriptorImageInfo, 4> binInfos{};
    for (size_t i = 0; i < 4; ++i) {
        binInfos[i] = { m_oitSampler, m_oitTransBins[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    }
    const VkDescriptorImageInfo accumInfo{
        m_oitSampler, m_oitColorAccum.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
    };

    std::array<VkWriteDescriptorSet, 11> writes{};
    // Pass 2 Set: binding 0 = uOitDepthBounds
    writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_oitPass2Set, 0, 0, 1,
                  VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &boundsInfo, nullptr, nullptr };

    // Pass 3 Set: binding 0 = uOitDepthBounds, bindings 1..4 = uOitTransBins[0..3]
    writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_oitPass3Set, 0, 0, 1,
                  VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &boundsInfo, nullptr, nullptr };
    for (uint32_t i = 0; i < 4; ++i) {
        writes[2 + i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_oitPass3Set, 1u + i, 0, 1,
                          VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &binInfos[i], nullptr, nullptr };
    }

    // Pass 4 Set: bindings 0..3 = uOitTransBins[0..3], binding 4 = uOitColorAccum
    for (uint32_t i = 0; i < 4; ++i) {
        writes[6 + i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_oitPass4Set, i, 0, 1,
                          VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &binInfos[i], nullptr, nullptr };
    }
    writes[10] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_oitPass4Set, 4, 0, 1,
                   VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &accumInfo, nullptr, nullptr };

    vkUpdateDescriptorSets(m_context.device(), static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
}

bool Renderer::createSharedIndexBuffer() {
    m_maxIndexedQuads = SHARED_INDEX_MAX_QUADS;
    std::vector<uint32_t> indices(static_cast<size_t>(m_maxIndexedQuads) * 6);
    for (uint32_t q = 0; q < m_maxIndexedQuads; ++q) {
        const uint32_t v = q * 4;
        const size_t   i = static_cast<size_t>(q) * 6;
        indices[i + 0] = v + 0;
        indices[i + 1] = v + 1;
        indices[i + 2] = v + 2;
        indices[i + 3] = v + 2;
        indices[i + 4] = v + 3;
        indices[i + 5] = v + 0;
    }

    const VkDeviceSize byteSize = indices.size() * sizeof(uint32_t);
    m_sharedIndexBuffer = createBuffer(
        m_context.allocator(), byteSize,
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VMA_MEMORY_USAGE_AUTO, 0);
    if (!m_sharedIndexBuffer.buffer) {
        log::error("Failed to create shared static index buffer");
        return false;
    }

    if (!m_uploader.uploadBufferData(indices.data(), byteSize, m_sharedIndexBuffer.buffer)) {
        log::error("Failed to upload shared static index buffer");
        destroyBuffer(m_context.allocator(), m_sharedIndexBuffer);
        return false;
    }

    log::info("Shared voxel index buffer ready: %u max quads (%.2f MB)",
              m_maxIndexedQuads, static_cast<double>(byteSize) / (1024.0 * 1024.0));
    return true;
}

bool Renderer::createSkyPipeline(const std::string& shaderDir) {
    const std::filesystem::path dir = pathFromUtf8(shaderDir);
    VkShaderModule vert = loadShaderModule(m_context.device(), pathToUtf8(dir / "sky.vert.spv"));
    VkShaderModule frag = loadShaderModule(m_context.device(), pathToUtf8(dir / "sky.frag.spv"));
    if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE) {
        if (vert != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), vert, nullptr);
        if (frag != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), frag, nullptr);
        return false;
    }

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset     = 0;
    pushRange.size       = sizeof(SkyPushConstants);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges    = &pushRange;

    if (vkCreatePipelineLayout(m_context.device(), &layoutInfo, nullptr, &m_skyPipelineLayout) != VK_SUCCESS) {
        log::error("Failed to create sky pipeline layout");
        vkDestroyShaderModule(m_context.device(), vert, nullptr);
        vkDestroyShaderModule(m_context.device(), frag, nullptr);
        return false;
    }

    GraphicsPipelineBuilder builder;
    m_skyPipeline = builder
        .setShaders(vert, frag)
        .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
        .setPolygonMode(VK_POLYGON_MODE_FILL)
        .setCullMode(VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE)
        .setColorAttachmentFormat(m_swapchain.colorFormat())
        .setDepthFormat(m_swapchain.depthFormat())
        .disableDepthTest()
        .disableBlending()
        .build(m_context.device(), m_skyPipelineLayout);

    vkDestroyShaderModule(m_context.device(), vert, nullptr);
    vkDestroyShaderModule(m_context.device(), frag, nullptr);

    return m_skyPipeline != VK_NULL_HANDLE;
}

void Renderer::destroySkyPipeline() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    if (m_skyPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_skyPipeline, nullptr);
        m_skyPipeline = VK_NULL_HANDLE;
    }
    if (m_skyPipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, m_skyPipelineLayout, nullptr);
        m_skyPipelineLayout = VK_NULL_HANDLE;
    }
}

bool Renderer::createVoxelPipelines(const std::string& shaderDir) {
    const std::filesystem::path dir = pathFromUtf8(shaderDir);
    VkShaderModule vert       = loadShaderModule(m_context.device(), pathToUtf8(dir / "voxel.vert.spv"));
    VkShaderModule opaqueFrag = loadShaderModule(m_context.device(), pathToUtf8(dir / "voxel_opaque.frag.spv"));
    VkShaderModule waterFrag  = loadShaderModule(m_context.device(), pathToUtf8(dir / "voxel_water.frag.spv"));

    auto cleanupModules = [&]() {
        if (vert != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), vert, nullptr);
        if (opaqueFrag != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), opaqueFrag, nullptr);
        if (waterFrag != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), waterFrag, nullptr);
    };

    if (vert == VK_NULL_HANDLE || opaqueFrag == VK_NULL_HANDLE || waterFrag == VK_NULL_HANDLE) {
        cleanupModules();
        return false;
    }

    // M6: No per-chunk push constants! Chunk origin is fetched via ChunkMeta SSBO[gl_BaseInstance].
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts    = &m_globalSetLayout;

    if (vkCreatePipelineLayout(m_context.device(), &layoutInfo, nullptr, &m_voxelPipelineLayout) != VK_SUCCESS) {
        log::error("Failed to create voxel pipeline layout");
        cleanupModules();
        return false;
    }

    VkVertexInputBindingDescription binding{};
    binding.binding   = 0;
    binding.stride    = sizeof(PackedVoxelVertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    std::vector<VkVertexInputAttributeDescription> attrs(4);
    attrs[0].location = 0;
    attrs[0].binding  = 0;
    attrs[0].format   = VK_FORMAT_R32_UINT;
    attrs[0].offset   = offsetof(PackedVoxelVertex, word0);

    attrs[1].location = 1;
    attrs[1].binding  = 0;
    attrs[1].format   = VK_FORMAT_R32_UINT;
    attrs[1].offset   = offsetof(PackedVoxelVertex, word1);

    attrs[2].location = 2;
    attrs[2].binding  = 0;
    attrs[2].format   = VK_FORMAT_R32_UINT;
    attrs[2].offset   = offsetof(PackedVoxelVertex, word2);

    attrs[3].location = 3;
    attrs[3].binding  = 0;
    attrs[3].format   = VK_FORMAT_R32_UINT;
    attrs[3].offset   = offsetof(PackedVoxelVertex, word3);

    {
        GraphicsPipelineBuilder builder;
        m_voxelOpaquePipeline = builder
            .setShaders(vert, opaqueFrag)
            .setVertexInput({ binding }, attrs)
            .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
            .setPolygonMode(VK_POLYGON_MODE_FILL)
            .setCullMode(VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE)
            .setColorAttachmentFormat(m_swapchain.colorFormat())
            .setDepthFormat(m_swapchain.depthFormat())
            .enableDepthTest(true, VK_COMPARE_OP_LESS)
            .disableBlending()
            .build(m_context.device(), m_voxelPipelineLayout);
    }

    if (m_context.supportsWireframe()) {
        GraphicsPipelineBuilder builder;
        m_voxelWireframePipeline = builder
            .setShaders(vert, opaqueFrag)
            .setVertexInput({ binding }, attrs)
            .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
            .setPolygonMode(VK_POLYGON_MODE_LINE)
            .setCullMode(VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE)
            .setColorAttachmentFormat(m_swapchain.colorFormat())
            .setDepthFormat(m_swapchain.depthFormat())
            .enableDepthTest(true, VK_COMPARE_OP_LESS)
            .disableBlending()
            .build(m_context.device(), m_voxelPipelineLayout);
    }

    {
        GraphicsPipelineBuilder builder;
        m_voxelWaterPipeline = builder
            .setShaders(vert, waterFrag)
            .setVertexInput({ binding }, attrs)
            .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
            .setPolygonMode(VK_POLYGON_MODE_FILL)
            .setCullMode(VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE)
            .setColorAttachmentFormat(m_swapchain.colorFormat())
            .setDepthFormat(m_swapchain.depthFormat())
            .enableDepthTest(false, VK_COMPARE_OP_LESS)
            .enableAlphaBlending()
            .build(m_context.device(), m_voxelPipelineLayout);
    }

    cleanupModules();
    return (m_voxelOpaquePipeline != VK_NULL_HANDLE) && (m_voxelWaterPipeline != VK_NULL_HANDLE);
}

void Renderer::destroyVoxelPipelines() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    if (m_voxelWaterPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_voxelWaterPipeline, nullptr);
        m_voxelWaterPipeline = VK_NULL_HANDLE;
    }
    if (m_voxelWireframePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_voxelWireframePipeline, nullptr);
        m_voxelWireframePipeline = VK_NULL_HANDLE;
    }
    if (m_voxelOpaquePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_voxelOpaquePipeline, nullptr);
        m_voxelOpaquePipeline = VK_NULL_HANDLE;
    }
    if (m_voxelPipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, m_voxelPipelineLayout, nullptr);
        m_voxelPipelineLayout = VK_NULL_HANDLE;
    }
}

bool Renderer::createOitPipelines(const std::string& shaderDir) {
    const std::filesystem::path dir = pathFromUtf8(shaderDir);
    VkShaderModule voxelVert     = loadShaderModule(m_context.device(), pathToUtf8(dir / "voxel.vert.spv"));
    VkShaderModule alphaVert     = loadShaderModule(m_context.device(), pathToUtf8(dir / "voxel_oit_alpha.vert.spv"));
    VkShaderModule boundsFrag    = loadShaderModule(m_context.device(), pathToUtf8(dir / "oit_depth_bounds.frag.spv"));
    VkShaderModule transFrag     = loadShaderModule(m_context.device(), pathToUtf8(dir / "oit_transmittance.frag.spv"));
    VkShaderModule accumFrag     = loadShaderModule(m_context.device(), pathToUtf8(dir / "oit_accumulate.frag.spv"));
    VkShaderModule compVert      = loadShaderModule(m_context.device(), pathToUtf8(dir / "oit_composite.vert.spv"));
    VkShaderModule compFrag      = loadShaderModule(m_context.device(), pathToUtf8(dir / "oit_composite.frag.spv"));

    auto cleanupModules = [&]() {
        VkDevice dev = m_context.device();
        if (voxelVert  != VK_NULL_HANDLE) vkDestroyShaderModule(dev, voxelVert, nullptr);
        if (alphaVert  != VK_NULL_HANDLE) vkDestroyShaderModule(dev, alphaVert, nullptr);
        if (boundsFrag != VK_NULL_HANDLE) vkDestroyShaderModule(dev, boundsFrag, nullptr);
        if (transFrag  != VK_NULL_HANDLE) vkDestroyShaderModule(dev, transFrag, nullptr);
        if (accumFrag  != VK_NULL_HANDLE) vkDestroyShaderModule(dev, accumFrag, nullptr);
        if (compVert   != VK_NULL_HANDLE) vkDestroyShaderModule(dev, compVert, nullptr);
        if (compFrag   != VK_NULL_HANDLE) vkDestroyShaderModule(dev, compFrag, nullptr);
    };

    if (voxelVert == VK_NULL_HANDLE || alphaVert == VK_NULL_HANDLE || boundsFrag == VK_NULL_HANDLE ||
        transFrag == VK_NULL_HANDLE || accumFrag == VK_NULL_HANDLE || compVert == VK_NULL_HANDLE ||
        compFrag == VK_NULL_HANDLE) {
        cleanupModules();
        return false;
    }

    // Pipeline layouts:
    //   Pass 1 (Depth Bounds): reuses m_voxelPipelineLayout (Set 0 = Global)
    //   Pass 2 (Transmittance): Set 0 = Global, Set 1 = m_oitPass2SetLayout
    //   Pass 3 (Accumulate):    Set 0 = Global, Set 1 = m_oitPass3SetLayout
    //   Pass 4 (Composite):     Set 0 = m_oitPass4SetLayout
    {
        const VkDescriptorSetLayout transSets[2] = { m_globalSetLayout, m_oitPass2SetLayout };
        VkPipelineLayoutCreateInfo info{};
        info.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        info.setLayoutCount = 2;
        info.pSetLayouts    = transSets;
        if (vkCreatePipelineLayout(m_context.device(), &info, nullptr, &m_oitTransmittancePipelineLayout) != VK_SUCCESS) {
            log::error("Failed to create OIT transmittance pipeline layout");
            cleanupModules();
            return false;
        }
    }
    {
        const VkDescriptorSetLayout accumSets[2] = { m_globalSetLayout, m_oitPass3SetLayout };
        VkPipelineLayoutCreateInfo info{};
        info.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        info.setLayoutCount = 2;
        info.pSetLayouts    = accumSets;
        if (vkCreatePipelineLayout(m_context.device(), &info, nullptr, &m_oitAccumulatePipelineLayout) != VK_SUCCESS) {
            log::error("Failed to create OIT accumulate pipeline layout");
            cleanupModules();
            return false;
        }
    }
    {
        VkPipelineLayoutCreateInfo info{};
        info.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        info.setLayoutCount = 1;
        info.pSetLayouts    = &m_oitPass4SetLayout;
        if (vkCreatePipelineLayout(m_context.device(), &info, nullptr, &m_oitCompositePipelineLayout) != VK_SUCCESS) {
            log::error("Failed to create OIT composite pipeline layout");
            cleanupModules();
            return false;
        }
    }

    VkVertexInputBindingDescription binding{};
    binding.binding   = 0;
    binding.stride    = sizeof(PackedVoxelVertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    std::vector<VkVertexInputAttributeDescription> attrs(4);
    attrs[0] = { 0, 0, VK_FORMAT_R32_UINT, static_cast<uint32_t>(offsetof(PackedVoxelVertex, word0)) };
    attrs[1] = { 1, 0, VK_FORMAT_R32_UINT, static_cast<uint32_t>(offsetof(PackedVoxelVertex, word1)) };
    attrs[2] = { 2, 0, VK_FORMAT_R32_UINT, static_cast<uint32_t>(offsetof(PackedVoxelVertex, word2)) };
    attrs[3] = { 3, 0, VK_FORMAT_R32_UINT, static_cast<uint32_t>(offsetof(PackedVoxelVertex, word3)) };

    // Pass 1: Depth Bounds (RG32F / RG16F, MAX blend, depth test LESS, no depth write)
    {
        GraphicsPipelineBuilder builder;
        m_oitDepthBoundsPipeline = builder
            .setShaders(alphaVert, boundsFrag)
            .setVertexInput({ binding }, attrs)
            .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
            .setPolygonMode(VK_POLYGON_MODE_FILL)
            .setCullMode(VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE)
            .setColorAttachmentFormat(m_oitDepthBoundsFormat)
            .setDepthFormat(m_swapchain.depthFormat())
            .enableDepthTest(false, VK_COMPARE_OP_LESS)
            .enableMaxBlending()
            .build(m_context.device(), m_voxelPipelineLayout);
    }

    // Pass 2: 16 Depth-Bin Transmittance (4x RGBA16F MRT, ADD blend, depth test LESS, no depth write)
    {
        const std::vector<VkFormat> binFormats = {
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_FORMAT_R16G16B16A16_SFLOAT
        };
        GraphicsPipelineBuilder builder;
        m_oitTransmittancePipeline = builder
            .setShaders(alphaVert, transFrag)
            .setVertexInput({ binding }, attrs)
            .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
            .setPolygonMode(VK_POLYGON_MODE_FILL)
            .setCullMode(VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE)
            .setColorAttachmentFormats(binFormats)
            .setDepthFormat(m_swapchain.depthFormat())
            .enableDepthTest(false, VK_COMPARE_OP_LESS)
            .enableAdditiveBlending()
            .build(m_context.device(), m_oitTransmittancePipelineLayout);
    }

    // Pass 3: Front-Transmittance Weighted Color Accumulation (RGBA16F, ADD blend, depth test LESS, no depth write)
    {
        GraphicsPipelineBuilder builder;
        m_oitAccumulatePipeline = builder
            .setShaders(voxelVert, accumFrag)
            .setVertexInput({ binding }, attrs)
            .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
            .setPolygonMode(VK_POLYGON_MODE_FILL)
            .setCullMode(VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE)
            .setColorAttachmentFormat(VK_FORMAT_R16G16B16A16_SFLOAT)
            .setDepthFormat(m_swapchain.depthFormat())
            .enableDepthTest(false, VK_COMPARE_OP_LESS)
            .enableAdditiveBlending()
            .build(m_context.device(), m_oitAccumulatePipelineLayout);
    }

    // Pass 4: Fullscreen Composite onto swapchain (Premultiplied alpha ONE, ONE_MINUS_SRC_ALPHA)
    {
        GraphicsPipelineBuilder builder;
        m_oitCompositePipeline = builder
            .setShaders(compVert, compFrag)
            .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
            .setPolygonMode(VK_POLYGON_MODE_FILL)
            .setCullMode(VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE)
            .setColorAttachmentFormat(m_swapchain.colorFormat())
            .setDepthFormat(m_swapchain.depthFormat())
            .disableDepthTest()
            .enablePremultipliedAlphaBlending()
            .build(m_context.device(), m_oitCompositePipelineLayout);
    }

    cleanupModules();
    return (m_oitDepthBoundsPipeline != VK_NULL_HANDLE) &&
           (m_oitTransmittancePipeline != VK_NULL_HANDLE) &&
           (m_oitAccumulatePipeline != VK_NULL_HANDLE) &&
           (m_oitCompositePipeline != VK_NULL_HANDLE);
}

void Renderer::destroyOitPipelines() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    if (m_oitCompositePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_oitCompositePipeline, nullptr);
        m_oitCompositePipeline = VK_NULL_HANDLE;
    }
    if (m_oitCompositePipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, m_oitCompositePipelineLayout, nullptr);
        m_oitCompositePipelineLayout = VK_NULL_HANDLE;
    }
    if (m_oitAccumulatePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_oitAccumulatePipeline, nullptr);
        m_oitAccumulatePipeline = VK_NULL_HANDLE;
    }
    if (m_oitAccumulatePipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, m_oitAccumulatePipelineLayout, nullptr);
        m_oitAccumulatePipelineLayout = VK_NULL_HANDLE;
    }
    if (m_oitTransmittancePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_oitTransmittancePipeline, nullptr);
        m_oitTransmittancePipeline = VK_NULL_HANDLE;
    }
    if (m_oitTransmittancePipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, m_oitTransmittancePipelineLayout, nullptr);
        m_oitTransmittancePipelineLayout = VK_NULL_HANDLE;
    }
    if (m_oitDepthBoundsPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_oitDepthBoundsPipeline, nullptr);
        m_oitDepthBoundsPipeline = VK_NULL_HANDLE;
    }
}

bool Renderer::createCullPipeline(const std::string& shaderDir) {
    const std::filesystem::path dir = pathFromUtf8(shaderDir);
    VkShaderModule comp = loadShaderModule(m_context.device(), pathToUtf8(dir / "cull_chunks.comp.spv"));
    if (comp == VK_NULL_HANDLE) {
        return false;
    }

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts    = &m_cullSetLayout;

    if (vkCreatePipelineLayout(m_context.device(), &layoutInfo, nullptr, &m_cullPipelineLayout) != VK_SUCCESS) {
        log::error("Failed to create compute culling pipeline layout");
        vkDestroyShaderModule(m_context.device(), comp, nullptr);
        return false;
    }

    VkComputePipelineCreateInfo pipeInfo{};
    pipeInfo.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipeInfo.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeInfo.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeInfo.stage.module = comp;
    pipeInfo.stage.pName  = "main";
    pipeInfo.layout       = m_cullPipelineLayout;

    const VkResult res = vkCreateComputePipelines(
        m_context.device(), VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &m_cullPipeline);
    vkDestroyShaderModule(m_context.device(), comp, nullptr);

    if (res != VK_SUCCESS) {
        log::error("Failed to create compute culling pipeline");
        return false;
    }
    return true;
}

void Renderer::destroyCullPipeline() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    if (m_cullPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_cullPipeline, nullptr);
        m_cullPipeline = VK_NULL_HANDLE;
    }
    if (m_cullPipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, m_cullPipelineLayout, nullptr);
        m_cullPipelineLayout = VK_NULL_HANDLE;
    }
}

bool Renderer::createDebugLinePipeline(const std::string& shaderDir) {
    const std::filesystem::path dir = pathFromUtf8(shaderDir);
    VkShaderModule vert = loadShaderModule(m_context.device(), pathToUtf8(dir / "debug_line.vert.spv"));
    VkShaderModule frag = loadShaderModule(m_context.device(), pathToUtf8(dir / "debug_line.frag.spv"));
    if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE) {
        if (vert != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), vert, nullptr);
        if (frag != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), frag, nullptr);
        return false;
    }

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    pushRange.offset     = 0;
    pushRange.size       = sizeof(DebugLinePushConstants);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges    = &pushRange;

    if (vkCreatePipelineLayout(m_context.device(), &layoutInfo, nullptr, &m_debugLinePipelineLayout) != VK_SUCCESS) {
        log::error("Failed to create debug line pipeline layout");
        vkDestroyShaderModule(m_context.device(), vert, nullptr);
        vkDestroyShaderModule(m_context.device(), frag, nullptr);
        return false;
    }

    VkVertexInputBindingDescription lineBinding{};
    lineBinding.binding   = 0;
    lineBinding.stride    = sizeof(DebugLineVertex);
    lineBinding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    std::vector<VkVertexInputAttributeDescription> lineAttrs(2);
    lineAttrs[0].location = 0;
    lineAttrs[0].binding  = 0;
    lineAttrs[0].format   = VK_FORMAT_R32G32B32_SFLOAT;
    lineAttrs[0].offset   = offsetof(DebugLineVertex, pos);

    lineAttrs[1].location = 1;
    lineAttrs[1].binding  = 0;
    lineAttrs[1].format   = VK_FORMAT_R32G32B32A32_SFLOAT;
    lineAttrs[1].offset   = offsetof(DebugLineVertex, color);

    GraphicsPipelineBuilder builder;
    m_debugLinePipeline = builder
        .setShaders(vert, frag)
        .setVertexInput({ lineBinding }, lineAttrs)
        .setInputTopology(VK_PRIMITIVE_TOPOLOGY_LINE_LIST)
        .setPolygonMode(VK_POLYGON_MODE_FILL)
        .setCullMode(VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE)
        .setColorAttachmentFormat(m_swapchain.colorFormat())
        .setDepthFormat(m_swapchain.depthFormat())
        .enableDepthTest(false, VK_COMPARE_OP_LESS_OR_EQUAL)
        .enableAlphaBlending()
        .build(m_context.device(), m_debugLinePipelineLayout);

    GraphicsPipelineBuilder overlayBuilder;
    m_debugLineOverlayPipeline = overlayBuilder
        .setShaders(vert, frag)
        .setVertexInput({ lineBinding }, lineAttrs)
        .setInputTopology(VK_PRIMITIVE_TOPOLOGY_LINE_LIST)
        .setPolygonMode(VK_POLYGON_MODE_FILL)
        .setCullMode(VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE)
        .setColorAttachmentFormat(m_swapchain.colorFormat())
        .setDepthFormat(m_swapchain.depthFormat())
        .disableDepthTest()
        .enableAlphaBlending()
        .build(m_context.device(), m_debugLinePipelineLayout);

    vkDestroyShaderModule(m_context.device(), vert, nullptr);
    vkDestroyShaderModule(m_context.device(), frag, nullptr);
    return m_debugLinePipeline != VK_NULL_HANDLE && m_debugLineOverlayPipeline != VK_NULL_HANDLE;
}

void Renderer::destroyDebugLinePipeline() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    if (m_debugLineOverlayPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_debugLineOverlayPipeline, nullptr);
        m_debugLineOverlayPipeline = VK_NULL_HANDLE;
    }
    if (m_debugLinePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_debugLinePipeline, nullptr);
        m_debugLinePipeline = VK_NULL_HANDLE;
    }
    if (m_debugLinePipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, m_debugLinePipelineLayout, nullptr);
        m_debugLinePipelineLayout = VK_NULL_HANDLE;
    }
}

bool Renderer::createHeldItemPipelines(const std::string& shaderDir) {
    const std::filesystem::path dir = pathFromUtf8(shaderDir);
    VkShaderModule vert = loadShaderModule(m_context.device(), pathToUtf8(dir / "held_item.vert.spv"));
    VkShaderModule frag = loadShaderModule(m_context.device(), pathToUtf8(dir / "held_item.frag.spv"));
    if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE) {
        if (vert != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), vert, nullptr);
        if (frag != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), frag, nullptr);
        return false;
    }

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    pushRange.offset     = 0;
    pushRange.size       = sizeof(HeldItemPushConstants);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount         = 1;
    layoutInfo.pSetLayouts            = &m_globalSetLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges    = &pushRange;

    if (vkCreatePipelineLayout(m_context.device(), &layoutInfo, nullptr, &m_heldItemPipelineLayout) != VK_SUCCESS) {
        log::error("Failed to create held item pipeline layout");
        vkDestroyShaderModule(m_context.device(), vert, nullptr);
        vkDestroyShaderModule(m_context.device(), frag, nullptr);
        return false;
    }

    VkVertexInputBindingDescription binding{};
    binding.binding   = 0;
    binding.stride    = sizeof(HeldItemVertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    std::vector<VkVertexInputAttributeDescription> attrs(6);
    attrs[0] = { 0, 0, VK_FORMAT_R32G32B32_SFLOAT,    static_cast<uint32_t>(offsetof(HeldItemVertex, pos)) };
    attrs[1] = { 1, 0, VK_FORMAT_R32G32B32_SFLOAT,    static_cast<uint32_t>(offsetof(HeldItemVertex, normal)) };
    attrs[2] = { 2, 0, VK_FORMAT_R32G32_SFLOAT,       static_cast<uint32_t>(offsetof(HeldItemVertex, uv)) };
    attrs[3] = { 3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(HeldItemVertex, color)) };
    attrs[4] = { 4, 0, VK_FORMAT_R32_UINT,            static_cast<uint32_t>(offsetof(HeldItemVertex, texLayer)) };
    attrs[5] = { 5, 0, VK_FORMAT_R32_UINT,            static_cast<uint32_t>(offsetof(HeldItemVertex, flags)) };

    {
        GraphicsPipelineBuilder builder;
        m_heldItemOpaquePipeline = builder
            .setShaders(vert, frag)
            .setVertexInput({ binding }, attrs)
            .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
            .setPolygonMode(VK_POLYGON_MODE_FILL)
            .setCullMode(VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE)
            .setColorAttachmentFormat(m_swapchain.colorFormat())
            .setDepthFormat(m_swapchain.depthFormat())
            .enableDepthTest(true, VK_COMPARE_OP_LESS)
            .disableBlending()
            .build(m_context.device(), m_heldItemPipelineLayout);
    }
    {
        GraphicsPipelineBuilder builder;
        m_heldItemTransparentPipeline = builder
            .setShaders(vert, frag)
            .setVertexInput({ binding }, attrs)
            .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
            .setPolygonMode(VK_POLYGON_MODE_FILL)
            .setCullMode(VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE)
            .setColorAttachmentFormat(m_swapchain.colorFormat())
            .setDepthFormat(m_swapchain.depthFormat())
            .enableDepthTest(false, VK_COMPARE_OP_LESS)
            .enableAlphaBlending()
            .build(m_context.device(), m_heldItemPipelineLayout);
    }

    vkDestroyShaderModule(m_context.device(), vert, nullptr);
    vkDestroyShaderModule(m_context.device(), frag, nullptr);
    return (m_heldItemOpaquePipeline != VK_NULL_HANDLE) &&
           (m_heldItemTransparentPipeline != VK_NULL_HANDLE);
}

void Renderer::destroyHeldItemPipelines() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    if (m_heldItemTransparentPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_heldItemTransparentPipeline, nullptr);
        m_heldItemTransparentPipeline = VK_NULL_HANDLE;
    }
    if (m_heldItemOpaquePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_heldItemOpaquePipeline, nullptr);
        m_heldItemOpaquePipeline = VK_NULL_HANDLE;
    }
    if (m_heldItemPipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, m_heldItemPipelineLayout, nullptr);
        m_heldItemPipelineLayout = VK_NULL_HANDLE;
    }
}

bool Renderer::createGhostVoxelPipeline(const std::string& shaderDir) {
    const std::filesystem::path dir = pathFromUtf8(shaderDir);
    VkShaderModule vert = loadShaderModule(m_context.device(), pathToUtf8(dir / "ghost_voxel.vert.spv"));
    VkShaderModule frag = loadShaderModule(m_context.device(), pathToUtf8(dir / "ghost_voxel.frag.spv"));
    if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE) {
        if (vert != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), vert, nullptr);
        if (frag != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), frag, nullptr);
        return false;
    }

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset     = 0;
    pushRange.size       = sizeof(GhostVoxelPushConstants);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount         = 1;
    layoutInfo.pSetLayouts            = &m_globalSetLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges    = &pushRange;

    if (vkCreatePipelineLayout(m_context.device(), &layoutInfo, nullptr, &m_ghostVoxelPipelineLayout) != VK_SUCCESS) {
        log::error("Failed to create ghost voxel pipeline layout");
        vkDestroyShaderModule(m_context.device(), vert, nullptr);
        vkDestroyShaderModule(m_context.device(), frag, nullptr);
        return false;
    }

    VkVertexInputBindingDescription binding{};
    binding.binding   = 0;
    binding.stride    = sizeof(GhostVoxelVertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    std::vector<VkVertexInputAttributeDescription> attrs(5);
    attrs[0] = { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(GhostVoxelVertex, pos)) };
    attrs[1] = { 1, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(GhostVoxelVertex, normal)) };
    attrs[2] = { 2, 0, VK_FORMAT_R32G32_SFLOAT,    static_cast<uint32_t>(offsetof(GhostVoxelVertex, uv)) };
    attrs[3] = { 3, 0, VK_FORMAT_R32_UINT,         static_cast<uint32_t>(offsetof(GhostVoxelVertex, texLayer)) };
    attrs[4] = { 4, 0, VK_FORMAT_R32_UINT,         static_cast<uint32_t>(offsetof(GhostVoxelVertex, flags)) };

    GraphicsPipelineBuilder builder;
    m_ghostVoxelPipeline = builder
        .setShaders(vert, frag)
        .setVertexInput({ binding }, attrs)
        .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
        .setPolygonMode(VK_POLYGON_MODE_FILL)
        .setCullMode(VK_CULL_MODE_BACK_BIT, VK_FRONT_FACE_COUNTER_CLOCKWISE)
        .setColorAttachmentFormat(m_swapchain.colorFormat())
        .setDepthFormat(m_swapchain.depthFormat())
        .enableDepthTest(true, VK_COMPARE_OP_LESS_OR_EQUAL)
        .enableAlphaBlending()
        .build(m_context.device(), m_ghostVoxelPipelineLayout);

    vkDestroyShaderModule(m_context.device(), vert, nullptr);
    vkDestroyShaderModule(m_context.device(), frag, nullptr);
    return m_ghostVoxelPipeline != VK_NULL_HANDLE;
}

void Renderer::destroyGhostVoxelPipeline() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    if (m_ghostVoxelPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_ghostVoxelPipeline, nullptr);
        m_ghostVoxelPipeline = VK_NULL_HANDLE;
    }
    if (m_ghostVoxelPipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, m_ghostVoxelPipelineLayout, nullptr);
        m_ghostVoxelPipelineLayout = VK_NULL_HANDLE;
    }
}

bool Renderer::handleSwapchainRecreate() {
    uint32_t width  = 0;
    uint32_t height = 0;
    m_window->getFramebufferSize(width, height);
    while (width == 0 || height == 0) {
        if (m_window->shouldClose()) {
            return false;
        }
        m_window->waitEvents();
        m_window->getFramebufferSize(width, height);
    }

    if (!m_swapchain.recreate(m_context, width, height, m_vsync)) {
        return false;
    }
    if (!createPresentSemaphores()) {
        return false;
    }
    if (!createOitResources()) {
        return false;
    }
    m_swapchainDirty = false;
    return true;
}

bool Renderer::renderFrame(float elapsedSeconds,
                           const glm::mat4& viewProj,
                           const glm::vec3& cameraPos,
                           const SkySettings& sky,
                           const RenderSettings& renderSettings,
                           std::span<const DebugLineVertex> debugLines,
                           std::span<const DebugLineVertex> overlayDebugLines,
                           const HeldItemRenderParams& heldItem,
                           const GhostVoxelRenderParams& ghostVoxel,
                           const std::function<void(VkCommandBuffer)>& overlayDraw) {
    if (!m_framePrepared) {
        if (!beginFrame()) {
            return false;
        }
    }

    FrameData& frame = m_frames[m_currentFrame];
    VkDevice   dev   = m_context.device();

    uint32_t imageIndex = 0;
    VkResult acquireRes = vkAcquireNextImageKHR(
        dev, m_swapchain.swapchain(), UINT64_MAX,
        frame.imageAvailableSemaphore, VK_NULL_HANDLE, &imageIndex);

    if (acquireRes == VK_ERROR_OUT_OF_DATE_KHR) {
        m_swapchainDirty = true;
        m_framePrepared  = false;
        return true; // stagedVertexCopies and dirty ChunkGpuMeta slots preserved for next frame
    }
    if (acquireRes != VK_SUCCESS && acquireRes != VK_SUBOPTIMAL_KHR) {
        log::error("vkAcquireNextImageKHR failed (%d)", static_cast<int>(acquireRes));
        m_framePrepared = false;
        return false;
    }

    // Active frustum (with optional Freeze Frustum debug snapshot)
    if (renderSettings.freezeFrustum) {
        if (!m_hasFrozenFrustum) {
            m_frozenFrustum    = Frustum::fromViewProjVulkan(viewProj);
            m_hasFrozenFrustum = true;
        }
    } else {
        m_hasFrozenFrustum = false;
    }
    const Frustum activeFrustum = m_hasFrozenFrustum
        ? m_frozenFrustum
        : Frustum::fromViewProjVulkan(viewProj);

    const uint32_t highWaterSlot = m_chunkPool.highWaterSlot();

    // Update per-frame Graphics UBO
    uint32_t debugFlags = 0u;
    if (renderSettings.showGreedyBorders) debugFlags |= 1u;
    if (renderSettings.showGreedyHeatmap) debugFlags |= 2u;

    FrameUniformData ubo{};
    ubo.viewProj     = viewProj;
    ubo.cameraPos    = glm::vec4(cameraPos, elapsedSeconds);
    ubo.sunDir       = glm::vec4(computeSunDirection(renderSettings.sunAzimuthDeg, renderSettings.sunElevationDeg),
                                 renderSettings.ambientStrength);
    ubo.fogColor     = glm::vec4(sky.horizonColor.r, sky.horizonColor.g, sky.horizonColor.b, renderSettings.fogStart);
    ubo.fogParams    = glm::vec4(renderSettings.fogEnd,
                                 renderSettings.enableAO ? renderSettings.aoStrength : 0.0f,
                                 renderSettings.enableFog ? 1.0f : 0.0f,
                                 static_cast<float>(debugFlags));
    ubo.debugOverlay = glm::vec4(renderSettings.greedyBorderColor, renderSettings.greedyBorderWidthPx);
    std::memcpy(frame.frameUbo.mapped, &ubo, sizeof(FrameUniformData));
    vmaFlushAllocation(m_context.allocator(), frame.frameUbo.allocation, 0, sizeof(FrameUniformData));

    // Update per-frame Compute Culling UBO
    CullUniformData cullUbo{};
    for (int i = 0; i < 6; ++i) {
        cullUbo.planes[i] = activeFrustum.planes[static_cast<size_t>(i)];
    }
    cullUbo.params = glm::uvec4(
        highWaterSlot,
        renderSettings.enableFrustumCulling ? 1u : 0u,
        renderSettings.renderWater ? 1u : 0u,
        m_chunkPool.maxSlots());
    std::memcpy(frame.cullUbo.mapped, &cullUbo, sizeof(CullUniformData));
    vmaFlushAllocation(m_context.allocator(), frame.cullUbo.allocation, 0, sizeof(CullUniformData));

    // Drain unique dirty ChunkGpuMeta slots into this frame's staging buffer (guaranteed headroom)
    m_chunkPool.consumeDirtyMetaSlots(m_dirtyMetaSlotsScratch);
    m_stagedMetaCopiesScratch.clear();
    if (!m_dirtyMetaSlotsScratch.empty()) {
        m_stagedMetaCopiesScratch.reserve(m_dirtyMetaSlotsScratch.size());
        for (uint32_t slot : m_dirtyMetaSlotsScratch) {
            const VkDeviceSize srcOff = alignUp(frame.stagingCursor, 16);
            if (srcOff + sizeof(ChunkGpuMeta) > FRAME_STAGING_BYTES) {
                log::error("Renderer: staging buffer overflow while flushing ChunkGpuMeta");
                break;
            }
            const ChunkGpuMeta& meta = m_chunkPool.slotMeta(slot);
            std::memcpy(static_cast<uint8_t*>(frame.stagingBuffer.mapped) + srcOff,
                        &meta, sizeof(ChunkGpuMeta));
            frame.stagingCursor = srcOff + sizeof(ChunkGpuMeta);

            VkBufferCopy copy{};
            copy.srcOffset = srcOff;
            copy.dstOffset = static_cast<VkDeviceSize>(slot) * sizeof(ChunkGpuMeta);
            copy.size      = sizeof(ChunkGpuMeta);
            m_stagedMetaCopiesScratch.push_back(copy);
        }
    }

    vkResetFences(dev, 1, &frame.inFlightFence);
    vkResetCommandBuffer(frame.commandBuffer, 0);

    VkCommandBuffer cmd = frame.commandBuffer;
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &beginInfo);

    const bool hasVertexCopies = !frame.stagedVertexCopies.empty();
    const bool hasMetaCopies   = !m_stagedMetaCopiesScratch.empty();
    const bool hasAnyCopies    = hasVertexCopies || hasMetaCopies;
    const bool runGpuIndirect  = renderSettings.useGpuIndirect && (highWaterSlot > 0u);

    // Prevent WAR hazard if previous in-flight frame is still reading ChunkMeta SSBO
    if (hasMetaCopies) {
        VkMemoryBarrier2 warBarrier{};
        warBarrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        warBarrier.srcStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
        warBarrier.srcAccessMask = VK_ACCESS_2_NONE;
        warBarrier.dstStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
        warBarrier.dstAccessMask = VK_ACCESS_2_NONE;

        VkDependencyInfo dep{};
        dep.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers    = &warBarrier;
        vkCmdPipelineBarrier2(cmd, &dep);
    }

    // 1. Batched Staging Uploads (MegaVertexBuffer + ChunkMetaBuffer)
    if (hasAnyCopies) {
        vmaFlushAllocation(m_context.allocator(), frame.stagingBuffer.allocation, 0, frame.stagingCursor);

        if (hasVertexCopies) {
            vkCmdCopyBuffer(cmd, frame.stagingBuffer.buffer, m_chunkPool.megaVertexBuffer(),
                            static_cast<uint32_t>(frame.stagedVertexCopies.size()),
                            frame.stagedVertexCopies.data());
        }
        if (hasMetaCopies) {
            vkCmdCopyBuffer(cmd, frame.stagingBuffer.buffer, m_chunkPool.metaBuffer(),
                            static_cast<uint32_t>(m_stagedMetaCopiesScratch.size()),
                            m_stagedMetaCopiesScratch.data());
        }
    }

    m_stats.stagedBytesLast = static_cast<uint32_t>(frame.stagingCursor);

    // 2. GPU Compute Frustum Culling + Indirect Command Generation
    if (runGpuIndirect) {
        vkCmdFillBuffer(cmd, frame.drawCountBuf.buffer, 0, sizeof(GpuCullReadback), 0);

        // Barrier A: TRANSFER (vertex copy + meta copy + drawCount clear) -> COMPUTE & VERTEX
        VkMemoryBarrier2 barrierA{};
        barrierA.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        barrierA.srcStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT;
        barrierA.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrierA.dstStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT |
                                 VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
        barrierA.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                                 VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
                                 VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT;

        VkDependencyInfo depA{};
        depA.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        depA.memoryBarrierCount = 1;
        depA.pMemoryBarriers    = &barrierA;
        vkCmdPipelineBarrier2(cmd, &depA);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_cullPipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_cullPipelineLayout,
                                0, 1, &frame.cullDescriptorSet, 0, nullptr);
        const uint32_t groupCountX = (highWaterSlot + 63u) / 64u;
        vkCmdDispatch(cmd, groupCountX, 1, 1);

        // Barrier B: COMPUTE writes (indirect cmds + draw counts) -> DRAW_INDIRECT & readback COPY
        VkMemoryBarrier2 barrierB{};
        barrierB.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        barrierB.srcStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barrierB.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        barrierB.dstStageMask  = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT;
        barrierB.dstAccessMask = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT;

        VkDependencyInfo depB{};
        depB.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        depB.memoryBarrierCount = 1;
        depB.pMemoryBarriers    = &barrierB;
        vkCmdPipelineBarrier2(cmd, &depB);

        // Non-blocking 24-byte telemetry readback (consumed 2 frames later after fence wait)
        VkBufferCopy rbCopy{};
        rbCopy.srcOffset = 0;
        rbCopy.dstOffset = 0;
        rbCopy.size      = sizeof(GpuCullReadback);
        vkCmdCopyBuffer(cmd, frame.drawCountBuf.buffer, frame.countReadbackBuf.buffer, 1, &rbCopy);
        frame.hasValidReadback = true;
    } else {
        frame.hasValidReadback = false;
        if (highWaterSlot == 0u) {
            m_lastGpuCullStats = {};
        }
        if (hasAnyCopies) {
            VkMemoryBarrier2 transferToVertex{};
            transferToVertex.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
            transferToVertex.srcStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
            transferToVertex.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            transferToVertex.dstStageMask  = VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT |
                                             VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
            transferToVertex.dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT |
                                             VK_ACCESS_2_SHADER_STORAGE_READ_BIT;

            VkDependencyInfo dep{};
            dep.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            dep.memoryBarrierCount = 1;
            dep.pMemoryBarriers    = &transferToVertex;
            vkCmdPipelineBarrier2(cmd, &dep);
        }
    }

    transitionImageLayout(
        cmd, m_swapchain.image(imageIndex), VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    transitionImageLayout(
        cmd, m_swapchain.depthImage(), VK_IMAGE_ASPECT_DEPTH_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, 0,
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);

    const bool hasVoxelDraws = (highWaterSlot > 0u && m_textureArray.imageView() != VK_NULL_HANDLE);
    const bool useWire       = renderSettings.wireframe && (m_voxelWireframePipeline != VK_NULL_HANDLE);
    const bool runOit        = renderSettings.enableOIT && renderSettings.renderWater &&
                               !useWire && hasVoxelDraws && m_oitReady &&
                               (m_oitDepthBoundsPipeline != VK_NULL_HANDLE) &&
                               (m_oitTransmittancePipeline != VK_NULL_HANDLE) &&
                               (m_oitAccumulatePipeline != VK_NULL_HANDLE) &&
                               (m_oitCompositePipeline != VK_NULL_HANDLE);

    VkRenderingAttachmentInfo colorAttachment{};
    colorAttachment.sType            = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    colorAttachment.imageView        = m_swapchain.imageView(imageIndex);
    colorAttachment.imageLayout      = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colorAttachment.loadOp           = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp          = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.clearValue.color = { { 0.05f, 0.07f, 0.12f, 1.0f } };

    VkRenderingAttachmentInfo depthAttachment{};
    depthAttachment.sType                   = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depthAttachment.imageView               = m_swapchain.depthImageView();
    depthAttachment.imageLayout             = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depthAttachment.loadOp                  = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAttachment.storeOp                 = runOit ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.clearValue.depthStencil = { 1.0f, 0 };

    VkRenderingInfo renderingInfo{};
    renderingInfo.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
    renderingInfo.renderArea.offset    = { 0, 0 };
    renderingInfo.renderArea.extent    = m_swapchain.extent();
    renderingInfo.layerCount           = 1;
    renderingInfo.colorAttachmentCount = 1;
    renderingInfo.pColorAttachments    = &colorAttachment;
    renderingInfo.pDepthAttachment     = &depthAttachment;

    vkCmdBeginRendering(cmd, &renderingInfo);

    VkViewport viewport{};
    viewport.x        = 0.0f;
    viewport.y        = 0.0f;
    viewport.width    = static_cast<float>(m_swapchain.extent().width);
    viewport.height   = static_cast<float>(m_swapchain.extent().height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &viewport);

    VkRect2D scissor{};
    scissor.offset = { 0, 0 };
    scissor.extent = m_swapchain.extent();
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    // Pass 1: Sky background
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_skyPipeline);
    SkyPushConstants skyPc{};
    skyPc.zenithColor  = sky.zenithColor;
    skyPc.horizonColor = sky.horizonColor;
    skyPc.groundColor  = sky.groundColor;
    skyPc.params       = { sky.horizonSharpness, elapsedSeconds, 0.0f, 0.0f };
    vkCmdPushConstants(cmd, m_skyPipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(SkyPushConstants), &skyPc);
    vkCmdDraw(cmd, 3, 1, 0, 0);

    uint32_t drawCalls      = 1;
    uint32_t visibleCount   = 0;
    uint32_t culledCount    = 0;
    uint32_t gpuOpaqueDraws = 0;
    uint32_t gpuWaterDraws  = 0;
    uint32_t opaqueTris     = 0;
    uint32_t waterTris      = 0;

    // Pass 2 & 3: Voxel Chunks (Opaque -> Translucent [MC 26.3 Depth-Bin OIT or Legacy Single-Pass])
    if (hasVoxelDraws) {
        const VkBuffer     megaVb   = m_chunkPool.megaVertexBuffer();
        const VkDeviceSize vbOffset = 0;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_voxelPipelineLayout,
                                0, 1, &frame.descriptorSet, 0, nullptr);
        vkCmdBindVertexBuffers(cmd, 0, 1, &megaVb, &vbOffset);
        vkCmdBindIndexBuffer(cmd, m_sharedIndexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);

        if (renderSettings.useGpuIndirect) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              useWire ? m_voxelWireframePipeline : m_voxelOpaquePipeline);
            vkCmdDrawIndexedIndirectCount(
                cmd,
                frame.opaqueIndirectBuf.buffer, 0,
                frame.drawCountBuf.buffer, 0,
                m_chunkPool.maxSlots(),
                sizeof(VkDrawIndexedIndirectCommand));
            drawCalls++;

            visibleCount   = m_lastGpuCullStats.visibleChunks;
            culledCount    = m_lastGpuCullStats.culledChunks;
            gpuOpaqueDraws = m_lastGpuCullStats.opaqueDrawCount;
            gpuWaterDraws  = renderSettings.renderWater ? m_lastGpuCullStats.waterDrawCount : 0u;
            opaqueTris     = m_lastGpuCullStats.opaqueTriangles;
            waterTris      = renderSettings.renderWater ? m_lastGpuCullStats.waterTriangles : 0u;
        } else {
            // A/B Comparison Fallback: CPU Frustum Culling + per-chunk vkCmdDrawIndexed via gl_BaseInstance
            m_cpuVisibleSlotsScratch.clear();
            m_cpuVisibleSlotsScratch.reserve(m_chunkPool.activeChunkCount());

            for (uint32_t slot = 0; slot < highWaterSlot; ++slot) {
                const auto& entry = m_chunkPool.slotEntry(slot);
                if (!entry.occupied) continue;

                if (renderSettings.enableFrustumCulling) {
                    const glm::vec3 minP(entry.meta.aabbMin);
                    const glm::vec3 maxP(entry.meta.aabbMax);
                    if (!activeFrustum.intersectsAABB(minP, maxP)) {
                        culledCount++;
                        continue;
                    }
                }
                m_cpuVisibleSlotsScratch.push_back(slot);
                visibleCount++;
            }

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              useWire ? m_voxelWireframePipeline : m_voxelOpaquePipeline);
            for (uint32_t slot : m_cpuVisibleSlotsScratch) {
                const ChunkGpuMeta& m = m_chunkPool.slotMeta(slot);
                if (m.opaqueIndexCnt == 0u) continue;
                vkCmdDrawIndexed(cmd, m.opaqueIndexCnt, 1, 0,
                                 static_cast<int32_t>(m.opaqueVertOff), slot);
                drawCalls++;
                gpuOpaqueDraws++;
                opaqueTris += m.opaqueIndexCnt / 3u;
            }
        }

        auto drawTranslucentChunks = [&](bool recordCpuStats) {
            if (renderSettings.useGpuIndirect) {
                vkCmdDrawIndexedIndirectCount(
                    cmd,
                    frame.waterIndirectBuf.buffer, 0,
                    frame.drawCountBuf.buffer, sizeof(uint32_t),
                    m_chunkPool.maxSlots(),
                    sizeof(VkDrawIndexedIndirectCommand));
                drawCalls++;
            } else {
                for (uint32_t slot : m_cpuVisibleSlotsScratch) {
                    const ChunkGpuMeta& m = m_chunkPool.slotMeta(slot);
                    if (m.waterIndexCnt == 0u) continue;
                    vkCmdDrawIndexed(cmd, m.waterIndexCnt, 1, 0,
                                     static_cast<int32_t>(m.waterVertOff), slot);
                    drawCalls++;
                    if (recordCpuStats) {
                        gpuWaterDraws++;
                        waterTris += m.waterIndexCnt / 3u;
                    }
                }
            }
        };

        if (renderSettings.renderWater) {
            if (!runOit) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  useWire ? m_voxelWireframePipeline : m_voxelWaterPipeline);
                drawTranslucentChunks(true);
            } else {
                // Close Main Pass A (Sky + Opaque) so depth buffer is flushed for read-only OIT passes
                vkCmdEndRendering(cmd);

                // Barrier 1: Opaque depth write -> OIT depth read; OIT DepthBounds WAR -> clear/write
                transitionImageLayout(
                    cmd, m_swapchain.depthImage(), VK_IMAGE_ASPECT_DEPTH_BIT,
                    VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);

                transitionImageLayout(
                    cmd, m_oitDepthBounds.image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

                VkRenderingAttachmentInfo oitDepthAtt{};
                oitDepthAtt.sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                oitDepthAtt.imageView   = m_swapchain.depthImageView();
                oitDepthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
                oitDepthAtt.loadOp      = VK_ATTACHMENT_LOAD_OP_LOAD;
                oitDepthAtt.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;

                // OIT Pass 1: Tight Per-Pixel Depth Bounds (-zMin, +zMax) via MAX blend
                {
                    VkRenderingAttachmentInfo boundsAtt{};
                    boundsAtt.sType            = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                    boundsAtt.imageView        = m_oitDepthBounds.view;
                    boundsAtt.imageLayout      = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                    boundsAtt.loadOp           = VK_ATTACHMENT_LOAD_OP_CLEAR;
                    boundsAtt.storeOp          = VK_ATTACHMENT_STORE_OP_STORE;
                    boundsAtt.clearValue.color = { { -1000.0f, -1000.0f, 0.0f, 0.0f } };

                    VkRenderingInfo pass1Info{};
                    pass1Info.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
                    pass1Info.renderArea.extent    = m_swapchain.extent();
                    pass1Info.layerCount           = 1;
                    pass1Info.colorAttachmentCount = 1;
                    pass1Info.pColorAttachments    = &boundsAtt;
                    pass1Info.pDepthAttachment     = &oitDepthAtt;

                    vkCmdBeginRendering(cmd, &pass1Info);
                    vkCmdSetViewport(cmd, 0, 1, &viewport);
                    vkCmdSetScissor(cmd, 0, 1, &scissor);
                    vkCmdBindVertexBuffers(cmd, 0, 1, &megaVb, &vbOffset);
                    vkCmdBindIndexBuffer(cmd, m_sharedIndexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_oitDepthBoundsPipeline);
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_voxelPipelineLayout,
                                            0, 1, &frame.descriptorSet, 0, nullptr);
                    drawTranslucentChunks(false);
                    vkCmdEndRendering(cmd);
                }

                // Barrier 2: DepthBounds write -> shader read; TransBins[0..3] WAR -> clear/write
                transitionImageLayout(
                    cmd, m_oitDepthBounds.image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                for (const auto& binImg : m_oitTransBins) {
                    transitionImageLayout(
                        cmd, binImg.image, VK_IMAGE_ASPECT_COLOR_BIT,
                        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                }

                // OIT Pass 2: 16 Log-Depth Bin Absorbance Accumulation (4x RGBA16F MRT, ADD blend)
                {
                    std::array<VkRenderingAttachmentInfo, 4> binAtts{};
                    for (size_t i = 0; i < 4; ++i) {
                        binAtts[i].sType            = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                        binAtts[i].imageView        = m_oitTransBins[i].view;
                        binAtts[i].imageLayout      = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                        binAtts[i].loadOp           = VK_ATTACHMENT_LOAD_OP_CLEAR;
                        binAtts[i].storeOp          = VK_ATTACHMENT_STORE_OP_STORE;
                        binAtts[i].clearValue.color = { { 0.0f, 0.0f, 0.0f, 0.0f } };
                    }

                    VkRenderingInfo pass2Info{};
                    pass2Info.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
                    pass2Info.renderArea.extent    = m_swapchain.extent();
                    pass2Info.layerCount           = 1;
                    pass2Info.colorAttachmentCount = 4;
                    pass2Info.pColorAttachments    = binAtts.data();
                    pass2Info.pDepthAttachment     = &oitDepthAtt;

                    vkCmdBeginRendering(cmd, &pass2Info);
                    vkCmdSetViewport(cmd, 0, 1, &viewport);
                    vkCmdSetScissor(cmd, 0, 1, &scissor);
                    vkCmdBindVertexBuffers(cmd, 0, 1, &megaVb, &vbOffset);
                    vkCmdBindIndexBuffer(cmd, m_sharedIndexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_oitTransmittancePipeline);
                    const VkDescriptorSet pass2Sets[2] = { frame.descriptorSet, m_oitPass2Set };
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_oitTransmittancePipelineLayout,
                                            0, 2, pass2Sets, 0, nullptr);
                    drawTranslucentChunks(false);
                    vkCmdEndRendering(cmd);
                }

                // Barrier 3: TransBins[0..3] write -> shader read; ColorAccum WAR -> clear/write
                for (const auto& binImg : m_oitTransBins) {
                    transitionImageLayout(
                        cmd, binImg.image, VK_IMAGE_ASPECT_COLOR_BIT,
                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                }
                transitionImageLayout(
                    cmd, m_oitColorAccum.image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

                // OIT Pass 3: Front-Transmittance Weighted Color Accumulation (RGBA16F, ADD blend)
                {
                    VkRenderingAttachmentInfo accumAtt{};
                    accumAtt.sType            = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                    accumAtt.imageView        = m_oitColorAccum.view;
                    accumAtt.imageLayout      = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                    accumAtt.loadOp           = VK_ATTACHMENT_LOAD_OP_CLEAR;
                    accumAtt.storeOp          = VK_ATTACHMENT_STORE_OP_STORE;
                    accumAtt.clearValue.color = { { 0.0f, 0.0f, 0.0f, 0.0f } };

                    VkRenderingInfo pass3Info{};
                    pass3Info.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
                    pass3Info.renderArea.extent    = m_swapchain.extent();
                    pass3Info.layerCount           = 1;
                    pass3Info.colorAttachmentCount = 1;
                    pass3Info.pColorAttachments    = &accumAtt;
                    pass3Info.pDepthAttachment     = &oitDepthAtt;

                    vkCmdBeginRendering(cmd, &pass3Info);
                    vkCmdSetViewport(cmd, 0, 1, &viewport);
                    vkCmdSetScissor(cmd, 0, 1, &scissor);
                    vkCmdBindVertexBuffers(cmd, 0, 1, &megaVb, &vbOffset);
                    vkCmdBindIndexBuffer(cmd, m_sharedIndexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_oitAccumulatePipeline);
                    const VkDescriptorSet pass3Sets[2] = { frame.descriptorSet, m_oitPass3Set };
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_oitAccumulatePipelineLayout,
                                            0, 2, pass3Sets, 0, nullptr);
                    drawTranslucentChunks(true);
                    vkCmdEndRendering(cmd);
                }

                // Barrier 4: ColorAccum write -> shader read; Swapchain color & depth ready for Main Pass B
                transitionImageLayout(
                    cmd, m_oitColorAccum.image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

                transitionImageLayout(
                    cmd, m_swapchain.image(imageIndex), VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

                transitionImageLayout(
                    cmd, m_swapchain.depthImage(), VK_IMAGE_ASPECT_DEPTH_BIT,
                    VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, 0,
                    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);

                // Resume Main Pass B on swapchain (LOAD opaque color & depth), composite OIT, then overlays
                VkRenderingAttachmentInfo resumeColorAtt{};
                resumeColorAtt.sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                resumeColorAtt.imageView   = m_swapchain.imageView(imageIndex);
                resumeColorAtt.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                resumeColorAtt.loadOp      = VK_ATTACHMENT_LOAD_OP_LOAD;
                resumeColorAtt.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;

                VkRenderingAttachmentInfo resumeDepthAtt{};
                resumeDepthAtt.sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                resumeDepthAtt.imageView   = m_swapchain.depthImageView();
                resumeDepthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
                resumeDepthAtt.loadOp      = VK_ATTACHMENT_LOAD_OP_LOAD;
                resumeDepthAtt.storeOp     = VK_ATTACHMENT_STORE_OP_DONT_CARE;

                VkRenderingInfo passBInfo{};
                passBInfo.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
                passBInfo.renderArea.extent    = m_swapchain.extent();
                passBInfo.layerCount           = 1;
                passBInfo.colorAttachmentCount = 1;
                passBInfo.pColorAttachments    = &resumeColorAtt;
                passBInfo.pDepthAttachment     = &resumeDepthAtt;

                vkCmdBeginRendering(cmd, &passBInfo);
                vkCmdSetViewport(cmd, 0, 1, &viewport);
                vkCmdSetScissor(cmd, 0, 1, &scissor);

                // OIT Pass 4: Fullscreen Energy-Conserving Composite onto Swapchain
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_oitCompositePipeline);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_oitCompositePipelineLayout,
                                        0, 1, &m_oitPass4Set, 0, nullptr);
                vkCmdDraw(cmd, 3, 1, 0, 0);
                drawCalls++;
            }
        }
    }

    // Pass 4.2: Holographic Ghost Voxel Preview (Phase A2: Paste / Move / Blueprint / Stack preview)
    // Drawn before Pass 4 DebugLines so Gizmo arrows and selection box wireframes always stay crisp on top.
    if (ghostVoxel.visible && !m_ghostVoxelVertices.empty() &&
        m_ghostVoxelPipeline != VK_NULL_HANDLE &&
        m_textureArray.imageView() != VK_NULL_HANDLE &&
        frame.ghostVoxelBuf.mapped) {
        if (frame.uploadedGhostVoxelRev != m_ghostVoxelMeshRevision) {
            const VkDeviceSize ghostBytes =
                static_cast<VkDeviceSize>(m_ghostVoxelVertices.size()) * sizeof(GhostVoxelVertex);
            std::memcpy(frame.ghostVoxelBuf.mapped, m_ghostVoxelVertices.data(), static_cast<size_t>(ghostBytes));
            vmaFlushAllocation(m_context.allocator(), frame.ghostVoxelBuf.allocation, 0, ghostBytes);
            frame.uploadedGhostVoxelRev = m_ghostVoxelMeshRevision;
        }

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_ghostVoxelPipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_ghostVoxelPipelineLayout,
                                0, 1, &frame.descriptorSet, 0, nullptr);
        const VkBuffer     ghostVb     = frame.ghostVoxelBuf.buffer;
        const VkDeviceSize ghostOffset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &ghostVb, &ghostOffset);

        const int copies = std::clamp(ghostVoxel.stackCount, 1, 32);
        const uint32_t vertCount = static_cast<uint32_t>(m_ghostVoxelVertices.size());
        for (int i = 0; i < copies; ++i) {
            const glm::ivec3 instOrigin = ghostVoxel.origin + ghostVoxel.stackStep * i;
            GhostVoxelPushConstants ghostPc{};
            ghostPc.originAndAlpha = glm::vec4(
                static_cast<float>(instOrigin.x),
                static_cast<float>(instOrigin.y),
                static_cast<float>(instOrigin.z),
                std::clamp(ghostVoxel.opacity, 0.12f, 0.95f));
            ghostPc.tintAndTime = glm::vec4(ghostVoxel.tintColor, elapsedSeconds);
            vkCmdPushConstants(cmd, m_ghostVoxelPipelineLayout,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(GhostVoxelPushConstants), &ghostPc);
            vkCmdDraw(cmd, vertCount, 1, 0, 0);
            drawCalls++;
        }
    }

    // Pass 4: Dynamic 3D debug lines (depth-tested world wireframes + depth-always 3D Gizmo overlay)
    const uint32_t worldLineVerts = static_cast<uint32_t>(
        std::min<size_t>(debugLines.size(), MAX_DEBUG_LINE_VERTICES)) & ~1u;
    const uint32_t remainingVerts = (MAX_DEBUG_LINE_VERTICES > worldLineVerts)
                                        ? (MAX_DEBUG_LINE_VERTICES - worldLineVerts)
                                        : 0u;
    const uint32_t overlayLineVerts = static_cast<uint32_t>(
        std::min<size_t>(overlayDebugLines.size(), static_cast<size_t>(remainingVerts))) & ~1u;
    const uint32_t totalLineVerts = worldLineVerts + overlayLineVerts;

    if (totalLineVerts >= 2u && m_debugLinePipeline != VK_NULL_HANDLE && frame.debugLineBuf.mapped) {
        auto* dstPtr = static_cast<DebugLineVertex*>(frame.debugLineBuf.mapped);
        if (worldLineVerts >= 2u) {
            std::memcpy(dstPtr, debugLines.data(), static_cast<size_t>(worldLineVerts) * sizeof(DebugLineVertex));
        }
        if (overlayLineVerts >= 2u) {
            std::memcpy(dstPtr + worldLineVerts, overlayDebugLines.data(),
                        static_cast<size_t>(overlayLineVerts) * sizeof(DebugLineVertex));
        }
        vmaFlushAllocation(m_context.allocator(), frame.debugLineBuf.allocation, 0,
                           static_cast<VkDeviceSize>(totalLineVerts) * sizeof(DebugLineVertex));

        const VkBuffer     lineVb     = frame.debugLineBuf.buffer;
        const VkDeviceSize lineOffset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &lineVb, &lineOffset);

        DebugLinePushConstants linePc{ viewProj };
        vkCmdPushConstants(cmd, m_debugLinePipelineLayout, VK_SHADER_STAGE_VERTEX_BIT,
                           0, sizeof(DebugLinePushConstants), &linePc);

        if (worldLineVerts >= 2u) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_debugLinePipeline);
            vkCmdDraw(cmd, worldLineVerts, 1, 0, 0);
            drawCalls++;
        }
        if (overlayLineVerts >= 2u && m_debugLineOverlayPipeline != VK_NULL_HANDLE) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_debugLineOverlayPipeline);
            vkCmdDraw(cmd, overlayLineVerts, 1, worldLineVerts, 0);
            drawCalls++;
        }
    }

    // Pass 4.5: First-person held item viewmodel (Play mode: 3D block cube or 1px-thick extruded item)
    if (heldItem.visible && !m_heldItemVertices.empty() &&
        m_heldItemOpaquePipeline != VK_NULL_HANDLE &&
        m_textureArray.imageView() != VK_NULL_HANDLE &&
        frame.heldItemBuf.mapped) {
        if (frame.uploadedHeldItemRev != m_heldItemMeshRevision) {
            const VkDeviceSize itemBytes =
                static_cast<VkDeviceSize>(m_heldItemVertices.size()) * sizeof(HeldItemVertex);
            std::memcpy(frame.heldItemBuf.mapped, m_heldItemVertices.data(), static_cast<size_t>(itemBytes));
            vmaFlushAllocation(m_context.allocator(), frame.heldItemBuf.allocation, 0, itemBytes);
            frame.uploadedHeldItemRev = m_heldItemMeshRevision;
        }

        // Clear depth buffer inside active dynamic rendering so held item never clips into walls
        // while preserving full 3D self-depth testing across cube faces & 1px extruded edges.
        VkClearAttachment depthClear{};
        depthClear.aspectMask              = VK_IMAGE_ASPECT_DEPTH_BIT;
        depthClear.clearValue.depthStencil = { 1.0f, 0 };

        VkClearRect clearRect{};
        clearRect.rect.offset    = { 0, 0 };
        clearRect.rect.extent    = m_swapchain.extent();
        clearRect.baseArrayLayer = 0;
        clearRect.layerCount     = 1;
        vkCmdClearAttachments(cmd, 1, &depthClear, 1, &clearRect);

        const float aspect = (m_swapchain.extent().height > 0)
            ? (static_cast<float>(m_swapchain.extent().width) / static_cast<float>(m_swapchain.extent().height))
            : (16.0f / 9.0f);
        glm::mat4 viewmodelProj = glm::perspective(glm::radians(heldItem.fovYDeg), aspect, 0.05f, 10.0f);
        viewmodelProj[1][1] *= -1.0f;

        HeldItemPushConstants itemPc{};
        itemPc.mvp = viewmodelProj * heldItem.modelMatrix;
        // Transform Minecraft-style dual view-space lights into model space so both cube faces
        // and 1/16-block extruded item rims receive crisp directional shading at any swing angle.
        const glm::vec3 light0View  = glm::normalize(glm::vec3(-0.32f, 0.88f,  0.45f));
        const glm::vec3 light1View  = glm::normalize(glm::vec3( 0.25f, 0.75f, -0.60f));
        const glm::mat3 rotScaleT   = glm::transpose(glm::mat3(heldItem.modelMatrix));
        const glm::vec3 light0Model = glm::normalize(rotScaleT * light0View);
        const glm::vec3 light1Model = glm::normalize(rotScaleT * light1View);
        itemPc.light0Model = glm::vec4(light0Model, 0.46f);
        itemPc.light1Model = glm::vec4(light1Model, 0.0f);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          m_heldItemIsTransparent ? m_heldItemTransparentPipeline : m_heldItemOpaquePipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_heldItemPipelineLayout,
                                0, 1, &frame.descriptorSet, 0, nullptr);
        const VkBuffer     itemVb     = frame.heldItemBuf.buffer;
        const VkDeviceSize itemOffset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &itemVb, &itemOffset);
        vkCmdPushConstants(cmd, m_heldItemPipelineLayout, VK_SHADER_STAGE_VERTEX_BIT,
                           0, sizeof(HeldItemPushConstants), &itemPc);
        vkCmdDraw(cmd, static_cast<uint32_t>(m_heldItemVertices.size()), 1, 0, 0);
        drawCalls++;
    }

    const GpuChunkPoolStats poolStats = m_chunkPool.queryStats();
    m_stats.gpuChunks         = poolStats.activeChunkCount;
    m_stats.visibleChunks     = visibleCount;
    m_stats.culledChunks      = culledCount;
    m_stats.drawCalls         = drawCalls;
    m_stats.gpuOpaqueDraws    = gpuOpaqueDraws;
    m_stats.gpuWaterDraws     = gpuWaterDraws;
    m_stats.opaqueTriangles   = opaqueTris;
    m_stats.waterTriangles    = waterTris;
    m_stats.usingGpuIndirect  = renderSettings.useGpuIndirect;
    m_stats.oitActive         = runOit;
    m_stats.oitFloat32Bounds  = (m_oitDepthBoundsFormat == VK_FORMAT_R32G32_SFLOAT);
    m_stats.poolUsedBytes     = poolStats.poolUsedBytes;
    m_stats.poolCapacityBytes = poolStats.poolCapacityBytes;
    m_stats.poolAllocations   = poolStats.allocationCount;
    m_stats.highWaterSlot     = poolStats.highWaterSlot;

    // Pass 5: ImGui overlay
    if (overlayDraw) {
        overlayDraw(cmd);
    }

    vkCmdEndRendering(cmd);

    transitionImageLayout(
        cmd, m_swapchain.image(imageIndex), VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);

    vkEndCommandBuffer(cmd);

    VkSemaphoreSubmitInfo waitSem{};
    waitSem.sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    waitSem.semaphore = frame.imageAvailableSemaphore;
    waitSem.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkCommandBufferSubmitInfo cmdSubmit{};
    cmdSubmit.sType         = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cmdSubmit.commandBuffer = cmd;

    VkSemaphore renderFinished = m_renderFinishedSemaphores[imageIndex];
    VkSemaphoreSubmitInfo signalSem{};
    signalSem.sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    signalSem.semaphore = renderFinished;
    signalSem.stageMask = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;

    VkSubmitInfo2 submitInfo{};
    submitInfo.sType                    = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submitInfo.waitSemaphoreInfoCount   = 1;
    submitInfo.pWaitSemaphoreInfos      = &waitSem;
    submitInfo.commandBufferInfoCount   = 1;
    submitInfo.pCommandBufferInfos      = &cmdSubmit;
    submitInfo.signalSemaphoreInfoCount = 1;
    submitInfo.pSignalSemaphoreInfos    = &signalSem;

    if (vkQueueSubmit2(m_context.graphicsQueue(), 1, &submitInfo, frame.inFlightFence) != VK_SUCCESS) {
        log::error("vkQueueSubmit2 failed");
        m_framePrepared = false;
        return false;
    }
    frame.stagedSubmitted = true;

    VkSwapchainKHR swapchains[] = { m_swapchain.swapchain() };
    VkPresentInfoKHR presentInfo{};
    presentInfo.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores    = &renderFinished;
    presentInfo.swapchainCount     = 1;
    presentInfo.pSwapchains        = swapchains;
    presentInfo.pImageIndices      = &imageIndex;

    VkResult presentRes = vkQueuePresentKHR(m_context.graphicsQueue(), &presentInfo);
    if (presentRes == VK_ERROR_OUT_OF_DATE_KHR || presentRes == VK_SUBOPTIMAL_KHR) {
        m_swapchainDirty = true;
    } else if (presentRes != VK_SUCCESS) {
        log::error("vkQueuePresentKHR failed (%d)", static_cast<int>(presentRes));
        m_framePrepared = false;
        return false;
    }

    m_currentFrame  = (m_currentFrame + 1) % MAX_FRAMES_IN_FLIGHT;
    m_framePrepared = false;
    m_stats.frameIndex++;
    return true;
}

} // namespace voxel
