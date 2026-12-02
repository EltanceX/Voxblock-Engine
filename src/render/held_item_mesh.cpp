#include "render/held_item_mesh.h"
#include "voxel/block_model.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace voxel {

namespace {

constexpr uint32_t NO_TEX_LAYER      = 0xFFFFFFFFu;
constexpr uint32_t FLAG_ALPHA_TEST   = 1u << 0;
constexpr uint32_t FLAG_EMISSIVE     = 1u << 1;
constexpr uint32_t MAX_EXTRUDE_GRID  = 64u;

float srgbChannelToLinear(uint8_t c8) noexcept {
    const float s = static_cast<float>(c8) / 255.0f;
    if (s <= 0.04045f) {
        return s / 12.92f;
    }
    return std::pow((s + 0.055f) / 1.055f, 2.4f);
}

glm::vec4 rgba8SrgbToLinear(uint8_t r, uint8_t g, uint8_t b, uint8_t a) noexcept {
    return {
        srgbChannelToLinear(r),
        srgbChannelToLinear(g),
        srgbChannelToLinear(b),
        static_cast<float>(a) / 255.0f
    };
}

// Emits 2 CCW triangles (6 vertices) for a quad (p0, p1, p2, p3)
void pushQuad(std::vector<HeldItemVertex>& out,
              const glm::vec3&             p0,
              const glm::vec3&             p1,
              const glm::vec3&             p2,
              const glm::vec3&             p3,
              const glm::vec3&             normal,
              const glm::vec4&             color,
              uint32_t                     texLayer,
              uint32_t                     flags) {
    // Standard Vulkan UV mapping: p0=BL(0,1), p1=BR(1,1), p2=TR(1,0), p3=TL(0,0)
    const HeldItemVertex v0{ p0, normal, { 0.0f, 1.0f }, color, texLayer, flags };
    const HeldItemVertex v1{ p1, normal, { 1.0f, 1.0f }, color, texLayer, flags };
    const HeldItemVertex v2{ p2, normal, { 1.0f, 0.0f }, color, texLayer, flags };
    const HeldItemVertex v3{ p3, normal, { 0.0f, 0.0f }, color, texLayer, flags };

    out.push_back(v0);
    out.push_back(v1);
    out.push_back(v2);

    out.push_back(v0);
    out.push_back(v2);
    out.push_back(v3);
}

void buildCubeMesh(const BlockDef& bdef, HeldItemMesh& outMesh) {
    outMesh.poseKind      = HeldItemPoseKind::CubeBlock;
    outMesh.isTransparent = (bdef.renderLayer == BlockRenderLayer::Transparent);
    outMesh.vertices.reserve(36);

    uint32_t flags = 0u;
    if (bdef.renderLayer == BlockRenderLayer::AlphaTest) flags |= FLAG_ALPHA_TEST;
    if (bdef.emission > 0)                               flags |= FLAG_EMISSIVE;

    constexpr float h = 0.5f;
    const glm::vec4 white{ 1.0f, 1.0f, 1.0f, 1.0f };

    // +X (Right)
    pushQuad(outMesh.vertices,
             {  h, -h,  h }, {  h, -h, -h }, {  h,  h, -h }, {  h,  h,  h },
             {  1.0f,  0.0f,  0.0f }, white,
             bdef.faceLayers[static_cast<size_t>(FaceDir::PosX)], flags);
    // -X (Left)
    pushQuad(outMesh.vertices,
             { -h, -h, -h }, { -h, -h,  h }, { -h,  h,  h }, { -h,  h, -h },
             { -1.0f,  0.0f,  0.0f }, white,
             bdef.faceLayers[static_cast<size_t>(FaceDir::NegX)], flags);
    // +Y (Top)
    pushQuad(outMesh.vertices,
             { -h,  h,  h }, {  h,  h,  h }, {  h,  h, -h }, { -h,  h, -h },
             {  0.0f,  1.0f,  0.0f }, white,
             bdef.faceLayers[static_cast<size_t>(FaceDir::PosY)], flags);
    // -Y (Bottom)
    pushQuad(outMesh.vertices,
             { -h, -h, -h }, {  h, -h, -h }, {  h, -h,  h }, { -h, -h,  h },
             {  0.0f, -1.0f,  0.0f }, white,
             bdef.faceLayers[static_cast<size_t>(FaceDir::NegY)], flags);
    // +Z (Front)
    pushQuad(outMesh.vertices,
             { -h, -h,  h }, {  h, -h,  h }, {  h,  h,  h }, { -h,  h,  h },
             {  0.0f,  0.0f,  1.0f }, white,
             bdef.faceLayers[static_cast<size_t>(FaceDir::PosZ)], flags);
    // -Z (Back)
    pushQuad(outMesh.vertices,
             {  h, -h, -h }, { -h, -h, -h }, { -h,  h, -h }, {  h,  h, -h },
             {  0.0f,  0.0f, -1.0f }, white,
             bdef.faceLayers[static_cast<size_t>(FaceDir::NegZ)], flags);
}

void buildExtrudedSpriteMesh(const uint8_t*   srcRgba,
                             uint32_t         srcSize,
                             HeldItemPoseKind poseKind,
                             bool             emissive,
                             HeldItemMesh&    outMesh) {
    if (!srcRgba || srcSize == 0) {
        return;
    }

    // Clamp extrusion grid to at most 64x64 so 128x128 packs stay lightweight on GPU
    const uint32_t       N = std::min(srcSize, MAX_EXTRUDE_GRID);
    std::vector<uint8_t> grid;
    const uint8_t*       px = srcRgba;

    if (N != srcSize) {
        grid.resize(static_cast<size_t>(N) * N * 4u);
        for (uint32_t dy = 0; dy < N; ++dy) {
            const uint32_t sy = (dy * srcSize) / N;
            for (uint32_t dx = 0; dx < N; ++dx) {
                const uint32_t sx = (dx * srcSize) / N;
                const size_t   si = (static_cast<size_t>(sy) * srcSize + sx) * 4u;
                const size_t   di = (static_cast<size_t>(dy) * N + dx) * 4u;
                grid[di + 0] = srcRgba[si + 0];
                grid[di + 1] = srcRgba[si + 1];
                grid[di + 2] = srcRgba[si + 2];
                grid[di + 3] = srcRgba[si + 3];
            }
        }
        px = grid.data();
    }

    auto pixelAt = [&](int x, int y) -> const uint8_t* {
        const size_t idx = (static_cast<size_t>(y) * N + static_cast<size_t>(x)) * 4u;
        return px + idx;
    };

    auto isOpaque = [&](int x, int y) -> bool {
        if (x < 0 || y < 0 || x >= static_cast<int>(N) || y >= static_cast<int>(N)) {
            return false;
        }
        return pixelAt(x, y)[3] >= 128u;
    };

    auto sameOpaqueRgb = [&](int x0, int y0, int x1, int y1) -> bool {
        if (!isOpaque(x0, y0) || !isOpaque(x1, y1)) return false;
        const uint8_t* a = pixelAt(x0, y0);
        const uint8_t* b = pixelAt(x1, y1);
        return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
    };

    // Match Minecraft's ItemModelGenerator: X/Y pixel grid preserves full sprite resolution (16/32/64),
    // while Z extrusion thickness stays at canonical 1/16 block (from.z=7.5 to to.z=8.5) so 32x/64x
    // resource packs retain Minecraft's chunky 3D held-item silhouette instead of becoming paper-thin.
    constexpr float MC_EXTRUDE_THICKNESS = 1.0f / 16.0f;
    const float     cell  = 1.0f / static_cast<float>(N);
    const float     halfT = 0.5f * MC_EXTRUDE_THICKNESS;
    const uint32_t  flags = emissive ? FLAG_EMISSIVE : 0u;

    outMesh.poseKind      = poseKind;
    outMesh.isTransparent = false;
    outMesh.extrudedGridN = N;
    outMesh.extrudedThick = MC_EXTRUDE_THICKNESS;
    outMesh.vertices.reserve(static_cast<size_t>(N) * N * 12u);

    // 1. Front (+Z) & Back (-Z) faces with horizontal run-length merging for identical opaque pixels
    for (int y = 0; y < static_cast<int>(N); ++y) {
        const float yTop = 0.5f - static_cast<float>(y) * cell;
        const float yBot = yTop - cell;

        int x = 0;
        while (x < static_cast<int>(N)) {
            if (!isOpaque(x, y)) {
                ++x;
                continue;
            }
            int runEnd = x + 1;
            while (runEnd < static_cast<int>(N) && sameOpaqueRgb(x, y, runEnd, y)) {
                ++runEnd;
            }

            const uint8_t*  p   = pixelAt(x, y);
            const glm::vec4 col = rgba8SrgbToLinear(p[0], p[1], p[2], 255u);
            const float     x0  = -0.5f + static_cast<float>(x) * cell;
            const float     x1  = -0.5f + static_cast<float>(runEnd) * cell;

            // Front (+Z)
            pushQuad(outMesh.vertices,
                     { x0, yBot,  halfT }, { x1, yBot,  halfT }, { x1, yTop,  halfT }, { x0, yTop,  halfT },
                     { 0.0f, 0.0f, 1.0f }, col, NO_TEX_LAYER, flags);
            // Back (-Z)
            pushQuad(outMesh.vertices,
                     { x1, yBot, -halfT }, { x0, yBot, -halfT }, { x0, yTop, -halfT }, { x1, yTop, -halfT },
                     { 0.0f, 0.0f, -1.0f }, col, NO_TEX_LAYER, flags);

            x = runEnd;
        }
    }

    // 2. Perimeter 1-pixel thickness side skirts (+X, -X, +Y, -Y) wherever an opaque pixel borders transparency
    for (int y = 0; y < static_cast<int>(N); ++y) {
        const float yTop = 0.5f - static_cast<float>(y) * cell;
        const float yBot = yTop - cell;

        for (int x = 0; x < static_cast<int>(N); ++x) {
            if (!isOpaque(x, y)) continue;

            const uint8_t*  p   = pixelAt(x, y);
            const glm::vec4 col = rgba8SrgbToLinear(p[0], p[1], p[2], 255u);
            const float     x0  = -0.5f + static_cast<float>(x) * cell;
            const float     x1  = x0 + cell;

            // Right edge (+X)
            if (!isOpaque(x + 1, y)) {
                pushQuad(outMesh.vertices,
                         { x1, yBot,  halfT }, { x1, yBot, -halfT }, { x1, yTop, -halfT }, { x1, yTop,  halfT },
                         { 1.0f, 0.0f, 0.0f }, col, NO_TEX_LAYER, flags);
            }
            // Left edge (-X)
            if (!isOpaque(x - 1, y)) {
                pushQuad(outMesh.vertices,
                         { x0, yBot, -halfT }, { x0, yBot,  halfT }, { x0, yTop,  halfT }, { x0, yTop, -halfT },
                         { -1.0f, 0.0f, 0.0f }, col, NO_TEX_LAYER, flags);
            }
            // Top edge (+Y, image y - 1 is above)
            if (!isOpaque(x, y - 1)) {
                pushQuad(outMesh.vertices,
                         { x0, yTop,  halfT }, { x1, yTop,  halfT }, { x1, yTop, -halfT }, { x0, yTop, -halfT },
                         { 0.0f, 1.0f, 0.0f }, col, NO_TEX_LAYER, flags);
            }
            // Bottom edge (-Y, image y + 1 is below)
            if (!isOpaque(x, y + 1)) {
                pushQuad(outMesh.vertices,
                         { x0, yBot, -halfT }, { x1, yBot, -halfT }, { x1, yBot,  halfT }, { x0, yBot,  halfT },
                         { 0.0f, -1.0f, 0.0f }, col, NO_TEX_LAYER, flags);
            }
        }
    }
}

} // namespace

HeldItemMesh buildHeldItemMesh(ItemId                 itemId,
                               const ItemRegistry&    items,
                               const BlockRegistry&   blocks,
                               const TexturePackData& packData) {
    HeldItemMesh mesh{};
    if (itemId == Item::None || itemId >= items.count()) {
        return mesh;
    }

    const ItemDef& idef = items.get(itemId);
    if (idef.kind == ItemKind::Block) {
        const BlockDef& bdef = blocks.get(idef.blockId);
        if (bdef.id == Block::Air || bdef.renderLayer == BlockRenderLayer::None) {
            return mesh;
        }
        if (bdef.shape == BlockShape::Cube) {
            buildCubeMesh(bdef, mesh);
            return mesh;
        }
        if (BlockModel::usesIsometricModelIcon(bdef.shape)) {
            BlockDef previewDef = bdef;
            if (previewDef.shape == BlockShape::Stairs) {
                previewDef.state.facing = HorizontalFacing::East;
                previewDef.state.half   = BlockHalf::Bottom;
            } else if (previewDef.shape == BlockShape::Lantern) {
                previewDef.state.hanging = false;
            }
            std::vector<ModelQuad> quads;
            BlockModel::buildQuads(previewDef, quads);
            mesh.poseKind      = HeldItemPoseKind::CubeBlock;
            mesh.isTransparent = (bdef.renderLayer == BlockRenderLayer::Transparent);
            mesh.vertices.reserve(quads.size() * 6u);
            const glm::vec4 white{ 1.0f, 1.0f, 1.0f, 1.0f };
            for (const ModelQuad& q : quads) {
                uint32_t hFlags = 0u;
                if ((q.flags & VERTEX_FLAG_ALPHA_TEST) != 0u) hFlags |= FLAG_ALPHA_TEST;
                if ((q.flags & VERTEX_FLAG_EMISSIVE) != 0u)   hFlags |= FLAG_EMISSIVE;
                const glm::vec3 o{ 0.5f, 0.5f, 0.5f };
                const HeldItemVertex v0{ q.pos[0] - o, q.normal, q.uv[0], white, q.texLayer, hFlags };
                const HeldItemVertex v1{ q.pos[1] - o, q.normal, q.uv[1], white, q.texLayer, hFlags };
                const HeldItemVertex v2{ q.pos[2] - o, q.normal, q.uv[2], white, q.texLayer, hFlags };
                const HeldItemVertex v3{ q.pos[3] - o, q.normal, q.uv[3], white, q.texLayer, hFlags };
                mesh.vertices.push_back(v0);
                mesh.vertices.push_back(v1);
                mesh.vertices.push_back(v2);
                mesh.vertices.push_back(v0);
                mesh.vertices.push_back(v2);
                mesh.vertices.push_back(v3);
            }
            return mesh;
        }

        // CrossQuad blocks (Torch, ShortGrass, Flowers, SugarCane) -> 1-pixel-thick extruded sprite from TexturePackData
        const uint16_t layer  = bdef.faceLayers[static_cast<size_t>(FaceDir::PosX)];
        const size_t   stride = static_cast<size_t>(packData.tileSize) * packData.tileSize * 4u;
        const size_t   offset = static_cast<size_t>(layer) * stride;
        if (packData.tileSize > 0 && layer < packData.layerCount && offset + stride <= packData.pixels.size()) {
            buildExtrudedSpriteMesh(packData.pixels.data() + offset,
                                    packData.tileSize,
                                    HeldItemPoseKind::FlatItem2D,
                                    bdef.emission > 0,
                                    mesh);
        }
        return mesh;
    }

    if (idef.kind == ItemKind::Tool || idef.kind == ItemKind::Material) {
        const auto* px = items.iconPixels2D(itemId);
        if (px && !px->empty()) {
            const uint32_t sz = items.iconSize2D(itemId);
            if (px->size() >= static_cast<size_t>(sz) * sz * 4u) {
                // Match Minecraft's item/handheld vs item/generated first-person classification
                const bool isHandheld =
                    idef.namespacedId == "engine:diamond_pickaxe" ||
                    idef.namespacedId == "engine:diamond_shovel"  ||
                    idef.namespacedId == "engine:diamond_axe"     ||
                    idef.namespacedId == "engine:diamond_sword"   ||
                    idef.namespacedId == "engine:brush"           ||
                    idef.namespacedId == "engine:stick";
                const HeldItemPoseKind pose = isHandheld
                    ? HeldItemPoseKind::Tool2D
                    : HeldItemPoseKind::FlatItem2D;
                buildExtrudedSpriteMesh(px->data(), sz, pose, false, mesh);
            }
        }
    }

    return mesh;
}

} // namespace voxel
