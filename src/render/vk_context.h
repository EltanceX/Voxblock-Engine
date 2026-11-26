#pragma once

#include <vulkan/vulkan.h>

#pragma warning(push, 0)
#include <vk_mem_alloc.h>
#pragma warning(pop)

#include <VkBootstrap.h>

#include <atomic>
#include <cstdint>
#include <string>

struct GLFWwindow;

namespace voxel {

struct GpuMemoryStats {
    uint64_t usedBytes   = 0;
    uint64_t budgetBytes = 0;
};

class VulkanContext {
public:
    VulkanContext() = default;
    ~VulkanContext();

    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    bool init(GLFWwindow* window, bool enableValidation);
    void shutdown();

    void waitIdle() const;
    GpuMemoryStats queryDeviceLocalMemory() const;

    VkInstance               instance() const { return m_instance; }
    VkSurfaceKHR             surface() const { return m_surface; }
    VkPhysicalDevice         physicalDevice() const { return m_physicalDevice; }
    VkDevice                 device() const { return m_device; }
    VkQueue                  graphicsQueue() const { return m_graphicsQueue; }
    uint32_t                 graphicsQueueFamily() const { return m_graphicsQueueFamily; }
    VmaAllocator             allocator() const { return m_allocator; }
    const vkb::Device&       vkbDevice() const { return m_vkbDevice; }
    const std::string&       gpuName() const { return m_gpuName; }
    uint32_t                 apiVersion() const { return m_apiVersion; }
    bool                     validationEnabled() const { return m_validationEnabled; }
    bool                     supportsWireframe() const { return m_supportsWireframe; }
    uint32_t                 maxDrawIndirectCount() const { return m_maxDrawIndirectCount; }

    uint32_t validationErrorCount() const { return m_validationErrors.load(std::memory_order_relaxed); }
    uint32_t validationWarningCount() const { return m_validationWarnings.load(std::memory_order_relaxed); }

private:
    static VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT      severity,
        VkDebugUtilsMessageTypeFlagsEXT             type,
        const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
        void*                                       userData);

    vkb::Instance        m_vkbInstance{};
    vkb::PhysicalDevice  m_vkbPhysicalDevice{};
    vkb::Device          m_vkbDevice{};

    VkInstance               m_instance            = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT m_debugMessenger      = VK_NULL_HANDLE;
    VkSurfaceKHR             m_surface             = VK_NULL_HANDLE;
    VkPhysicalDevice         m_physicalDevice      = VK_NULL_HANDLE;
    VkDevice                 m_device              = VK_NULL_HANDLE;
    VkQueue                  m_graphicsQueue       = VK_NULL_HANDLE;
    uint32_t                 m_graphicsQueueFamily = 0;
    VmaAllocator             m_allocator           = VK_NULL_HANDLE;

    std::string m_gpuName;
    uint32_t    m_apiVersion        = VK_API_VERSION_1_3;
    bool        m_validationEnabled    = false;
    bool        m_supportsWireframe    = false;
    uint32_t    m_maxDrawIndirectCount = 0;

    std::atomic<uint32_t> m_validationErrors{ 0 };
    std::atomic<uint32_t> m_validationWarnings{ 0 };
};

} // namespace voxel
