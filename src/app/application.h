#pragma once

#include "app/camera.h"
#include "app/window.h"
#include "assets/block_registry.h"
#include "assets/texture_pack.h"
#include "core/config.h"
#include "render/renderer.h"
#include "ui/debug_ui.h"
#include "voxel/terrain_gen.h"
#include "voxel/world.h"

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
    void rebuildTerrainWorld(bool resetCamera);
    void loadDemoWorld();
    void resetCameraToWorldSpawn();

    EngineConfig    m_config;
    Window          m_window;
    Camera          m_camera;
    Renderer        m_renderer;
    DebugUi         m_debugUi;
    SkySettings     m_sky;
    RenderSettings  m_renderSettings;
    BlockRegistry   m_blockRegistry;
    TexturePackData m_texturePack;
    TerrainParams   m_terrainParams;
    World           m_world;
#ifdef NDEBUG
    int             m_worldRadius = 3; // 7x7x6 = 294 chunks in Release
#else
    int             m_worldRadius = 2; // 5x5x6 = 150 chunks in Debug for fast startup
#endif
    bool            m_resourcePackLoaded = false;
    bool            m_initialized        = false;
};

} // namespace voxel
