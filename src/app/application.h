#pragma once

#include "app/camera.h"
#include "app/window.h"
#include "assets/block_registry.h"
#include "assets/texture_pack.h"
#include "core/config.h"
#include "render/renderer.h"
#include "ui/debug_ui.h"
#include "voxel/chunk.h"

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
    EngineConfig    m_config;
    Window          m_window;
    Camera          m_camera;
    Renderer        m_renderer;
    DebugUi         m_debugUi;
    SkySettings     m_sky;
    RenderSettings  m_renderSettings;
    BlockRegistry   m_blockRegistry;
    TexturePackData m_texturePack;
    ChunkVoxelData  m_demoChunk;
    bool            m_resourcePackLoaded = false;
    bool            m_initialized        = false;
};

} // namespace voxel
