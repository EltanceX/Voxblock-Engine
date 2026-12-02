#pragma once

#include "voxel/editor/editor_tool.h"
#include "voxel/editor/transform_gizmo.h"

#include <glm/vec3.hpp>

#include <cstdint>

namespace voxel {

enum class ShapeKind : uint8_t {
    Sphere = 0,
    Ellipsoid,
    Cylinder,
    Cone,
    Torus,
    Arch,
    Pyramid,
    Box
};

struct ShapeSettings {
    ShapeKind  kind                 = ShapeKind::Sphere;
    glm::ivec3 halfExtents{ 6, 6, 6 }; // X/Y/Z half-sizes (1..32)
    int        tubeRadius           = 2; // Torus tube radius or Arch ring thickness (1..16)
    bool       hollow               = false;
    int        wallThickness        = 1;     // Shell wall thickness in voxels when hollow (1..8)
    float      yawDeg               = 0.0f;  // Rotation around +Y (-180..180)
    float      pitchDeg             = 0.0f;  // Tilt around local X (-90..90)
    bool       respectMask          = true;  // Filter world destination through Global Mask / Selection
    bool       keepActiveAfterStamp = true;  // Keep placement active after Enter for rapid stamping
    float      previewOpacity       = 0.72f; // 0.20..0.95
};

// Phase A3: Procedural 3D Shape Generator with real-time Holographic Ghost Preview & 3D Transform Gizmo.
class ShapeTool final : public IEditorTool {
public:
    ShapeTool();

    static const char* shapeKindName(ShapeKind kind) noexcept;

    EditorToolId id() const noexcept override { return EditorToolId::Shape; }
    const char*  name() const noexcept override { return "Shape"; }
    const char*  shortHint() const noexcept override {
        return "LMB: Place Shape | Drag Gizmo: Move/Resize | [/]: Scale | R: Rotate | Enter: Stamp | Esc: Clear";
    }
    bool isInteracting() const noexcept override { return m_gizmo.isDragging(); }

    void onDeactivate(EditHistory& /*history*/) override { m_gizmo.reset(); }
    void onReset() override;
    void onUpdate(const EditorFrameInput& input, EditorContext& ctx) override;
    bool onAdjustSize(float delta) override;
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const override;

    ShapeSettings&       settings() noexcept { return m_settings; }
    const ShapeSettings& settings() const noexcept { return m_settings; }

    bool               hasPlacement() const noexcept { return m_hasCenter; }
    glm::ivec3         center() const noexcept { return m_center; }
    void               setCenter(const glm::ivec3& center) noexcept;
    void               clearPlacement() noexcept;
    void               rotateYaw(float deltaDeg) noexcept;
    void               markPreviewDirty() noexcept { m_previewDirty = true; }

    // Ensures preview VoxelBuffer is up to date for the given palette/block/registry.
    void ensurePreviewBuilt(const BlockPalette&  palette,
                            BlockId              activeHotbarBlock,
                            const BlockRegistry& registry);

    // Atomically commits the current shape into World + EditHistory.
    uint32_t commitShape(World&                world,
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
    bool     evaluateLocalSolid(const glm::vec3& localPos) const noexcept;
    uint64_t computeStateHash(const BlockPalette& palette, BlockId activeHotbarBlock) const noexcept;
    void     rebuildPreviewBuffer(const BlockPalette&  palette,
                                  BlockId              activeHotbarBlock,
                                  const BlockRegistry& registry);

    ShapeSettings    m_settings{};
    TransformGizmo3D m_gizmo;
    glm::ivec3       m_center{ 0, 64, 0 };
    bool             m_hasCenter = false;

    VoxelBuffer m_previewBuffer;
    glm::ivec3  m_previewOrigin{ 0, 64, 0 };
    uint64_t    m_lastBuiltHash = 0;
    bool        m_previewDirty  = true;

    glm::vec3  m_lastCamPos{ 0.0f };
    RaycastHit m_lastHoverHit{};
};

} // namespace voxel
