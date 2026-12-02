#pragma once

#include "app/camera.h"
#include "app/window.h"
#include "assets/block_registry.h"
#include "assets/item_registry.h"
#include "assets/resource_pack_manager.h"
#include "assets/texture_pack.h"
#include "core/config.h"
#include "io/blueprint_codec.h"
#include "io/codec_registry.h"
#include "io/mc_anvil_codec.h"
#include "io/sc_world_codec.h"
#include "io/world_persistence.h"
#include "render/renderer.h"
#include "ui/debug_ui.h"
#include "ui/editor_ui.h"
#include "ui/hud_ui.h"
#include "voxel/edit_history.h"
#include "voxel/editor/editor_session.h"
#include "voxel/player_controller.h"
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
    void syncPlayerFromCamera(bool startFlying = false);
    void setEngineMode(EngineMode nextMode);
    void syncFogToRenderDistance();
    void processPendingBlockActions();
    void updateHeldItemViewmodel(float dt, float elapsedSeconds, HeldItemRenderParams& outParams);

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
    void          refreshSurvivalcraftSavesList();
    bool          importAndOpenSurvivalcraftSave(const std::filesystem::path& scPath);
    bool          openSurvivalcraftSaveReadOnly(const std::filesystem::path& scPath);
    bool          exportCurrentWorldToSc(const std::filesystem::path& dstScPath,
                                         const ScExportOptions&       options,
                                         bool                         patchMode);
    void          refreshResourcePacksList();
    bool          switchResourcePack(const std::filesystem::path& packPath, bool initialStartup = false);
    bool          reloadCurrentResourcePack();
    void          refreshBlueprintsList();
    glm::ivec3    suggestedPasteOrigin() const;

    EngineConfig                m_config;
    Window                      m_window;
    Camera                      m_camera;
    PlayerController            m_player;
    EngineMode                  m_mode = EngineMode::Play;
    Renderer                    m_renderer;
    DebugUi                     m_debugUi;
    HudUi                       m_hudUi;
    EditorUi                    m_editorUi;
    SkySettings                 m_sky;
    RenderSettings              m_renderSettings;
    BlockRegistry                 m_blockRegistry;
    ItemRegistry                  m_itemRegistry;
    TexturePackData               m_texturePack;
    std::filesystem::path         m_packsRootDir;
    std::filesystem::path         m_activePackPath;
    std::filesystem::path         m_defaultFallbackPackPath;
    ResourcePackInfo              m_activePackInfo{};
    std::vector<ResourcePackInfo> m_availablePacks;
    bool                          m_pendingReloadPack = false;
    bool                          m_pendingSwitchPack = false;
    std::filesystem::path         m_pendingSwitchPackPath;
    std::string                   m_lastPackExportStatus;
    bool                          m_lastPackExportOk  = false;
    TerrainParams               m_terrainParams;
    StreamingSettings           m_streamingSettings;
    SaveSettings                m_saveSettings;
    InteractionState            m_interaction;
    WorldCodecRegistry          m_codecRegistry;
    WorldPersistence            m_persistence;
    WorldMetadata               m_activeWorldMeta;
    std::filesystem::path        m_savesRootDir;
    std::vector<SavedWorldEntry> m_savedWorlds;
    std::filesystem::path          m_mcSavesRootDir;
    std::vector<MinecraftSaveInfo> m_mcSaves;
    bool                           m_hasMcImportReport = false;
    std::string                    m_lastMcImportWorldName;
    ImportExportStats              m_lastMcImportStats{};
    bool                           m_hasMcExportReport  = false;
    bool                           m_lastMcExportWasPatch = false;
    std::string                    m_lastMcExportPathUtf8;
    ImportExportStats              m_lastMcExportStats{};

    std::filesystem::path              m_scSavesRootDir;
    std::vector<SurvivalcraftSaveInfo> m_scSaves;
    bool                               m_hasScImportReport = false;
    std::string                        m_lastScImportWorldName;
    ImportExportStats                  m_lastScImportStats{};
    bool                               m_hasScExportReport    = false;
    bool                               m_lastScExportWasPatch = false;
    std::string                        m_lastScExportPathUtf8;
    ImportExportStats                  m_lastScExportStats{};
    World                        m_world;
    EditHistory                  m_editHistory;
    EditorSession                m_editorSession;
    DebugLineBatch               m_debugLines;
    bool                         m_editLmbWasDown = false;
    std::filesystem::path        m_blueprintsRootDir;
    std::vector<BlueprintInfo>   m_availableBlueprints;
    std::string                  m_lastBlueprintStatus;
    bool                         m_lastBlueprintOk        = true;
    uint64_t                     m_cachedGhostRev         = 0;
    const VoxelBuffer*           m_cachedGhostBuffer      = nullptr;
    uint64_t                     m_cachedGhostPackEpoch   = 0;

    float             m_autoSaveAccumSec       = 0.0f;
    bool              m_pendingBreakBlock      = false;
    bool              m_pendingPlaceBlock      = false;
    bool              m_pendingPickBlock       = false;
    bool              m_pendingUndo            = false;
    bool              m_pendingRedo            = false;
    bool              m_pendingDeleteSelection = false;
    bool              m_pendingCopySelection   = false;
    bool              m_pendingCutSelection    = false;
    bool              m_pendingBeginPaste      = false;
    bool              m_pendingConfirmPaste    = false;
    bool              m_pendingRotatePaste     = false;
    bool              m_pendingFlipPasteX      = false;
    bool              m_pendingRemoveSplineNode = false;
    bool              m_spacePressedThisFrame = false;
    int               m_lastRenderDistance    = -1;
    uint64_t          m_resourcePackEpoch     = 0;
    ItemId            m_cachedHeldItem        = Item::None;
    int               m_cachedHeldSlot        = -1;
    uint64_t          m_cachedHeldPackEpoch   = 0;
    HeldItemPoseKind  m_heldItemPose          = HeldItemPoseKind::None;
    float             m_heldSwingTimer        = 0.0f; // 0 = idle, (0..1] = active swing
    float             m_heldEquipProgress     = 1.0f; // 0..1 raise-in on hotbar switch
    float             m_heldBobPhase          = 0.0f;
    float             m_heldBobAmp            = 0.0f;
    bool              m_resourcePackLoaded = false;
    bool              m_initialized        = false;
};

} // namespace voxel
