#include "app/application.h"
#include "core/log.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include <chrono>

namespace voxel {

Application::~Application() {
    shutdown();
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
            } else if (key == GLFW_KEY_ESCAPE) {
                m_window.requestClose();
            }
        }
    });

    if (!m_renderer.init(m_window, m_config.shaderDir, m_config.enableValidation, m_config.vsync)) {
        shutdown();
        return false;
    }

    if (!m_debugUi.init(m_window.handle(), m_renderer)) {
        shutdown();
        return false;
    }

    m_initialized = true;
    log::info("M0 initialization complete (Press F1 to toggle Debug UI, ESC to exit)");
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
        DebugUiContext uiCtx{};
        uiCtx.deltaSeconds     = dt;
        uiCtx.resourcePackPath = m_config.resourcePackPath;
        m_debugUi.buildWidgets(m_renderer, m_sky, uiCtx);

        const bool ok = m_renderer.renderFrame(elapsed, m_sky, [this](VkCommandBuffer cmd) {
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
