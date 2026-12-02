#pragma once

#include "voxel/editor/editor_tool.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <vector>

namespace voxel {

struct ExtrudeSettings {
    bool     matchSameBlock     = true;  // Flood-fill only adjacent coplanar blocks of the same BlockId
    int      maxRadius          = 20;    // Max coplanar BFS radius in blocks (2..48)
    int      maxDepth           = 24;    // Max drag push/pull depth in blocks (1..48)
    uint32_t maxFaces           = 2048u; // Hard cap on coplanar face count
    bool     usePaletteOnExtend = false; // False: clone each cell's original material; True: use Palette / Hotbar
    bool     respectMask        = true;  // Filter world destination through Global Mask / Selection
    float    previewOpacity     = 0.72f; // Ghost opacity when dragging outward
};

struct ExtrudeSeedCell {
    glm::ivec3 pos{ 0, 0, 0 };
    BlockId    blockId = Block::Stone;
};

// Phase A3: SketchUp / Axiom-style coplanar connected-face normal push/pull extrusion tool.
class ExtrudeTool final : public IEditorTool {
public:
    ExtrudeTool() = default;

    EditorToolId id() const noexcept override { return EditorToolId::Extrude; }
    const char*  name() const noexcept override { return "Extrude"; }
    const char*  shortHint() const noexcept override {
        return "LMB Click: +1 Out | Shift+LMB: -1 In | LMB Drag: Push/Pull Along Normal | [/]: Max Radius";
    }
    bool isInteracting() const noexcept override { return m_dragging; }

    void onDeactivate(EditHistory& /*history*/) override { cancelDrag(); }
    void onReset() override;
    void onUpdate(const EditorFrameInput& input, EditorContext& ctx) override;
    bool onAdjustSize(float delta) override;
    void appendPreviewLines(const World& world, DebugLineBatch& outLines) const override;

    ExtrudeSettings&       settings() noexcept { return m_settings; }
    const ExtrudeSettings& settings() const noexcept { return m_settings; }

    uint32_t hoveredFaceCount() const noexcept { return static_cast<uint32_t>(m_hoverCells.size()); }
    int      activeDragSteps() const noexcept { return m_dragging ? m_dragSteps : 0; }
    uint32_t lastModifiedCount() const noexcept { return m_lastModified; }

    // Programmatic helper: floods the coplanar exposed face patch and extrudes by `signedSteps` (+out / -in).
    uint32_t extrudeAtFace(const glm::ivec3&     seedPos,
                           const glm::ivec3&     faceNormal,
                           int                   signedSteps,
                           World&                world,
                           const BlockPalette&   palette,
                           BlockId               activeHotbarBlock,
                           const BlockMask&      mask,
                           const VoxelSelection& selection,
                           const BlockRegistry&  registry,
                           EditHistory&          history,
                           const SymmetryState*  optSymmetry = nullptr);

    bool               hasGhostPreview() const noexcept { return m_dragging && m_dragSteps > 0 && !m_previewBuffer.empty(); }
    const VoxelBuffer& previewBuffer() const noexcept { return m_previewBuffer; }
    glm::ivec3         previewOrigin() const noexcept { return m_previewOrigin; }

private:
    void collectCoplanarFace(const World&                  world,
                             const BlockRegistry&          registry,
                             const glm::ivec3&             seedPos,
                             const glm::ivec3&             faceNormal,
                             std::vector<ExtrudeSeedCell>& outCells) const;

    uint32_t applyExtrudeCells(const std::vector<ExtrudeSeedCell>& cells,
                               const glm::ivec3&                   faceNormal,
                               int                                 signedSteps,
                               World&                              world,
                               const BlockPalette&                 palette,
                               BlockId                             activeHotbarBlock,
                               const BlockMask&                    mask,
                               const VoxelSelection&               selection,
                               const BlockRegistry&                registry,
                               EditHistory&                        history,
                               const SymmetryState*                optSymmetry = nullptr);

    void rebuildDragGhostPreview(const BlockPalette&  palette,
                                 BlockId              activeHotbarBlock,
                                 const BlockRegistry& registry);

    void cancelDrag() noexcept;

    ExtrudeSettings m_settings{};

    // Hover cache
    bool                         m_hasHover = false;
    glm::ivec3                   m_hoverSeedPos{ 0, 0, 0 };
    glm::ivec3                   m_hoverNormal{ 0, 1, 0 };
    std::vector<ExtrudeSeedCell> m_hoverCells;
    bool                         m_hoverDirty = true;

    // Active drag state
    bool                         m_dragging      = false;
    bool                         m_dragShift     = false;
    glm::ivec3                   m_dragNormal{ 0, 1, 0 };
    glm::vec3                    m_dragAnchorWorld{ 0.0f };
    float                        m_dragStartT    = 0.0f;
    int                          m_dragSteps     = 0;
    std::vector<ExtrudeSeedCell> m_dragCells;

    VoxelBuffer m_previewBuffer;
    glm::ivec3  m_previewOrigin{ 0, 0, 0 };
    uint32_t    m_lastModified = 0;
};

} // namespace voxel
