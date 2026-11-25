#include "ui/debug_ui.h"
#include "app/camera.h"
#include "assets/block_registry.h"
#include "core/log.h"
#include "render/renderer.h"

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <cmath>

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

bool DebugUi::wantsMouse() const {
    return m_initialized && m_visible && ImGui::GetIO().WantCaptureMouse;
}

bool DebugUi::wantsKeyboard() const {
    return m_initialized && m_visible && ImGui::GetIO().WantCaptureKeyboard;
}

void DebugUi::beginFrame() {
    if (!m_initialized) return;
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
}

void DebugUi::buildWidgets(Renderer& renderer,
                           Camera& camera,
                           SkySettings& sky,
                           RenderSettings& renderSettings,
                           const DebugUiContext& uiCtx) {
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
    ImGui::SetNextWindowSize(ImVec2(380.0f, 560.0f), ImGuiCond_FirstUseEver);

    if (ImGui::Begin("Voxel Engine Debug (M1)  [F1 Toggle]")) {
        if (ImGui::CollapsingHeader("Performance", ImGuiTreeNodeFlags_DefaultOpen)) {
            const ImGuiIO& io = ImGui::GetIO();
            ImGui::Text("FPS: %.1f (%.2f ms)", io.Framerate, frameMs);
            ImGui::PlotLines("Frame ms",
                             m_frameTimesMs.data(),
                             static_cast<int>(FRAME_HISTORY_SIZE),
                             static_cast<int>(m_historyOffset),
                             nullptr, 0.0f, 33.3f, ImVec2(0.0f, 48.0f));
            ImGui::Text("Chunks: %u | Draw Calls: %u", stats.gpuChunks, stats.drawCalls);
            ImGui::Text("Tris: %u opaque + %u water", stats.opaqueTriangles, stats.waterTriangles);

            const double usedMB   = static_cast<double>(memStats.usedBytes) / (1024.0 * 1024.0);
            const double budgetMB = static_cast<double>(memStats.budgetBytes) / (1024.0 * 1024.0);
            ImGui::Text("VRAM (VMA): %.1f MB / %.1f MB", usedMB, budgetMB);
            ImGui::Text("Validation: %s (E:%u W:%u)",
                        vkCtx.validationEnabled() ? "ON" : "OFF",
                        vkCtx.validationErrorCount(),
                        vkCtx.validationWarningCount());
        }

        if (ImGui::CollapsingHeader("Camera & Controls", ImGuiTreeNodeFlags_DefaultOpen)) {
            const glm::vec3 pos = camera.position();
            const int cx = static_cast<int>(std::floor(pos.x / CHUNK_SIZE));
            const int cy = static_cast<int>(std::floor(pos.y / CHUNK_SIZE));
            const int cz = static_cast<int>(std::floor(pos.z / CHUNK_SIZE));
            ImGui::Text("Pos: (%.1f, %.1f, %.1f) | Chunk: (%d, %d, %d)", pos.x, pos.y, pos.z, cx, cy, cz);
            ImGui::Text("Yaw: %.1f  Pitch: %.1f  CursorLock: %s",
                        camera.yawDeg(), camera.pitchDeg(),
                        camera.isCursorLocked() ? "ON [Tab]" : "OFF [RMB/Tab]");
            ImGui::SliderFloat("FOV", &camera.fovDeg(), 45.0f, 110.0f);
            ImGui::SliderFloat("Fly Speed", &camera.moveSpeed(), 4.0f, 80.0f);
            if (ImGui::Button("Reset Demo View")) {
                camera.setPosition({ -10.0f, 26.0f, -10.0f });
                camera.lookAt({ 16.0f, 13.0f, 16.0f });
            }
            ImGui::TextDisabled("WASD: Move | Space/Shift: Up/Down | Ctrl: Boost");
        }

        if (ImGui::CollapsingHeader("Render Debug", ImGuiTreeNodeFlags_DefaultOpen)) {
            bool vsync = renderer.vsync();
            if (ImGui::Checkbox("VSync (FIFO)", &vsync)) {
                renderer.setVsync(vsync);
            }
            if (vkCtx.supportsWireframe()) {
                ImGui::SameLine();
                ImGui::Checkbox("Wireframe", &renderSettings.wireframe);
            }
            ImGui::Checkbox("Enable AO", &renderSettings.enableAO);
            ImGui::SameLine();
            ImGui::Checkbox("Render Water", &renderSettings.renderWater);
            ImGui::SliderFloat("AO Strength", &renderSettings.aoStrength, 0.0f, 1.5f);
            ImGui::SliderFloat("Sun Azimuth", &renderSettings.sunAzimuthDeg, -180.0f, 180.0f);
            ImGui::SliderFloat("Sun Elevation", &renderSettings.sunElevationDeg, 5.0f, 88.0f);
            ImGui::SliderFloat("Ambient", &renderSettings.ambientStrength, 0.05f, 0.8f);
            ImGui::Checkbox("Enable Distance Fog", &renderSettings.enableFog);
            if (renderSettings.enableFog) {
                ImGui::SliderFloat("Fog Start", &renderSettings.fogStart, 16.0f, 256.0f);
                ImGui::SliderFloat("Fog End", &renderSettings.fogEnd, 32.0f, 512.0f);
            }
        }

        if (ImGui::CollapsingHeader("Sky Colors")) {
            ImGui::ColorEdit3("Zenith", &sky.zenithColor.x);
            ImGui::ColorEdit3("Horizon", &sky.horizonColor.x);
            ImGui::ColorEdit3("Ground", &sky.groundColor.x);
            ImGui::SliderFloat("Sharpness", &sky.horizonSharpness, 0.15f, 2.5f);
        }

        if (ImGui::CollapsingHeader("Quadral Resource Pack")) {
            ImGui::TextWrapped("Pack: %s", uiCtx.resourcePackPath.c_str());
            ImGui::TextColored(uiCtx.resourcePackLoaded ? ImVec4(0.3f, 0.9f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.3f, 1.0f),
                               "Status: %s | Texture2DArray: %u layers (%u mips)",
                               uiCtx.resourcePackLoaded ? "Loaded" : "Fallback",
                               renderer.textureArray().layerCount(),
                               renderer.textureArray().mipLevels());
            if (uiCtx.textureLayerNames && ImGui::TreeNode("Loaded Texture Layers")) {
                for (size_t i = 0; i < uiCtx.textureLayerNames->size(); ++i) {
                    ImGui::Text("[%2zu] %s", i, (*uiCtx.textureLayerNames)[i].c_str());
                }
                ImGui::TreePop();
            }
        }

        if (ImGui::CollapsingHeader("Vulkan Device")) {
            ImGui::TextWrapped("GPU: %s", vkCtx.gpuName().c_str());
            ImGui::Text("API: Vulkan %u.%u.%u | Swapchain: %ux%u (%u imgs)",
                        VK_API_VERSION_MAJOR(vkCtx.apiVersion()),
                        VK_API_VERSION_MINOR(vkCtx.apiVersion()),
                        VK_API_VERSION_PATCH(vkCtx.apiVersion()),
                        swapchain.extent().width, swapchain.extent().height, swapchain.imageCount());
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
