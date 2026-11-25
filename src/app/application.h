#pragma once

#include "app/window.h"
#include "core/config.h"
#include "render/renderer.h"
#include "ui/debug_ui.h"

namespace voxel {

class Application {
public:
    Application() = default;
    ~Application();

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    bool init(const EngineConfig& config);
    int  run();
    void shutdown();

private:
    EngineConfig m_config;
    Window       m_window;
    Renderer     m_renderer;
    DebugUi      m_debugUi;
    SkySettings  m_sky;
    bool         m_initialized = false;
};

} // namespace voxel
