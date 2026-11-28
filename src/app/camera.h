#pragma once

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <array>

struct GLFWwindow;

namespace voxel {

struct Frustum {
    // Normalized planes (a, b, c, d) where a*x + b*y + c*z + d >= 0 is inside
    std::array<glm::vec4, 6> planes{};

    static Frustum fromViewProjVulkan(const glm::mat4& vp) noexcept;
    bool intersectsAABB(const glm::vec3& minP, const glm::vec3& maxP) const noexcept;
};

class Camera {
public:
    Camera() = default;

    void setPosition(const glm::vec3& pos) { m_position = pos; }
    void setYawPitch(float yawDeg, float pitchDeg);
    void lookAt(const glm::vec3& target);

    void update(GLFWwindow* window, float dt, bool uiCapturesMouse, bool uiCapturesKeyboard);
    void updateLookOnly(GLFWwindow* window, bool uiCapturesMouse);
    bool isRmbDragging() const noexcept { return m_rmbDragging; }
    void toggleCursorLock(GLFWwindow* window);
    void setCursorLocked(GLFWwindow* window, bool locked);
    bool isCursorLocked() const { return m_cursorLocked; }

    glm::vec3 position() const { return m_position; }
    glm::vec3 forward() const;
    glm::vec3 right() const;
    glm::vec3 up() const;

    glm::mat4 viewMatrix() const;
    glm::mat4 projectionMatrix(float aspect) const;
    glm::mat4 viewProjectionMatrix(float aspect) const;

    float& fovDeg() { return m_fovDeg; }
    float& moveSpeed() { return m_moveSpeed; }
    float& mouseSensitivity() { return m_sensitivity; }
    float  yawDeg() const { return m_yawDeg; }
    float  pitchDeg() const { return m_pitchDeg; }
    float  nearPlane() const { return m_nearPlane; }
    float  farPlane() const { return m_farPlane; }
    void   setFarPlane(float farPlane) { m_farPlane = (farPlane > 64.0f) ? farPlane : 64.0f; }

private:
    glm::vec3 m_position     = { -12.0f, 24.0f, -12.0f };
    float     m_yawDeg       = 45.0f;
    float     m_pitchDeg     = -24.0f;
    float     m_fovDeg       = 70.0f;
    float     m_nearPlane    = 0.1f;
    float     m_farPlane     = 1000.0f;
    float     m_moveSpeed    = 18.0f;
    float     m_sensitivity  = 0.12f;

    bool   m_cursorLocked    = false;
    bool   m_rmbDragging     = false;
    bool   m_hasLastCursor   = false;
    double m_lastCursorX     = 0.0;
    double m_lastCursorY     = 0.0;
};

} // namespace voxel
