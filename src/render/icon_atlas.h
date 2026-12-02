#pragma once

#include <vulkan/vulkan.h>

#pragma warning(push, 0)
#include <vk_mem_alloc.h>
#pragma warning(pop)

#include <cstdint>

namespace voxel {

class VulkanContext;
class ImmediateUploader;
class BlockRegistry;
class ItemRegistry;
struct TexturePackData;

struct IconUvRect {
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
};

// Offline CPU-baked 2048x2048 RGBA8_SRGB icon atlas (32x32 grid of 64x64 slots = 1024 icons).
// - Cube, Slab & Stairs blocks -> 3D isometric models (top/left/right faces shaded cleanly)
// - Torch, CrossQuad blocks & 2D Tools/Materials -> crisp nearest-scaled 2D icons
class IconAtlas {
public:
    static constexpr uint32_t ATLAS_DIM = 2048u;
    static constexpr uint32_t ICON_SIZE = 64u;
    static constexpr uint32_t GRID_COLS = ATLAS_DIM / ICON_SIZE; // 32
    static constexpr uint32_t GRID_ROWS = ATLAS_DIM / ICON_SIZE; // 32
    static constexpr uint32_t MAX_SLOTS = GRID_COLS * GRID_ROWS; // 1024

    IconAtlas() = default;
    ~IconAtlas();

    IconAtlas(const IconAtlas&)            = delete;
    IconAtlas& operator=(const IconAtlas&) = delete;

    bool init(const VulkanContext&     ctx,
              const ImmediateUploader& uploader,
              const BlockRegistry&     blocks,
              const TexturePackData&   packData,
              const ItemRegistry&      items);
    void shutdown();

    bool        isValid() const noexcept { return m_imageView != VK_NULL_HANDLE && m_sampler != VK_NULL_HANDLE; }
    VkImageView imageView() const noexcept { return m_imageView; }
    VkSampler   sampler() const noexcept { return m_sampler; }
    uint32_t    bakedIconCount() const noexcept { return m_bakedIconCount; }

    static IconUvRect uvRect(uint16_t slot) noexcept {
        const uint32_t s   = static_cast<uint32_t>(slot) % MAX_SLOTS;
        const uint32_t col = s % GRID_COLS;
        const uint32_t row = s / GRID_COLS;
        constexpr float inv = 1.0f / static_cast<float>(ATLAS_DIM);
        const float x0 = static_cast<float>(col * ICON_SIZE);
        const float y0 = static_cast<float>(row * ICON_SIZE);
        return { x0 * inv, y0 * inv, (x0 + static_cast<float>(ICON_SIZE)) * inv, (y0 + static_cast<float>(ICON_SIZE)) * inv };
    }

private:
    const VulkanContext* m_ctx            = nullptr;
    VkImage              m_image          = VK_NULL_HANDLE;
    VmaAllocation        m_allocation     = VK_NULL_HANDLE;
    VkImageView          m_imageView      = VK_NULL_HANDLE;
    VkSampler            m_sampler        = VK_NULL_HANDLE;
    uint32_t             m_bakedIconCount = 0;
};

} // namespace voxel
