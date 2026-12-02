#pragma once

#include "assets/block_registry.h"
#include "core/debug_lines.h"
#include "core/types.h"
#include "voxel/edit_history.h"
#include "voxel/editor/block_mask.h"
#include "voxel/editor/block_palette.h"
#include "voxel/editor/voxel_selection.h"
#include "voxel/raycast.h"
#include "voxel/world.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace voxel {

class SymmetryState;

enum class LandscapeTool : uint8_t {
    Sculpt = 0, // LMB: raise / add along normal | Shift+LMB: lower / carve along normal
    Smooth,     // LMB: smooth surface (3D mean curvature in Surface3D, Gaussian height in Heightmap2D)
    Flatten,    // LMB: flatten to tangent plane (3D) or target Y (2.5D) | Shift+LMB: shave/scrape | Alt+LMB: sample
    Paint,      // LMB: paint solid voxels with active hotbar block
    Sphere      // LMB: 3D volumetric add | Shift+LMB: 3D volumetric carve
};

enum class BrushSpaceMode : uint8_t {
    Surface3D   = 0, // Blender Sculpt-style: brush aligns to 3D surface normal, sculpts cliffs/overhangs/any angle
    Heightmap2D = 1  // Unreal Landscape-style: vertical XZ heightfield sculpting
};

enum class LandscapeFalloffShape : uint8_t {
    Smoothstep = 0,
    Linear,
    Spherical,
    Tip
};

struct LandscapeBrushSettings {
    LandscapeTool         tool                 = LandscapeTool::Sculpt;
    BrushSpaceMode        spaceMode            = BrushSpaceMode::Surface3D;
    LandscapeFalloffShape falloffShape         = LandscapeFalloffShape::Smoothstep;
    float                 radius               = 8.0f;   // 1.0 .. 28.0
    float                 falloff              = 0.55f;  // 0.0 .. 1.0
    float                 strength             = 0.45f;  // 0.05 .. 1.0
    float                 reachDistance        = 160.0f; // 32.0 .. 240.0
    int                   paintDepth           = 2;      // 1 .. 5
    bool                  paintSphere3D        = false;  // In Heightmap2D: false = top layers, true = full 3D sphere
    bool                  sculptUseHotbarBlock = false;  // false = inherit surface material, true = use active block
    bool                  lockFlattenHeight    = false;  // Lock target Y (2.5D) or target plane (3D) across strokes
    int                   flattenTargetY       = 64;
};

// Voxel terrain & 3D sculpture editor (strictly Vulkan & GLFW agnostic).
// Supports both:
// - Surface3D (Blender Sculpt-style): smooth local surface normal estimation, tangent-aligned dual ring
//   preview, and true 3D volumetric Sculpt / Smooth / Flatten / Paint on cliffs, overhangs, and floating islands.
// - Heightmap2D (Unreal Landscape-style): sub-voxel float height accumulator + ground-conforming rings.
class LandscapeEditor {
public:
    LandscapeEditor() = default;

    LandscapeBrushSettings&       settings() noexcept { return m_settings; }
    const LandscapeBrushSettings& settings() const noexcept { return m_settings; }

    static float       evalFalloff(float normalizedDist, float falloff, LandscapeFalloffShape shape) noexcept;
    static const char* toolName(LandscapeTool tool) noexcept;
    static const char* spaceModeName(BrushSpaceMode mode) noexcept;
    static const char* falloffShapeName(LandscapeFalloffShape shape) noexcept;

    void adjustRadius(float delta) noexcept;

    // Called every frame in Edit mode.
    void update(float                 dt,
                const RaycastHit&     hoverHit,
                bool                  lmbDown,
                bool                  shiftDown,
                bool                  altDown,
                bool                  allowStartStroke,
                BlockId               activeHotbarBlock,
                const BlockRegistry&  registry,
                World&                world,
                EditHistory&          history,
                const BlockMask*      mask      = nullptr,
                const BlockPalette*   palette   = nullptr,
                const VoxelSelection* selection = nullptr,
                const SymmetryState*  symmetry  = nullptr);

    // Ends any in-progress stroke and commits pending edits to EditHistory.
    void finishStroke(EditHistory& history);

    // Clears hover/stroke caches (call on mode exit or world switch).
    void reset();

    // Emits Blender-style surface-normal disc (Surface3D), ground-conforming rings (Heightmap2D), or 3D sphere.
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const;

    bool              isStrokeActive() const noexcept { return m_strokeActive; }
    bool              hasHoverHit() const noexcept { return m_lastHit.hit; }
    const RaycastHit& lastHit() const noexcept { return m_lastHit; }
    glm::vec3         surfaceNormal() const noexcept { return m_hoverNormal; }
    float             hoverSlopeDeg() const noexcept { return BlockMask::slopeDegFromNormal(m_hoverNormal); }
    glm::vec3         flattenPlaneNormal() const noexcept { return m_flattenPlaneNormal; }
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

    static glm::vec3 estimateSurfaceNormal(const glm::ivec3&    center,
                                           const glm::ivec3&    fallbackFaceNormal,
                                           float                brushRadius,
                                           const BlockRegistry& registry,
                                           const World&         world);

    ColumnHeightState& ensureColumnState(int                  wx,
                                         int                  wz,
                                         int                  hintY,
                                         BlockId              overrideCapBlock,
                                         const BlockRegistry& registry,
                                         const World&         world);

    void appendColumnHeightDelta(int                          wx,
                                 int                          wz,
                                 ColumnHeightState&           col,
                                 int                          targetIntY,
                                 int                          minWorldY,
                                 int                          maxWorldY,
                                 float                        columnSlopeDeg,
                                 BlockId                      activeBlock,
                                 const BlockRegistry&         registry,
                                 const World&                 world,
                                 const BlockMask*             mask,
                                 const BlockPalette*          palette,
                                 std::vector<VoxelBlockEdit>& outEdits);

    // 2.5D Heightmap tools (Unreal Landscape style)
    void applySculpt2D(float                dt,
                       const glm::ivec3&    center,
                       bool                 invert,
                       BlockId              activeBlock,
                       const BlockRegistry& registry,
                       World&               world,
                       EditHistory&         history,
                       const BlockMask*     mask,
                       const BlockPalette*  palette);

    void applySmooth2D(float                dt,
                       const glm::ivec3&    center,
                       const BlockRegistry& registry,
                       World&               world,
                       EditHistory&         history,
                       const BlockMask*     mask);

    void applyFlatten2D(float                dt,
                        const glm::ivec3&    center,
                        bool                 shaveOnly,
                        const BlockRegistry& registry,
                        World&               world,
                        EditHistory&         history,
                        const BlockMask*     mask);

    void applyPaint2D(const glm::ivec3&    center,
                      BlockId              paintBlock,
                      const BlockRegistry& registry,
                      World&               world,
                      EditHistory&         history,
                      const BlockMask*     mask,
                      const BlockPalette*  palette);

    // 3D Surface-Normal tools (Blender Sculpt style — arbitrary orientation!)
    void applySculpt3D(float                dt,
                       const glm::ivec3&    center,
                       const glm::vec3&     normal,
                       bool                 carve,
                       BlockId              activeBlock,
                       const BlockRegistry& registry,
                       World&               world,
                       EditHistory&         history,
                       const BlockMask*     mask,
                       const BlockPalette*  palette);

    void applySmooth3D(float                dt,
                       const glm::ivec3&    center,
                       const BlockRegistry& registry,
                       World&               world,
                       EditHistory&         history,
                       const BlockMask*     mask);

    void applyFlatten3D(float                dt,
                        const glm::ivec3&    center,
                        bool                 scrapeOnly,
                        BlockId              activeBlock,
                        const BlockRegistry& registry,
                        World&               world,
                        EditHistory&         history,
                        const BlockMask*     mask,
                        const BlockPalette*  palette);

    void applyPaint3D(const glm::ivec3&    center,
                      BlockId              paintBlock,
                      const BlockRegistry& registry,
                      World&               world,
                      EditHistory&         history,
                      const BlockMask*     mask,
                      const BlockPalette*  palette);

    void applySphere(float                dt,
                     const glm::ivec3&    center,
                     bool                 carve,
                     BlockId              fillBlock,
                     const BlockRegistry& registry,
                     World&               world,
                     EditHistory&         history,
                     const BlockMask*     mask,
                     const BlockPalette*  palette);

    void commitBatch(World& world, EditHistory& history);

    LandscapeBrushSettings m_settings{};
    RaycastHit             m_lastHit{};
    glm::vec3              m_hoverNormal            = { 0.0f, 1.0f, 0.0f };
    glm::vec3              m_flattenPlanePoint      = { 0.0f, 64.0f, 0.0f };
    glm::vec3              m_flattenPlaneNormal     = { 0.0f, 1.0f, 0.0f };
    bool                   m_hasFlattenPlane        = false;
    bool                   m_lastShiftDown          = false;
    bool                   m_strokeActive           = false;
    bool                   m_altPickConsumed        = false;
    bool                   m_hasLastStampPos        = false;
    glm::vec3              m_lastStampPos{ 0.0f };
    float                  m_stampCooldownSec       = 0.0f;
    BlockId                m_strokeSampledBlock     = Block::Stone;
    uint32_t               m_activeStrokeVoxelCount = 0;
    uint32_t               m_lastStrokeVoxelCount   = 0;

    const VoxelSelection* m_activeSelection = nullptr;
    const SymmetryState*  m_activeSymmetry  = nullptr;
    const BlockRegistry*  m_activeRegistry  = nullptr;
    std::unordered_map<int64_t, ColumnHeightState>      m_strokeColumns;
    std::unordered_map<glm::ivec3, float, ChunkCoordHash> m_strokeDensity;
    std::vector<uint8_t>                                m_solidGridScratch;
    std::vector<BlockId>                                m_blockGridScratch;
    std::vector<VoxelBlockEdit>                         m_editScratch;
    std::vector<VoxelBlockUndoEntry>                    m_undoScratch;
};

} // namespace voxel
