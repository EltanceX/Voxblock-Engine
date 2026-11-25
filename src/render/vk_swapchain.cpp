#include "render/vk_swapchain.h"
#include "render/vk_context.h"
#include "core/log.h"

namespace voxel {

VulkanSwapchain::~VulkanSwapchain() {
    shutdown();
}

bool VulkanSwapchain::init(const VulkanContext& ctx, uint32_t width, uint32_t height, bool vsync) {
    m_ctx = &ctx;

    vkb::SwapchainBuilder builder{ ctx.vkbDevice() };
    builder
        .set_desired_format({ VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR })
        .set_desired_present_mode(vsync ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_MAILBOX_KHR)
        .add_fallback_present_mode(VK_PRESENT_MODE_FIFO_KHR)
        .set_desired_extent(width, height)
        .add_image_usage_flags(VK_IMAGE_USAGE_TRANSFER_DST_BIT);

    auto ret = builder.build();
    if (!ret) {
        log::error("Failed to create Vulkan swapchain: %s", ret.error().message().c_str());
        return false;
    }

    m_vkbSwapchain = ret.value();
    m_swapchain    = m_vkbSwapchain.swapchain;
    m_colorFormat  = m_vkbSwapchain.image_format;
    m_extent       = m_vkbSwapchain.extent;

    auto imgs = m_vkbSwapchain.get_images();
    auto views = m_vkbSwapchain.get_image_views();
    if (!imgs || !views) {
        log::error("Failed to get swapchain images/views");
        shutdown();
        return false;
    }
    m_images     = imgs.value();
    m_imageViews = views.value();

    if (!createDepthResources(ctx)) {
        shutdown();
        return false;
    }

    log::info("Swapchain created: %ux%u, %zu images, format=%d, vsync=%s",
              m_extent.width, m_extent.height, m_images.size(),
              static_cast<int>(m_colorFormat), vsync ? "ON" : "OFF");
    return true;
}

bool VulkanSwapchain::recreate(const VulkanContext& ctx, uint32_t width, uint32_t height, bool vsync) {
    ctx.waitIdle();
    shutdown();
    return init(ctx, width, height, vsync);
}

void VulkanSwapchain::shutdown() {
    destroyDepthResources();

    if (m_swapchain != VK_NULL_HANDLE) {
        m_vkbSwapchain.destroy_image_views(m_imageViews);
        vkb::destroy_swapchain(m_vkbSwapchain);
        m_swapchain = VK_NULL_HANDLE;
    }
    m_images.clear();
    m_imageViews.clear();
}

bool VulkanSwapchain::createDepthResources(const VulkanContext& ctx) {
    m_depthFormat = VK_FORMAT_D32_SFLOAT;

    VkImageCreateInfo imageInfo{};
    imageInfo.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType     = VK_IMAGE_TYPE_2D;
    imageInfo.format        = m_depthFormat;
    imageInfo.extent        = { m_extent.width, m_extent.height, 1 };
    imageInfo.mipLevels     = 1;
    imageInfo.arrayLayers   = 1;
    imageInfo.samples       = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling        = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage         = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    imageInfo.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage         = VMA_MEMORY_USAGE_AUTO;
    allocInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

    if (vmaCreateImage(ctx.allocator(), &imageInfo, &allocInfo,
                       &m_depthImage, &m_depthAllocation, nullptr) != VK_SUCCESS) {
        log::error("Failed to create depth image");
        return false;
    }

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image                           = m_depthImage;
    viewInfo.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format                          = m_depthFormat;
    viewInfo.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_DEPTH_BIT;
    viewInfo.subresourceRange.baseMipLevel   = 0;
    viewInfo.subresourceRange.levelCount     = 1;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount     = 1;

    if (vkCreateImageView(ctx.device(), &viewInfo, nullptr, &m_depthImageView) != VK_SUCCESS) {
        log::error("Failed to create depth image view");
        destroyDepthResources();
        return false;
    }
    return true;
}

void VulkanSwapchain::destroyDepthResources() {
    if (!m_ctx) return;

    if (m_depthImageView != VK_NULL_HANDLE) {
        vkDestroyImageView(m_ctx->device(), m_depthImageView, nullptr);
        m_depthImageView = VK_NULL_HANDLE;
    }
    if (m_depthImage != VK_NULL_HANDLE) {
        vmaDestroyImage(m_ctx->allocator(), m_depthImage, m_depthAllocation);
        m_depthImage      = VK_NULL_HANDLE;
        m_depthAllocation = VK_NULL_HANDLE;
    }
}

} // namespace voxel
