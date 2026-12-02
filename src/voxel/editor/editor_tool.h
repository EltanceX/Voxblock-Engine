#pragma once

#include "assets/block_registry.h"
#include "core/debug_lines.h"
#include "voxel/edit_history.h"
#include "voxel/editor/block_mask.h"
#include "voxel/editor/block_palette.h"
#include "voxel/editor/symmetry.h"
#include "voxel/editor/voxel_buffer.h"
#include "voxel/editor/voxel_selection.h"
#include "voxel/raycast.h"
#include "voxel/world.h"

#include <glm/vec3.hpp>

#include <cstdint>

namespace voxel {

enum class EditorToolId : uint8_t {
    SculptBrush   = 0, // Phase A0: 3D/2.5D Sculpt, Smooth, Flatten, Paint, Sphere
    BoxSelect     = 1, // Phase A1: 3D Box Selection + Interactive 3D Gizmo
    MagicSelect   = 2, // Phase A1: 3D Flood-Fill Magic Wand Selection
    PasteMove     = 3, // Phase A2: Clipboard Paste / Move / Rotate / Mirror / Stack + Ghost Preview
    Shape         = 4, // Phase A3: Procedural 3D Shape Generator + Ghost Preview + Gizmo
    Spline        = 5, // Phase A3: 3D Catmull-Rom Path / Road / Bridge / Wall Lofting + Ghost Preview
    Extrude       = 6, // Phase A3: Coplanar Connected-Face Normal Push / Pull Extrusion
    AdvancedBrush = 7  // Phase A3: Rock (Noise), Erode (Thermal Melt), Weld (Bridge), Clutter (Scatter)
};

struct EditorFrameInput {
    float      dt                = 0.0f;
    RaycastHit hoverHit{};
    glm::vec3  cameraPos{ 0.0f };
    glm::vec3  rayOrigin{ 0.0f };
    glm::vec3  rayDir{ 0.0f, 0.0f, -1.0f };
    bool       lmbDown           = false;
    bool       lmbPressed        = false;
    bool       lmbReleased       = false;
    bool       rmbDown           = false;
    bool       shiftDown         = false;
    bool       ctrlDown          = false;
    bool       altDown           = false;
    bool       allowStartAction  = false;
    BlockId    activeHotbarBlock = Block::Air;
};

struct EditorContext {
    World&               world;
    const BlockRegistry& registry;
    EditHistory&         history;
    BlockMask&           mask;
    BlockPalette&        palette;
    VoxelSelection&      selection;
    VoxelBuffer&         clipboard;
    SymmetryState&       symmetry;
};

// Plugin-style Edit-mode tool interface (strictly Vulkan & GLFW agnostic).
class IEditorTool {
public:
    virtual ~IEditorTool() = default;

    virtual EditorToolId id() const noexcept = 0;
    virtual const char*  name() const noexcept = 0;
    virtual const char*  shortHint() const noexcept = 0;
    virtual float        reachDistance() const noexcept { return 160.0f; }
    virtual bool         isInteracting() const noexcept { return false; }

    virtual void onDeactivate(EditHistory& history) { (void)history; }
    virtual void onReset() {}
    virtual void onUpdate(const EditorFrameInput& input, EditorContext& ctx) = 0;
    virtual bool onAdjustSize(float delta) {
        (void)delta;
        return false;
    }
    virtual void appendPreviewLines(const World& world, DebugLineBatch& outLines) const = 0;
};

} // namespace voxel
