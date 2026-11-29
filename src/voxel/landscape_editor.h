#pragma once

#include "assets/block_registry.h"
#include "core/debug_lines.h"
#include "core/types.h"
#include "voxel/edit_history.h"
#include "voxel/raycast.h"
#include "voxel/world.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace voxel {

enum class LandscapeTool : uint8_t {
    Sculpt = 0, // LMB: raise terrain | Shift+LMB: lower terrain
    Smooth,     // LMB: neighborhood height smoothing
    Flatten,    // LMB: pull toward targetY | Shift+LMB: shave above targetY | Alt+LMB: pick targetY
    Paint,      // LMB: paint surface/3D solid voxels with active hotbar block
    Sphere      // LMB: 3D volumetric add | Shift+LMB: 3D volumetric carve
};

enum class LandscapeFalloffShape : uint8_t {
    Smoothstep = 0,
    Linear,
    Spherical,
    Tip
};

struct LandscapeBrushSettings {
    LandscapeTool         tool                  = LandscapeTool::Sculpt;
    LandscapeFalloffShape falloffShape          = LandscapeFalloffShape::Smoothstep;
    float                 radius                = 8.0f;   // 1.0 .. 28.0
    float                 falloff               = 0.55f;  // 0.0 .. 1.0
    float                 strength              = 0.45f;  // 0.05 .. 1.0
    float                 reachDistance         = 160.0f; // 32.0 .. 240.0
    int                   paintDepth            = 2;      // 1 .. 5
    bool                  paintSphere3D         = false;  // false = 2.5D surface layers, true = 3D sphere paint
    bool                  sculptUseHotbarBlock  = false;  // false = preserve natural cap, true = use active block
    bool                  lockFlattenHeight     = false;  // true = keep manual flattenTargetY across strokes
    int                   flattenTargetY        = 64;
};

// Unreal Engine Landscape-inspired voxel terrain editor (strictly Vulkan & GLFW agnostic).
// Uses a per-stroke sub-voxel float height accumulator so even low-strength brushes sculpt
// smoothly and continuously, commits each stroke as a single EditHistory transaction, and emits
// ground-conforming dual rings or 3D sphere wireframes into DebugLineBatch.
class LandscapeEditor {
public:
    LandscapeEditor() = default;

    LandscapeBrushSettings&       settings() noexcept { return m_settings; }
    const LandscapeBrushSettings& settings() const noexcept { return m_settings; }

    static float evalFalloff(float normalizedDist, float falloff, LandscapeFalloffShape shape) noexcept;
    static const char* toolName(LandscapeTool tool) noexcept;
    static const char* falloffShapeName(LandscapeFalloffShape shape) noexcept;

    void adjustRadius(float delta) noexcept;

    // Called every frame in Edit mode.
    // - hoverHit: raycast result against World (valid if hoverHit.hit)
    // - allowStartStroke: false when cursor is over ImGui or inventory is open
    void update(float                dt,
                const RaycastHit&    hoverHit,
                bool                 lmbDown,
                bool                 shiftDown,
                bool                 altDown,
                bool                 allowStartStroke,
                BlockId              activeHotbarBlock,
                const BlockRegistry& registry,
                World&               world,
                EditHistory&         history);

    // Ends any in-progress stroke and commits pending edits to EditHistory.
    void finishStroke(EditHistory& history);

    // Clears hover/stroke caches (call on mode exit or world switch).
    void reset();

    // Emits ground-conforming dual rings (2.5D tools) or 3D sphere wireframe (Sphere / 3D Paint).
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const;

    bool              isStrokeActive() const noexcept { return m_strokeActive; }
    bool              hasHoverHit() const noexcept { return m_lastHit.hit; }
    const RaycastHit& lastHit() const noexcept { return m_lastHit; }
    uint32_t          lastStrokeVoxelCount() const noexcept { return m_lastStrokeVoxelCount; }
    uint32_t          activeStrokeVoxelCount() const noexcept { return m_activeStrokeVoxelCount; }

private:
    struct ColumnHeightState {
        int     baseIntY     = 0;
        int     currentIntY  = 0;
        float   floatHeight  = 0.0f;
        BlockId surfaceBlock = Block::Grass;
        BlockId subBlock     = Block::Dirt;
        bool    valid        = false;
    };

    static int64_t packColumnKey(int wx, int wz) noexcept {
        return (static_cast<int64_t>(wx) << 32) ^ static_cast<uint32_t>(wz);
    }

    ColumnHeightState& ensureColumnState(int                  wx,
                                         int                  wz,
                                         int                  hintY,
                                         BlockId              overrideCapBlock,
                                         const BlockRegistry& registry,
                                         const World&         world);

    void appendColumnHeightDelta(int                         wx,
                                 int                         wz,
                                 ColumnHeightState&          col,
                                 int                         targetIntY,
                                 int                         minWorldY,
                                 int                         maxWorldY,
                                 std::vector<VoxelBlockEdit>& outEdits);

    void applySculpt(float                dt,
                     const glm::ivec3&    center,
                     bool                 invert,
                     BlockId              activeBlock,
                     const BlockRegistry& registry,
                     World&               world,
                     EditHistory&         history);

    void applySmooth(float                dt,
                     const glm::ivec3&    center,
                     const BlockRegistry& registry,
                     World&               world,
                     EditHistory&         history);

    void applyFlatten(float                dt,
                      const glm::ivec3&    center,
                      bool                 shaveOnly,
                      const BlockRegistry& registry,
                      World&               world,
                      EditHistory&         history);

    void applyPaint(const glm::ivec3&    center,
                    BlockId              paintBlock,
                    const BlockRegistry& registry,
                    World&               world,
                    EditHistory&         history);

    void applySphere(float                dt,
                     const glm::ivec3&    center,
                     bool                 carve,
                     BlockId              fillBlock,
                     const BlockRegistry& registry,
                     World&               world,
                     EditHistory&         history);

    void commitBatch(World& world, EditHistory& history);

    LandscapeBrushSettings m_settings{};
    RaycastHit             m_lastHit{};
    bool                   m_lastShiftDown          = false;
    bool                   m_strokeActive           = false;
    bool                   m_altPickConsumed        = false;
    bool                   m_hasLastStampPos        = false;
    glm::vec3              m_lastStampPos{ 0.0f };
    float                  m_stampCooldownSec       = 0.0f;
    uint32_t               m_activeStrokeVoxelCount = 0;
    uint32_t               m_lastStrokeVoxelCount   = 0;

    std::unordered_map<int64_t, ColumnHeightState> m_strokeColumns;
    std::vector<VoxelBlockEdit>                    m_editScratch;
    std::vector<VoxelBlockUndoEntry>               m_undoScratch;
};

} // namespace voxel
