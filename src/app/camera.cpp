#include "app/camera.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace voxel {

void Camera::lookAt(const glm::vec3& target) {
    const glm::vec3 dir = glm::normalize(target - m_position);
    m_pitchDeg = std::clamp(glm::degrees(std::asin(std::clamp(dir.y, -1.0f, 1.0f))), -89.0f, 89.0f);
    m_yawDeg   = glm::degrees(std::atan2(dir.z, dir.x));
}

glm::vec3 Camera::forward() const {
    const float yaw   = glm::radians(m_yawDeg);
    const float pitch = glm::radians(m_pitchDeg);
    glm::vec3 f;
    f.x = std::cos(yaw) * std::cos(pitch);
    f.y = std::sin(pitch);
    f.z = std::sin(yaw) * std::cos(pitch);
    return glm::normalize(f);
}

glm::vec3 Camera::right() const {
    return glm::normalize(glm::cross(forward(), glm::vec3(0.0f, 1.0f, 0.0f)));
}

glm::vec3 Camera::up() const {
    return glm::normalize(glm::cross(right(), forward()));
}

glm::mat4 Camera::viewMatrix() const {
    return glm::lookAt(m_position, m_position + forward(), glm::vec3(0.0f, 1.0f, 0.0f));
}

glm::mat4 Camera::projectionMatrix(float aspect) const {
    glm::mat4 proj = glm::perspective(glm::radians(m_fovDeg), std::max(0.01f, aspect), m_nearPlane, m_farPlane);
    // Vulkan clip-space Y points downward; flip Y so world +Y is up and CCW stays CCW
    proj[1][1] *= -1.0f;
    return proj;
}

glm::mat4 Camera::viewProjectionMatrix(float aspect) const {
    return projectionMatrix(aspect) * viewMatrix();
}

void Camera::toggleCursorLock(GLFWwindow* window) {
    setCursorLocked(window, !m_cursorLocked);
}

void Camera::setCursorLocked(GLFWwindow* window, bool locked) {
    if (!window) return;
    m_cursorLocked  = locked;
    m_hasLastCursor = false;
    glfwSetInputMode(window, GLFW_CURSOR, locked ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
}

void Camera::update(GLFWwindow* window, float dt, bool uiCapturesMouse, bool uiCapturesKeyboard) {
    if (!window) return;

    const bool rmbDown = (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS);
    if (!m_cursorLocked) {
        if (rmbDown && !uiCapturesMouse) {
            if (!m_rmbDragging) {
                m_rmbDragging   = true;
                m_hasLastCursor = false;
            }
        } else {
            m_rmbDragging   = false;
            m_hasLastCursor = false;
        }
    }

    const bool lookActive = m_cursorLocked || m_rmbDragging;
    if (lookActive) {
        double cx = 0.0;
        double cy = 0.0;
        glfwGetCursorPos(window, &cx, &cy);
        if (!m_hasLastCursor) {
            m_lastCursorX   = cx;
            m_lastCursorY   = cy;
            m_hasLastCursor = true;
        } else {
            const float dx = static_cast<float>(cx - m_lastCursorX);
            const float dy = static_cast<float>(cy - m_lastCursorY);
            m_lastCursorX = cx;
            m_lastCursorY = cy;

            m_yawDeg   += dx * m_sensitivity;
            m_pitchDeg -= dy * m_sensitivity;
            m_pitchDeg  = std::clamp(m_pitchDeg, -89.0f, 89.0f);
        }
    }

    const bool moveAllowed = m_cursorLocked || m_rmbDragging || !uiCapturesKeyboard;
    if (!moveAllowed) {
        return;
    }

    glm::vec3 fwd = forward();
    glm::vec3 rgt = right();
    glm::vec3 delta(0.0f);

    if (glfwGetKey(window, GLFW_KEY_W) == GLFW_PRESS) delta += fwd;
    if (glfwGetKey(window, GLFW_KEY_S) == GLFW_PRESS) delta -= fwd;
    if (glfwGetKey(window, GLFW_KEY_D) == GLFW_PRESS) delta += rgt;
    if (glfwGetKey(window, GLFW_KEY_A) == GLFW_PRESS) delta -= rgt;
    if (glfwGetKey(window, GLFW_KEY_SPACE) == GLFW_PRESS || glfwGetKey(window, GLFW_KEY_E) == GLFW_PRESS) {
        delta.y += 1.0f;
    }
    if (glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS || glfwGetKey(window, GLFW_KEY_Q) == GLFW_PRESS) {
        delta.y -= 1.0f;
    }

    if (glm::dot(delta, delta) > 1e-6f) {
        float speed = m_moveSpeed;
        if (glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS) {
            speed *= 2.5f;
        }
        m_position += glm::normalize(delta) * speed * dt;
    }
}

} // namespace voxel
