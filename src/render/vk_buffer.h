#pragma once

#include <vulkan/vulkan.h>

#pragma warning(push, 0)
#include <vk_mem_alloc.h>
#pragma warning(pop)

#include <cstddef>
#include <functional>

namespace voxel {

class VulkanContext;

struct AllocatedBuffer {
    VkBuffer      buffer     = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkDeviceSize  size       = 0;
    void*         mapped     = nullptr;
};

AllocatedBuffer createBuffer(VmaAllocator             allocator,
                             VkDeviceSize             size,
                             VkBufferUsageFlags       usage,
                             VmaMemoryUsage           memUsage,
                             VmaAllocationCreateFlags allocFlags = 0);

void destroyBuffer(VmaAllocator allocator, AllocatedBuffer& buffer);

class ImmediateUploader {
public:
    ImmediateUploader() = default;
    ~ImmediateUploader();

    ImmediateUploader(const ImmediateUploader&) = delete;
    ImmediateUploader& operator=(const ImmediateUploader&) = delete;

    bool init(const VulkanContext& ctx);
    void shutdown();

    bool submit(const std::function<void(VkCommandBuffer)>& recordFn) const;
    bool uploadBufferData(const void* data, VkDeviceSize size, VkBuffer dstBuffer, VkDeviceSize dstOffset = 0) const;

private:
    const VulkanContext* m_ctx           = nullptr;
    VkCommandPool        m_commandPool   = VK_NULL_HANDLE;
    VkCommandBuffer      m_commandBuffer = VK_NULL_HANDLE;
    VkFence              m_fence         = VK_NULL_HANDLE;
};

} // namespace voxel
