#include "render/icon_atlas.h"
#include "assets/block_registry.h"
#include "assets/item_registry.h"
#include "assets/texture_pack.h"
#include "core/log.h"
#include "render/vk_buffer.h"
#include "render/vk_context.h"
#include "voxel/block_model.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

namespace voxel {

namespace {

constexpr uint32_t ICON_N = IconAtlas::ICON_SIZE; // 64
using IconCanvas = std::array<uint8_t, ICON_N * ICON_N * 4u>;

struct Rgba8 {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    uint8_t a = 0;
};

inline Rgba8 sampleTileNearest(const uint8_t* tilePixels, uint32_t tileSize, float u, float v) noexcept {
    if (!tilePixels || tileSize == 0) return { 245, 30, 235, 255 };
    const int tx = std::clamp(static_cast<int>(std::floor(u * static_cast<float>(tileSize))),
                              0, static_cast<int>(tileSize) - 1);
    const int ty = std::clamp(static_cast<int>(std::floor(v * static_cast<float>(tileSize))),
                              0, static_cast<int>(tileSize) - 1);
    const size_t idx = (static_cast<size_t>(ty) * tileSize + static_cast<size_t>(tx)) * 4u;
    return { tilePixels[idx + 0], tilePixels[idx + 1], tilePixels[idx + 2], tilePixels[idx + 3] };
}

inline Rgba8 sampleTileBilinear(const uint8_t* tilePixels, uint32_t tileSize, float u, float v) noexcept {
    if (!tilePixels || tileSize == 0) return { 245, 30, 235, 255 };
    const float fx = u * static_cast<float>(tileSize) - 0.5f;
    const float fy = v * static_cast<float>(tileSize) - 0.5f;
    const int   x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, static_cast<int>(tileSize) - 1);
    const int   y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, static_cast<int>(tileSize) - 1);
    const int   x1 = std::clamp(x0 + 1, 0, static_cast<int>(tileSize) - 1);
    const int   y1 = std::clamp(y0 + 1, 0, static_cast<int>(tileSize) - 1);
    const float tx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);
    const float ty = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);

    const size_t i00 = (static_cast<size_t>(y0) * tileSize + static_cast<size_t>(x0)) * 4u;
    const size_t i10 = (static_cast<size_t>(y0) * tileSize + static_cast<size_t>(x1)) * 4u;
    const size_t i01 = (static_cast<size_t>(y1) * tileSize + static_cast<size_t>(x0)) * 4u;
    const size_t i11 = (static_cast<size_t>(y1) * tileSize + static_cast<size_t>(x1)) * 4u;

    auto lerpCh = [&](int c) -> uint8_t {
        const float top = static_cast<float>(tilePixels[i00 + c]) * (1.0f - tx) +
                          static_cast<float>(tilePixels[i10 + c]) * tx;
        const float bot = static_cast<float>(tilePixels[i01 + c]) * (1.0f - tx) +
                          static_cast<float>(tilePixels[i11 + c]) * tx;
        return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(top * (1.0f - ty) + bot * ty)), 0, 255));
    };
    return { lerpCh(0), lerpCh(1), lerpCh(2), lerpCh(3) };
}

inline Rgba8 sampleTile(const uint8_t* tilePixels, uint32_t tileSize, float u, float v, bool smooth) noexcept {
    return smooth ? sampleTileBilinear(tilePixels, tileSize, u, v)
                  : sampleTileNearest(tilePixels, tileSize, u, v);
}

inline Rgba8 shadeRgba(Rgba8 c, float shade, bool alphaTest) noexcept {
    if (alphaTest && c.a < 128u) {
        return { 0, 0, 0, 0 };
    }
    const auto scale = [&](uint8_t ch) -> uint8_t {
        return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(static_cast<float>(ch) * shade)), 0, 255));
    };
    return { scale(c.r), scale(c.g), scale(c.b), alphaTest ? static_cast<uint8_t>(255) : c.a };
}

inline void blendPixelOver(IconCanvas& canvas, int x, int y, Rgba8 src) noexcept {
    if (src.a == 0 || x < 0 || y < 0 || x >= static_cast<int>(ICON_N) || y >= static_cast<int>(ICON_N)) return;
    const size_t i = (static_cast<size_t>(y) * ICON_N + static_cast<size_t>(x)) * 4u;
    if (src.a == 255 || canvas[i + 3] == 0) {
        canvas[i + 0] = src.r;
        canvas[i + 1] = src.g;
        canvas[i + 2] = src.b;
        canvas[i + 3] = src.a;
        return;
    }

    const float sa   = static_cast<float>(src.a) / 255.0f;
    const float da   = static_cast<float>(canvas[i + 3]) / 255.0f;
    const float outA = sa + da * (1.0f - sa);
    if (outA <= 1e-5f) return;

    auto blendCh = [&](uint8_t sc, uint8_t dc) -> uint8_t {
        const float v = (static_cast<float>(sc) * sa + static_cast<float>(dc) * da * (1.0f - sa)) / outA;
        return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 255));
    };
    canvas[i + 0] = blendCh(src.r, canvas[i + 0]);
    canvas[i + 1] = blendCh(src.g, canvas[i + 1]);
    canvas[i + 2] = blendCh(src.b, canvas[i + 2]);
    canvas[i + 3] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(outA * 255.0f)), 0, 255));
}

const uint8_t* getPackLayerPixels(const TexturePackData& packData, uint16_t layer) noexcept {
    if (packData.tileSize == 0 || layer >= packData.layerCount) return nullptr;
    const size_t stride = static_cast<size_t>(packData.tileSize) * packData.tileSize * 4u;
    const size_t offset = static_cast<size_t>(layer) * stride;
    if (offset + stride > packData.pixels.size()) return nullptr;
    return packData.pixels.data() + offset;
}

// Adds a crisp 1px subtle dark contour around opaque/semi-transparent icon silhouettes so bright
// blocks (Snow/Calcite/Diorite) remain cleanly readable on any slot background.
void applySubtleOutline(IconCanvas& canvas, uint8_t outlineAlpha) {
    IconCanvas copy = canvas;
    for (int y = 0; y < static_cast<int>(ICON_N); ++y) {
        for (int x = 0; x < static_cast<int>(ICON_N); ++x) {
            const size_t i = (static_cast<size_t>(y) * ICON_N + static_cast<size_t>(x)) * 4u;
            if (copy[i + 3] > 0) continue;

            bool touchesSolid = false;
            constexpr int kOff[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
            for (const auto& o : kOff) {
                const int nx = x + o[0];
                const int ny = y + o[1];
                if (nx < 0 || ny < 0 || nx >= static_cast<int>(ICON_N) || ny >= static_cast<int>(ICON_N)) continue;
                const size_t ni = (static_cast<size_t>(ny) * ICON_N + static_cast<size_t>(nx)) * 4u;
                if (copy[ni + 3] >= 64u) {
                    touchesSolid = true;
                    break;
                }
            }
            if (touchesSolid) {
                canvas[i + 0] = 10;
                canvas[i + 1] = 12;
                canvas[i + 2] = 16;
                canvas[i + 3] = outlineAlpha;
            }
        }
    }
}

// Bake a 64x64 3D isometric Minecraft-style cube from the block's top/left/right textures.
// Geometry (pixel centers in 64x64):
//   T=(32,7), R=(56,19), C=(32,31), L=(8,19), LB=(8,45), B=(32,57), RB=(56,45)
void bakeIsometricCube64(const BlockDef&        def,
                         const TexturePackData& packData,
                         IconCanvas&            outCanvas) {
    outCanvas.fill(0u);

    const uint32_t tileSize = packData.tileSize;
    const uint8_t* topPx    = getPackLayerPixels(packData, def.faceLayers[static_cast<size_t>(FaceDir::PosY)]);
    const uint8_t* leftPx   = getPackLayerPixels(packData, def.faceLayers[static_cast<size_t>(FaceDir::PosZ)]);
    const uint8_t* rightPx  = getPackLayerPixels(packData, def.faceLayers[static_cast<size_t>(FaceDir::PosX)]);
    const uint8_t* botPx    = getPackLayerPixels(packData, def.faceLayers[static_cast<size_t>(FaceDir::NegY)]);

    const bool isAlphaTest   = (def.renderLayer == BlockRenderLayer::AlphaTest);
    const bool isTransparent = (def.renderLayer == BlockRenderLayer::Transparent);
    const bool isEmissive    = (def.emission > 0);
    const bool smoothSample  = (packData.filter == TextureFilterMode::Linear) || (tileSize > 48u);

    const float shadeTop   = isEmissive ? 1.05f : 1.00f;
    const float shadeLeft  = isEmissive ? 0.96f : 0.82f;
    const float shadeRight = isEmissive ? 0.90f : 0.64f;

    constexpr float kCx = 32.0f;
    constexpr float kTy = 7.0f;
    constexpr float kDx = 24.0f; // Half horizontal span
    constexpr float kDy = 12.0f; // Half diamond vertical span
    constexpr float kH  = 26.0f; // Vertical side face height

    // Pass 0 (transparent cubes like Water/Ice/Glass only): draw faint back/bottom interior faces
    // so the translucent cube shows authentic 3D depth through its front faces.
    if (isTransparent) {
        const float backAlphaScale = 0.55f;
        for (int y = 0; y < static_cast<int>(ICON_N); ++y) {
            const float py = static_cast<float>(y) + 0.5f;
            for (int x = 0; x < static_cast<int>(ICON_N); ++x) {
                const float px = static_cast<float>(x) + 0.5f;

                // Bottom diamond (shifted down by kH from top diamond)
                const float exB = px - kCx;
                const float eyB = py - (kTy + kH);
                const float uB  = 0.5f * (eyB / kDy + exB / kDx);
                const float vB  = 0.5f * (eyB / kDy - exB / kDx);
                if (uB >= 0.0f && uB < 1.0f && vB >= 0.0f && vB < 1.0f) {
                    Rgba8 c = shadeRgba(sampleTile(botPx ? botPx : topPx, tileSize, uB, vB, smoothSample), 0.52f, false);
                    c.a     = static_cast<uint8_t>(static_cast<float>(c.a) * backAlphaScale);
                    blendPixelOver(outCanvas, x, y, c);
                }

                // Back-left interior wall: x in [8..32], top edge from L=(8,19) up to T=(32,7)
                if (px >= (kCx - kDx) && px < kCx) {
                    const float u = (px - (kCx - kDx)) / kDx;
                    const float yTop = (kTy + kDy) - u * kDy;
                    const float v = (py - yTop) / kH;
                    if (v >= 0.0f && v < 1.0f) {
                        Rgba8 c = shadeRgba(sampleTile(rightPx, tileSize, u, v, smoothSample), 0.58f, false);
                        c.a     = static_cast<uint8_t>(static_cast<float>(c.a) * backAlphaScale);
                        blendPixelOver(outCanvas, x, y, c);
                    }
                }
                // Back-right interior wall: x in [32..56], top edge from T=(32,7) down to R=(56,19)
                if (px >= kCx && px < (kCx + kDx)) {
                    const float u = (px - kCx) / kDx;
                    const float yTop = kTy + u * kDy;
                    const float v = (py - yTop) / kH;
                    if (v >= 0.0f && v < 1.0f) {
                        Rgba8 c = shadeRgba(sampleTile(leftPx, tileSize, u, v, smoothSample), 0.65f, false);
                        c.a     = static_cast<uint8_t>(static_cast<float>(c.a) * backAlphaScale);
                        blendPixelOver(outCanvas, x, y, c);
                    }
                }
            }
        }
    }

    // Pass 1: Front 3 visible faces (Top, Left, Right) — mutually disjoint analytically!
    for (int y = 0; y < static_cast<int>(ICON_N); ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        for (int x = 0; x < static_cast<int>(ICON_N); ++x) {
            const float px = static_cast<float>(x) + 0.5f;

            // 1) Top face diamond: P(u,v) = T + u*(R-T) + v*(L-T)
            const float ex = px - kCx;
            const float ey = py - kTy;
            const float uT = 0.5f * (ey / kDy + ex / kDx);
            const float vT = 0.5f * (ey / kDy - ex / kDx);
            if (uT >= 0.0f && uT < 1.0f && vT >= 0.0f && vT < 1.0f) {
                const Rgba8 c = shadeRgba(sampleTile(topPx, tileSize, uT, vT, smoothSample), shadeTop, isAlphaTest);
                blendPixelOver(outCanvas, x, y, c);
                continue;
            }

            // 2) Left front face: x in [8..32), top edge from L=(8,19) down to C=(32,31)
            if (px >= (kCx - kDx) && px < kCx) {
                const float u    = (px - (kCx - kDx)) / kDx;
                const float yTop = (kTy + kDy) + u * kDy;
                const float v    = (py - yTop) / kH;
                if (v >= 0.0f && v < 1.0f) {
                    const Rgba8 c = shadeRgba(sampleTile(leftPx, tileSize, u, v, smoothSample), shadeLeft, isAlphaTest);
                    blendPixelOver(outCanvas, x, y, c);
                    continue;
                }
            }

            // 3) Right front face: x in [32..56), top edge from C=(32,31) up to R=(56,19)
            if (px >= kCx && px < (kCx + kDx)) {
                const float u    = (px - kCx) / kDx;
                const float yTop = (kTy + 2.0f * kDy) - u * kDy;
                const float v    = (py - yTop) / kH;
                if (v >= 0.0f && v < 1.0f) {
                    const Rgba8 c = shadeRgba(sampleTile(rightPx, tileSize, u, v, smoothSample), shadeRight, isAlphaTest);
                    blendPixelOver(outCanvas, x, y, c);
                    continue;
                }
            }
        }
    }

    applySubtleOutline(outCanvas, isTransparent ? 95u : 135u);
}

// Offline Z-buffered 64x64 isometric rasterizer for arbitrary Box-Element BlockModels (Stairs, Slabs, etc.).
void bakeIsometricModel64(const BlockDef& bdef, const TexturePackData& packData, IconCanvas& outCanvas) {
    outCanvas.fill(0u);

    BlockDef previewDef = bdef;
    if (previewDef.shape == BlockShape::Stairs) {
        // Orient step ascending toward -X/+Z so both stair treads and risers read crisply in 3/4 isometric view
        previewDef.state.facing = HorizontalFacing::West;
        previewDef.state.half   = BlockHalf::Bottom;
    }

    std::vector<ModelQuad> quads;
    BlockModel::buildQuads(previewDef, quads);
    if (quads.empty()) return;

    const bool     isAlphaTest   = (bdef.renderLayer == BlockRenderLayer::AlphaTest);
    const bool     isTransparent = (bdef.renderLayer == BlockRenderLayer::Transparent);
    const bool     smoothSample  = (packData.filter == TextureFilterMode::Linear);
    const uint32_t tileSize      = packData.tileSize;

    // Exact isometric projection matching bakeIsometricCube64:
    // Camera looks from (+X, +Y, +Z) -> (-1, -1, -1):
    //   screenX = 32 + (x - z) * 24
    //   screenY = 32 - (y - 0.5) * 28 + (x + z - 1.0) * 12
    //   depth   = x + y + z (larger = closer to camera)
    auto project = [](const glm::vec3& p) noexcept -> glm::vec3 {
        const float sx = 32.0f + (p.x - p.z) * 24.0f;
        const float sy = 32.0f - (p.y - 0.5f) * 27.0f + ((p.x + p.z) - 1.0f) * 12.0f;
        const float sz = p.x + p.y + p.z;
        return { sx, sy, sz };
    };

    const glm::vec3 viewDir = glm::normalize(glm::vec3(1.0f, 0.85f, 1.0f));
    std::array<float, ICON_N * ICON_N> zbuf{};
    zbuf.fill(-1e9f);

    auto shadeForDir = [&](FaceDir dir) noexcept -> float {
        if (bdef.emission > 0) return 1.0f;
        switch (dir) {
            case FaceDir::PosY: return 1.00f;
            case FaceDir::PosZ: return 0.82f;
            case FaceDir::PosX: return 0.68f;
            case FaceDir::NegZ: return 0.78f;
            case FaceDir::NegX: return 0.74f;
            case FaceDir::NegY: return 0.56f;
        }
        return 0.85f;
    };

    auto rasterTri = [&](const glm::vec3& a, const glm::vec2& uva,
                         const glm::vec3& b, const glm::vec2& uvb,
                         const glm::vec3& c, const glm::vec2& uvc,
                         const uint8_t* tilePx, float shade) {
        const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        if (std::abs(area) < 1e-4f) return;
        const float invArea = 1.0f / area;

        const int minX = std::clamp(static_cast<int>(std::floor(std::min({ a.x, b.x, c.x }))), 0, static_cast<int>(ICON_N) - 1);
        const int maxX = std::clamp(static_cast<int>(std::ceil(std::max({ a.x, b.x, c.x }))),  0, static_cast<int>(ICON_N) - 1);
        const int minY = std::clamp(static_cast<int>(std::floor(std::min({ a.y, b.y, c.y }))), 0, static_cast<int>(ICON_N) - 1);
        const int maxY = std::clamp(static_cast<int>(std::ceil(std::max({ a.y, b.y, c.y }))),  0, static_cast<int>(ICON_N) - 1);

        for (int py = minY; py <= maxY; ++py) {
            const float fy = static_cast<float>(py) + 0.5f;
            for (int px = minX; px <= maxX; ++px) {
                const float fx = static_cast<float>(px) + 0.5f;
                const float w0 = ((b.x - fx) * (c.y - fy) - (b.y - fy) * (c.x - fx)) * invArea;
                const float w1 = ((c.x - fx) * (a.y - fy) - (c.y - fy) * (a.x - fx)) * invArea;
                const float w2 = 1.0f - w0 - w1;
                if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;

                const float z = w0 * a.z + w1 * b.z + w2 * c.z;
                const size_t zi = static_cast<size_t>(py) * ICON_N + static_cast<size_t>(px);
                if (z < zbuf[zi] - 1e-4f) continue;

                const float u = std::clamp(w0 * uva.x + w1 * uvb.x + w2 * uvc.x, 0.0f, 0.9999f);
                const float v = std::clamp(w0 * uva.y + w1 * uvb.y + w2 * uvc.y, 0.0f, 0.9999f);
                const Rgba8 col = shadeRgba(sampleTile(tilePx, tileSize, u, v, smoothSample), shade, isAlphaTest);
                if (col.a == 0u) continue;

                zbuf[zi] = z;
                const size_t di = zi * 4u;
                outCanvas[di + 0] = col.r;
                outCanvas[di + 1] = col.g;
                outCanvas[di + 2] = col.b;
                outCanvas[di + 3] = col.a;
            }
        }
    };

    for (const ModelQuad& q : quads) {
        if (glm::dot(q.normal, viewDir) <= 0.0f) continue;
        const uint8_t* tilePx = getPackLayerPixels(packData, q.texLayer);
        const float    shade  = shadeForDir(q.shadeDir);
        const glm::vec3 p0 = project(q.pos[0]);
        const glm::vec3 p1 = project(q.pos[1]);
        const glm::vec3 p2 = project(q.pos[2]);
        const glm::vec3 p3 = project(q.pos[3]);
        rasterTri(p0, q.uv[0], p1, q.uv[1], p2, q.uv[2], tilePx, shade);
        rasterTri(p0, q.uv[0], p2, q.uv[2], p3, q.uv[3], tilePx, shade);
    }

    applySubtleOutline(outCanvas, isTransparent ? 95u : 135u);
}

// Bake a 64x64 2D flat icon (48x48 centered at offset 8,8) with subtle shadow.
void bakeFlatIcon64(const uint8_t* srcRgba, uint32_t srcSize, bool smoothSample, IconCanvas& outCanvas) {
    outCanvas.fill(0u);
    if (!srcRgba || srcSize == 0) return;

    constexpr int kScaled = 48;
    constexpr int kOffset = (static_cast<int>(ICON_N) - kScaled) / 2; // 8
    const bool    smooth  = smoothSample || (srcSize > static_cast<uint32_t>(kScaled));

    // Soft drop shadow at (+2, +2)
    for (int dy = 0; dy < kScaled; ++dy) {
        const float v = (static_cast<float>(dy) + 0.5f) / static_cast<float>(kScaled);
        for (int dx = 0; dx < kScaled; ++dx) {
            const float u = (static_cast<float>(dx) + 0.5f) / static_cast<float>(kScaled);
            const Rgba8 c = sampleTile(srcRgba, srcSize, u, v, smooth);
            if (c.a >= 64u) {
                blendPixelOver(outCanvas, kOffset + dx + 2, kOffset + dy + 2, { 0, 0, 0, 90 });
            }
        }
    }

    // Foreground blit (nearest for crisp pixel-art, bilinear for stylized linear / >48px icons)
    for (int dy = 0; dy < kScaled; ++dy) {
        const float v = (static_cast<float>(dy) + 0.5f) / static_cast<float>(kScaled);
        for (int dx = 0; dx < kScaled; ++dx) {
            const float u = (static_cast<float>(dx) + 0.5f) / static_cast<float>(kScaled);
            const Rgba8 c = sampleTile(srcRgba, srcSize, u, v, smooth);
            blendPixelOver(outCanvas, kOffset + dx, kOffset + dy, c);
        }
    }
}

void blitCanvasToAtlas(std::vector<uint8_t>& atlasPixels, uint16_t slot, const IconCanvas& canvas) {
    const uint32_t s   = static_cast<uint32_t>(slot) % IconAtlas::MAX_SLOTS;
    const uint32_t col = s % IconAtlas::GRID_COLS;
    const uint32_t row = s / IconAtlas::GRID_COLS;
    const uint32_t ox  = col * IconAtlas::ICON_SIZE;
    const uint32_t oy  = row * IconAtlas::ICON_SIZE;

    for (uint32_t y = 0; y < IconAtlas::ICON_SIZE; ++y) {
        const size_t srcOff = static_cast<size_t>(y) * IconAtlas::ICON_SIZE * 4u;
        const size_t dstOff = (static_cast<size_t>(oy + y) * IconAtlas::ATLAS_DIM + ox) * 4u;
        std::memcpy(atlasPixels.data() + dstOff, canvas.data() + srcOff, IconAtlas::ICON_SIZE * 4u);
    }
}

} // namespace

IconAtlas::~IconAtlas() {
    shutdown();
}

bool IconAtlas::init(const VulkanContext&     ctx,
                     const ImmediateUploader& uploader,
                     const BlockRegistry&     blocks,
                     const TexturePackData&   packData,
                     const ItemRegistry&      items) {
    shutdown();
    m_ctx = &ctx;

    const auto tStart = std::chrono::steady_clock::now();

    std::vector<uint8_t> atlasPixels(static_cast<size_t>(ATLAS_DIM) * ATLAS_DIM * 4u, 0u);
    IconCanvas canvas{};
    uint32_t baked3D = 0;
    uint32_t baked2D = 0;

    const bool smoothFlat = (packData.filter == TextureFilterMode::Linear);
    const size_t itemCount = std::min<size_t>(items.count(), MAX_SLOTS);
    for (ItemId iid = 1; iid < itemCount; ++iid) {
        const ItemDef& def = items.get(iid);
        if (def.kind == ItemKind::Block) {
            const BlockDef& bdef = blocks.get(def.blockId);
            if (bdef.shape == BlockShape::Cube) {
                bakeIsometricCube64(bdef, packData, canvas);
                ++baked3D;
            } else if (bdef.shape == BlockShape::Slab || bdef.shape == BlockShape::Stairs) {
                bakeIsometricModel64(bdef, packData, canvas);
                ++baked3D;
            } else {
                const uint8_t* flatPx = getPackLayerPixels(packData, bdef.faceLayers[static_cast<size_t>(FaceDir::PosX)]);
                bakeFlatIcon64(flatPx, packData.tileSize, smoothFlat, canvas);
                ++baked2D;
            }
            blitCanvasToAtlas(atlasPixels, def.atlasSlot, canvas);
        } else if (def.kind == ItemKind::Tool || def.kind == ItemKind::Material) {
            const auto* px2d = items.iconPixels2D(iid);
            if (px2d && !px2d->empty()) {
                bakeFlatIcon64(px2d->data(), items.iconSize2D(iid), smoothFlat, canvas);
                blitCanvasToAtlas(atlasPixels, def.atlasSlot, canvas);
                ++baked2D;
            }
        }
    }
    m_bakedIconCount = baked3D + baked2D;

    // Upload 1024x1024 RGBA8_SRGB atlas to GPU device-local VkImage
    VkImageCreateInfo imageInfo{};
    imageInfo.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType     = VK_IMAGE_TYPE_2D;
    imageInfo.format        = VK_FORMAT_R8G8B8A8_SRGB;
    imageInfo.extent        = { ATLAS_DIM, ATLAS_DIM, 1 };
    imageInfo.mipLevels     = 1;
    imageInfo.arrayLayers   = 1;
    imageInfo.samples       = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling        = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage         = VMA_MEMORY_USAGE_AUTO;
    allocInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

    if (vmaCreateImage(ctx.allocator(), &imageInfo, &allocInfo,
                       &m_image, &m_allocation, nullptr) != VK_SUCCESS) {
        log::error("IconAtlas: failed to create VkImage");
        shutdown();
        return false;
    }

    AllocatedBuffer staging = createBuffer(
        ctx.allocator(), atlasPixels.size(),
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VMA_MEMORY_USAGE_AUTO,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    if (!staging.buffer || !staging.mapped) {
        shutdown();
        return false;
    }
    std::memcpy(staging.mapped, atlasPixels.data(), atlasPixels.size());

    const bool uploaded = uploader.submit([&](VkCommandBuffer cmd) {
        VkImageMemoryBarrier2 toTransfer{};
        toTransfer.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        toTransfer.srcStageMask                    = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
        toTransfer.srcAccessMask                   = 0;
        toTransfer.dstStageMask                    = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        toTransfer.dstAccessMask                   = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        toTransfer.oldLayout                       = VK_IMAGE_LAYOUT_UNDEFINED;
        toTransfer.newLayout                       = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image                           = m_image;
        toTransfer.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        toTransfer.subresourceRange.baseMipLevel   = 0;
        toTransfer.subresourceRange.levelCount     = 1;
        toTransfer.subresourceRange.baseArrayLayer = 0;
        toTransfer.subresourceRange.layerCount     = 1;

        VkDependencyInfo dep1{};
        dep1.sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep1.imageMemoryBarrierCount = 1;
        dep1.pImageMemoryBarriers    = &toTransfer;
        vkCmdPipelineBarrier2(cmd, &dep1);

        VkBufferImageCopy region{};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1;
        region.imageExtent                 = { ATLAS_DIM, ATLAS_DIM, 1 };
        vkCmdCopyBufferToImage(cmd, staging.buffer, m_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        VkImageMemoryBarrier2 toShaderRead = toTransfer;
        toShaderRead.srcStageMask  = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        toShaderRead.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        toShaderRead.dstStageMask  = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        toShaderRead.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        toShaderRead.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toShaderRead.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkDependencyInfo dep2{};
        dep2.sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep2.imageMemoryBarrierCount = 1;
        dep2.pImageMemoryBarriers    = &toShaderRead;
        vkCmdPipelineBarrier2(cmd, &dep2);
    });

    destroyBuffer(ctx.allocator(), staging);
    if (!uploaded) {
        shutdown();
        return false;
    }

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image                           = m_image;
    viewInfo.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format                          = VK_FORMAT_R8G8B8A8_SRGB;
    viewInfo.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
    viewInfo.subresourceRange.baseMipLevel   = 0;
    viewInfo.subresourceRange.levelCount     = 1;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount     = 1;

    if (vkCreateImageView(ctx.device(), &viewInfo, nullptr, &m_imageView) != VK_SUCCESS) {
        log::error("IconAtlas: failed to create VkImageView");
        shutdown();
        return false;
    }

    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType            = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter        = VK_FILTER_NEAREST;
    samplerInfo.minFilter        = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode       = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU     = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV     = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW     = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.borderColor      = VK_BORDER_COLOR_INT_TRANSPARENT_BLACK;

    if (vkCreateSampler(ctx.device(), &samplerInfo, nullptr, &m_sampler) != VK_SUCCESS) {
        log::error("IconAtlas: failed to create VkSampler");
        shutdown();
        return false;
    }

    const float elapsedMs = std::chrono::duration<float, std::milli>(
        std::chrono::steady_clock::now() - tStart).count();
    log::info("GPU IconAtlas baked in %.1f ms: %ux%u (%u 3D cubes + %u 2D icons = %u total)",
              elapsedMs, ATLAS_DIM, ATLAS_DIM, baked3D, baked2D, m_bakedIconCount);
    return true;
}

void IconAtlas::shutdown() {
    if (!m_ctx) return;
    VkDevice dev = m_ctx->device();
    if (dev != VK_NULL_HANDLE) {
        if (m_sampler != VK_NULL_HANDLE) {
            vkDestroySampler(dev, m_sampler, nullptr);
            m_sampler = VK_NULL_HANDLE;
        }
        if (m_imageView != VK_NULL_HANDLE) {
            vkDestroyImageView(dev, m_imageView, nullptr);
            m_imageView = VK_NULL_HANDLE;
        }
    }
    if (m_image != VK_NULL_HANDLE && m_ctx->allocator() != VK_NULL_HANDLE) {
        vmaDestroyImage(m_ctx->allocator(), m_image, m_allocation);
        m_image      = VK_NULL_HANDLE;
        m_allocation = VK_NULL_HANDLE;
    }
    m_bakedIconCount = 0;
    m_ctx            = nullptr;
}

} // namespace voxel
