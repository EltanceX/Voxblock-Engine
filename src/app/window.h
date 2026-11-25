#pragma once

#include <cstdint>
#include <functional>
#include <string>

struct GLFWwindow;

namespace voxel {

class Window {
public:
    Window() = default;
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    bool init(uint32_t width, uint32_t height, const std::string& title);
    void shutdown();

    void pollEvents() const;
    void waitEvents() const;
    bool shouldClose() const;
    void requestClose() const;

    void getFramebufferSize(uint32_t& outWidth, uint32_t& outHeight) const;
    bool consumeResizedFlag();

    void setKeyCallback(std::function<void(int key, int action, int mods)> callback);

    GLFWwindow* handle() const { return m_window; }

private:
    static void framebufferResizeCallback(GLFWwindow* window, int width, int height);
    static void keyCallback(GLFWwindow* window, int key, int scancode, int action, int mods);

    GLFWwindow* m_window  = nullptr;
    bool        m_resized = false;
    std::function<void(int, int, int)> m_onKey;
};

} // namespace voxel
