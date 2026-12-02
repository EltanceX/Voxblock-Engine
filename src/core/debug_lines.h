#pragma once

#include <glm/gtc/constants.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <cmath>
#include <cstdint>
#include <vector>

namespace voxel {

// Per-vertex payload for the Renderer's dynamic 3D LINE_LIST overlay (strictly Vulkan-agnostic).
struct DebugLineVertex {
    glm::vec3 pos{ 0.0f };
    glm::vec4 color{ 1.0f };
};
static_assert(sizeof(DebugLineVertex) == 28);

class DebugLineBatch {
public:
    class OverlayScope {
    public:
        explicit OverlayScope(DebugLineBatch& batch) noexcept : m_batch(batch), m_prev(batch.m_overlayMode) {
            m_batch.m_overlayMode = true;
        }
        ~OverlayScope() noexcept {
            m_batch.m_overlayMode = m_prev;
        }
        OverlayScope(const OverlayScope&) = delete;
        OverlayScope& operator=(const OverlayScope&) = delete;

    private:
        DebugLineBatch& m_batch;
        bool            m_prev = false;
    };

    void clear() noexcept {
        m_vertices.clear();
        m_overlayVertices.clear();
        m_overlayMode = false;
    }
    bool empty() const noexcept { return m_vertices.empty() && m_overlayVertices.empty(); }
    size_t vertexCount() const noexcept { return m_vertices.size(); }
    size_t overlayVertexCount() const noexcept { return m_overlayVertices.size(); }
    const std::vector<DebugLineVertex>& vertices() const noexcept { return m_vertices; }
    const std::vector<DebugLineVertex>& overlayVertices() const noexcept { return m_overlayVertices; }

    void setOverlayMode(bool enabled) noexcept { m_overlayMode = enabled; }
    bool isOverlayMode() const noexcept { return m_overlayMode; }

    void addLine(const glm::vec3& a, const glm::vec3& b, const glm::vec4& color) {
        auto& dst = m_overlayMode ? m_overlayVertices : m_vertices;
        dst.push_back({ a, color });
        dst.push_back({ b, color });
    }

    void addBox(const glm::vec3& minP, const glm::vec3& maxP, const glm::vec4& color) {
        const glm::vec3 c[8] = {
            { minP.x, minP.y, minP.z },
            { maxP.x, minP.y, minP.z },
            { minP.x, minP.y, maxP.z },
            { maxP.x, minP.y, maxP.z },
            { minP.x, maxP.y, minP.z },
            { maxP.x, maxP.y, minP.z },
            { minP.x, maxP.y, maxP.z },
            { maxP.x, maxP.y, maxP.z }
        };
        static constexpr int kEdges[12][2] = {
            { 0, 1 }, { 1, 3 }, { 3, 2 }, { 2, 0 }, // Bottom
            { 4, 5 }, { 5, 7 }, { 7, 6 }, { 6, 4 }, // Top
            { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }  // Pillars
        };
        m_vertices.reserve(m_vertices.size() + 24);
        for (const auto& e : kEdges) {
            addLine(c[e[0]], c[e[1]], color);
        }
    }

    void addCross(const glm::vec3& center, float halfExtent, const glm::vec4& color) {
        addLine(center - glm::vec3(halfExtent, 0.0f, 0.0f), center + glm::vec3(halfExtent, 0.0f, 0.0f), color);
        addLine(center - glm::vec3(0.0f, halfExtent, 0.0f), center + glm::vec3(0.0f, halfExtent, 0.0f), color);
        addLine(center - glm::vec3(0.0f, 0.0f, halfExtent), center + glm::vec3(0.0f, 0.0f, halfExtent), color);
    }

    void addSphereWireframe(const glm::vec3& center,
                            float            radius,
                            const glm::vec4& color,
                            int              segments = 48) {
        if (radius <= 0.0f || segments < 8) return;
        const float step = glm::two_pi<float>() / static_cast<float>(segments);
        m_vertices.reserve(m_vertices.size() + static_cast<size_t>(segments) * 6u);
        for (int i = 0; i < segments; ++i) {
            const float a0 = step * static_cast<float>(i);
            const float a1 = step * static_cast<float>((i + 1) % segments);
            const float c0 = std::cos(a0) * radius;
            const float s0 = std::sin(a0) * radius;
            const float c1 = std::cos(a1) * radius;
            const float s1 = std::sin(a1) * radius;

            // XZ equator
            addLine(center + glm::vec3(c0, 0.0f, s0), center + glm::vec3(c1, 0.0f, s1), color);
            // XY meridian
            addLine(center + glm::vec3(c0, s0, 0.0f), center + glm::vec3(c1, s1, 0.0f), color);
            // YZ meridian
            addLine(center + glm::vec3(0.0f, c0, s0), center + glm::vec3(0.0f, c1, s1), color);
        }
    }

private:
    std::vector<DebugLineVertex> m_vertices;
    std::vector<DebugLineVertex> m_overlayVertices;
    bool                         m_overlayMode = false;
};

} // namespace voxel
