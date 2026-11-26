#pragma once

#include "app/camera.h"
#include "app/window.h"
#include "assets/block_registry.h"
#include "assets/texture_pack.h"
#include "core/config.h"
#include "io/codec_registry.h"
#include "io/mc_anvil_codec.h"
#include "io/world_persistence.h"
#include "render/renderer.h"
#include "ui/debug_ui.h"
#include "voxel/terrain_gen.h"
#include "voxel/world.h"

#include <filesystem>
#include <string>
#include <vector>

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
    void resetCameraToWorldSpawn();
    void syncFogToRenderDistance();
    void processPendingBlockActions();

    WorldMetadata buildCurrentWorldMetadata() const;
    bool          openOrCreateWorld(const std::filesystem::path& worldDir,
                                    const std::string&           displayName,
                                    bool                         createIfMissing,
                                    const TerrainParams*         newWorldParams = nullptr);
    void          saveCurrentWorld(bool syncFlush);
    void          regenerateCurrentWorld();
    void          refreshSavedWorldsList();
    void          refreshMinecraftSavesList();
    bool          importAndOpenMinecraftSave(const std::filesystem::path& mcSaveDir);
    bool          openMinecraftSaveReadOnly(const std::filesystem::path& mcSaveDir);
    bool          exportCurrentWorldToMc(const std::filesystem::path& dstMcSaveDir,
                                         const std::string&           exportLevelName,
                                         bool                         patchMode);

    EngineConfig                m_config;
    Window                      m_window;
    Camera                      m_camera;
    Renderer                    m_renderer;
    DebugUi                     m_debugUi;
    SkySettings                 m_sky;
    RenderSettings              m_renderSettings;
    BlockRegistry               m_blockRegistry;
    TexturePackData             m_texturePack;
    TerrainParams               m_terrainParams;
    StreamingSettings           m_streamingSettings;
    SaveSettings                m_saveSettings;
    InteractionState            m_interaction;
    WorldCodecRegistry          m_codecRegistry;
    WorldPersistence            m_persistence;
    WorldMetadata               m_activeWorldMeta;
    std::filesystem::path        m_savesRootDir;
    std::vector<SavedWorldEntry> m_savedWorlds;
    std::filesystem::path        m_mcSavesRootDir;
    std::vector<MinecraftSaveInfo> m_mcSaves;
    bool                         m_hasImportReport = false;
    std::string                  m_lastImportWorldName;
    ImportExportStats            m_lastImportStats{};
    bool                         m_hasExportReport = false;
    bool                         m_lastExportWasPatch = false;
    std::string                  m_lastExportPathUtf8;
    ImportExportStats            m_lastExportStats{};
    World                        m_world;

    float             m_autoSaveAccumSec   = 0.0f;
    bool              m_pendingBreakBlock  = false;
    bool              m_pendingPlaceBlock  = false;
    bool              m_pendingPickBlock   = false;
    int               m_lastRenderDistance = -1;
    bool              m_resourcePackLoaded = false;
    bool              m_initialized        = false;
};

} // namespace voxel
