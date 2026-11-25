#include "ui/debug_ui.h"
#include "render/renderer.h"
#include "core/log.h"

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <filesystem>

namespace voxel {

DebugUi::~DebugUi() {
    shutdown();
}

bool DebugUi::init(GLFWwindow* window, const Renderer& renderer) {
    const auto& ctx       = renderer.context();
    const auto& swapchain = renderer.swapchain();
    m_device              = ctx.device();

    const VkDescriptorPoolSize poolSizes[] = {
        { VK_DESCRIPTOR_TYPE_SAMPLER, 100 },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 100 },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 100 },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 100 },
        { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 100 },
        { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 100 },
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 100 },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 100 },
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 100 },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 100 },
        { VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 100 }
    };

    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    poolInfo.maxSets       = 256;
    poolInfo.poolSizeCount = static_cast<uint32_t>(std::size(poolSizes));
    poolInfo.pPoolSizes    = poolSizes;

    if (vkCreateDescriptorPool(m_device, &poolInfo, nullptr, &m_descriptorPool) != VK_SUCCESS) {
        log::error("Failed to create ImGui descriptor pool");
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
#ifdef ImGuiConfigFlags_DockingEnable
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
#endif
    ImGui::StyleColorsDark();

    if (!ImGui_ImplGlfw_InitForVulkan(window, true)) {
        log::error("ImGui_ImplGlfw_InitForVulkan failed");
        shutdown();
        return false;
    }

    VkFormat colorFormat = swapchain.colorFormat();
    VkPipelineRenderingCreateInfo pipelineRendering{};
    pipelineRendering.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    pipelineRendering.colorAttachmentCount    = 1;
    pipelineRendering.pColorAttachmentFormats = &colorFormat;
    pipelineRendering.depthAttachmentFormat   = swapchain.depthFormat();

    ImGui_ImplVulkan_InitInfo initInfo{};
    initInfo.ApiVersion          = VK_API_VERSION_1_3;
    initInfo.Instance            = ctx.instance();
    initInfo.PhysicalDevice      = ctx.physicalDevice();
    initInfo.Device              = ctx.device();
    initInfo.QueueFamily         = ctx.graphicsQueueFamily();
    initInfo.Queue               = ctx.graphicsQueue();
    initInfo.DescriptorPool      = m_descriptorPool;
    initInfo.MinImageCount       = std::max(2u, swapchain.imageCount());
    initInfo.ImageCount          = swapchain.imageCount();
    initInfo.UseDynamicRendering = true;

    // Compatible with both ImGui 1.91 (flat fields) and ImGui 1.92+ (PipelineInfoMain)
    auto configurePipelineInfo = [&](auto& info) {
        if constexpr (requires { info.PipelineInfoMain; }) {
            info.PipelineInfoMain.PipelineRenderingCreateInfo = pipelineRendering;
            info.PipelineInfoMain.MSAASamples                 = VK_SAMPLE_COUNT_1_BIT;
        } else {
            info.PipelineRenderingCreateInfo = pipelineRendering;
            info.MSAASamples                 = VK_SAMPLE_COUNT_1_BIT;
        }
    };
    configurePipelineInfo(initInfo);

    if (!ImGui_ImplVulkan_Init(&initInfo)) {
        log::error("ImGui_ImplVulkan_Init failed");
        ImGui_ImplGlfw_Shutdown();
        shutdown();
        return false;
    }

    m_initialized = true;
    log::info("Dear ImGui initialized (Vulkan 1.3 Dynamic Rendering)");
    return true;
}

void DebugUi::shutdown() {
    if (m_initialized) {
        if (m_device != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(m_device);
        }
        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
        m_initialized = false;
    }
    if (m_descriptorPool != VK_NULL_HANDLE && m_device != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(m_device, m_descriptorPool, nullptr);
        m_descriptorPool = VK_NULL_HANDLE;
    }
    m_device = VK_NULL_HANDLE;
}

void DebugUi::beginFrame() {
    if (!m_initialized) return;
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
}

void DebugUi::buildWidgets(Renderer& renderer, SkySettings& sky, const DebugUiContext& uiCtx) {
    if (!m_initialized) return;

    const float frameMs = uiCtx.deltaSeconds * 1000.0f;
    m_frameTimesMs[m_historyOffset] = frameMs;
    m_historyOffset = (m_historyOffset + 1) % FRAME_HISTORY_SIZE;

    if (!m_visible) {
        return;
    }

    const auto& vkCtx     = renderer.context();
    const auto& swapchain = renderer.swapchain();
    const auto& stats     = renderer.stats();
    const auto  memStats  = vkCtx.queryDeviceLocalMemory();

    ImGui::SetNextWindowPos(ImVec2(14.0f, 14.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(370.0f, 440.0f), ImGuiCond_FirstUseEver);

    if (ImGui::Begin("Voxel Engine Debug (M0)  [F1 Toggle]")) {
        if (ImGui::CollapsingHeader("Performance", ImGuiTreeNodeFlags_DefaultOpen)) {
            const ImGuiIO& io = ImGui::GetIO();
            ImGui::Text("FPS: %.1f (%.2f ms)", io.Framerate, frameMs);
            ImGui::PlotLines("Frame ms",
                             m_frameTimesMs.data(),
                             static_cast<int>(FRAME_HISTORY_SIZE),
                             static_cast<int>(m_historyOffset),
                             nullptr, 0.0f, 33.3f, ImVec2(0.0f, 52.0f));
            ImGui::Text("Frame #: %llu | Draw Calls: %u | Tris: %u",
                        static_cast<unsigned long long>(stats.frameIndex),
                        stats.drawCalls,
                        stats.triangles);

            const double usedMB   = static_cast<double>(memStats.usedBytes) / (1024.0 * 1024.0);
            const double budgetMB = static_cast<double>(memStats.budgetBytes) / (1024.0 * 1024.0);
            ImGui::Text("VRAM (VMA): %.1f MB / %.1f MB", usedMB, budgetMB);
        }

        if (ImGui::CollapsingHeader("Vulkan Device", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::TextWrapped("GPU: %s", vkCtx.gpuName().c_str());
            ImGui::Text("API: Vulkan %u.%u.%u (Target 1.3)",
                        VK_API_VERSION_MAJOR(vkCtx.apiVersion()),
                        VK_API_VERSION_MINOR(vkCtx.apiVersion()),
                        VK_API_VERSION_PATCH(vkCtx.apiVersion()));
            ImGui::Text("Swapchain: %ux%u (%u images)",
                        swapchain.extent().width, swapchain.extent().height, swapchain.imageCount());
            ImGui::Text("Validation: %s (Errors: %u, Warnings: %u)",
                        vkCtx.validationEnabled() ? "ON" : "OFF",
                        vkCtx.validationErrorCount(),
                        vkCtx.validationWarningCount());

            bool vsync = renderer.vsync();
            if (ImGui::Checkbox("VSync (FIFO)", &vsync)) {
                renderer.setVsync(vsync);
            }
        }

        if (ImGui::CollapsingHeader("Sky Shader Test (GLSL)", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::ColorEdit3("Zenith", &sky.zenithColor.x);
            ImGui::ColorEdit3("Horizon", &sky.horizonColor.x);
            ImGui::ColorEdit3("Ground", &sky.groundColor.x);
            ImGui::SliderFloat("Sharpness", &sky.horizonSharpness, 0.15f, 2.5f);
        }

        if (ImGui::CollapsingHeader("Assets (M1 Ready)")) {
            const bool packExists = std::filesystem::exists(uiCtx.resourcePackPath);
            ImGui::TextWrapped("Pack: %s", uiCtx.resourcePackPath.c_str());
            ImGui::TextColored(packExists ? ImVec4(0.3f, 0.9f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.3f, 1.0f),
                               "Status: %s", packExists ? "Found on disk" : "Not found");
        }

        ImGui::Separator();
        ImGui::Checkbox("Show ImGui Demo Window", &m_showDemoWindow);
    }
    ImGui::End();

    if (m_showDemoWindow) {
        ImGui::ShowDemoWindow(&m_showDemoWindow);
    }
}

void DebugUi::endFrameAndRender(VkCommandBuffer cmd) {
    if (!m_initialized) return;
    ImGui::Render();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
}

} // namespace voxel
