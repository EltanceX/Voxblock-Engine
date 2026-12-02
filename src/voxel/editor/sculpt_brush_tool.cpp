#include "voxel/editor/sculpt_brush_tool.h"

namespace voxel {

void SculptBrushTool::onUpdate(const EditorFrameInput& input, EditorContext& ctx) {
    m_editor.update(input.dt,
                    input.hoverHit,
                    input.lmbDown,
                    input.shiftDown,
                    input.altDown,
                    input.allowStartAction,
                    input.activeHotbarBlock,
                    ctx.registry,
                    ctx.world,
                    ctx.history,
                    &ctx.mask,
                    &ctx.palette,
                    &ctx.selection,
                    &ctx.symmetry);
}

} // namespace voxel
