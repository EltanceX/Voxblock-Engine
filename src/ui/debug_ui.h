#pragma once

#include "assets/block_registry.h"
#include "assets/item_registry.h"
#include "assets/resource_pack_manager.h"
#include "io/mc_anvil_codec.h"
#include "io/sc_world_codec.h"
#include "io/world_persistence.h"
#include "voxel/raycast.h"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct GLFWwindow;

namespace voxel {

class Renderer;
class Camera;
class PlayerController;
class World;
class WorldCodecRegistry;
struct SkySettings;
struct RenderSettings;
struct TerrainParams;
struct StreamingSettings;

struct SaveSettings {
    bool  autoSaveEnabled     = true;
    float autoSaveIntervalSec = 30.0f;
};

struct InteractionState {
    static constexpr size_t HOTBAR_SIZE = 9;

    std::array<ItemId, HOTBAR_SIZE> hotbar{};
    int        activeSlot    = 0;
    float      reachDistance = 8.0f;
    bool       includeFluids = false;
    bool       showHud       = true;
    RaycastHit currentHit{};

    ItemId activeItem() const noexcept {
        const size_t idx = static_cast<size_t>((activeSlot % static_cast<int>(HOTBAR_SIZE) +
                                                static_cast<int>(HOTBAR_SIZE)) %
                                               static_cast<int>(HOTBAR_SIZE));
        return hotbar[idx];
    }

    BlockId activeBlock(const ItemRegistry& items) const noexcept {
        const ItemDef& def = items.get(activeItem());
        return (def.kind == ItemKind::Block) ? def.blockId : Block::Air;
    }

    void initDefaultHotbar(const ItemRegistry& items) {
        hotbar[0] = items.itemForBlock(Block::Cobblestone);
        hotbar[1] = items.itemForBlock(Block::OakPlanks);
        hotbar[2] = items.itemForBlock(Block::Glass);
        hotbar[3] = items.itemForBlock(Block::Glowstone);
        hotbar[4] = items.itemForBlock(Block::StoneBricks);
        hotbar[5] = items.itemForBlock(Block::Grass);
        hotbar[6] = items.itemForBlock(Block::Torch);
        hotbar[7] = items.findByNamespace("engine:diamond_pickaxe").value_or(items.itemForBlock(Block::Deepslate));
        hotbar[8] = items.findByNamespace("engine:brush").value_or(items.itemForBlock(Block::TNT));
    }
};

struct DebugUiContext {
    float                                     deltaSeconds       = 0.0f;
    std::string                               resourcePackPath;
    bool                                      resourcePackLoaded = false;
    const ResourcePackInfo*                   activeResourcePack     = nullptr;
    const std::vector<ResourcePackInfo>*      availableResourcePacks = nullptr;
    std::string                               packsRootUtf8;
    std::string                               lastPackExportStatus;
    bool                                      lastPackExportOk       = false;
    const std::vector<std::string>*           textureLayerNames   = nullptr;
    const BlockRegistry*                      blockRegistry       = nullptr;
    const ItemRegistry*                       itemRegistry        = nullptr;
    const World*                              world               = nullptr;
    const WorldPersistence*               persistence        = nullptr;
    const WorldCodecRegistry*             codecRegistry      = nullptr;
    const std::vector<SavedWorldEntry>*       savedWorlds         = nullptr;
    const std::vector<MinecraftSaveInfo>*     mcSaves             = nullptr;
    std::string                               mcSavesRootUtf8;
    bool                                      hasMcImportReport   = false;
    std::string                               lastMcImportWorldName;
    const ImportExportStats*                  lastMcImportStats   = nullptr;
    bool                                      hasMcExportReport   = false;
    bool                                      lastMcExportWasPatch = false;
    std::string                               lastMcExportPathUtf8;
    const ImportExportStats*                  lastMcExportStats   = nullptr;
    bool                                      canPatchMcExport    = false;

    const std::vector<SurvivalcraftSaveInfo>* scSaves             = nullptr;
    std::string                               scSavesRootUtf8;
    bool                                      hasScImportReport   = false;
    std::string                               lastScImportWorldName;
    const ImportExportStats*                  lastScImportStats   = nullptr;
    bool                                      hasScExportReport   = false;
    bool                                      lastScExportWasPatch = false;
    std::string                               lastScExportPathUtf8;
    const ImportExportStats*                  lastScExportStats   = nullptr;
    bool                                      canPatchScExport    = false;

    uint32_t                                  editedChunksCount   = 0;
    EngineMode                                engineMode          = EngineMode::Play;
    uint32_t                                  undoCount           = 0;
    uint32_t                                  redoCount           = 0;
    std::string                               nextUndoLabel;
    std::string                               nextRedoLabel;
};

struct DebugUiActions {
    bool                  regenerateTerrain     = false;
    bool                  rebuildAllMeshes      = false;
    bool                  loadDemoChunk         = false;
    bool                  resetCameraSpawn      = false;
    bool                  openCreativeInventory = false;
    bool                  requestModeChange     = false;
    EngineMode            targetMode            = EngineMode::Play;
    bool                  teleportRequested     = false;
    glm::vec3             teleportPos{};
    bool                  undoEdit              = false;
    bool                  redoEdit              = false;
    bool                  saveWorldNow          = false;
    bool                  refreshSavesList   = false;
    bool                  createNewWorld     = false;
    std::string           newWorldName;
    bool                  openSavedWorld     = false;
    std::filesystem::path openWorldDir;

    // Minecraft 1.20.1 actions
    bool                  scanMcSaves        = false;
    std::string           mcSavesRootUtf8;
    bool                  importMcSave       = false;
    bool                  openMcSaveDirect   = false;
    std::filesystem::path targetMcSaveDir;
    bool                  exportMcStandalone = false;
    bool                  exportMcPatch      = false;
    std::string           exportMcName;

    // Survivalcraft 2.4 actions
    bool                  scanScSaves        = false;
    std::string           scSavesRootUtf8;
    bool                  importScSave       = false;
    bool                  openScSaveDirect   = false;
    std::filesystem::path targetScSavePath;
    bool                  exportScStandalone = false;
    bool                  exportScPatch      = false;
    ScExportOptions       exportScOptions;

    // Resource Pack hot-swap, reload & template export actions (P2/P3)
    bool                  scanResourcePacks    = false;
    std::string           packsRootUtf8;
    bool                  switchResourcePack   = false;
    std::filesystem::path targetResourcePackPath;
    bool                  reloadResourcePack   = false;
    bool                  exportTemplatePack   = false;
    std::string           exportPackName;
    uint32_t              exportPackTileSize   = 32;
    TextureFilterMode     exportPackFilter     = TextureFilterMode::Nearest;
};

class DebugUi {
public:
    DebugUi() = default;
    ~DebugUi();

    DebugUi(const DebugUi&) = delete;
    DebugUi& operator=(const DebugUi&) = delete;

    bool init(GLFWwindow* window, const Renderer& renderer);
    void shutdown();

    // Must be called when GPU is idle and NOT inside an active ImGui frame:
    // releaseIconAtlasTexture() BEFORE destroying old IconAtlas VkImageView/VkSampler,
    // refreshIconAtlasTexture() AFTER uploading the new IconAtlas.
    void releaseIconAtlasTexture();
    void refreshIconAtlasTexture(const Renderer& renderer);

    void setMcSavesRootInput(const std::string& utf8Path);
    void setScSavesRootInput(const std::string& utf8Path);
    void setPacksRootInput(const std::string& utf8Path);

    void toggleVisible() { m_visible = !m_visible; }
    bool isVisible() const { return m_visible; }
    bool wantsMouse() const;
    bool wantsKeyboard() const;
    bool wantsTextInput() const;
    uint64_t iconAtlasTextureId() const noexcept {
        return reinterpret_cast<uint64_t>(m_iconAtlasDescSet);
    }

    void beginFrame();
    DebugUiActions buildWidgets(Renderer&             renderer,
                                Camera&               camera,
                                PlayerController&     player,
                                SkySettings&          sky,
                                RenderSettings&       renderSettings,
                                TerrainParams&        terrainParams,
                                StreamingSettings&    streamingSettings,
                                SaveSettings&         saveSettings,
                                InteractionState&     interaction,
                                const DebugUiContext& ctx);
    void endFrameAndRender(VkCommandBuffer cmd);

private:
    static constexpr size_t FRAME_HISTORY_SIZE = 120;

    VkDevice         m_device           = VK_NULL_HANDLE;
    VkDescriptorPool m_descriptorPool   = VK_NULL_HANDLE;
    VkDescriptorSet  m_iconAtlasDescSet = VK_NULL_HANDLE;
    bool             m_initialized      = false;
    bool             m_visible          = true;
    bool             m_showDemoWindow   = false;
    float            m_teleportPos[3]   = { 16.0f, 96.0f, 16.0f };
    char             m_blockFilter[64]{};
    char             m_newWorldName[64]  = "my_world";
    char             m_mcSavesDir[320]{};
    char             m_exportMcName[64]  = "VoxelEngine_Export";
    char             m_scSavesDir[320]{};
    char             m_exportScName[64]   = "VoxelEngine_SC";
    char             m_packsRootDir[320]  = "packs";
    char             m_exportPackName[64] = "my_stylized_pack";
    int              m_exportPackResIdx   = 1; // 0=16, 1=32, 2=64, 3=128
    int              m_exportPackFilter   = 1; // 0=nearest, 1=linear
    bool             m_exportScAsZip     = false;
    bool             m_exportScCreative  = true;
    bool             m_exportScShiftY64  = false;

    std::array<float, FRAME_HISTORY_SIZE> m_frameTimesMs{};
    size_t                                m_historyOffset = 0;
};

} // namespace voxel
