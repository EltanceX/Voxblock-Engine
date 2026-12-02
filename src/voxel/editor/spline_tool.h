#pragma once

#include "voxel/editor/editor_tool.h"
#include "voxel/editor/transform_gizmo.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <vector>

namespace voxel {

enum class SplineProfile : uint8_t {
    Road = 0, // Flat horizontal road deck with configurable width & foundation depth
    Bridge,   // 3D curved bridge deck + optional side parapets + terrain-reaching support pillars
    Tube,     // Circular 3D swept pipe / branch / tunnel (solid or hollow)
    Wall      // Tall vertical curved wall following the spline curve
};

struct SplineSettings {
    SplineProfile profile        = SplineProfile::Road;
    int           radius         = 2;     // Half-width for Road/Bridge/Wall, or tube radius for Tube (0..12)
    int           height         = 3;     // Foundation depth (Road), deck thickness (Bridge), or wall height (1..16)
    bool          hollow         = false; // Hollow shell for Tube profile
    bool          snapToTerrain  = true;  // Project Road/Wall/Tube curve onto terrain surface
    bool          addParapet     = true;  // Bridge: raised 1-block railings on both outer edges
    bool          addPillars     = true;  // Bridge: drop vertical support pillars to ground
    int           pillarSpacing  = 8;     // Blocks between bridge support pillars (4..24)
    bool          closedLoop     = false; // Connect last node back to first node (requires >= 3 nodes)
    bool          respectMask    = true;  // Filter world destination through Global Mask / Selection
    float         previewOpacity = 0.74f; // 0.20..0.95
};

// Phase A3: Interactive 3D Catmull-Rom Spline tool for Roads, Bridges, Walls, and Organic Tubes.
class SplineTool final : public IEditorTool {
public:
    SplineTool();

    static const char* profileName(SplineProfile profile) noexcept;

    EditorToolId id() const noexcept override { return EditorToolId::Spline; }
    const char*  name() const noexcept override { return "Spline"; }
    const char*  shortHint() const noexcept override {
        return "LMB: Add/Select Node | Drag Gizmo: Move Node | Del/Bksp: Remove Node | Enter: Stamp | Esc: Clear";
    }
    bool isInteracting() const noexcept override { return m_gizmo.isDragging(); }

    void onDeactivate(EditHistory& /*history*/) override { m_gizmo.reset(); }
    void onReset() override;
    void onUpdate(const EditorFrameInput& input, EditorContext& ctx) override;
    bool onAdjustSize(float delta) override;
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const override;

    SplineSettings&       settings() noexcept { return m_settings; }
    const SplineSettings& settings() const noexcept { return m_settings; }

    const std::vector<glm::ivec3>& nodes() const noexcept { return m_nodes; }
    int                            selectedNodeIndex() const noexcept { return m_selectedNode; }
    bool                           hasNodes() const noexcept { return !m_nodes.empty(); }

    void addNode(const glm::ivec3& pos);
    void setNodePosition(int index, const glm::ivec3& pos);
    void selectNode(int index) noexcept;
    bool removeSelectedOrLastNode();
    void clearNodes();
    void markPreviewDirty() noexcept { m_previewDirty = true; }

    void ensurePreviewBuilt(const World&         world,
                            const BlockPalette&  palette,
                            BlockId              activeHotbarBlock,
                            const BlockRegistry& registry);

    uint32_t commitSpline(World&                world,
                          const BlockPalette&   palette,
                          BlockId               activeHotbarBlock,
                          const BlockMask&      mask,
                          const VoxelSelection& selection,
                          const BlockRegistry&  registry,
                          EditHistory&          history,
                          const SymmetryState*  optSymmetry = nullptr);

    const VoxelBuffer& previewBuffer() const noexcept { return m_previewBuffer; }
    glm::ivec3         previewOrigin() const noexcept { return m_previewOrigin; }

    TransformGizmo3D&       gizmo() noexcept { return m_gizmo; }
    const TransformGizmo3D& gizmo() const noexcept { return m_gizmo; }

private:
    static glm::vec3 evalCatmullRom(const glm::vec3& p0,
                                    const glm::vec3& p1,
                                    const glm::vec3& p2,
                                    const glm::vec3& p3,
                                    float            t) noexcept;
    int      pickNodeByRay(const glm::vec3& rayOrigin, const glm::vec3& rayDir, const glm::vec3& camPos) const noexcept;
    uint64_t computeStateHash(const BlockPalette& palette, BlockId activeHotbarBlock) const noexcept;
    void     rebuildCurveAndPreview(const World&         world,
                                    const BlockPalette&  palette,
                                    BlockId              activeHotbarBlock,
                                    const BlockRegistry& registry);

    SplineSettings          m_settings{};
    TransformGizmo3D        m_gizmo;
    std::vector<glm::ivec3> m_nodes;
    int                     m_selectedNode = -1;

    std::vector<glm::vec3> m_sampledCurve;
    VoxelBuffer            m_previewBuffer;
    glm::ivec3             m_previewOrigin{ 0, 64, 0 };
    uint64_t               m_lastBuiltHash = 0;
    bool                   m_previewDirty  = true;

    glm::vec3  m_lastCamPos{ 0.0f };
    RaycastHit m_lastHoverHit{};
};

} // namespace voxel
