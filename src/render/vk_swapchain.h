#pragma once

#include <vulkan/vulkan.h>

#pragma warning(push, 0)
#include <vk_mem_alloc.h>
#pragma warning(pop)

#include <VkBootstrap.h>

#include <cstdint>
#include <vector>

namespace voxel {

class VulkanContext;

class VulkanSwapchain {
public:
    VulkanSwapchain() = default;
    ~VulkanSwapchain();

    VulkanSwapchain(const VulkanSwapchain&) = delete;
    VulkanSwapchain& operator=(const VulkanSwapchain&) = delete;

    bool init(const VulkanContext& ctx, uint32_t width, uint32_t height, bool vsync);
    bool recreate(const VulkanContext& ctx, uint32_t width, uint32_t height, bool vsync);
    void shutdown();

    VkSwapchainKHR swapchain() const { return m_swapchain; }
    VkFormat       colorFormat() const { return m_colorFormat; }
    VkFormat       depthFormat() const { return m_depthFormat; }
    VkExtent2D     extent() const { return m_extent; }
    uint32_t       imageCount() const { return static_cast<uint32_t>(m_images.size()); }

    VkImage     image(uint32_t index) const { return m_images[index]; }
    VkImageView imageView(uint32_t index) const { return m_imageViews[index]; }

    VkImage     depthImage() const { return m_depthImage; }
    VkImageView depthImageView() const { return m_depthImageView; }

private:
    bool createDepthResources(const VulkanContext& ctx);
    void destroyDepthResources();

    const VulkanContext*     m_ctx            = nullptr;
    vkb::Swapchain           m_vkbSwapchain{};
    VkSwapchainKHR           m_swapchain      = VK_NULL_HANDLE;
    VkFormat                 m_colorFormat    = VK_FORMAT_UNDEFINED;
    VkFormat                 m_depthFormat    = VK_FORMAT_D32_SFLOAT;
    VkExtent2D               m_extent{};
    std::vector<VkImage>     m_images;
    std::vector<VkImageView> m_imageViews;

    VkImage       m_depthImage      = VK_NULL_HANDLE;
    VmaAllocation m_depthAllocation = VK_NULL_HANDLE;
    VkImageView   m_depthImageView  = VK_NULL_HANDLE;
};

} // namespace voxel
