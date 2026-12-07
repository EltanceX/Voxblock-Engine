#include "app/window.h"
#include "core/log.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <windows.h>
#endif

namespace voxel {

Window::~Window() {
    shutdown();
}

bool Window::init(uint32_t width, uint32_t height, const std::string& title) {
    if (!glfwInit()) {
        log::error("Failed to initialize GLFW");
        return false;
    }

    if (!glfwVulkanSupported()) {
        log::error("GLFW reports Vulkan is not supported on this machine");
        glfwTerminate();
        return false;
    }

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);

    m_window = glfwCreateWindow(static_cast<int>(width), static_cast<int>(height),
                                title.c_str(), nullptr, nullptr);
    if (!m_window) {
        log::error("Failed to create GLFW window (%ux%u)", width, height);
        glfwTerminate();
        return false;
    }

    glfwSetWindowUserPointer(m_window, this);
    glfwSetFramebufferSizeCallback(m_window, framebufferResizeCallback);
    glfwSetKeyCallback(m_window, keyCallback);
    glfwSetMouseButtonCallback(m_window, mouseButtonCallback);
    glfwSetScrollCallback(m_window, scrollCallback);

#ifdef _WIN32
    if (HWND hwnd = glfwGetWin32Window(m_window)) {
        HINSTANCE hInst = GetModuleHandleW(nullptr);
        constexpr WORD kAppIconResourceId = 101;
        if (auto hBig = static_cast<HICON>(LoadImageW(
                hInst, MAKEINTRESOURCEW(kAppIconResourceId), IMAGE_ICON,
                GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED))) {
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(hBig));
        }
        if (auto hSmall = static_cast<HICON>(LoadImageW(
                hInst, MAKEINTRESOURCEW(kAppIconResourceId), IMAGE_ICON,
                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED))) {
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hSmall));
        }
    }
#endif

    log::info("GLFW window created (%ux%u)", width, height);
    return true;
}

void Window::shutdown() {
    if (m_window) {
        glfwDestroyWindow(m_window);
        m_window = nullptr;
        glfwTerminate();
    }
}

void Window::pollEvents() const {
    glfwPollEvents();
}

void Window::waitEvents() const {
    glfwWaitEvents();
}

bool Window::shouldClose() const {
    return m_window == nullptr || glfwWindowShouldClose(m_window) != 0;
}

void Window::requestClose() const {
    if (m_window) {
        glfwSetWindowShouldClose(m_window, GLFW_TRUE);
    }
}

void Window::getFramebufferSize(uint32_t& outWidth, uint32_t& outHeight) const {
    int w = 0;
    int h = 0;
    if (m_window) {
        glfwGetFramebufferSize(m_window, &w, &h);
    }
    outWidth  = static_cast<uint32_t>(w > 0 ? w : 0);
    outHeight = static_cast<uint32_t>(h > 0 ? h : 0);
}

bool Window::consumeResizedFlag() {
    const bool wasResized = m_resized;
    m_resized = false;
    return wasResized;
}

void Window::setKeyCallback(std::function<void(int, int, int)> callback) {
    m_onKey = std::move(callback);
}

void Window::setMouseButtonCallback(std::function<void(int, int, int)> callback) {
    m_onMouseButton = std::move(callback);
}

void Window::setScrollCallback(std::function<void(double, double)> callback) {
    m_onScroll = std::move(callback);
}

void Window::framebufferResizeCallback(GLFWwindow* window, int /*width*/, int /*height*/) {
    if (auto* self = static_cast<Window*>(glfwGetWindowUserPointer(window))) {
        self->m_resized = true;
    }
}

void Window::keyCallback(GLFWwindow* window, int key, int /*scancode*/, int action, int mods) {
    if (auto* self = static_cast<Window*>(glfwGetWindowUserPointer(window))) {
        if (self->m_onKey) {
            self->m_onKey(key, action, mods);
        }
    }
}

void Window::mouseButtonCallback(GLFWwindow* window, int button, int action, int mods) {
    if (auto* self = static_cast<Window*>(glfwGetWindowUserPointer(window))) {
        if (self->m_onMouseButton) {
            self->m_onMouseButton(button, action, mods);
        }
    }
}

void Window::scrollCallback(GLFWwindow* window, double xoffset, double yoffset) {
    if (auto* self = static_cast<Window*>(glfwGetWindowUserPointer(window))) {
        if (self->m_onScroll) {
            self->m_onScroll(xoffset, yoffset);
        }
    }
}

} // namespace voxel
