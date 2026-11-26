#include "app/application.h"
#include "core/log.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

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
        m_camera.lookAt({ spawn.x + 36.0f, spawn.y - 14.0f, spawn.z + 36.0f });
    }
}

void Application::rebuildTerrainWorld(bool resetCamera) {
    m_renderer.clearChunkMeshes();
    m_world.buildStaticTerrain(
        m_worldRadius, m_terrainParams, m_blockRegistry,
        [this](const ChunkCoord& coord, const ChunkMeshData& mesh) {
            m_renderer.uploadChunkMesh(coord, mesh);
        });

    // Scale fog gracefully to match current static world extent
    const float worldHalfExtent = static_cast<float>(m_worldRadius) * CHUNK_SIZE + CHUNK_SIZE * 0.5f;
    m_renderSettings.enableFog = true;
    m_renderSettings.fogStart  = worldHalfExtent * 0.65f;
    m_renderSettings.fogEnd    = worldHalfExtent * 1.45f;

    if (resetCamera) {
        resetCameraToWorldSpawn();
    }
}

void Application::loadDemoWorld() {
    m_renderer.clearChunkMeshes();
    m_world.buildDemoChunk(
        m_blockRegistry,
        [this](const ChunkCoord& coord, const ChunkMeshData& mesh) {
            m_renderer.uploadChunkMesh(coord, mesh);
        });
    m_renderSettings.enableFog = false;
    resetCameraToWorldSpawn();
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

    // Load Quadral texture pack and upload Texture2DArray to GPU
    m_resourcePackLoaded = loadQuadralTexturePack(m_config.resourcePackPath, m_blockRegistry, m_texturePack);
    if (!m_renderer.uploadTexturePack(m_texturePack)) {
        log::error("Failed to upload Texture2DArray to GPU");
        shutdown();
        return false;
    }

    // Generate M2 multi-chunk procedural terrain world with seamless 26-neighbor stitching
    m_camera.moveSpeed() = 32.0f;
    rebuildTerrainWorld(true);

    if (!m_debugUi.init(m_window.handle(), m_renderer)) {
        shutdown();
        return false;
    }

    m_initialized = true;
    log::info("M2 initialization complete (RMB/Tab: Look, WASD+Space/Shift: Fly, Ctrl: Boost, F1: Debug UI)");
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

        m_debugUi.beginFrame();
        m_camera.update(m_window.handle(), dt, m_debugUi.wantsMouse(), m_debugUi.wantsKeyboard());

        DebugUiContext uiCtx{};
        uiCtx.deltaSeconds       = dt;
        uiCtx.resourcePackPath   = m_config.resourcePackPath;
        uiCtx.resourcePackLoaded = m_resourcePackLoaded;
        uiCtx.textureLayerNames  = &m_texturePack.layerNames;
        uiCtx.blockRegistry      = &m_blockRegistry;
        uiCtx.world              = &m_world;

        const DebugUiActions actions = m_debugUi.buildWidgets(
            m_renderer, m_camera, m_sky, m_renderSettings,
            m_terrainParams, m_worldRadius, uiCtx);

        if (actions.regenerateTerrain) {
            rebuildTerrainWorld(false);
        } else if (actions.loadDemoChunk) {
            loadDemoWorld();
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
            log::info("Smoke test reached %u frames; shutting down cleanly", renderedFrames);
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
    m_renderer.context().waitIdle();
    m_debugUi.shutdown();
    m_renderer.shutdown();
    m_window.shutdown();
    m_initialized = false;
}

} // namespace voxel
