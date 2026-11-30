#include "app/camera.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace voxel {

Frustum Frustum::fromViewProjVulkan(const glm::mat4& vp) noexcept {
    // GLM matrices are column-major: row(r) = (vp[0][r], vp[1][r], vp[2][r], vp[3][r])
    auto row = [&](int r) -> glm::vec4 {
        return { vp[0][r], vp[1][r], vp[2][r], vp[3][r] };
    };

    const glm::vec4 r0 = row(0);
    const glm::vec4 r1 = row(1);
    const glm::vec4 r2 = row(2);
    const glm::vec4 r3 = row(3);

    Frustum f{};
    f.planes[0] = r3 + r0; // Left   (x >= -w)
    f.planes[1] = r3 - r0; // Right  (x <=  w)
    f.planes[2] = r3 + r1; // Bottom (y >= -w)
    f.planes[3] = r3 - r1; // Top    (y <=  w)
    f.planes[4] = r2;      // Near   (z >=  0 in Vulkan [0, 1] NDC)
    f.planes[5] = r3 - r2; // Far    (z <=  w)

    for (auto& p : f.planes) {
        const float len = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
        if (len > 1e-6f) {
            p /= len;
        }
    }
    return f;
}

bool Frustum::intersectsAABB(const glm::vec3& minP, const glm::vec3& maxP) const noexcept {
    for (const glm::vec4& p : planes) {
        // Select p-vertex (corner farthest along plane normal)
        const float px = (p.x >= 0.0f) ? maxP.x : minP.x;
        const float py = (p.y >= 0.0f) ? maxP.y : minP.y;
        const float pz = (p.z >= 0.0f) ? maxP.z : minP.z;
        if (p.x * px + p.y * py + p.z * pz + p.w < 0.0f) {
            return false;
        }
    }
    return true;
}

void Camera::setYawPitch(float yawDeg, float pitchDeg) {
    m_yawDeg   = yawDeg;
    m_pitchDeg = std::clamp(pitchDeg, -89.0f, 89.0f);
}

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

void Camera::updateLookOnly(GLFWwindow* window, bool uiCapturesMouse) {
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
    } else {
        m_rmbDragging = false;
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
}

void Camera::update(GLFWwindow* window, float dt, bool uiCapturesMouse, bool uiCapturesKeyboard) {
    if (!window) return;

    updateLookOnly(window, uiCapturesMouse);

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
    if (glfwGetKey(window, GLFW_KEY_SPACE) == GLFW_PRESS) {
        delta.y += 1.0f;
    }
    // Reserve Shift in Edit mode for inverted sculpting (Shift+LMB); use Q or C to descend
    if (glfwGetKey(window, GLFW_KEY_Q) == GLFW_PRESS || glfwGetKey(window, GLFW_KEY_C) == GLFW_PRESS) {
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
