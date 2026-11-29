#pragma once

#include <vulkan/vulkan.h>

#pragma warning(push, 0)
#include <vk_mem_alloc.h>
#pragma warning(pop)

#include <cstdint>

namespace voxel {

class VulkanContext;
class ImmediateUploader;
struct TexturePackData;

class TextureArray {
public:
    TextureArray() = default;
    ~TextureArray();

    TextureArray(const TextureArray&) = delete;
    TextureArray& operator=(const TextureArray&) = delete;

    bool init(const VulkanContext&     ctx,
              const ImmediateUploader& uploader,
              const TexturePackData&   packData);
    void shutdown();

    VkImageView imageView() const { return m_imageView; }
    VkSampler   sampler() const { return m_sampler; }
    uint32_t    tileSize() const { return m_tileSize; }
    uint32_t    layerCount() const { return m_layerCount; }
    uint32_t    mipLevels() const { return m_mipLevels; }

private:
    const VulkanContext* m_ctx        = nullptr;
    VkImage              m_image      = VK_NULL_HANDLE;
    VmaAllocation        m_allocation = VK_NULL_HANDLE;
    VkImageView          m_imageView  = VK_NULL_HANDLE;
    VkSampler            m_sampler    = VK_NULL_HANDLE;
    uint32_t             m_tileSize   = 0;
    uint32_t             m_layerCount = 0;
    uint32_t             m_mipLevels  = 1;
};

} // namespace voxel
