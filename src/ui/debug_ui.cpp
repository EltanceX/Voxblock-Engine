#include "ui/debug_ui.h"
#include "app/camera.h"
#include "assets/block_registry.h"
#include "core/log.h"
#include "render/renderer.h"
#include "voxel/player_controller.h"
#include "voxel/terrain_gen.h"
#include "voxel/world.h"

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>

namespace voxel {

namespace {

const char* biomeName(BiomeType b) {
    switch (b) {
        case BiomeType::Ocean:  return "Ocean";
        case BiomeType::Beach:  return "Beach";
        case BiomeType::Plains: return "Plains";
        case BiomeType::Forest: return "Forest";
        case BiomeType::Desert: return "Desert";
        case BiomeType::Snowy:  return "Snowy";
    }
    return "Unknown";
}

bool containsCaseInsensitive(const std::string& haystack, const char* needle) {
    if (!needle || needle[0] == '\0') return true;
    std::string h = haystack;
    std::string n = needle;
    for (char& c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return h.find(n) != std::string::npos;
}

} // namespace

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

    // Load Windows CJK UI font if available so Chinese save names (e.g. "新的世界") render cleanly
    {
        std::error_code ec;
        const char* fontCandidates[] = {
            R"(C:\Windows\Fonts\msyh.ttc)",
            R"(C:\Windows\Fonts\simhei.ttf)"
        };
        for (const char* fontPath : fontCandidates) {
            if (std::filesystem::is_regular_file(fontPath, ec)) {
                io.Fonts->AddFontFromFileTTF(fontPath, 16.0f, nullptr, io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
                break;
            }
        }
    }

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

    if (renderer.iconAtlas().isValid()) {
        m_iconAtlasDescSet = ImGui_ImplVulkan_AddTexture(
            renderer.iconAtlas().sampler(),
            renderer.iconAtlas().imageView(),
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }

    m_initialized = true;
    log::info("Dear ImGui initialized (Vulkan 1.3 Dynamic Rendering, IconAtlas=%s)",
              m_iconAtlasDescSet != VK_NULL_HANDLE ? "READY" : "NONE");
    return true;
}

void DebugUi::shutdown() {
    if (m_initialized) {
        if (m_device != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(m_device);
        }
        if (m_iconAtlasDescSet != VK_NULL_HANDLE) {
            ImGui_ImplVulkan_RemoveTexture(m_iconAtlasDescSet);
            m_iconAtlasDescSet = VK_NULL_HANDLE;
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
    return m_initialized && ImGui::GetIO().WantCaptureMouse;
}

bool DebugUi::wantsKeyboard() const {
    return m_initialized && ImGui::GetIO().WantCaptureKeyboard;
}

bool DebugUi::wantsTextInput() const {
    return m_initialized && ImGui::GetIO().WantTextInput;
}

void DebugUi::releaseIconAtlasTexture() {
    if (!m_initialized) return;
    if (m_iconAtlasDescSet != VK_NULL_HANDLE) {
        ImGui_ImplVulkan_RemoveTexture(m_iconAtlasDescSet);
        m_iconAtlasDescSet = VK_NULL_HANDLE;
    }
}

void DebugUi::refreshIconAtlasTexture(const Renderer& renderer) {
    if (!m_initialized) return;
    releaseIconAtlasTexture();
    if (renderer.iconAtlas().isValid()) {
        m_iconAtlasDescSet = ImGui_ImplVulkan_AddTexture(
            renderer.iconAtlas().sampler(),
            renderer.iconAtlas().imageView(),
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
}

void DebugUi::setMcSavesRootInput(const std::string& utf8Path) {
    const size_t n = std::min(utf8Path.size(), sizeof(m_mcSavesDir) - 1);
    std::memcpy(m_mcSavesDir, utf8Path.data(), n);
    m_mcSavesDir[n] = '\0';
}

void DebugUi::setScSavesRootInput(const std::string& utf8Path) {
    const size_t n = std::min(utf8Path.size(), sizeof(m_scSavesDir) - 1);
    std::memcpy(m_scSavesDir, utf8Path.data(), n);
    m_scSavesDir[n] = '\0';
}

void DebugUi::setPacksRootInput(const std::string& utf8Path) {
    const size_t n = std::min(utf8Path.size(), sizeof(m_packsRootDir) - 1);
    std::memcpy(m_packsRootDir, utf8Path.data(), n);
    m_packsRootDir[n] = '\0';
}

void DebugUi::beginFrame() {
    if (!m_initialized) return;
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
}

DebugUiActions DebugUi::buildWidgets(Renderer&             renderer,
                                     Camera&               camera,
                                     PlayerController&     player,
                                     SkySettings&          sky,
                                     RenderSettings&       renderSettings,
                                     TerrainParams&        terrainParams,
                                     StreamingSettings&    streamingSettings,
                                     SaveSettings&         saveSettings,
                                     InteractionState&     interaction,
                                     const DebugUiContext& uiCtx) {
    DebugUiActions actions{};
    if (!m_initialized) return actions;

    const float frameMs = uiCtx.deltaSeconds * 1000.0f;
    m_frameTimesMs[m_historyOffset] = frameMs;
    m_historyOffset = (m_historyOffset + 1) % FRAME_HISTORY_SIZE;

    if (!m_visible) {
        return actions;
    }

    const auto& vkCtx     = renderer.context();
    const auto& swapchain = renderer.swapchain();
    const auto& stats     = renderer.stats();
    const auto  memStats  = vkCtx.queryDeviceLocalMemory();

    ImGui::SetNextWindowPos(ImVec2(14.0f, 14.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(415.0f, 690.0f), ImGuiCond_FirstUseEver);

    if (ImGui::Begin("Voxblock Engine Debug (v3 / MC + SC)  [F1 Toggle]")) {
        if (ImGui::CollapsingHeader("Performance", ImGuiTreeNodeFlags_DefaultOpen)) {
            const ImGuiIO& io = ImGui::GetIO();
            ImGui::Text("FPS: %.1f (%.2f ms) | Mode: %s | OIT: %s",
                        io.Framerate, frameMs,
                        stats.usingGpuIndirect ? "GPU Indirect" : "CPU Direct (A/B)",
                        stats.oitActive
                            ? (stats.oitFloat32Bounds ? "16-Bin (RG32F)" : "16-Bin (RG16F)")
                            : "OFF");
            ImGui::PlotLines("Frame ms",
                             m_frameTimesMs.data(),
                             static_cast<int>(FRAME_HISTORY_SIZE),
                             static_cast<int>(m_historyOffset),
                             nullptr, 0.0f, 33.3f, ImVec2(0.0f, 44.0f));
            ImGui::Text("Chunks: %u vis / %u culled / %u GPU (slots:%u)",
                        stats.visibleChunks, stats.culledChunks, stats.gpuChunks, stats.highWaterSlot);
            ImGui::Text("CPU Draw Calls: %u | Sub-Draws: %u opaque + %u water",
                        stats.drawCalls, stats.gpuOpaqueDraws, stats.gpuWaterDraws);
            ImGui::Text("Tris: %u opaque + %u water", stats.opaqueTriangles, stats.waterTriangles);

            const double poolUsedMB = static_cast<double>(stats.poolUsedBytes) / (1024.0 * 1024.0);
            const double poolCapMB  = static_cast<double>(stats.poolCapacityBytes) / (1024.0 * 1024.0);
            const double poolPct    = (poolCapMB > 0.0) ? (100.0 * poolUsedMB / poolCapMB) : 0.0;
            const double usedMB     = static_cast<double>(memStats.usedBytes) / (1024.0 * 1024.0);
            const double budgetMB   = static_cast<double>(memStats.budgetBytes) / (1024.0 * 1024.0);
            const double stagedKB   = static_cast<double>(stats.stagedBytesLast) / 1024.0;
            const bool   poolHigh   = (poolPct >= 92.0) || (uiCtx.world && uiCtx.world->stats().megaPoolFull);
            if (poolHigh) {
                ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.20f, 1.0f),
                                   "MegaPool: %.1f / %.0f MB (%.0f%% FULL - evicting farthest!)",
                                   poolUsedMB, poolCapMB, poolPct);
            } else {
                ImGui::Text("MegaPool: %.1f / %.0f MB (%.0f%%, %u slices) | Staged: %.0f KB",
                            poolUsedMB, poolCapMB, poolPct, stats.poolAllocations, stagedKB);
            }
            ImGui::Text("VRAM (VMA): %.1f / %.1f MB | Val: %s (E:%u W:%u)",
                        usedMB, budgetMB,
                        vkCtx.validationEnabled() ? "ON" : "OFF",
                        vkCtx.validationErrorCount(),
                        vkCtx.validationWarningCount());
        }

        if (ImGui::CollapsingHeader("World, Saves & Import/Export (MC + SC)", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (uiCtx.persistence && uiCtx.persistence->isOpen()) {
                const auto pStats = uiCtx.persistence->stats();
                const auto& meta  = uiCtx.persistence->metadata();
                ImGui::Text("Active World: %s  [%s]",
                            meta.worldName.c_str(),
                            uiCtx.persistence->activeFormatId().c_str());
                ImGui::TextWrapped("Dir: %s", pathToUtf8(uiCtx.persistence->worldDir()).c_str());
                ImGui::Text("Disk I/O: %llu loaded | %llu saved | Queue: %u | Last: %.0fs ago",
                            static_cast<unsigned long long>(pStats.totalChunksLoaded),
                            static_cast<unsigned long long>(pStats.totalChunksSaved),
                            pStats.queuedWrites,
                            pStats.secondsSinceSave);
                if (uiCtx.world) {
                    ImGui::Text("Unsaved Dirty Chunks: %u", uiCtx.world->stats().dirtyOnDiskCount);
                }

                if (ImGui::Button("Save World Now")) {
                    actions.saveWorldNow = true;
                }
                ImGui::SameLine();
                ImGui::Checkbox("Auto-Save", &saveSettings.autoSaveEnabled);
                if (saveSettings.autoSaveEnabled) {
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(70.0f);
                    ImGui::DragFloat("##AutoSaveSec", &saveSettings.autoSaveIntervalSec, 1.0f, 10.0f, 300.0f, "%.0fs");
                }
            } else {
                ImGui::TextDisabled("Persistence: OFF (--no-save or Demo Mode)");
            }

            ImGui::Separator();
            ImGui::SetNextItemWidth(180.0f);
            ImGui::InputText("New World", m_newWorldName, sizeof(m_newWorldName));
            ImGui::SameLine();
            if (ImGui::Button("Create & Open") && m_newWorldName[0] != '\0') {
                actions.createNewWorld = true;
                actions.newWorldName   = m_newWorldName;
            }

            if (uiCtx.savedWorlds) {
                if (ImGui::Button("Refresh Saves")) {
                    actions.refreshSavesList = true;
                }
                ImGui::SameLine();
                ImGui::Text("Found %zu world(s) in saves/", uiCtx.savedWorlds->size());

                if (!uiCtx.savedWorlds->empty()) {
                    if (ImGui::BeginChild("SavedWorldsList", ImVec2(0.0f, 92.0f), true)) {
                        for (size_t i = 0; i < uiCtx.savedWorlds->size(); ++i) {
                            const auto& entry = (*uiCtx.savedWorlds)[i];
                            const bool  isCur = uiCtx.persistence && uiCtx.persistence->isOpen() &&
                                                (uiCtx.persistence->worldDir() == entry.directory);
                            char label[200];
                            std::snprintf(label, sizeof(label), "%s  (seed=%d, %s)%s##save_%zu",
                                          entry.metadata.worldName.c_str(),
                                          entry.metadata.terrainParams.seed,
                                          entry.formatId.c_str(),
                                          isCur ? " [ACTIVE]" : "",
                                          i);
                            if (ImGui::Selectable(label, isCur) && !isCur) {
                                actions.openSavedWorld = true;
                                actions.openWorldDir   = entry.directory;
                            }
                        }
                    }
                    ImGui::EndChild();
                }
            }

            if (uiCtx.codecRegistry && ImGui::TreeNode("Registered World Codecs")) {
                const auto formats = uiCtx.codecRegistry->listFormats();
                for (const auto& f : formats) {
                    ImGui::Text("- %s (%s) [R:%d W:%d Patch:%d]",
                                f.displayName.c_str(),
                                f.formatId.c_str(),
                                f.capabilities.canRead ? 1 : 0,
                                f.capabilities.canWrite ? 1 : 0,
                                f.capabilities.supportsPatch ? 1 : 0);
                }
                ImGui::TextDisabled("Extensible via WorldCodecRegistry (v3: Luanti, MagicaVoxel .vox, Litematica)");
                ImGui::TreePop();
            }

            ImGui::Separator();
            if (ImGui::BeginTabBar("ExternalGamesImportExportTabs")) {
                if (ImGui::BeginTabItem("Minecraft 1.20.1")) {
                    if (ImGui::TreeNodeEx("MC Export (Standalone & Patch)", ImGuiTreeNodeFlags_DefaultOpen)) {
                        ImGui::SetNextItemWidth(210.0f);
                        ImGui::InputText("Export Folder##Mc", m_exportMcName, sizeof(m_exportMcName));
                        ImGui::TextDisabled("Output: %s\\%s", uiCtx.mcSavesRootUtf8.c_str(), m_exportMcName);

                        if (ImGui::Button("Export New MC Save (Standalone)") && m_exportMcName[0] != '\0') {
                            actions.exportMcStandalone = true;
                            actions.exportMcName       = m_exportMcName;
                        }

                        if (uiCtx.canPatchMcExport) {
                            char patchBtnLabel[96];
                            std::snprintf(patchBtnLabel, sizeof(patchBtnLabel),
                                          "Patch Export to MC 1.20.1 (%u edited chunks)", uiCtx.editedChunksCount);
                            if (ImGui::Button(patchBtnLabel) && m_exportMcName[0] != '\0') {
                                actions.exportMcPatch = true;
                                actions.exportMcName  = m_exportMcName;
                            }
                            ImGui::TextDisabled("Non-destructive: copies original MC save & diffs only edited blocks.");
                        } else {
                            ImGui::TextDisabled("Patch Export available when playing an imported MC world.");
                        }

                        if (uiCtx.hasMcExportReport && uiCtx.lastMcExportStats) {
                            const auto& st = *uiCtx.lastMcExportStats;
                            ImGui::TextColored(ImVec4(0.35f, 0.90f, 1.0f, 1.0f),
                                               "%s Export OK in %.0f ms: %u MC cols, %llu %s",
                                               uiCtx.lastMcExportWasPatch ? "Patch" : "Standalone",
                                               st.elapsedMs,
                                               st.chunksProcessed,
                                               static_cast<unsigned long long>(st.blocksMapped),
                                               uiCtx.lastMcExportWasPatch ? "voxel edits" : "blocks");
                            ImGui::TextWrapped("Saved to: %s", uiCtx.lastMcExportPathUtf8.c_str());
                        }
                        ImGui::TreePop();
                    }

                    ImGui::Separator();
                    if (ImGui::TreeNodeEx("MC Anvil Import (.mca)", ImGuiTreeNodeFlags_DefaultOpen)) {
                        ImGui::SetNextItemWidth(-95.0f);
                        ImGui::InputText("##McSavesDir", m_mcSavesDir, sizeof(m_mcSavesDir));
                        ImGui::SameLine();
                        if (ImGui::Button("Scan MC")) {
                            actions.scanMcSaves     = true;
                            actions.mcSavesRootUtf8 = m_mcSavesDir;
                        }

                        if (uiCtx.mcSaves && !uiCtx.mcSaves->empty()) {
                            ImGui::Text("Found %zu MC Anvil save(s):", uiCtx.mcSaves->size());
                            for (size_t i = 0; i < uiCtx.mcSaves->size(); ++i) {
                                const auto& mc = (*uiCtx.mcSaves)[i];
                                ImGui::PushID(static_cast<int>(i));
                                ImGui::Text("%s (DV:%d, %u .mca)",
                                            mc.levelName.c_str(), mc.dataVersion, mc.regionCount);
                                ImGui::SameLine();
                                if (ImGui::SmallButton("Import (.vxr)")) {
                                    actions.importMcSave    = true;
                                    actions.targetMcSaveDir = mc.directory;
                                }
                                ImGui::SameLine();
                                if (ImGui::SmallButton("Direct RO")) {
                                    actions.openMcSaveDirect = true;
                                    actions.targetMcSaveDir  = mc.directory;
                                }
                                ImGui::PopID();
                            }
                        } else {
                            ImGui::TextDisabled("No Minecraft saves found in configured directory.");
                        }

                        if (uiCtx.hasMcImportReport && uiCtx.lastMcImportStats) {
                            const auto& st = *uiCtx.lastMcImportStats;
                            const double totalNonAir = static_cast<double>(st.blocksMapped + st.blocksUnmapped);
                            const double hitPct = (totalNonAir > 0.0)
                                ? (100.0 * static_cast<double>(st.blocksMapped) / totalNonAir)
                                : 100.0;
                            ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.55f, 1.0f),
                                               "Imported '%s': %u chunks in %.0f ms (%.2f%% mapped)",
                                               uiCtx.lastMcImportWorldName.c_str(),
                                               st.chunksProcessed, st.elapsedMs, hitPct);
                            if (!st.topUnmappedNames.empty() && ImGui::TreeNode("Top Unmapped MC Blocks")) {
                                for (const auto& [bname, bcnt] : st.topUnmappedNames) {
                                    ImGui::Text("  %s: %llu", bname.c_str(), static_cast<unsigned long long>(bcnt));
                                }
                                ImGui::TreePop();
                            }
                        }
                        ImGui::TreePop();
                    }

                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Survivalcraft 2.4")) {
                    if (ImGui::TreeNodeEx("SC Export (Dir & .scworld)", ImGuiTreeNodeFlags_DefaultOpen)) {
                        ImGui::SetNextItemWidth(210.0f);
                        ImGui::InputText("Export Name##Sc", m_exportScName, sizeof(m_exportScName));
                        ImGui::Checkbox("Pack as .scworld (ZIP)", &m_exportScAsZip);
                        ImGui::SameLine();
                        ImGui::Checkbox("Creative Mode", &m_exportScCreative);
                        ImGui::Checkbox("Shift Y +64 (keep deepslate in Standalone)", &m_exportScShiftY64);
                        ImGui::TextDisabled("Output: %s\\%s%s",
                                            uiCtx.scSavesRootUtf8.c_str(),
                                            m_exportScName,
                                            m_exportScAsZip ? ".scworld" : "");

                        auto fillScOpts = [&]() {
                            ScExportOptions opts{};
                            opts.exportWorldName = m_exportScName;
                            opts.gameMode        = m_exportScCreative ? "Creative" : "Survival";
                            opts.yOffset         = m_exportScShiftY64 ? 64 : 0;
                            opts.packAsScWorld   = m_exportScAsZip;
                            return opts;
                        };

                        if (ImGui::Button("Export New SC Save (Standalone)") && m_exportScName[0] != '\0') {
                            actions.exportScStandalone = true;
                            actions.exportScOptions    = fillScOpts();
                        }

                        if (uiCtx.canPatchScExport) {
                            char patchBtnLabel[104];
                            std::snprintf(patchBtnLabel, sizeof(patchBtnLabel),
                                          "Patch Export to SC 2.4 (%u edited chunks)", uiCtx.editedChunksCount);
                            if (ImGui::Button(patchBtnLabel) && m_exportScName[0] != '\0') {
                                actions.exportScPatch   = true;
                                actions.exportScOptions = fillScOpts();
                            }
                            ImGui::TextDisabled("Non-destructive: keeps entities/wiring/shafts & diffs edited voxels.");
                        } else {
                            ImGui::TextDisabled("Patch Export available when playing an imported SC world.");
                        }

                        if (uiCtx.hasScExportReport && uiCtx.lastScExportStats) {
                            const auto& st = *uiCtx.lastScExportStats;
                            ImGui::TextColored(ImVec4(0.35f, 0.90f, 1.0f, 1.0f),
                                               "%s SC Export OK in %.0f ms: %u SC cols, %llu %s",
                                               uiCtx.lastScExportWasPatch ? "Patch" : "Standalone",
                                               st.elapsedMs,
                                               st.chunksProcessed,
                                               static_cast<unsigned long long>(st.blocksMapped),
                                               uiCtx.lastScExportWasPatch ? "voxel edits" : "blocks");
                            ImGui::TextWrapped("Saved to: %s", uiCtx.lastScExportPathUtf8.c_str());
                        }
                        ImGui::TreePop();
                    }

                    ImGui::Separator();
                    if (ImGui::TreeNodeEx("SC Import (Regions & .scworld)", ImGuiTreeNodeFlags_DefaultOpen)) {
                        ImGui::SetNextItemWidth(-95.0f);
                        ImGui::InputText("##ScSavesDir", m_scSavesDir, sizeof(m_scSavesDir));
                        ImGui::SameLine();
                        if (ImGui::Button("Scan SC")) {
                            actions.scanScSaves     = true;
                            actions.scSavesRootUtf8 = m_scSavesDir;
                        }

                        if (uiCtx.scSaves && !uiCtx.scSaves->empty()) {
                            ImGui::Text("Found %zu SC save(s):", uiCtx.scSaves->size());
                            for (size_t i = 0; i < uiCtx.scSaves->size(); ++i) {
                                const auto& sc = (*uiCtx.scSaves)[i];
                                ImGui::PushID(static_cast<int>(i));
                                ImGui::Text("%s%s (v%s, %u rgn)",
                                            sc.isScWorldZip ? "[ZIP] " : "",
                                            sc.worldName.c_str(),
                                            sc.version.c_str(),
                                            sc.regionCount);
                                ImGui::SameLine();
                                if (ImGui::SmallButton("Import (.vxr)")) {
                                    actions.importScSave     = true;
                                    actions.targetScSavePath = sc.path;
                                }
                                ImGui::SameLine();
                                if (ImGui::SmallButton("Direct RO")) {
                                    actions.openScSaveDirect = true;
                                    actions.targetScSavePath = sc.path;
                                }
                                ImGui::PopID();
                            }
                        } else {
                            ImGui::TextDisabled("No Survivalcraft saves (.scworld or Worlds/) found.");
                        }

                        if (uiCtx.hasScImportReport && uiCtx.lastScImportStats) {
                            const auto& st = *uiCtx.lastScImportStats;
                            const double totalNonAir = static_cast<double>(st.blocksMapped + st.blocksUnmapped);
                            const double hitPct = (totalNonAir > 0.0)
                                ? (100.0 * static_cast<double>(st.blocksMapped) / totalNonAir)
                                : 100.0;
                            ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.55f, 1.0f),
                                               "Imported '%s': %u chunks in %.0f ms (%.2f%% mapped)",
                                               uiCtx.lastScImportWorldName.c_str(),
                                               st.chunksProcessed, st.elapsedMs, hitPct);
                            if (!st.topUnmappedNames.empty() && ImGui::TreeNode("Top Unmapped SC Blocks")) {
                                for (const auto& [bname, bcnt] : st.topUnmappedNames) {
                                    ImGui::Text("  %s: %llu", bname.c_str(), static_cast<unsigned long long>(bcnt));
                                }
                                ImGui::TreePop();
                            }
                        }
                        ImGui::TreePop();
                    }

                    ImGui::EndTabItem();
                }

                ImGui::EndTabBar();
            }
        }

        if (ImGui::CollapsingHeader("Block Interaction & Palette (M5)", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (interaction.currentHit.hit && uiCtx.blockRegistry) {
                const BlockDef& hitDef = uiCtx.blockRegistry->get(interaction.currentHit.blockId);
                ImGui::Text("Target: %s (%s)", hitDef.name.c_str(), hitDef.namespacedId.c_str());
                ImGui::Text("Voxel: (%d, %d, %d) | Normal: (%d, %d, %d) | Dist: %.2f",
                            interaction.currentHit.blockPos.x,
                            interaction.currentHit.blockPos.y,
                            interaction.currentHit.blockPos.z,
                            interaction.currentHit.faceNormal.x,
                            interaction.currentHit.faceNormal.y,
                            interaction.currentHit.faceNormal.z,
                            interaction.currentHit.distance);
            } else {
                ImGui::TextDisabled("Target: <none in reach>");
            }

            if (uiCtx.world) {
                ImGui::Text("Modified (Dirty) Chunks: %u", uiCtx.world->stats().dirtyOnDiskCount);
            }

            {
                char undoBtn[96];
                char redoBtn[96];
                if (uiCtx.undoCount > 0 && !uiCtx.nextUndoLabel.empty()) {
                    std::snprintf(undoBtn, sizeof(undoBtn), "Undo (%u: %s)##UndoBtn", uiCtx.undoCount, uiCtx.nextUndoLabel.c_str());
                } else {
                    std::snprintf(undoBtn, sizeof(undoBtn), "Undo (%u)##UndoBtn", uiCtx.undoCount);
                }
                if (uiCtx.redoCount > 0 && !uiCtx.nextRedoLabel.empty()) {
                    std::snprintf(redoBtn, sizeof(redoBtn), "Redo (%u: %s)##RedoBtn", uiCtx.redoCount, uiCtx.nextRedoLabel.c_str());
                } else {
                    std::snprintf(redoBtn, sizeof(redoBtn), "Redo (%u)##RedoBtn", uiCtx.redoCount);
                }
                ImGui::BeginDisabled(uiCtx.undoCount == 0);
                if (ImGui::Button(undoBtn)) {
                    actions.undoEdit = true;
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(uiCtx.redoCount == 0);
                if (ImGui::Button(redoBtn)) {
                    actions.redoEdit = true;
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::TextDisabled("[Ctrl+Z/Y]");
            }

            ImGui::SliderFloat("Reach Distance", &interaction.reachDistance, 3.0f, 20.0f, "%.1f");
            ImGui::Checkbox("Show Crosshair & Hotbar", &interaction.showHud);
            ImGui::SameLine();
            ImGui::Checkbox("Target Fluids", &interaction.includeFluids);
            if (ImGui::Button("Open Creative Inventory [E]")) {
                actions.openCreativeInventory = true;
            }

            if (uiCtx.itemRegistry && ImGui::TreeNode("Quick Item Picker (click to assign to active slot)")) {
                ImGui::InputText("Filter", m_blockFilter, sizeof(m_blockFilter));
                if (ImGui::BeginChild("BlockPaletteScroll", ImVec2(0.0f, 165.0f), true)) {
                    const size_t totalItems = uiCtx.itemRegistry->count();
                    for (ItemId iid = 1; iid < totalItems; ++iid) {
                        const ItemDef& def = uiCtx.itemRegistry->get(iid);
                        if (!containsCaseInsensitive(def.name, m_blockFilter) &&
                            !containsCaseInsensitive(def.namespacedId, m_blockFilter)) {
                            continue;
                        }
                        const bool isCur = (interaction.activeItem() == iid);
                        char label[128];
                        std::snprintf(label, sizeof(label), "[%2u] %s  (%s)",
                                      static_cast<unsigned>(iid), def.name.c_str(), def.namespacedId.c_str());
                        if (ImGui::Selectable(label, isCur)) {
                            interaction.hotbar[static_cast<size_t>(interaction.activeSlot)] = iid;
                        }
                    }
                }
                ImGui::EndChild();
                ImGui::TreePop();
            }
        }

        if (ImGui::CollapsingHeader("Meshing & GPU Culling (M4/M6)", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::Checkbox("GPU Indirect Culling (M6)", &renderSettings.useGpuIndirect);
            ImGui::SameLine();
            ImGui::Checkbox("Frustum Culling", &renderSettings.enableFrustumCulling);

            ImGui::Checkbox("Greedy Meshing", &streamingSettings.useGreedyMeshing);
            ImGui::SameLine();
            ImGui::Checkbox("Freeze Frustum", &renderSettings.freezeFrustum);

            ImGui::Checkbox("Greedy Quad Borders", &renderSettings.showGreedyBorders);

            if (renderSettings.showGreedyBorders) {
                ImGui::Checkbox("Quad Area Heatmap", &renderSettings.showGreedyHeatmap);
                ImGui::ColorEdit3("Border Color", &renderSettings.greedyBorderColor.x);
                ImGui::SliderFloat("Border Width (px)", &renderSettings.greedyBorderWidthPx, 0.6f, 3.0f, "%.2f");
            }

            if (vkCtx.supportsWireframe()) {
                ImGui::Checkbox("Triangle Wireframe (VK_POLYGON_MODE_LINE)", &renderSettings.wireframe);
            }
        }

        if (ImGui::CollapsingHeader("Streaming Chunk System (M3)", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (uiCtx.world) {
                const auto& ws = uiCtx.world->stats();
                ImGui::Text("Workers: %u active / %u total | Queue: %u jobs",
                            ws.poolActiveWorkers, ws.workerCount, ws.poolQueuedJobs);
                ImGui::Text("Slots: %u | Ready GPU: %u | Empty: %u | Evicted: %u",
                            ws.totalSlots, ws.readyGpuChunks, ws.emptySkipped, ws.evictedTotal);
                ImGui::Text("Pipeline: Gen %u -> WaitNb %u -> Mesh %u -> Upload %u",
                            ws.generatingCount, ws.waitingNeighbors, ws.meshingCount, ws.pendingUpload);
                ImGui::Text("World Y: [%d, %d] (384 blocks)",
                            terrainParams.minChunkY * CHUNK_SIZE,
                            (terrainParams.maxChunkY + 1) * CHUNK_SIZE - 1);
            }

            ImGui::SliderInt("Render Distance", &streamingSettings.renderDistance, 3, 24);
            ImGui::SliderInt("Max Uploads / Frame", &streamingSettings.maxUploadsPerFrame, 1, 32);
            ImGui::SliderFloat("Upload Budget (ms)", &streamingSettings.uploadBudgetMs, 0.5f, 8.0f, "%.1f");
            ImGui::Checkbox("Freeze Streaming", &streamingSettings.freezeStreaming);

            if (ImGui::Button("Rebuild Meshes")) {
                actions.rebuildAllMeshes = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Regenerate World")) {
                actions.regenerateTerrain = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("M1 Demo")) {
                actions.loadDemoChunk = true;
            }
        }

        if (ImGui::CollapsingHeader("Camera, Mode & Play Physics (E2)")) {
            int modeIdx = (uiCtx.engineMode == EngineMode::Edit) ? 1 : 0;
            if (ImGui::RadioButton("Play Mode (Physics)", &modeIdx, 0)) {
                actions.requestModeChange = true;
                actions.targetMode        = EngineMode::Play;
            }
            ImGui::SameLine();
            if (ImGui::RadioButton("Edit Mode (Free Cam)", &modeIdx, 1)) {
                actions.requestModeChange = true;
                actions.targetMode        = EngineMode::Edit;
            }
            ImGui::SameLine();
            ImGui::TextDisabled("[F2]");

            const glm::vec3 pos = camera.position();
            const int cx = floorDiv(static_cast<int>(std::floor(pos.x)), CHUNK_SIZE);
            const int cy = floorDiv(static_cast<int>(std::floor(pos.y)), CHUNK_SIZE);
            const int cz = floorDiv(static_cast<int>(std::floor(pos.z)), CHUNK_SIZE);
            ImGui::Text("Eye: (%.1f, %.1f, %.1f) | Chunk: (%d, %d, %d)", pos.x, pos.y, pos.z, cx, cy, cz);

            if (uiCtx.engineMode == EngineMode::Play) {
                const glm::vec3 feet = player.feetPosition();
                const glm::vec3 vel  = player.velocity();
                ImGui::Text("Feet: (%.2f, %.2f, %.2f) | Vel: (%.1f, %.1f, %.1f)",
                            feet.x, feet.y, feet.z, vel.x, vel.y, vel.z);
                ImGui::Text("State: %s | Ground:%d | Water:%d | WaitChunk:%d",
                            player.isFlying() ? "FLYING" : "GRAVITY",
                            player.isOnGround() ? 1 : 0,
                            player.isInWater() ? 1 : 0,
                            player.isWaitingForChunk() ? 1 : 0);

                bool flying = player.isFlying();
                if (ImGui::Checkbox("Creative Flying (2x Space)", &flying)) {
                    player.setFlying(flying);
                }
                ImGui::SameLine();
                ImGui::Checkbox("Exit Flight on Land", &player.config().exitFlightOnLanding);
            }

            if (uiCtx.world && !uiCtx.world->isDemoMode()) {
                const ColumnSample col = uiCtx.world->generator().sampleColumn(
                    static_cast<int>(std::floor(pos.x)), static_cast<int>(std::floor(pos.z)));
                ImGui::Text("Biome: %s | Surface Y: %d (T=%.2f M=%.2f)",
                            biomeName(col.biome), col.surfaceY, col.temp, col.moisture);
            }

            ImGui::Text("Yaw: %.1f  Pitch: %.1f  CursorLock: %s",
                        camera.yawDeg(), camera.pitchDeg(),
                        camera.isCursorLocked() ? "ON [Tab]" : "OFF [RMB/Tab]");
            ImGui::SliderFloat("FOV", &camera.fovDeg(), 45.0f, 110.0f);
            ImGui::SliderFloat("Edit Fly Speed", &camera.moveSpeed(), 8.0f, 150.0f);

            ImGui::InputFloat3("Teleport XYZ", m_teleportPos, "%.0f");
            if (ImGui::Button("Teleport")) {
                actions.teleportRequested = true;
                actions.teleportPos       = { m_teleportPos[0], m_teleportPos[1], m_teleportPos[2] };
            }
            ImGui::SameLine();
            if (ImGui::Button("Reset Spawn View")) {
                actions.resetCameraSpawn = true;
            }
            ImGui::TextDisabled("Play: WASD + Space(Jump/2xFly) + Shift(Sneak/Down) + Ctrl(Sprint)");
            ImGui::TextDisabled("Edit: WASD + Space/Q,C(Up/Down) + Ctrl(Boost) + RMB Look");
        }

        if (ImGui::CollapsingHeader("Terrain Params")) {
            ImGui::InputInt("Seed", &terrainParams.seed);
            ImGui::SameLine();
            if (ImGui::Button("Random")) {
                static std::mt19937 rng{ std::random_device{}() };
                terrainParams.seed = static_cast<int>(rng() & 0x7FFFFFFFu);
                actions.regenerateTerrain = true;
            }
            ImGui::SliderInt("Sea Level", &terrainParams.seaLevel, 32, 96);
            ImGui::SliderFloat("Height Scale", &terrainParams.heightScale, 0.4f, 1.8f);
            ImGui::Checkbox("3D Caves", &terrainParams.enableCaves);
            ImGui::SameLine();
            ImGui::Checkbox("Trees", &terrainParams.enableTrees);
            ImGui::SameLine();
            ImGui::Checkbox("Flora", &terrainParams.enableFlora);
            if (terrainParams.enableTrees) {
                ImGui::SliderFloat("Tree Density", &terrainParams.treeDensity, 0.002f, 0.06f, "%.3f");
            }
            if (ImGui::Button("Apply & Regenerate")) {
                actions.regenerateTerrain = true;
            }
        }

        if (ImGui::CollapsingHeader("Render Debug")) {
            bool vsync = renderer.vsync();
            if (ImGui::Checkbox("VSync (FIFO)", &vsync)) {
                renderer.setVsync(vsync);
            }
            ImGui::Checkbox("Enable AO", &renderSettings.enableAO);
            ImGui::SameLine();
            ImGui::Checkbox("Render Water", &renderSettings.renderWater);
            ImGui::Checkbox("OIT Translucency (MC 26.3 16-Bin) [F3+X]", &renderSettings.enableOIT);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("4-pass Depth-Bounds + 16-Bin Transmittance OIT.\nEliminates stained glass / water flicker & overlap order glitches without CPU sorting.");
            }
            ImGui::SliderFloat("AO Strength", &renderSettings.aoStrength, 0.0f, 1.5f);
            ImGui::SliderFloat("Sun Azimuth", &renderSettings.sunAzimuthDeg, -180.0f, 180.0f);
            ImGui::SliderFloat("Sun Elevation", &renderSettings.sunElevationDeg, 5.0f, 88.0f);
            ImGui::SliderFloat("Ambient", &renderSettings.ambientStrength, 0.05f, 0.8f);
            ImGui::Checkbox("Enable Distance Fog", &renderSettings.enableFog);
            if (renderSettings.enableFog) {
                ImGui::SliderFloat("Fog Start", &renderSettings.fogStart, 32.0f, 512.0f);
                ImGui::SliderFloat("Fog End", &renderSettings.fogEnd, 64.0f, 768.0f);
            }
        }

        if (ImGui::CollapsingHeader("Sky Colors")) {
            ImGui::ColorEdit3("Zenith", &sky.zenithColor.x);
            ImGui::ColorEdit3("Horizon", &sky.horizonColor.x);
            ImGui::ColorEdit3("Ground", &sky.groundColor.x);
            ImGui::SliderFloat("Sharpness", &sky.horizonSharpness, 0.15f, 2.5f);
        }

        if (ImGui::CollapsingHeader("Resource Packs (Engine v1 / MC)", ImGuiTreeNodeFlags_DefaultOpen)) {
            const ResourcePackInfo* active = uiCtx.activeResourcePack;
            if (active && !active->name.empty()) {
                const bool isNative = (active->format == ResourcePackFormat::EngineNativeV1);
                ImGui::TextColored(isNative ? ImVec4(0.35f, 0.92f, 0.78f, 1.0f) : ImVec4(0.95f, 0.78f, 0.32f, 1.0f),
                                   "[%s]", ResourcePackManager::formatBadge(active->format));
                ImGui::SameLine();
                ImGui::Text("%s", active->name.c_str());
                if (!active->version.empty()) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("v%s", active->version.c_str());
                }
                if (!active->author.empty()) {
                    ImGui::TextDisabled("Author: %s", active->author.c_str());
                }
                if (!active->description.empty()) {
                    ImGui::TextWrapped("%s", active->description.c_str());
                }
            } else {
                ImGui::TextWrapped("Pack: %s",
                                   uiCtx.resourcePackPath.empty()
                                       ? "<None - Missing Texture Fallback>"
                                       : uiCtx.resourcePackPath.c_str());
            }

            ImGui::TextColored(uiCtx.resourcePackLoaded ? ImVec4(0.3f, 0.9f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.3f, 1.0f),
                               "%s | %ux%u | %u layers (%u mips) | filter=%s | tint=%s",
                               uiCtx.resourcePackLoaded ? "Loaded" : "Fallback",
                               renderer.textureArray().tileSize(),
                               renderer.textureArray().tileSize(),
                               renderer.textureArray().layerCount(),
                               renderer.textureArray().mipLevels(),
                               active ? ResourcePackManager::filterName(active->filter) : "nearest",
                               active ? ResourcePackManager::tintModeName(active->tintMode) : "mc_grayscale");

            if (ImGui::Button("Reload Current Pack [F3+T]")) {
                actions.reloadResourcePack = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Scan Packs")) {
                actions.scanResourcePacks = true;
                actions.packsRootUtf8     = m_packsRootDir;
            }

            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputText("##PacksRootDir", m_packsRootDir, sizeof(m_packsRootDir),
                                 ImGuiInputTextFlags_EnterReturnsTrue)) {
                actions.scanResourcePacks = true;
                actions.packsRootUtf8     = m_packsRootDir;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Resource packs scan directory (supports Engine Pack v1 folders / .zip / .vxpack and MC packs)");
            }

            if (uiCtx.availableResourcePacks) {
                ImGui::Text("Available Packs (%zu):", uiCtx.availableResourcePacks->size());
                if (ImGui::BeginChild("ResourcePacksList", ImVec2(0.0f, 130.0f), true)) {
                    if (uiCtx.availableResourcePacks->empty()) {
                        ImGui::TextDisabled("No packs found in '%s'.", m_packsRootDir);
                    } else {
                        for (size_t i = 0; i < uiCtx.availableResourcePacks->size(); ++i) {
                            const ResourcePackInfo& p = (*uiCtx.availableResourcePacks)[i];
                            const bool isActive = active && !active->path.empty() && (p.path == active->path);
                            const bool isNative = (p.format == ResourcePackFormat::EngineNativeV1);

                            ImGui::PushID(static_cast<int>(i));
                            ImGui::TextColored(isNative ? ImVec4(0.35f, 0.92f, 0.78f, 1.0f) : ImVec4(0.95f, 0.78f, 0.32f, 1.0f),
                                               "[%s]", ResourcePackManager::formatBadge(p.format));
                            ImGui::SameLine();
                            ImGui::Text("%s (%ux, %s)",
                                        p.name.c_str(),
                                        p.tileSize,
                                        p.isDirectory ? "DIR" : "ZIP");
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip("Path: %s\nFilter: %s | Tint: %s%s%s",
                                                  pathToUtf8(p.path).c_str(),
                                                  ResourcePackManager::filterName(p.filter),
                                                  ResourcePackManager::tintModeName(p.tintMode),
                                                  p.description.empty() ? "" : "\n",
                                                  p.description.c_str());
                            }
                            ImGui::SameLine();
                            ImGui::BeginDisabled(isActive);
                            if (ImGui::SmallButton(isActive ? "Active" : "Apply")) {
                                actions.switchResourcePack     = true;
                                actions.targetResourcePackPath = p.path;
                            }
                            ImGui::EndDisabled();
                            ImGui::PopID();
                        }
                    }
                }
                ImGui::EndChild();
            }

            if (ImGui::TreeNode("Export Engine Pack v1 Template (P3)")) {
                ImGui::TextDisabled("Export current 81 blocks + 16 items as editable PNGs into packs/");
                ImGui::InputText("Template Name##PackTplName", m_exportPackName, sizeof(m_exportPackName));
                static constexpr const char* kResLabels[] = { "16x16", "32x32", "64x64", "128x128" };
                static constexpr uint32_t    kResValues[] = { 16u, 32u, 64u, 128u };
                ImGui::Combo("Tile Size##PackTplRes", &m_exportPackResIdx, kResLabels, 4);
                static constexpr const char* kFilterLabels[] = { "nearest (Pixel Art)", "linear (Stylized Smooth)" };
                ImGui::Combo("Filter##PackTplFilter", &m_exportPackFilter, kFilterLabels, 2);

                if (ImGui::Button("Export Template Pack")) {
                    actions.exportTemplatePack = true;
                    actions.exportPackName     = m_exportPackName;
                    actions.exportPackTileSize = kResValues[std::clamp(m_exportPackResIdx, 0, 3)];
                    actions.exportPackFilter   = (m_exportPackFilter == 1)
                        ? TextureFilterMode::Linear
                        : TextureFilterMode::Nearest;
                }
                if (!uiCtx.lastPackExportStatus.empty()) {
                    ImGui::TextColored(uiCtx.lastPackExportOk ? ImVec4(0.35f, 0.92f, 0.45f, 1.0f)
                                                              : ImVec4(1.0f, 0.42f, 0.35f, 1.0f),
                                       "%s", uiCtx.lastPackExportStatus.c_str());
                }
                ImGui::TreePop();
            }

            if (uiCtx.textureLayerNames && ImGui::TreeNode("Loaded Texture Layers")) {
                for (size_t i = 0; i < uiCtx.textureLayerNames->size(); ++i) {
                    ImGui::Text("[%2zu] %s", i, (*uiCtx.textureLayerNames)[i].c_str());
                }
                ImGui::TreePop();
            }
            if (m_iconAtlasDescSet != VK_NULL_HANDLE && uiCtx.itemRegistry &&
                ImGui::TreeNode("Icon Atlas Preview (E0: 3D Blocks + 2D Items)")) {
                ImGui::Text("Baked icons: %u (%zu items registered)",
                            renderer.iconAtlas().bakedIconCount(),
                            uiCtx.itemRegistry->count() > 0 ? uiCtx.itemRegistry->count() - 1 : 0);
                const ImTextureID texId = reinterpret_cast<ImTextureID>(m_iconAtlasDescSet);
                const size_t total = uiCtx.itemRegistry->count();
                constexpr int cols = 8;
                int shown = 0;
                for (ItemId iid = 1; iid < total; ++iid) {
                    const ItemDef& def = uiCtx.itemRegistry->get(iid);
                    const IconUvRect uv = IconAtlas::uvRect(def.atlasSlot);
                    if (shown % cols != 0) ImGui::SameLine(0.0f, 4.0f);
                    ImGui::Image(texId, ImVec2(38.0f, 38.0f), ImVec2(uv.u0, uv.v0), ImVec2(uv.u1, uv.v1));
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("%s\n(%s)", def.name.c_str(), def.namespacedId.c_str());
                    }
                    ++shown;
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

    return actions;
}

void DebugUi::endFrameAndRender(VkCommandBuffer cmd) {
    if (!m_initialized) return;
    ImGui::Render();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
}

} // namespace voxel
