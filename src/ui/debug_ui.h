#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <string>

struct GLFWwindow;

namespace voxel {

class Renderer;
struct SkySettings;

struct DebugUiContext {
    float       deltaSeconds = 0.0f;
    std::string resourcePackPath;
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

    void beginFrame();
    void buildWidgets(Renderer& renderer, SkySettings& sky, const DebugUiContext& ctx);
    void endFrameAndRender(VkCommandBuffer cmd);

private:
    static constexpr size_t FRAME_HISTORY_SIZE = 120;

    VkDevice         m_device         = VK_NULL_HANDLE;
    VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
    bool             m_initialized    = false;
    bool             m_visible        = true;
    bool             m_showDemoWindow = false;

    std::array<float, FRAME_HISTORY_SIZE> m_frameTimesMs{};
    size_t                                m_historyOffset = 0;
};

} // namespace voxel
