#pragma once

#include "voxel/editor/editor_tool.h"

#include <FastNoiseLite.h>
#include <glm/vec3.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace voxel {

enum class AdvancedBrushMode : uint8_t {
    Rock = 0, // 3D FBM-warped ellipsoid boulder / stalactite / cavern brush
    Erode,    // Cellular thermal erosion + talus deposition / melt smoothing brush
    Weld,     // Morphological 3D gap-bridging / seam-welding brush
    Clutter   // Ecological ground-surface foliage / debris / blueprint scatter brush
};

enum class ClutterPreset : uint8_t {
    MeadowFlora = 0, // Short grass + wildflowers
    ForestFloor,     // Grass + leaf shrubs + moss + pebbles + flowers
    RockyDebris,     // Cobblestone, Andesite, Tuff, Gravel pebbles
    ActivePalette,   // Scatter directly from BlockPalette / active hotbar block
    BlueprintStamp   // Scatter custom .vxstruct blueprint (or current Clipboard) with optional random 90-deg yaw
};

struct AdvancedBrushSettings {
    AdvancedBrushMode mode           = AdvancedBrushMode::Rock;
    float             radius         = 8.0f;  // 2.0 .. 28.0
    float             strength       = 0.55f; // 0.10 .. 1.0
    float             reachDistance  = 160.0f;
    bool              respectMask    = true;

    // Rock (Noise) parameters
    float noiseFrequency  = 0.11f; // 0.03 .. 0.30
    float warpStrength    = 0.42f; // 0.10 .. 0.85
    float verticalStretch = 1.0f;  // 0.40 .. 2.50
    int   seed            = 2026;

    // Erode / Melt parameters
    int  erodeIterations = 2;    // 1 .. 4
    bool talusDeposit    = true; // Deposit eroded material at concave cliff bases

    // Weld / Bridge parameters
    int  weldSpan       = 4;    // Max gap span in blocks to bridge (2 .. 8)
    bool weldSmoothPass = true; // Follow bridging with 1 curvature smoothing pass

    // Clutter / Scatter parameters
    ClutterPreset clutterPreset    = ClutterPreset::MeadowFlora;
    float         clutterDensity   = 0.28f; // 0.04 .. 0.90
    float         clutterMaxSlope  = 42.0f; // Max ground slope in degrees (5 .. 80)
    int           clutterSpacing   = 2;     // Min horizontal spacing between scattered items (1 .. 12)
    bool          clutterRandYaw90 = true;  // Randomize 90-deg Y rotation when scattering blueprints
};

// Phase A3: Axiom-style Advanced Terrain & Ecological Brushes (Rock, Erode, Weld, Clutter).
class AdvancedBrushTool final : public IEditorTool {
public:
    AdvancedBrushTool();

    static const char* modeName(AdvancedBrushMode mode) noexcept;
    static const char* clutterPresetName(ClutterPreset preset) noexcept;

    EditorToolId id() const noexcept override { return EditorToolId::AdvancedBrush; }
    const char*  name() const noexcept override { return modeName(m_settings.mode); }
    const char*  shortHint() const noexcept override;
    float        reachDistance() const noexcept override { return m_settings.reachDistance; }
    bool         isInteracting() const noexcept override { return m_strokeActive; }

    void onDeactivate(EditHistory& history) override;
    void onReset() override;
    void onUpdate(const EditorFrameInput& input, EditorContext& ctx) override;
    bool onAdjustSize(float delta) override;
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const override;

    AdvancedBrushSettings&       settings() noexcept { return m_settings; }
    const AdvancedBrushSettings& settings() const noexcept { return m_settings; }

    // Optional dedicated blueprint buffer for ClutterPreset::BlueprintStamp
    void               setClutterBlueprint(VoxelBuffer buffer, std::string name);
    void               clearClutterBlueprint() noexcept;
    bool               hasClutterBlueprint() const noexcept { return !m_clutterBlueprint.empty(); }
    const std::string& clutterBlueprintName() const noexcept { return m_clutterBlueprintName; }

    uint32_t lastStrokeModified() const noexcept { return m_lastStrokeModified; }

    // Programmatic single-dab entry point (used both during interactive strokes and unit tests).
    uint32_t applyDabAt(const glm::ivec3&     center,
                        bool                  invert,
                        World&                world,
                        const BlockPalette&   palette,
                        BlockId               activeHotbarBlock,
                        const BlockMask&      mask,
                        const VoxelSelection& selection,
                        const VoxelBuffer&    clipboard,
                        const BlockRegistry&  registry,
                        EditHistory&          history,
                        bool                  insideActiveStroke = false,
                        const SymmetryState*  optSymmetry        = nullptr);

private:
    void syncNoise() noexcept;

    uint32_t runRockDab(const glm::ivec3&                center,
                        bool                             invert,
                        const World&                     world,
                        const BlockPalette&              palette,
                        BlockId                          activeHotbarBlock,
                        const BlockMask&                 mask,
                        const VoxelSelection&            selection,
                        const BlockRegistry&             registry,
                        std::vector<VoxelBlockEdit>&     outEdits);

    uint32_t runErodeDab(const glm::ivec3&               center,
                         bool                            invert,
                         const World&                    world,
                         const BlockPalette&             palette,
                         BlockId                         activeHotbarBlock,
                         const BlockMask&                mask,
                         const VoxelSelection&           selection,
                         const BlockRegistry&            registry,
                         std::vector<VoxelBlockEdit>&    outEdits) const;

    uint32_t runWeldDab(const glm::ivec3&                center,
                        bool                             invert,
                        const World&                     world,
                        const BlockPalette&              palette,
                        BlockId                          activeHotbarBlock,
                        const BlockMask&                 mask,
                        const VoxelSelection&            selection,
                        const BlockRegistry&             registry,
                        std::vector<VoxelBlockEdit>&     outEdits) const;

    uint32_t runClutterDab(const glm::ivec3&             center,
                           bool                          invert,
                           const World&                  world,
                           const BlockPalette&           palette,
                           BlockId                       activeHotbarBlock,
                           const BlockMask&              mask,
                           const VoxelSelection&         selection,
                           const VoxelBuffer&            clipboard,
                           const BlockRegistry&          registry,
                           std::vector<VoxelBlockEdit>&  outEdits);

    AdvancedBrushSettings m_settings{};
    FastNoiseLite         m_noise;
    int                   m_cachedSeed = 0;
    float                 m_cachedFreq = -1.0f;

    VoxelBuffer m_clutterBlueprint;
    std::string m_clutterBlueprintName;

    bool       m_strokeActive       = false;
    float      m_strokeCooldown     = 0.0f;
    uint32_t   m_strokeDabCounter   = 0;
    uint32_t   m_lastStrokeModified = 0;
    RaycastHit m_lastHoverHit{};
};

} // namespace voxel
