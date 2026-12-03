#define VMA_IMPLEMENTATION
#pragma warning(push, 0)
#include <vk_mem_alloc.h>
#pragma warning(pop)

#include "render/vk_context.h"
#include "core/log.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include <vector>

namespace voxel {

VulkanContext::~VulkanContext() {
    shutdown();
}

VKAPI_ATTR VkBool32 VKAPI_CALL VulkanContext::debugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT      severity,
    VkDebugUtilsMessageTypeFlagsEXT             /*type*/,
    const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
    void*                                       userData) {
    auto* self = static_cast<VulkanContext*>(userData);
    const char* msg = (callbackData && callbackData->pMessage) ? callbackData->pMessage : "<null>";

    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        if (self) self->m_validationErrors.fetch_add(1, std::memory_order_relaxed);
        log::error("[Vulkan] %s", msg);
    } else if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        if (self) self->m_validationWarnings.fetch_add(1, std::memory_order_relaxed);
        log::warn("[Vulkan] %s", msg);
    } else {
        log::debug("[Vulkan] %s", msg);
    }
    return VK_FALSE;
}

bool VulkanContext::init(GLFWwindow* window, bool enableValidation) {
    m_validationEnabled = enableValidation;

    vkb::InstanceBuilder instanceBuilder;
    instanceBuilder
        .set_app_name("Voxblock Engine")
        .set_engine_name("VoxblockEngine")
        .require_api_version(1, 3, 0);

    if (enableValidation) {
        instanceBuilder
            .request_validation_layers(true)
            .set_debug_callback(debugCallback)
            .set_debug_callback_user_data_pointer(this)
            .set_debug_messenger_severity(
                VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT);
    }

    auto instRet = instanceBuilder.build();
    if (!instRet) {
        log::error("Failed to create Vulkan instance: %s", instRet.error().message().c_str());
        return false;
    }

    m_vkbInstance    = instRet.value();
    m_instance       = m_vkbInstance.instance;
    m_debugMessenger = m_vkbInstance.debug_messenger;

    if (glfwCreateWindowSurface(m_instance, window, nullptr, &m_surface) != VK_SUCCESS) {
        log::error("Failed to create GLFW Vulkan window surface");
        shutdown();
        return false;
    }

    VkPhysicalDeviceVulkan11Features features11{};
    features11.sType                = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    features11.shaderDrawParameters = VK_TRUE;

    VkPhysicalDeviceVulkan12Features features12{};
    features12.sType             = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    features12.drawIndirectCount = VK_TRUE;

    VkPhysicalDeviceVulkan13Features features13{};
    features13.sType                          = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    features13.dynamicRendering               = VK_TRUE;
    features13.synchronization2               = VK_TRUE;
    features13.shaderDemoteToHelperInvocation = VK_TRUE;

    VkPhysicalDeviceFeatures features10{};
    features10.samplerAnisotropy = VK_TRUE;
    features10.fillModeNonSolid  = VK_TRUE;
    features10.multiDrawIndirect = VK_TRUE;

    vkb::PhysicalDeviceSelector selector{ m_vkbInstance };
    auto physRet = selector
        .set_minimum_version(1, 3)
        .prefer_gpu_device_type(vkb::PreferredDeviceType::discrete)
        .set_required_features_11(features11)
        .set_required_features_12(features12)
        .set_required_features_13(features13)
        .set_required_features(features10)
        .set_surface(m_surface)
        .select();

    if (!physRet) {
        log::warn("Primary GPU selection failed (%s); retrying without fillModeNonSolid",
                  physRet.error().message().c_str());
        features10.fillModeNonSolid = VK_FALSE;
        physRet = selector
            .set_minimum_version(1, 3)
            .prefer_gpu_device_type(vkb::PreferredDeviceType::discrete)
            .set_required_features_11(features11)
            .set_required_features_12(features12)
            .set_required_features_13(features13)
            .set_required_features(features10)
            .set_surface(m_surface)
            .select();
        if (!physRet) {
            log::error("Failed to select Vulkan 1.3 physical device: %s",
                       physRet.error().message().c_str());
            shutdown();
            return false;
        }
        m_supportsWireframe = false;
    } else {
        m_supportsWireframe = true;
    }

    m_vkbPhysicalDevice    = physRet.value();
    m_physicalDevice       = m_vkbPhysicalDevice.physical_device;
    m_gpuName              = m_vkbPhysicalDevice.properties.deviceName;
    m_apiVersion           = m_vkbPhysicalDevice.properties.apiVersion;
    m_maxDrawIndirectCount = m_vkbPhysicalDevice.properties.limits.maxDrawIndirectCount;

    vkb::DeviceBuilder deviceBuilder{ m_vkbPhysicalDevice };
    auto devRet = deviceBuilder.build();
    if (!devRet) {
        log::error("Failed to create logical Vulkan device: %s", devRet.error().message().c_str());
        shutdown();
        return false;
    }

    m_vkbDevice = devRet.value();
    m_device    = m_vkbDevice.device;

    auto queueRet = m_vkbDevice.get_queue(vkb::QueueType::graphics);
    auto queueIdx = m_vkbDevice.get_queue_index(vkb::QueueType::graphics);
    if (!queueRet || !queueIdx) {
        log::error("Failed to retrieve graphics queue from logical device");
        shutdown();
        return false;
    }
    m_graphicsQueue       = queueRet.value();
    m_graphicsQueueFamily = queueIdx.value();

    VmaAllocatorCreateInfo allocatorInfo{};
    allocatorInfo.physicalDevice   = m_physicalDevice;
    allocatorInfo.device           = m_device;
    allocatorInfo.instance         = m_instance;
    allocatorInfo.vulkanApiVersion = VK_API_VERSION_1_3;

    if (vmaCreateAllocator(&allocatorInfo, &m_allocator) != VK_SUCCESS) {
        log::error("Failed to create VMA allocator");
        shutdown();
        return false;
    }

    log::info("Vulkan 1.3 initialized on GPU: %s (API %u.%u.%u, Validation=%s, maxDrawIndirectCount=%u)",
              m_gpuName.c_str(),
              VK_API_VERSION_MAJOR(m_apiVersion),
              VK_API_VERSION_MINOR(m_apiVersion),
              VK_API_VERSION_PATCH(m_apiVersion),
              m_validationEnabled ? "ON" : "OFF",
              m_maxDrawIndirectCount);
    return true;
}

void VulkanContext::shutdown() {
    if (m_device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(m_device);
    }
    if (m_allocator != VK_NULL_HANDLE) {
        vmaDestroyAllocator(m_allocator);
        m_allocator = VK_NULL_HANDLE;
    }
    if (m_device != VK_NULL_HANDLE) {
        vkb::destroy_device(m_vkbDevice);
        m_device = VK_NULL_HANDLE;
    }
    if (m_surface != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(m_instance, m_surface, nullptr);
        m_surface = VK_NULL_HANDLE;
    }
    if (m_instance != VK_NULL_HANDLE) {
        vkb::destroy_instance(m_vkbInstance);
        m_instance       = VK_NULL_HANDLE;
        m_debugMessenger = VK_NULL_HANDLE;
    }
}

void VulkanContext::waitIdle() const {
    if (m_device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(m_device);
    }
}

GpuMemoryStats VulkanContext::queryDeviceLocalMemory() const {
    GpuMemoryStats stats{};
    if (!m_allocator || !m_physicalDevice) {
        return stats;
    }

    VkPhysicalDeviceMemoryProperties memProps{};
    vkGetPhysicalDeviceMemoryProperties(m_physicalDevice, &memProps);

    VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
    vmaGetHeapBudgets(m_allocator, budgets);

    for (uint32_t i = 0; i < memProps.memoryHeapCount; ++i) {
        if ((memProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
            stats.usedBytes   += budgets[i].usage;
            stats.budgetBytes += budgets[i].budget;
        }
    }
    return stats;
}

} // namespace voxel
