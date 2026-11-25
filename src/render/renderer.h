#pragma once

#include "render/vk_context.h"
#include "render/vk_swapchain.h"

#include <glm/vec4.hpp>
#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace voxel {

class Window;

struct SkySettings {
    glm::vec4 zenithColor      = { 0.16f, 0.43f, 0.85f, 1.0f };
    glm::vec4 horizonColor     = { 0.67f, 0.84f, 0.98f, 1.0f };
    glm::vec4 groundColor      = { 0.25f, 0.30f, 0.36f, 1.0f };
    float     horizonSharpness = 0.65f;
};

struct RenderFrameStats {
    uint64_t frameIndex = 0;
    uint32_t drawCalls  = 0;
    uint32_t triangles  = 0;
};

class Renderer {
public:
    static constexpr uint32_t MAX_FRAMES_IN_FLIGHT = 2;

    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool init(Window& window, const std::string& shaderDir, bool enableValidation, bool vsync);
    void shutdown();

    void setVsync(bool enabled);
    bool vsync() const { return m_vsync; }

    // Renders one frame and invokes overlayDraw inside the active Dynamic Rendering pass (for ImGui)
    bool renderFrame(float elapsedSeconds,
                     const SkySettings& sky,
                     const std::function<void(VkCommandBuffer)>& overlayDraw);

    const VulkanContext&   context() const { return m_context; }
    const VulkanSwapchain& swapchain() const { return m_swapchain; }
    const RenderFrameStats& stats() const { return m_stats; }

private:
    struct FrameData {
        VkCommandPool   commandPool             = VK_NULL_HANDLE;
        VkCommandBuffer commandBuffer           = VK_NULL_HANDLE;
        VkSemaphore     imageAvailableSemaphore = VK_NULL_HANDLE;
        VkFence         inFlightFence           = VK_NULL_HANDLE;
    };

    bool createFrameSyncObjects();
    void destroyFrameSyncObjects();
    bool createPresentSemaphores();
    void destroyPresentSemaphores();
    bool createSkyPipeline(const std::string& shaderDir);
    void destroySkyPipeline();
    bool handleSwapchainRecreate();

    Window*         m_window = nullptr;
    VulkanContext   m_context;
    VulkanSwapchain m_swapchain;
    std::string     m_shaderDir;
    bool            m_vsync              = true;
    bool            m_swapchainDirty     = false;

    std::array<FrameData, MAX_FRAMES_IN_FLIGHT> m_frames{};
    std::vector<VkSemaphore>                    m_renderFinishedSemaphores;

    VkPipelineLayout m_skyPipelineLayout = VK_NULL_HANDLE;
    VkPipeline       m_skyPipeline       = VK_NULL_HANDLE;

    uint32_t         m_currentFrame = 0;
    RenderFrameStats m_stats{};
};

} // namespace voxel
