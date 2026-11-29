#include "render/texture_array.h"
#include "render/vk_buffer.h"
#include "render/vk_context.h"
#include "assets/texture_pack.h"
#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace voxel {

namespace {

// Downsample RGBA8 by 2x2 box filter in linear light (sRGB-aware),
// with alpha preservation for cutout textures like leaves.
std::vector<uint8_t> downsampleMip(const uint8_t* src, uint32_t srcSize, bool preserveAlpha) {
    const uint32_t dstSize = std::max(1u, srcSize / 2u);
    std::vector<uint8_t> dst(static_cast<size_t>(dstSize) * dstSize * 4);

    auto srgbToLinear = [](uint8_t c) -> float {
        const float f = static_cast<float>(c) / 255.0f;
        return std::pow(f, 2.2f);
    };
    auto linearToSrgb = [](float f) -> uint8_t {
        const float s = std::pow(std::clamp(f, 0.0f, 1.0f), 1.0f / 2.2f);
        return static_cast<uint8_t>(std::round(s * 255.0f));
    };

    for (uint32_t y = 0; y < dstSize; ++y) {
        for (uint32_t x = 0; x < dstSize; ++x) {
            float rSum = 0.0f, gSum = 0.0f, bSum = 0.0f, aSum = 0.0f;
            float wSum = 0.0f;
            uint8_t maxA = 0;

            for (uint32_t oy = 0; oy < 2; ++oy) {
                for (uint32_t ox = 0; ox < 2; ++ox) {
                    const uint32_t sx = std::min(srcSize - 1, x * 2 + ox);
                    const uint32_t sy = std::min(srcSize - 1, y * 2 + oy);
                    const size_t   si = (static_cast<size_t>(sy) * srcSize + sx) * 4;

                    const uint8_t a8 = src[si + 3];
                    const float   af = static_cast<float>(a8) / 255.0f;
                    const float   w  = preserveAlpha ? std::max(0.01f, af) : 1.0f;

                    rSum += srgbToLinear(src[si + 0]) * w;
                    gSum += srgbToLinear(src[si + 1]) * w;
                    bSum += srgbToLinear(src[si + 2]) * w;
                    aSum += af;
                    wSum += w;
                    maxA  = std::max(maxA, a8);
                }
            }

            const size_t di = (static_cast<size_t>(y) * dstSize + x) * 4;
            dst[di + 0] = linearToSrgb(rSum / wSum);
            dst[di + 1] = linearToSrgb(gSum / wSum);
            dst[di + 2] = linearToSrgb(bSum / wSum);

            if (preserveAlpha) {
                const float avgA = aSum * 0.25f;
                const float maxAf = static_cast<float>(maxA) / 255.0f;
                dst[di + 3] = static_cast<uint8_t>(std::round((avgA * 0.5f + maxAf * 0.5f) * 255.0f));
            } else {
                dst[di + 3] = static_cast<uint8_t>(std::round((aSum * 0.25f) * 255.0f));
            }
        }
    }
    return dst;
}

} // namespace

TextureArray::~TextureArray() {
    shutdown();
}

bool TextureArray::init(const VulkanContext&     ctx,
                        const ImmediateUploader& uploader,
                        const TexturePackData&   packData) {
    shutdown();
    m_ctx = &ctx;

    if (packData.layerCount == 0 || packData.tileSize == 0) {
        log::error("TextureArray::init called with empty TexturePackData");
        return false;
    }

    const uint32_t tileSize = packData.tileSize;
    m_tileSize              = tileSize;
    m_layerCount            = packData.layerCount;
    // Stop mip chain at 2x2 (16->4 mips, 32->5 mips, 64->6 mips, 128->7 mips) to preserve crisp colors at distance
    const uint32_t fullMips = static_cast<uint32_t>(std::floor(std::log2(static_cast<double>(tileSize)))) + 1u;
    m_mipLevels             = std::max(1u, fullMips > 1u ? (fullMips - 1u) : 1u);

    // Build all mip chains on CPU and pack into a single staging buffer
    std::vector<uint8_t> stagingBytes;
    std::vector<VkBufferImageCopy> copyRegions;
    copyRegions.reserve(static_cast<size_t>(m_layerCount) * m_mipLevels);

    const size_t baseLayerStride = static_cast<size_t>(tileSize) * tileSize * 4;

    for (uint32_t layer = 0; layer < m_layerCount; ++layer) {
        const bool preserveAlpha = (layer < packData.layerIsAlphaTest.size()) &&
                                   (packData.layerIsAlphaTest[layer] != 0);

        std::vector<uint8_t> curMip(
            packData.pixels.begin() + static_cast<ptrdiff_t>(layer * baseLayerStride),
            packData.pixels.begin() + static_cast<ptrdiff_t>((layer + 1) * baseLayerStride));
        uint32_t curSize = tileSize;

        for (uint32_t mip = 0; mip < m_mipLevels; ++mip) {
            const VkDeviceSize offset = stagingBytes.size();
            stagingBytes.insert(stagingBytes.end(), curMip.begin(), curMip.end());

            VkBufferImageCopy region{};
            region.bufferOffset                    = offset;
            region.bufferRowLength                 = 0;
            region.bufferImageHeight               = 0;
            region.imageSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
            region.imageSubresource.mipLevel       = mip;
            region.imageSubresource.baseArrayLayer = layer;
            region.imageSubresource.layerCount     = 1;
            region.imageOffset                     = { 0, 0, 0 };
            region.imageExtent                     = { curSize, curSize, 1 };
            copyRegions.push_back(region);

            if (mip + 1 < m_mipLevels) {
                curMip  = downsampleMip(curMip.data(), curSize, preserveAlpha);
                curSize = std::max(1u, curSize / 2u);
            }
        }
    }

    VkImageCreateInfo imageInfo{};
    imageInfo.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType     = VK_IMAGE_TYPE_2D;
    imageInfo.format        = VK_FORMAT_R8G8B8A8_SRGB;
    imageInfo.extent        = { tileSize, tileSize, 1 };
    imageInfo.mipLevels     = m_mipLevels;
    imageInfo.arrayLayers   = m_layerCount;
    imageInfo.samples       = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling        = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage         = VMA_MEMORY_USAGE_AUTO;
    allocInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

    if (vmaCreateImage(ctx.allocator(), &imageInfo, &allocInfo,
                       &m_image, &m_allocation, nullptr) != VK_SUCCESS) {
        log::error("TextureArray: failed to create VkImage");
        return false;
    }

    AllocatedBuffer staging = createBuffer(
        ctx.allocator(), stagingBytes.size(),
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_MEMORY_USAGE_AUTO,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    if (!staging.buffer || !staging.mapped) {
        shutdown();
        return false;
    }
    std::memcpy(staging.mapped, stagingBytes.data(), stagingBytes.size());

    const bool uploaded = uploader.submit([&](VkCommandBuffer cmd) {
        VkImageMemoryBarrier2 toTransfer{};
        toTransfer.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        toTransfer.srcStageMask                    = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
        toTransfer.srcAccessMask                   = 0;
        toTransfer.dstStageMask                    = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        toTransfer.dstAccessMask                   = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        toTransfer.oldLayout                       = VK_IMAGE_LAYOUT_UNDEFINED;
        toTransfer.newLayout                       = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image                           = m_image;
        toTransfer.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        toTransfer.subresourceRange.baseMipLevel   = 0;
        toTransfer.subresourceRange.levelCount     = m_mipLevels;
        toTransfer.subresourceRange.baseArrayLayer = 0;
        toTransfer.subresourceRange.layerCount     = m_layerCount;

        VkDependencyInfo dep1{};
        dep1.sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep1.imageMemoryBarrierCount = 1;
        dep1.pImageMemoryBarriers    = &toTransfer;
        vkCmdPipelineBarrier2(cmd, &dep1);

        vkCmdCopyBufferToImage(cmd, staging.buffer, m_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               static_cast<uint32_t>(copyRegions.size()), copyRegions.data());

        VkImageMemoryBarrier2 toShaderRead = toTransfer;
        toShaderRead.srcStageMask  = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        toShaderRead.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        toShaderRead.dstStageMask  = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        toShaderRead.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        toShaderRead.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toShaderRead.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkDependencyInfo dep2{};
        dep2.sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep2.imageMemoryBarrierCount = 1;
        dep2.pImageMemoryBarriers    = &toShaderRead;
        vkCmdPipelineBarrier2(cmd, &dep2);
    });

    destroyBuffer(ctx.allocator(), staging);
    if (!uploaded) {
        shutdown();
        return false;
    }

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image                           = m_image;
    viewInfo.viewType                        = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    viewInfo.format                          = VK_FORMAT_R8G8B8A8_SRGB;
    viewInfo.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
    viewInfo.subresourceRange.baseMipLevel   = 0;
    viewInfo.subresourceRange.levelCount     = m_mipLevels;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount     = m_layerCount;

    if (vkCreateImageView(ctx.device(), &viewInfo, nullptr, &m_imageView) != VK_SUCCESS) {
        log::error("TextureArray: failed to create VkImageView");
        shutdown();
        return false;
    }

    const VkFilter vkFilter = (packData.filter == TextureFilterMode::Linear)
        ? VK_FILTER_LINEAR
        : VK_FILTER_NEAREST;

    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType            = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter        = vkFilter;
    samplerInfo.minFilter        = vkFilter;
    samplerInfo.mipmapMode       = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    samplerInfo.addressModeU     = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.addressModeV     = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.addressModeW     = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.mipLodBias       = 0.0f;
    samplerInfo.anisotropyEnable = VK_TRUE;
    samplerInfo.maxAnisotropy    = 8.0f;
    samplerInfo.minLod           = 0.0f;
    samplerInfo.maxLod           = static_cast<float>(m_mipLevels - 1);
    samplerInfo.borderColor      = VK_BORDER_COLOR_INT_OPAQUE_BLACK;

    if (vkCreateSampler(ctx.device(), &samplerInfo, nullptr, &m_sampler) != VK_SUCCESS) {
        log::error("TextureArray: failed to create VkSampler");
        shutdown();
        return false;
    }

    log::info("GPU Texture2DArray created: %ux%u x %u layers, %u mip levels (filter=%s)",
              tileSize, tileSize, m_layerCount, m_mipLevels,
              (packData.filter == TextureFilterMode::Linear) ? "linear" : "nearest");
    return true;
}

void TextureArray::shutdown() {
    if (!m_ctx) return;
    VkDevice dev = m_ctx->device();
    if (dev != VK_NULL_HANDLE) {
        if (m_sampler != VK_NULL_HANDLE) {
            vkDestroySampler(dev, m_sampler, nullptr);
            m_sampler = VK_NULL_HANDLE;
        }
        if (m_imageView != VK_NULL_HANDLE) {
            vkDestroyImageView(dev, m_imageView, nullptr);
            m_imageView = VK_NULL_HANDLE;
        }
    }
    if (m_image != VK_NULL_HANDLE && m_ctx->allocator() != VK_NULL_HANDLE) {
        vmaDestroyImage(m_ctx->allocator(), m_image, m_allocation);
        m_image      = VK_NULL_HANDLE;
        m_allocation = VK_NULL_HANDLE;
    }
    m_tileSize   = 0;
    m_layerCount = 0;
    m_mipLevels  = 1;
    m_ctx        = nullptr;
}

} // namespace voxel
