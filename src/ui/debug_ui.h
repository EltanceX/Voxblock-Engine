#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct GLFWwindow;

namespace voxel {

class Renderer;
class Camera;
class BlockRegistry;
class World;
struct SkySettings;
struct RenderSettings;
struct TerrainParams;
struct StreamingSettings;

struct DebugUiContext {
    float                           deltaSeconds       = 0.0f;
    std::string                     resourcePackPath;
    bool                            resourcePackLoaded = false;
    const std::vector<std::string>* textureLayerNames  = nullptr;
    const BlockRegistry*            blockRegistry      = nullptr;
    const World*                    world              = nullptr;
};

struct DebugUiActions {
    bool regenerateTerrain = false;
    bool rebuildAllMeshes  = false;
    bool loadDemoChunk     = false;
    bool resetCameraSpawn  = false;
};

class DebugUi {
public:
    DebugUi() = default;
    ~DebugUi();

    DebugUi(const DebugUi&) = delete;
    DebugUi& operator=(const DebugUi&) = delete;

    bool init(GLFWwindow* window, const Renderer& renderer);
    void shutdown();

    void toggleVisible() { m_visible = !m_visible; }
    bool isVisible() const { return m_visible; }
    bool wantsMouse() const;
    bool wantsKeyboard() const;

    void beginFrame();
    DebugUiActions buildWidgets(Renderer&             renderer,
                                Camera&               camera,
                                SkySettings&          sky,
                                RenderSettings&       renderSettings,
                                TerrainParams&        terrainParams,
                                StreamingSettings&    streamingSettings,
                                const DebugUiContext& ctx);
    void endFrameAndRender(VkCommandBuffer cmd);

private:
    static constexpr size_t FRAME_HISTORY_SIZE = 120;

    VkDevice         m_device         = VK_NULL_HANDLE;
    VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
    bool             m_initialized    = false;
    bool             m_visible        = true;
    bool             m_showDemoWindow = false;
    float            m_teleportPos[3] = { 16.0f, 96.0f, 16.0f };

    std::array<float, FRAME_HISTORY_SIZE> m_frameTimesMs{};
    size_t                                m_historyOffset = 0;
};

} // namespace voxel
