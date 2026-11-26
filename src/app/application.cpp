#include "app/application.h"
#include "core/log.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>

namespace voxel {

Application::~Application() {
    shutdown();
}

void Application::resetCameraToWorldSpawn() {
    const glm::vec3 spawn = m_world.recommendedSpawnPosition();
    m_camera.setPosition(spawn);
    if (m_world.isDemoMode()) {
        m_camera.lookAt({ 16.0f, 13.0f, 16.0f });
    } else {
        m_camera.lookAt({ spawn.x + 48.0f, spawn.y - 16.0f, spawn.z + 48.0f });
    }
}

void Application::syncFogToRenderDistance() {
    if (m_world.isDemoMode()) {
        m_renderSettings.enableFog = false;
        return;
    }
    const float maxDist = static_cast<float>(std::max(3, m_streamingSettings.renderDistance)) * CHUNK_SIZE;
    m_renderSettings.fogStart = std::max(32.0f, maxDist * 0.58f);
    m_renderSettings.fogEnd   = std::max(64.0f, maxDist * 0.96f);
    m_lastRenderDistance      = m_streamingSettings.renderDistance;
}

bool Application::init(const EngineConfig& config) {
    m_config = config;

    if (!m_window.init(m_config.windowWidth, m_config.windowHeight, m_config.windowTitle)) {
        return false;
    }

    m_window.setKeyCallback([this](int key, int action, int /*mods*/) {
        if (action == GLFW_PRESS) {
            if (key == GLFW_KEY_F1) {
                m_debugUi.toggleVisible();
            } else if (key == GLFW_KEY_TAB) {
                m_camera.toggleCursorLock(m_window.handle());
            } else if (key == GLFW_KEY_ESCAPE) {
                if (m_camera.isCursorLocked()) {
                    m_camera.setCursorLocked(m_window.handle(), false);
                } else {
                    m_window.requestClose();
                }
            }
        }
    });

    if (!m_renderer.init(m_window, m_config.shaderDir, m_config.enableValidation, m_config.vsync)) {
        shutdown();
        return false;
    }

    m_resourcePackLoaded = loadQuadralTexturePack(m_config.resourcePackPath, m_blockRegistry, m_texturePack);
    if (!m_renderer.uploadTexturePack(m_texturePack)) {
        log::error("Failed to upload Texture2DArray to GPU");
        shutdown();
        return false;
    }

    // Initialize multithreaded streaming World
    m_world.init(&m_blockRegistry, m_terrainParams);
    m_world.setStreamingCallbacks(
        [this](const ChunkCoord& coord, const ChunkMeshData& mesh) -> bool {
            return m_renderer.uploadChunkMesh(coord, mesh);
        },
        [this](const ChunkCoord& coord) {
            m_renderer.removeChunkMesh(coord);
        },
        [this]() {
            m_renderer.clearChunkMeshes();
        });

    m_camera.moveSpeed() = 40.0f;
    resetCameraToWorldSpawn();
    syncFogToRenderDistance();

    if (!m_debugUi.init(m_window.handle(), m_renderer)) {
        shutdown();
        return false;
    }

    m_initialized = true;
    log::info("M4 initialization complete (Greedy Meshing + Frustum Culling + Streaming)");
    return true;
}

int Application::run() {
    using Clock = std::chrono::steady_clock;
    const auto startTime = Clock::now();
    auto       lastTime  = startTime;

    uint32_t renderedFrames = 0;

    while (!m_window.shouldClose()) {
        m_window.pollEvents();

        const auto  now     = Clock::now();
        const float dt      = std::chrono::duration<float>(now - lastTime).count();
        const float elapsed = std::chrono::duration<float>(now - startTime).count();
        lastTime            = now;

        // Wait on frame fence & prepare per-frame zero-stall staging ring buffer
        if (!m_renderer.beginFrame()) {
            break;
        }

        m_debugUi.beginFrame();
        m_camera.update(m_window.handle(), dt, m_debugUi.wantsMouse(), m_debugUi.wantsKeyboard());

        // In smoke-test mode, gently glide camera forward to exercise streaming + unloading
        if (m_config.smokeTestFrames > 0) {
            m_camera.setPosition(m_camera.position() + glm::vec3(1.5f, 0.0f, 1.0f));
        }

        // Advance multithreaded chunk streaming & budgeted GPU staging uploads
        m_world.update(m_camera.position(), m_streamingSettings);

        DebugUiContext uiCtx{};
        uiCtx.deltaSeconds       = dt;
        uiCtx.resourcePackPath   = m_config.resourcePackPath;
        uiCtx.resourcePackLoaded = m_resourcePackLoaded;
        uiCtx.textureLayerNames  = &m_texturePack.layerNames;
        uiCtx.blockRegistry      = &m_blockRegistry;
        uiCtx.world              = &m_world;

        const DebugUiActions actions = m_debugUi.buildWidgets(
            m_renderer, m_camera, m_sky, m_renderSettings,
            m_terrainParams, m_streamingSettings, uiCtx);

        if (m_streamingSettings.renderDistance != m_lastRenderDistance && !m_world.isDemoMode()) {
            syncFogToRenderDistance();
        }

        if (actions.regenerateTerrain) {
            m_world.resetTerrain(m_terrainParams);
            m_renderSettings.enableFog = true;
            syncFogToRenderDistance();
        } else if (actions.rebuildAllMeshes) {
            m_world.rebuildAllMeshes();
        } else if (actions.loadDemoChunk) {
            m_world.loadDemoChunk();
            m_renderSettings.enableFog = false;
            resetCameraToWorldSpawn();
        }
        if (actions.resetCameraSpawn) {
            resetCameraToWorldSpawn();
        }

        const VkExtent2D extent = m_renderer.swapchain().extent();
        const float aspect = (extent.height > 0)
            ? (static_cast<float>(extent.width) / static_cast<float>(extent.height))
            : (16.0f / 9.0f);
        const glm::mat4 viewProj = m_camera.viewProjectionMatrix(aspect);

        const bool ok = m_renderer.renderFrame(
            elapsed, viewProj, m_camera.position(), m_sky, m_renderSettings,
            [this](VkCommandBuffer cmd) {
                m_debugUi.endFrameAndRender(cmd);
            });
        if (!ok) {
            log::error("Render frame failed; exiting main loop");
            return 1;
        }

        renderedFrames++;
        if (m_config.smokeTestFrames > 0 && renderedFrames >= m_config.smokeTestFrames) {
            const auto& ws = m_world.stats();
            const auto& rs = m_renderer.stats();
            log::info("Smoke test reached %u frames (gpuChunks=%u, visible=%u, culled=%u, opaqueTris=%u, waterTris=%u, emptySkipped=%u); shutting down cleanly",
                      renderedFrames, rs.gpuChunks, rs.visibleChunks, rs.culledChunks,
                      rs.opaqueTriangles, rs.waterTriangles, ws.emptySkipped);
            break;
        }
    }

    m_renderer.context().waitIdle();

    const uint32_t valErrors   = m_renderer.context().validationErrorCount();
    const uint32_t valWarnings = m_renderer.context().validationWarningCount();
    log::info("Shutdown summary: frames=%u, validationErrors=%u, validationWarnings=%u",
              renderedFrames, valErrors, valWarnings);

    if (m_config.smokeTestFrames > 0 && valErrors > 0) {
        log::error("Smoke test failed due to %u Vulkan validation error(s)", valErrors);
        return 2;
    }
    return 0;
}

void Application::shutdown() {
    if (!m_initialized && !m_window.handle()) {
        return;
    }
    // Shut down worker threads before tearing down GPU resources
    m_world.shutdown();
    m_renderer.context().waitIdle();
    m_debugUi.shutdown();
    m_renderer.shutdown();
    m_window.shutdown();
    m_initialized = false;
}

} // namespace voxel
