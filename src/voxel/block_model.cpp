#include "voxel/block_model.h"

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace voxel {

namespace {

// Maps standard CCW corner UV rect [u0..u1] x [v0..v1] with optional 90-deg CW rotation (0..3)
void assignFaceUvs(glm::vec2 outUv[4], float u0, float v0, float u1, float v1, uint8_t rotCW) noexcept {
    // Base order matches chunk_mesher: 0=BL(u0,v1), 1=BR(u1,v1), 2=TR(u1,v0), 3=TL(u0,v0)
    const glm::vec2 base[4] = {
        { u0, v1 },
        { u1, v1 },
        { u1, v0 },
        { u0, v0 }
    };
    const uint8_t r = rotCW & 3u;
    for (int i = 0; i < 4; ++i) {
        outUv[i] = base[(i + 4 - r) & 3];
    }
}

glm::vec3 rotateAroundPivot(const glm::vec3& p,
                            const glm::vec3& pivot,
                            const glm::vec3& axis,
                            float            angleDeg) noexcept {
    const float rad = glm::radians(angleDeg);
    const float c   = std::cos(rad);
    const float s   = std::sin(rad);
    const glm::vec3 v = p - pivot;
    // Rodrigues rotation formula
    const glm::vec3 r = v * c + glm::cross(axis, v) * s + axis * glm::dot(axis, v) * (1.0f - c);
    return pivot + r;
}

// Emits an axis-aligned Minecraft-style 0..16 pixel box with automatic per-face UV cropping & optional tilt.
void appendElementBox(std::vector<ModelQuad>&         out,
                      const glm::vec3&                from16,
                      const glm::vec3&                to16,
                      const std::array<uint16_t, 6>&  faceLayers,
                      const std::array<uint8_t, 6>&   faceUvRot,
                      uint32_t                        flags,
                      bool                            allowFaceCull,
                      const glm::vec3*                optPivot16 = nullptr,
                      const glm::vec3*                optAxis    = nullptr,
                      float                           angleDeg   = 0.0f) {
    const float x0 = from16.x / 16.0f, y0 = from16.y / 16.0f, z0 = from16.z / 16.0f;
    const float x1 = to16.x / 16.0f,   y1 = to16.y / 16.0f,   z1 = to16.z / 16.0f;
    const bool  hasRot = (optPivot16 != nullptr && optAxis != nullptr && std::abs(angleDeg) > 1e-3f);
    const glm::vec3 pivot = hasRot ? (*optPivot16 / 16.0f) : glm::vec3(0.0f);

    auto pushFace = [&](FaceDir          dir,
                        const glm::vec3& p0,
                        const glm::vec3& p1,
                        const glm::vec3& p2,
                        const glm::vec3& p3,
                        const glm::vec3& nrm,
                        float            u0,
                        float            v0,
                        float            u1,
                        float            v1,
                        bool             flushOuter) {
        ModelQuad q{};
        q.pos[0]   = hasRot ? rotateAroundPivot(p0, pivot, *optAxis, angleDeg) : p0;
        q.pos[1]   = hasRot ? rotateAroundPivot(p1, pivot, *optAxis, angleDeg) : p1;
        q.pos[2]   = hasRot ? rotateAroundPivot(p2, pivot, *optAxis, angleDeg) : p2;
        q.pos[3]   = hasRot ? rotateAroundPivot(p3, pivot, *optAxis, angleDeg) : p3;
        q.normal   = hasRot ? glm::normalize(rotateAroundPivot(nrm, { 0, 0, 0 }, *optAxis, angleDeg)) : nrm;
        q.shadeDir = dir;
        assignFaceUvs(q.uv, u0, v0, u1, v1, faceUvRot[static_cast<size_t>(dir)]);
        q.texLayer = faceLayers[static_cast<size_t>(dir)];
        q.flags    = flags;
        q.cullable = allowFaceCull && !hasRot && flushOuter;
        q.cullFace = dir;
        out.push_back(q);
    };

    constexpr float kEps = 1e-4f;

    // +X (East): u runs -Z (1-z1 .. 1-z0), v runs -Y (1-y1 .. 1-y0)
    pushFace(FaceDir::PosX,
             { x1, y0, z1 }, { x1, y0, z0 }, { x1, y1, z0 }, { x1, y1, z1 },
             { 1, 0, 0 }, 1.0f - z1, 1.0f - y1, 1.0f - z0, 1.0f - y0,
             std::abs(x1 - 1.0f) < kEps);
    // -X (West): u runs +Z (z0 .. z1), v runs -Y (1-y1 .. 1-y0)
    pushFace(FaceDir::NegX,
             { x0, y0, z0 }, { x0, y0, z1 }, { x0, y1, z1 }, { x0, y1, z0 },
             { -1, 0, 0 }, z0, 1.0f - y1, z1, 1.0f - y0,
             std::abs(x0) < kEps);
    // +Y (Top): u runs +X (x0 .. x1), v runs +Z (z0 .. z1)
    pushFace(FaceDir::PosY,
             { x0, y1, z1 }, { x1, y1, z1 }, { x1, y1, z0 }, { x0, y1, z0 },
             { 0, 1, 0 }, x0, z0, x1, z1,
             std::abs(y1 - 1.0f) < kEps);
    // -Y (Bottom): u runs +X (x0 .. x1), v runs -Z (1-z1 .. 1-z0)
    pushFace(FaceDir::NegY,
             { x0, y0, z0 }, { x1, y0, z0 }, { x1, y0, z1 }, { x0, y0, z1 },
             { 0, -1, 0 }, x0, 1.0f - z1, x1, 1.0f - z0,
             std::abs(y0) < kEps);
    // +Z (South): u runs +X (x0 .. x1), v runs -Y (1-y1 .. 1-y0)
    pushFace(FaceDir::PosZ,
             { x0, y0, z1 }, { x1, y0, z1 }, { x1, y1, z1 }, { x0, y1, z1 },
             { 0, 0, 1 }, x0, 1.0f - y1, x1, 1.0f - y0,
             std::abs(z1 - 1.0f) < kEps);
    // -Z (North): u runs -X (1-x1 .. 1-x0), v runs -Y (1-y1 .. 1-y0)
    pushFace(FaceDir::NegZ,
             { x1, y0, z0 }, { x0, y0, z0 }, { x0, y1, z0 }, { x1, y1, z0 },
             { 0, 0, -1 }, 1.0f - x1, 1.0f - y1, 1.0f - x0, 1.0f - y0,
             std::abs(z0) < kEps);
}

// Builds authentic 3D Minecraft 2x10x2 torch stick (standing or 22.5-deg wall-mounted)
void appendTorchModel(std::vector<ModelQuad>& out, const BlockDef& def, uint32_t flags) {
    const uint16_t layer  = def.faceLayers[static_cast<size_t>(FaceDir::PosX)];
    const uint32_t tFlags = flags | VERTEX_FLAG_EMISSIVE;

    // Exact Minecraft torch.png pixel UV rects (stick spans x=[7..9], y=[6..16] in image coords)
    constexpr float u0     = 7.0f / 16.0f;
    constexpr float u1     = 9.0f / 16.0f;
    constexpr float vSide0 = 6.0f / 16.0f;
    constexpr float vSide1 = 16.0f / 16.0f;
    constexpr float vTop0  = 6.0f / 16.0f;
    constexpr float vTop1  = 8.0f / 16.0f;
    constexpr float vBot0  = 14.0f / 16.0f;
    constexpr float vBot1  = 16.0f / 16.0f;

    glm::vec3 from16{ 7.0f, 0.0f, 7.0f };
    glm::vec3 to16{ 9.0f, 10.0f, 9.0f };
    glm::vec3 pivot16{ 8.0f, 3.5f, 8.0f };
    glm::vec3 rotAxis{ 0.0f, 0.0f, 1.0f };
    float     angleDeg = 0.0f;

    if (def.state.wallMounted) {
        // Wall torch sits raised to y=3..13, shifted to the attached wall, tilted 22.5 deg outward toward `facing`
        from16.y = 3.0f;
        to16.y   = 13.0f;
        constexpr float kShift = 5.5f;
        switch (def.state.facing) {
            case HorizontalFacing::East: // Attached to -X wall, tilts toward +X
                from16.x -= kShift;
                to16.x   -= kShift;
                pivot16   = { 8.0f - kShift, 3.5f, 8.0f };
                rotAxis   = { 0.0f, 0.0f, 1.0f };
                angleDeg  = -22.5f;
                break;
            case HorizontalFacing::West: // Attached to +X wall, tilts toward -X
                from16.x += kShift;
                to16.x   += kShift;
                pivot16   = { 8.0f + kShift, 3.5f, 8.0f };
                rotAxis   = { 0.0f, 0.0f, 1.0f };
                angleDeg  = 22.5f;
                break;
            case HorizontalFacing::South: // Attached to -Z wall, tilts toward +Z
                from16.z -= kShift;
                to16.z   -= kShift;
                pivot16   = { 8.0f, 3.5f, 8.0f - kShift };
                rotAxis   = { 1.0f, 0.0f, 0.0f };
                angleDeg  = 22.5f;
                break;
            case HorizontalFacing::North: // Attached to +Z wall, tilts toward -Z
                from16.z += kShift;
                to16.z   += kShift;
                pivot16   = { 8.0f, 3.5f, 8.0f + kShift };
                rotAxis   = { 1.0f, 0.0f, 0.0f };
                angleDeg  = -22.5f;
                break;
        }
    }

    const float     x0    = from16.x / 16.0f, y0 = from16.y / 16.0f, z0 = from16.z / 16.0f;
    const float     x1    = to16.x / 16.0f,   y1 = to16.y / 16.0f,   z1 = to16.z / 16.0f;
    const bool      tilt  = def.state.wallMounted;
    const glm::vec3 pivot = pivot16 / 16.0f;

    auto pushTorchQuad = [&](FaceDir          dir,
                             const glm::vec3& p0,
                             const glm::vec3& p1,
                             const glm::vec3& p2,
                             const glm::vec3& p3,
                             const glm::vec3& nrm,
                             float            qu0,
                             float            qv0,
                             float            qu1,
                             float            qv1) {
        ModelQuad q{};
        q.pos[0]   = tilt ? rotateAroundPivot(p0, pivot, rotAxis, angleDeg) : p0;
        q.pos[1]   = tilt ? rotateAroundPivot(p1, pivot, rotAxis, angleDeg) : p1;
        q.pos[2]   = tilt ? rotateAroundPivot(p2, pivot, rotAxis, angleDeg) : p2;
        q.pos[3]   = tilt ? rotateAroundPivot(p3, pivot, rotAxis, angleDeg) : p3;
        q.normal   = tilt ? glm::normalize(rotateAroundPivot(nrm, { 0, 0, 0 }, rotAxis, angleDeg)) : nrm;
        q.shadeDir = dir;
        assignFaceUvs(q.uv, qu0, qv0, qu1, qv1, 0u);
        q.texLayer = layer;
        q.flags    = tFlags;
        q.cullable = false;
        out.push_back(q);
    };

    pushTorchQuad(FaceDir::PosX, { x1, y0, z1 }, { x1, y0, z0 }, { x1, y1, z0 }, { x1, y1, z1 }, { 1, 0, 0 }, u0, vSide0, u1, vSide1);
    pushTorchQuad(FaceDir::NegX, { x0, y0, z0 }, { x0, y0, z1 }, { x0, y1, z1 }, { x0, y1, z0 }, { -1, 0, 0 }, u0, vSide0, u1, vSide1);
    pushTorchQuad(FaceDir::PosZ, { x0, y0, z1 }, { x1, y0, z1 }, { x1, y1, z1 }, { x0, y1, z1 }, { 0, 0, 1 }, u0, vSide0, u1, vSide1);
    pushTorchQuad(FaceDir::NegZ, { x1, y0, z0 }, { x0, y0, z0 }, { x0, y1, z0 }, { x1, y1, z0 }, { 0, 0, -1 }, u0, vSide0, u1, vSide1);
    pushTorchQuad(FaceDir::PosY, { x0, y1, z1 }, { x1, y1, z1 }, { x1, y1, z0 }, { x0, y1, z0 }, { 0, 1, 0 }, u0, vTop0, u1, vTop1);
    pushTorchQuad(FaceDir::NegY, { x0, y0, z0 }, { x1, y0, z0 }, { x1, y0, z1 }, { x0, y0, z1 }, { 0, -1, 0 }, u0, vBot0, u1, vBot1);
}

void appendCrossQuadModel(std::vector<ModelQuad>& out, const BlockDef& def, uint32_t flags) {
    const uint16_t layer  = def.faceLayers[static_cast<size_t>(FaceDir::PosX)];
    const uint32_t cFlags = flags | VERTEX_FLAG_ALPHA_TEST;

    auto pushPlane = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& nrm) {
        ModelQuad front{};
        front.pos[0]   = { a.x, 0.0f, a.z };
        front.pos[1]   = { b.x, 0.0f, b.z };
        front.pos[2]   = { b.x, 1.0f, b.z };
        front.pos[3]   = { a.x, 1.0f, a.z };
        front.normal   = nrm;
        front.shadeDir = FaceDir::PosY;
        assignFaceUvs(front.uv, 0.0f, 0.0f, 1.0f, 1.0f, 0u);
        front.texLayer = layer;
        front.flags    = cFlags;
        out.push_back(front);

        ModelQuad back{};
        back.pos[0]   = { b.x, 0.0f, b.z };
        back.pos[1]   = { a.x, 0.0f, a.z };
        back.pos[2]   = { a.x, 1.0f, a.z };
        back.pos[3]   = { b.x, 1.0f, b.z };
        back.normal   = -nrm;
        back.shadeDir = FaceDir::PosY;
        assignFaceUvs(back.uv, 0.0f, 0.0f, 1.0f, 1.0f, 0u);
        back.texLayer = layer;
        back.flags    = cFlags;
        out.push_back(back);
    };

    pushPlane({ 0.15f, 0.0f, 0.15f }, { 0.85f, 0.0f, 0.85f }, { -0.7071f, 0.0f, 0.7071f });
    pushPlane({ 0.85f, 0.0f, 0.15f }, { 0.15f, 0.0f, 0.85f }, { -0.7071f, 0.0f, -0.7071f });
}

} // namespace

uint32_t BlockModel::vertexFlagsForBlock(const BlockDef& def) noexcept {
    uint32_t f = 0u;
    if (def.renderLayer == BlockRenderLayer::AlphaTest)   f |= VERTEX_FLAG_ALPHA_TEST;
    if (def.renderLayer == BlockRenderLayer::Transparent) f |= VERTEX_FLAG_WATER;
    if (def.emission > 0)                                 f |= VERTEX_FLAG_EMISSIVE;
    return f;
}

void BlockModel::buildQuads(const BlockDef& def, std::vector<ModelQuad>& outQuads) {
    outQuads.clear();
    if (def.renderLayer == BlockRenderLayer::None) return;

    const uint32_t flags = vertexFlagsForBlock(def);
    static constexpr std::array<uint8_t, 6> kNoRot{ 0, 0, 0, 0, 0, 0 };

    switch (def.shape) {
        case BlockShape::Cube:
            appendElementBox(outQuads, { 0, 0, 0 }, { 16, 16, 16 }, def.faceLayers, def.faceUvRot, flags, true);
            break;

        case BlockShape::CrossQuad:
            appendCrossQuadModel(outQuads, def, flags);
            break;

        case BlockShape::Slab:
            if (def.state.slabType == SlabType::Top) {
                appendElementBox(outQuads, { 0, 8, 0 }, { 16, 16, 16 }, def.faceLayers, kNoRot, flags, true);
            } else if (def.state.slabType == SlabType::Double) {
                appendElementBox(outQuads, { 0, 0, 0 }, { 16, 16, 16 }, def.faceLayers, kNoRot, flags, true);
            } else {
                appendElementBox(outQuads, { 0, 0, 0 }, { 16, 8, 16 }, def.faceLayers, kNoRot, flags, true);
            }
            break;

        case BlockShape::Stairs: {
            const bool isTop = (def.state.half == BlockHalf::Top);
            // 1. Base half-slab
            if (isTop) {
                appendElementBox(outQuads, { 0, 8, 0 }, { 16, 16, 16 }, def.faceLayers, kNoRot, flags, true);
            } else {
                appendElementBox(outQuads, { 0, 0, 0 }, { 16, 8, 16 }, def.faceLayers, kNoRot, flags, true);
            }
            // 2. Step riser half on the `facing` side (Minecraft convention: facing = direction stairs ascend toward)
            const float sy0 = isTop ? 0.0f : 8.0f;
            const float sy1 = isTop ? 8.0f : 16.0f;
            glm::vec3   stepFrom{ 0.0f, sy0, 0.0f };
            glm::vec3   stepTo{ 16.0f, sy1, 8.0f }; // North (-Z)
            switch (def.state.facing) {
                case HorizontalFacing::North:
                    stepFrom = { 0.0f, sy0, 0.0f };
                    stepTo   = { 16.0f, sy1, 8.0f };
                    break;
                case HorizontalFacing::South:
                    stepFrom = { 0.0f, sy0, 8.0f };
                    stepTo   = { 16.0f, sy1, 16.0f };
                    break;
                case HorizontalFacing::East:
                    stepFrom = { 8.0f, sy0, 0.0f };
                    stepTo   = { 16.0f, sy1, 16.0f };
                    break;
                case HorizontalFacing::West:
                    stepFrom = { 0.0f, sy0, 0.0f };
                    stepTo   = { 8.0f, sy1, 16.0f };
                    break;
            }
            appendElementBox(outQuads, stepFrom, stepTo, def.faceLayers, kNoRot, flags, true);
            break;
        }

        case BlockShape::Torch:
            appendTorchModel(outQuads, def, flags);
            break;
    }
}

} // namespace voxel
