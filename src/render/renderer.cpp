#include "render/renderer.h"
#include "render/vk_pipeline.h"
#include "app/window.h"
#include "assets/texture_pack.h"
#include "core/log.h"
#include "voxel/chunk_mesher.h"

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

struct ChunkPushConstants {
    glm::ivec4 chunkOrigin; // xyz = chunkCoord * CHUNK_SIZE
};

struct SelectionBoxPushConstants {
    glm::mat4 viewProj;
    glm::vec4 boxMin;
    glm::vec4 boxMax;
    glm::vec4 color;
};
static_assert(sizeof(SelectionBoxPushConstants) == 112);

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

bool Renderer::init(Window& window, const std::string& shaderDir, bool enableValidation, bool vsync) {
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
        !createFrameSyncObjects() ||
        !createPresentSemaphores() ||
        !createDescriptors() ||
        !createSharedIndexBuffer() ||
        !createSkyPipeline(m_shaderDir) ||
        !createVoxelPipelines(m_shaderDir) ||
        !createDebugLinePipeline(m_shaderDir)) {
        shutdown();
        return false;
    }

    return true;
}

void Renderer::shutdown() {
    m_context.waitIdle();

    for (auto& [coord, mesh] : m_chunkMeshes) {
        destroyBuffer(m_context.allocator(), mesh.opaqueVertexBuffer);
        destroyBuffer(m_context.allocator(), mesh.waterVertexBuffer);
    }
    m_chunkMeshes.clear();

    for (auto& frame : m_frames) {
        for (auto& buf : frame.pendingDestroys) {
            destroyBuffer(m_context.allocator(), buf);
        }
        frame.pendingDestroys.clear();
        frame.stagedCopies.clear();
    }

    destroyDebugLinePipeline();
    destroyVoxelPipelines();
    destroySkyPipeline();
    destroyBuffer(m_context.allocator(), m_sharedIndexBuffer);
    m_textureArray.shutdown();
    destroyDescriptors();
    destroyPresentSemaphores();
    destroyFrameSyncObjects();
    m_uploader.shutdown();
    m_swapchain.shutdown();
    m_context.shutdown();
    m_window        = nullptr;
    m_framePrepared = false;
}

bool Renderer::uploadTexturePack(const TexturePackData& packData) {
    m_context.waitIdle();
    if (!m_textureArray.init(m_context, m_uploader, packData)) {
        return false;
    }
    updateDescriptorTextureBindings();
    return true;
}

void Renderer::deferDestroyBuffer(AllocatedBuffer& buf) {
    if (buf.buffer != VK_NULL_HANDLE) {
        m_frames[m_currentFrame].pendingDestroys.push_back(buf);
        buf = {};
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

    // Release GPU buffers retired during this frame slot 2 frames ago
    for (auto& buf : frame.pendingDestroys) {
        destroyBuffer(m_context.allocator(), buf);
    }
    frame.pendingDestroys.clear();

    // Only reset staging cursor if the previous batch of copies was actually submitted
    if (frame.stagedSubmitted) {
        frame.stagingCursor = 0;
        frame.stagedCopies.clear();
        frame.stagedSubmitted = false;
    }

    m_framePrepared = true;
    return true;
}

bool Renderer::uploadChunkMesh(const ChunkCoord& coord, const ChunkMeshData& meshData) {
    if (meshData.empty()) {
        removeChunkMesh(coord);
        return true;
    }

    const VkDeviceSize opaqueBytes = meshData.opaqueVertices.size() * sizeof(PackedVoxelVertex);
    const VkDeviceSize waterBytes  = meshData.waterVertices.size() * sizeof(PackedVoxelVertex);

    // Zero-stall async path: write directly into current frame's mapped staging ring buffer
    if (m_framePrepared) {
        FrameData& frame = m_frames[m_currentFrame];
        const VkDeviceSize alignedOpaque = alignUp(opaqueBytes, 16);
        const VkDeviceSize alignedWater  = alignUp(waterBytes, 16);
        const VkDeviceSize totalNeeded   = alignedOpaque + alignedWater;

        if (frame.stagingCursor + totalNeeded > FRAME_STAGING_BYTES) {
            return false; // Frame staging buffer full; caller will retry next frame
        }

        ChunkGpuMesh gpuMesh{};
        auto stageVertexList = [&](const std::vector<PackedVoxelVertex>& verts,
                                   VkDeviceSize                          byteSize,
                                   AllocatedBuffer&                      outBuf,
                                   uint32_t&                             outQuads) -> bool {
            if (verts.empty() || byteSize == 0) return true;
            const uint32_t quads = static_cast<uint32_t>(verts.size() / 4);
            if (quads > m_maxIndexedQuads) {
                log::warn("Chunk mesh quad count (%u) exceeds shared index capacity (%u); clamping",
                          quads, m_maxIndexedQuads);
            }

            outBuf = createBuffer(
                m_context.allocator(), byteSize,
                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VMA_MEMORY_USAGE_AUTO, 0);
            if (!outBuf.buffer) {
                return false;
            }

            const VkDeviceSize offset = alignUp(frame.stagingCursor, 16);
            std::memcpy(static_cast<uint8_t*>(frame.stagingBuffer.mapped) + offset,
                        verts.data(), static_cast<size_t>(byteSize));
            frame.stagingCursor = offset + byteSize;
            frame.stagedCopies.push_back(StagedBufferCopy{ offset, byteSize, outBuf.buffer });
            outQuads = std::min(quads, m_maxIndexedQuads);
            return true;
        };

        if (!stageVertexList(meshData.opaqueVertices, opaqueBytes, gpuMesh.opaqueVertexBuffer, gpuMesh.opaqueQuadCount) ||
            !stageVertexList(meshData.waterVertices, waterBytes, gpuMesh.waterVertexBuffer, gpuMesh.waterQuadCount)) {
            deferDestroyBuffer(gpuMesh.opaqueVertexBuffer);
            deferDestroyBuffer(gpuMesh.waterVertexBuffer);
            return false;
        }

        auto it = m_chunkMeshes.find(coord);
        if (it != m_chunkMeshes.end()) {
            deferDestroyBuffer(it->second.opaqueVertexBuffer);
            deferDestroyBuffer(it->second.waterVertexBuffer);
            it->second = gpuMesh;
        } else {
            m_chunkMeshes.emplace(coord, gpuMesh);
        }
        return true;
    }

    // Immediate fallback path (used only before the frame loop begins, e.g. M1 Demo Chunk)
    ChunkGpuMesh gpuMesh{};
    auto uploadImmediate = [&](const std::vector<PackedVoxelVertex>& verts,
                               VkDeviceSize                          byteSize,
                               AllocatedBuffer&                      outBuf,
                               uint32_t&                             outQuads) -> bool {
        if (verts.empty() || byteSize == 0) return true;
        const uint32_t quads = static_cast<uint32_t>(verts.size() / 4);
        outBuf = createBuffer(
            m_context.allocator(), byteSize,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_MEMORY_USAGE_AUTO, 0);
        if (!outBuf.buffer) return false;
        if (!m_uploader.uploadBufferData(verts.data(), byteSize, outBuf.buffer)) {
            destroyBuffer(m_context.allocator(), outBuf);
            return false;
        }
        outQuads = std::min(quads, m_maxIndexedQuads);
        return true;
    };

    if (!uploadImmediate(meshData.opaqueVertices, opaqueBytes, gpuMesh.opaqueVertexBuffer, gpuMesh.opaqueQuadCount) ||
        !uploadImmediate(meshData.waterVertices, waterBytes, gpuMesh.waterVertexBuffer, gpuMesh.waterQuadCount)) {
        destroyBuffer(m_context.allocator(), gpuMesh.opaqueVertexBuffer);
        destroyBuffer(m_context.allocator(), gpuMesh.waterVertexBuffer);
        return false;
    }

    auto it = m_chunkMeshes.find(coord);
    if (it != m_chunkMeshes.end()) {
        deferDestroyBuffer(it->second.opaqueVertexBuffer);
        deferDestroyBuffer(it->second.waterVertexBuffer);
        it->second = gpuMesh;
    } else {
        m_chunkMeshes.emplace(coord, gpuMesh);
    }
    return true;
}

void Renderer::removeChunkMesh(const ChunkCoord& coord) {
    auto it = m_chunkMeshes.find(coord);
    if (it != m_chunkMeshes.end()) {
        deferDestroyBuffer(it->second.opaqueVertexBuffer);
        deferDestroyBuffer(it->second.waterVertexBuffer);
        m_chunkMeshes.erase(it);
    }
}

void Renderer::clearChunkMeshes() {
    for (auto& [coord, mesh] : m_chunkMeshes) {
        deferDestroyBuffer(mesh.opaqueVertexBuffer);
        deferDestroyBuffer(mesh.waterVertexBuffer);
    }
    m_chunkMeshes.clear();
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
    }
    return true;
}

void Renderer::destroyFrameSyncObjects() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    for (auto& frame : m_frames) {
        destroyBuffer(m_context.allocator(), frame.stagingBuffer);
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
    VkDescriptorSetLayoutBinding uboBinding{};
    uboBinding.binding         = 0;
    uboBinding.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    uboBinding.descriptorCount = 1;
    uboBinding.stageFlags      = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutBinding texBinding{};
    texBinding.binding         = 1;
    texBinding.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    texBinding.descriptorCount = 1;
    texBinding.stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;

    const VkDescriptorSetLayoutBinding bindings[2] = { uboBinding, texBinding };
    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 2;
    layoutInfo.pBindings    = bindings;

    if (vkCreateDescriptorSetLayout(m_context.device(), &layoutInfo, nullptr, &m_globalSetLayout) != VK_SUCCESS) {
        log::error("Failed to create global descriptor set layout");
        return false;
    }

    const VkDescriptorPoolSize poolSizes[2] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, MAX_FRAMES_IN_FLIGHT },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MAX_FRAMES_IN_FLIGHT }
    };
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets       = MAX_FRAMES_IN_FLIGHT;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes    = poolSizes;

    if (vkCreateDescriptorPool(m_context.device(), &poolInfo, nullptr, &m_globalDescriptorPool) != VK_SUCCESS) {
        log::error("Failed to create global descriptor pool");
        return false;
    }

    std::array<VkDescriptorSetLayout, MAX_FRAMES_IN_FLIGHT> layouts{};
    layouts.fill(m_globalSetLayout);

    VkDescriptorSetAllocateInfo allocInfo{};
    allocInfo.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.descriptorPool     = m_globalDescriptorPool;
    allocInfo.descriptorSetCount = MAX_FRAMES_IN_FLIGHT;
    allocInfo.pSetLayouts        = layouts.data();

    std::array<VkDescriptorSet, MAX_FRAMES_IN_FLIGHT> sets{};
    if (vkAllocateDescriptorSets(m_context.device(), &allocInfo, sets.data()) != VK_SUCCESS) {
        log::error("Failed to allocate global descriptor sets");
        return false;
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        m_frames[i].descriptorSet = sets[i];

        VkDescriptorBufferInfo bufInfo{};
        bufInfo.buffer = m_frames[i].frameUbo.buffer;
        bufInfo.offset = 0;
        bufInfo.range  = sizeof(FrameUniformData);

        VkWriteDescriptorSet write{};
        write.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet          = m_frames[i].descriptorSet;
        write.dstBinding      = 0;
        write.descriptorCount = 1;
        write.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo     = &bufInfo;
        vkUpdateDescriptorSets(m_context.device(), 1, &write, 0, nullptr);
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

    if (m_globalDescriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(dev, m_globalDescriptorPool, nullptr);
        m_globalDescriptorPool = VK_NULL_HANDLE;
    }
    if (m_globalSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(dev, m_globalSetLayout, nullptr);
        m_globalSetLayout = VK_NULL_HANDLE;
    }
    for (auto& frame : m_frames) {
        frame.descriptorSet = VK_NULL_HANDLE;
    }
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
    const std::filesystem::path dir(shaderDir);
    VkShaderModule vert = loadShaderModule(m_context.device(), (dir / "sky.vert.spv").string());
    VkShaderModule frag = loadShaderModule(m_context.device(), (dir / "sky.frag.spv").string());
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
    const std::filesystem::path dir(shaderDir);
    VkShaderModule vert       = loadShaderModule(m_context.device(), (dir / "voxel.vert.spv").string());
    VkShaderModule opaqueFrag = loadShaderModule(m_context.device(), (dir / "voxel_opaque.frag.spv").string());
    VkShaderModule waterFrag  = loadShaderModule(m_context.device(), (dir / "voxel_water.frag.spv").string());

    auto cleanupModules = [&]() {
        if (vert != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), vert, nullptr);
        if (opaqueFrag != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), opaqueFrag, nullptr);
        if (waterFrag != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), waterFrag, nullptr);
    };

    if (vert == VK_NULL_HANDLE || opaqueFrag == VK_NULL_HANDLE || waterFrag == VK_NULL_HANDLE) {
        cleanupModules();
        return false;
    }

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    pushRange.offset     = 0;
    pushRange.size       = sizeof(ChunkPushConstants);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount         = 1;
    layoutInfo.pSetLayouts            = &m_globalSetLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges    = &pushRange;

    if (vkCreatePipelineLayout(m_context.device(), &layoutInfo, nullptr, &m_voxelPipelineLayout) != VK_SUCCESS) {
        log::error("Failed to create voxel pipeline layout");
        cleanupModules();
        return false;
    }

    VkVertexInputBindingDescription binding{};
    binding.binding   = 0;
    binding.stride    = sizeof(PackedVoxelVertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    std::vector<VkVertexInputAttributeDescription> attrs(2);
    attrs[0].location = 0;
    attrs[0].binding  = 0;
    attrs[0].format   = VK_FORMAT_R32_UINT;
    attrs[0].offset   = offsetof(PackedVoxelVertex, word0);

    attrs[1].location = 1;
    attrs[1].binding  = 0;
    attrs[1].format   = VK_FORMAT_R32_UINT;
    attrs[1].offset   = offsetof(PackedVoxelVertex, word1);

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
            .setCullMode(VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE)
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

bool Renderer::createDebugLinePipeline(const std::string& shaderDir) {
    const std::filesystem::path dir(shaderDir);
    VkShaderModule vert = loadShaderModule(m_context.device(), (dir / "debug_line.vert.spv").string());
    VkShaderModule frag = loadShaderModule(m_context.device(), (dir / "debug_line.frag.spv").string());
    if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE) {
        if (vert != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), vert, nullptr);
        if (frag != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), frag, nullptr);
        return false;
    }

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    pushRange.offset     = 0;
    pushRange.size       = sizeof(SelectionBoxPushConstants);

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

    GraphicsPipelineBuilder builder;
    m_debugLinePipeline = builder
        .setShaders(vert, frag)
        .setInputTopology(VK_PRIMITIVE_TOPOLOGY_LINE_LIST)
        .setPolygonMode(VK_POLYGON_MODE_FILL)
        .setCullMode(VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE)
        .setColorAttachmentFormat(m_swapchain.colorFormat())
        .setDepthFormat(m_swapchain.depthFormat())
        .enableDepthTest(false, VK_COMPARE_OP_LESS_OR_EQUAL)
        .enableAlphaBlending()
        .build(m_context.device(), m_debugLinePipelineLayout);

    vkDestroyShaderModule(m_context.device(), vert, nullptr);
    vkDestroyShaderModule(m_context.device(), frag, nullptr);
    return m_debugLinePipeline != VK_NULL_HANDLE;
}

void Renderer::destroyDebugLinePipeline() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    if (m_debugLinePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_debugLinePipeline, nullptr);
        m_debugLinePipeline = VK_NULL_HANDLE;
    }
    if (m_debugLinePipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, m_debugLinePipelineLayout, nullptr);
        m_debugLinePipelineLayout = VK_NULL_HANDLE;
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
    m_swapchainDirty = false;
    return true;
}

bool Renderer::renderFrame(float elapsedSeconds,
                           const glm::mat4& viewProj,
                           const glm::vec3& cameraPos,
                           const SkySettings& sky,
                           const RenderSettings& renderSettings,
                           const SelectionBox& selectionBox,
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
        return true; // stagedCopies preserved and will submit on next frame!
    }
    if (acquireRes != VK_SUCCESS && acquireRes != VK_SUBOPTIMAL_KHR) {
        log::error("vkAcquireNextImageKHR failed (%d)", static_cast<int>(acquireRes));
        m_framePrepared = false;
        return false;
    }

    // Update per-frame UBO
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

    vkResetFences(dev, 1, &frame.inFlightFence);
    vkResetCommandBuffer(frame.commandBuffer, 0);

    VkCommandBuffer cmd = frame.commandBuffer;
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &beginInfo);

    // Record zero-stall async chunk buffer copies staged this frame
    if (!frame.stagedCopies.empty()) {
        vmaFlushAllocation(m_context.allocator(), frame.stagingBuffer.allocation, 0, frame.stagingCursor);

        for (const auto& c : frame.stagedCopies) {
            VkBufferCopy region{};
            region.srcOffset = c.srcOffset;
            region.dstOffset = 0;
            region.size      = c.size;
            vkCmdCopyBuffer(cmd, frame.stagingBuffer.buffer, c.dstBuffer, 1, &region);
        }

        VkMemoryBarrier2 transferToVertex{};
        transferToVertex.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        transferToVertex.srcStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
        transferToVertex.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        transferToVertex.dstStageMask  = VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT;
        transferToVertex.dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT;

        VkDependencyInfo dep{};
        dep.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers    = &transferToVertex;
        vkCmdPipelineBarrier2(cmd, &dep);
    }

    m_stats.stagedBytesLast = static_cast<uint32_t>(frame.stagingCursor);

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
    depthAttachment.storeOp                 = VK_ATTACHMENT_STORE_OP_DONT_CARE;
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

    uint32_t drawCalls     = 1;
    uint32_t opaqueTris    = 0;
    uint32_t waterTris     = 0;
    uint32_t visibleCount  = 0;
    uint32_t culledCount   = 0;

    // CPU AABB Frustum Culling (with optional Freeze Frustum debug snapshot)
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

    m_visibleChunks.clear();
    m_visibleChunks.reserve(m_chunkMeshes.size());

    for (const auto& [coord, mesh] : m_chunkMeshes) {
        if (renderSettings.enableFrustumCulling) {
            const glm::vec3 minP(static_cast<float>(coord.x * CHUNK_SIZE),
                                 static_cast<float>(coord.y * CHUNK_SIZE),
                                 static_cast<float>(coord.z * CHUNK_SIZE));
            const glm::vec3 maxP = minP + glm::vec3(static_cast<float>(CHUNK_SIZE));
            if (!activeFrustum.intersectsAABB(minP, maxP)) {
                culledCount++;
                continue;
            }
        }
        m_visibleChunks.push_back(VisibleChunkRef{ coord, &mesh });
        visibleCount++;
    }

    // Pass 2 & 3: Visible Voxel Chunks (Opaque -> Water)
    if (!m_visibleChunks.empty() && m_textureArray.imageView() != VK_NULL_HANDLE) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_voxelPipelineLayout,
                                0, 1, &frame.descriptorSet, 0, nullptr);
        vkCmdBindIndexBuffer(cmd, m_sharedIndexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);

        const bool useWire = renderSettings.wireframe && (m_voxelWireframePipeline != VK_NULL_HANDLE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          useWire ? m_voxelWireframePipeline : m_voxelOpaquePipeline);

        const VkDeviceSize vbOffset = 0;
        for (const auto& ref : m_visibleChunks) {
            const ChunkGpuMesh& mesh = *ref.mesh;
            if (mesh.opaqueQuadCount == 0 || !mesh.opaqueVertexBuffer.buffer) continue;

            ChunkPushConstants pc{};
            pc.chunkOrigin = glm::ivec4(ref.coord * CHUNK_SIZE, 0);
            vkCmdPushConstants(cmd, m_voxelPipelineLayout, VK_SHADER_STAGE_VERTEX_BIT,
                               0, sizeof(ChunkPushConstants), &pc);
            vkCmdBindVertexBuffers(cmd, 0, 1, &mesh.opaqueVertexBuffer.buffer, &vbOffset);
            vkCmdDrawIndexed(cmd, mesh.opaqueQuadCount * 6, 1, 0, 0, 0);

            drawCalls++;
            opaqueTris += mesh.opaqueQuadCount * 2;
        }

        if (renderSettings.renderWater) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              useWire ? m_voxelWireframePipeline : m_voxelWaterPipeline);
            for (const auto& ref : m_visibleChunks) {
                const ChunkGpuMesh& mesh = *ref.mesh;
                if (mesh.waterQuadCount == 0 || !mesh.waterVertexBuffer.buffer) continue;

                ChunkPushConstants pc{};
                pc.chunkOrigin = glm::ivec4(ref.coord * CHUNK_SIZE, 0);
                vkCmdPushConstants(cmd, m_voxelPipelineLayout, VK_SHADER_STAGE_VERTEX_BIT,
                                   0, sizeof(ChunkPushConstants), &pc);
                vkCmdBindVertexBuffers(cmd, 0, 1, &mesh.waterVertexBuffer.buffer, &vbOffset);
                vkCmdDrawIndexed(cmd, mesh.waterQuadCount * 6, 1, 0, 0, 0);

                drawCalls++;
                waterTris += mesh.waterQuadCount * 2;
            }
        }
    }

    // Pass 4: Targeted block wireframe selection box (24 bufferless line vertices)
    if (selectionBox.visible && m_debugLinePipeline != VK_NULL_HANDLE) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_debugLinePipeline);
        SelectionBoxPushConstants boxPc{};
        boxPc.viewProj = viewProj;
        boxPc.boxMin   = glm::vec4(selectionBox.minP, 1.0f);
        boxPc.boxMax   = glm::vec4(selectionBox.maxP, 1.0f);
        boxPc.color    = selectionBox.color;
        vkCmdPushConstants(cmd, m_debugLinePipelineLayout, VK_SHADER_STAGE_VERTEX_BIT,
                           0, sizeof(SelectionBoxPushConstants), &boxPc);
        vkCmdDraw(cmd, 24, 1, 0, 0);
        drawCalls++;
    }

    m_stats.gpuChunks       = static_cast<uint32_t>(m_chunkMeshes.size());
    m_stats.visibleChunks   = visibleCount;
    m_stats.culledChunks    = culledCount;
    m_stats.drawCalls       = drawCalls;
    m_stats.opaqueTriangles = opaqueTris;
    m_stats.waterTriangles  = waterTris;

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
