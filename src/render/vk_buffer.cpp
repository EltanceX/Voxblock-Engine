#include "render/vk_buffer.h"
#include "render/vk_context.h"
#include "core/log.h"

#include <cstring>

namespace voxel {

AllocatedBuffer createBuffer(VmaAllocator             allocator,
                             VkDeviceSize             size,
                             VkBufferUsageFlags       usage,
                             VmaMemoryUsage           memUsage,
                             VmaAllocationCreateFlags allocFlags) {
    AllocatedBuffer out{};
    if (size == 0 || allocator == VK_NULL_HANDLE) {
        return out;
    }

    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size        = size;
    bufferInfo.usage       = usage;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = memUsage;
    allocInfo.flags = allocFlags;

    VmaAllocationInfo resultInfo{};
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                        &out.buffer, &out.allocation, &resultInfo) != VK_SUCCESS) {
        log::error("vmaCreateBuffer failed (size=%llu)", static_cast<unsigned long long>(size));
        return {};
    }

    out.size   = size;
    out.mapped = resultInfo.pMappedData;
    return out;
}

void destroyBuffer(VmaAllocator allocator, AllocatedBuffer& buffer) {
    if (buffer.buffer != VK_NULL_HANDLE && allocator != VK_NULL_HANDLE) {
        vmaDestroyBuffer(allocator, buffer.buffer, buffer.allocation);
    }
    buffer = {};
}

ImmediateUploader::~ImmediateUploader() {
    shutdown();
}

bool ImmediateUploader::init(const VulkanContext& ctx) {
    m_ctx = &ctx;

    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = ctx.graphicsQueueFamily();

    if (vkCreateCommandPool(ctx.device(), &poolInfo, nullptr, &m_commandPool) != VK_SUCCESS) {
        log::error("ImmediateUploader: failed to create command pool");
        return false;
    }

    VkCommandBufferAllocateInfo allocInfo{};
    allocInfo.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool        = m_commandPool;
    allocInfo.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;

    if (vkAllocateCommandBuffers(ctx.device(), &allocInfo, &m_commandBuffer) != VK_SUCCESS) {
        log::error("ImmediateUploader: failed to allocate command buffer");
        shutdown();
        return false;
    }

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(ctx.device(), &fenceInfo, nullptr, &m_fence) != VK_SUCCESS) {
        log::error("ImmediateUploader: failed to create fence");
        shutdown();
        return false;
    }

    return true;
}

void ImmediateUploader::shutdown() {
    if (!m_ctx) return;
    VkDevice dev = m_ctx->device();
    if (dev != VK_NULL_HANDLE) {
        if (m_fence != VK_NULL_HANDLE) {
            vkDestroyFence(dev, m_fence, nullptr);
            m_fence = VK_NULL_HANDLE;
        }
        if (m_commandPool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(dev, m_commandPool, nullptr);
            m_commandPool   = VK_NULL_HANDLE;
            m_commandBuffer = VK_NULL_HANDLE;
        }
    }
    m_ctx = nullptr;
}

bool ImmediateUploader::submit(const std::function<void(VkCommandBuffer)>& recordFn) const {
    if (!m_ctx || !recordFn) return false;
    VkDevice dev = m_ctx->device();

    vkResetFences(dev, 1, &m_fence);
    vkResetCommandBuffer(m_commandBuffer, 0);

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(m_commandBuffer, &beginInfo);

    recordFn(m_commandBuffer);

    vkEndCommandBuffer(m_commandBuffer);

    VkCommandBufferSubmitInfo cmdSubmit{};
    cmdSubmit.sType         = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cmdSubmit.commandBuffer = m_commandBuffer;

    VkSubmitInfo2 submitInfo{};
    submitInfo.sType                  = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submitInfo.commandBufferInfoCount = 1;
    submitInfo.pCommandBufferInfos    = &cmdSubmit;

    if (vkQueueSubmit2(m_ctx->graphicsQueue(), 1, &submitInfo, m_fence) != VK_SUCCESS) {
        log::error("ImmediateUploader: vkQueueSubmit2 failed");
        return false;
    }

    if (vkWaitForFences(dev, 1, &m_fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
        log::error("ImmediateUploader: vkWaitForFences failed");
        return false;
    }
    return true;
}

bool ImmediateUploader::uploadBufferData(const void* data,
                                         VkDeviceSize size,
                                         VkBuffer dstBuffer,
                                         VkDeviceSize dstOffset) const {
    if (!m_ctx || !data || size == 0 || dstBuffer == VK_NULL_HANDLE) {
        return false;
    }

    AllocatedBuffer staging = createBuffer(
        m_ctx->allocator(), size,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_MEMORY_USAGE_AUTO,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    if (!staging.buffer || !staging.mapped) {
        return false;
    }

    std::memcpy(staging.mapped, data, static_cast<size_t>(size));

    const bool ok = submit([&](VkCommandBuffer cmd) {
        VkBufferCopy copy{};
        copy.srcOffset = 0;
        copy.dstOffset = dstOffset;
        copy.size      = size;
        vkCmdCopyBuffer(cmd, staging.buffer, dstBuffer, 1, &copy);
    });

    destroyBuffer(m_ctx->allocator(), staging);
    return ok;
}

} // namespace voxel
