#include "voxel/block_model.h"

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec4.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace voxel {

namespace {

constexpr std::array<uint8_t, 6> kNoRot{ 0, 0, 0, 0, 0, 0 };

HorizontalFacing oppositeFacing(HorizontalFacing f) noexcept {
    return static_cast<HorizontalFacing>((static_cast<uint8_t>(f) + 2u) & 3u);
}

HorizontalFacing rotateFacingCW(HorizontalFacing f) noexcept {
    return static_cast<HorizontalFacing>((static_cast<uint8_t>(f) + 1u) & 3u);
}

HorizontalFacing rotateFacingCCW(HorizontalFacing f) noexcept {
    return static_cast<HorizontalFacing>((static_cast<uint8_t>(f) + 3u) & 3u);
}

BlockId neighborForFacing(const BlockModelNeighbors& nb, HorizontalFacing f) noexcept {
    switch (f) {
        case HorizontalFacing::North: return nb.north;
        case HorizontalFacing::East:  return nb.east;
        case HorizontalFacing::South: return nb.south;
        case HorizontalFacing::West:  return nb.west;
    }
    return Block::Air;
}

bool fenceGateConnectsFrom(const BlockDef& gateDef, HorizontalFacing approachDir) noexcept {
    if (gateDef.shape != BlockShape::FenceGate) return false;
    // A gate facing North/South spans X (posts on East/West), so neighbors connect from East/West.
    const bool gateFacesNS = (gateDef.state.facing == HorizontalFacing::North ||
                              gateDef.state.facing == HorizontalFacing::South);
    const bool approachEW  = (approachDir == HorizontalFacing::East ||
                              approachDir == HorizontalFacing::West);
    return gateFacesNS == approachEW;
}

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

// Rotates a 0..16 box around (8, y, 8) by 90 deg CW `turns` times (0=N, 1=E, 2=S, 3=W)
void rotateBox16Y90(glm::vec3& from16, glm::vec3& to16, int turnsCW) noexcept {
    const int t = ((turnsCW % 4) + 4) % 4;
    for (int i = 0; i < t; ++i) {
        // CW around +Y looking from +Y down: (x, z) -> (16 - z, x)
        const float nx0 = 16.0f - to16.z;
        const float nx1 = 16.0f - from16.z;
        const float nz0 = from16.x;
        const float nz1 = to16.x;
        from16.x = nx0;
        to16.x   = nx1;
        from16.z = nz0;
        to16.z   = nz1;
    }
}

ModelBox boxFrom16(const glm::vec3& from16, const glm::vec3& to16) noexcept {
    return ModelBox{ from16 / 16.0f, to16 / 16.0f };
}

constexpr uint8_t faceBit(FaceDir dir) noexcept {
    return static_cast<uint8_t>(1u << static_cast<uint8_t>(dir));
}

// Emits an axis-aligned Minecraft-style 0..16 pixel box with automatic per-face UV cropping & optional tilt.
void appendElementBox(std::vector<ModelQuad>&        out,
                      const glm::vec3&               from16,
                      const glm::vec3&               to16,
                      const std::array<uint16_t, 6>& faceLayers,
                      const std::array<uint8_t, 6>&  faceUvRot,
                      uint32_t                       flags,
                      bool                           allowFaceCull,
                      const glm::vec3*               optPivot16   = nullptr,
                      const glm::vec3*               optAxis      = nullptr,
                      float                          angleDeg     = 0.0f,
                      uint8_t                        skipFaceMask = 0u) {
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
        if ((skipFaceMask & faceBit(dir)) != 0u) {
            return;
        }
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

// Emits a 0..16 box with explicit per-face UV rects (used by Lantern / Torch / custom atlas blocks).
void appendCustomUvBox(std::vector<ModelQuad>& out,
                       const glm::vec3&        from16,
                       const glm::vec3&        to16,
                       uint16_t                texLayer,
                       uint32_t                flags,
                       const glm::vec4&        sideUv16,   // (u0, v0, u1, v1) in 0..16 pixels
                       const glm::vec4&        topUv16,
                       const glm::vec4&        botUv16) {
    const float x0 = from16.x / 16.0f, y0 = from16.y / 16.0f, z0 = from16.z / 16.0f;
    const float x1 = to16.x / 16.0f,   y1 = to16.y / 16.0f,   z1 = to16.z / 16.0f;

    auto push = [&](FaceDir dir, const glm::vec3& p0, const glm::vec3& p1,
                    const glm::vec3& p2, const glm::vec3& p3, const glm::vec3& nrm,
                    const glm::vec4& uv16) {
        ModelQuad q{};
        q.pos[0]   = p0;
        q.pos[1]   = p1;
        q.pos[2]   = p2;
        q.pos[3]   = p3;
        q.normal   = nrm;
        q.shadeDir = dir;
        assignFaceUvs(q.uv, uv16.x / 16.0f, uv16.y / 16.0f, uv16.z / 16.0f, uv16.w / 16.0f, 0u);
        q.texLayer = texLayer;
        q.flags    = flags;
        q.cullable = false;
        out.push_back(q);
    };

    push(FaceDir::PosX, { x1, y0, z1 }, { x1, y0, z0 }, { x1, y1, z0 }, { x1, y1, z1 }, { 1, 0, 0 }, sideUv16);
    push(FaceDir::NegX, { x0, y0, z0 }, { x0, y0, z1 }, { x0, y1, z1 }, { x0, y1, z0 }, { -1, 0, 0 }, sideUv16);
    push(FaceDir::PosZ, { x0, y0, z1 }, { x1, y0, z1 }, { x1, y1, z1 }, { x0, y1, z1 }, { 0, 0, 1 }, sideUv16);
    push(FaceDir::NegZ, { x1, y0, z0 }, { x0, y0, z0 }, { x0, y1, z0 }, { x1, y1, z0 }, { 0, 0, -1 }, sideUv16);
    push(FaceDir::PosY, { x0, y1, z1 }, { x1, y1, z1 }, { x1, y1, z0 }, { x0, y1, z0 }, { 0, 1, 0 }, topUv16);
    push(FaceDir::NegY, { x0, y0, z0 }, { x1, y0, z0 }, { x1, y0, z1 }, { x0, y0, z1 }, { 0, -1, 0 }, botUv16);
}

void pushDoubleSidedQuad(std::vector<ModelQuad>& out,
                         const glm::vec3&        p0,
                         const glm::vec3&        p1,
                         const glm::vec3&        p2,
                         const glm::vec3&        p3,
                         const glm::vec3&        nrm,
                         FaceDir                 shadeDir,
                         float                   u0,
                         float                   v0,
                         float                   u1,
                         float                   v1,
                         uint16_t                texLayer,
                         uint32_t                flags) {
    ModelQuad front{};
    front.pos[0]   = p0;
    front.pos[1]   = p1;
    front.pos[2]   = p2;
    front.pos[3]   = p3;
    front.normal   = nrm;
    front.shadeDir = shadeDir;
    assignFaceUvs(front.uv, u0, v0, u1, v1, 0u);
    front.texLayer = texLayer;
    front.flags    = flags;
    out.push_back(front);

    ModelQuad back{};
    back.pos[0]   = p1;
    back.pos[1]   = p0;
    back.pos[2]   = p3;
    back.pos[3]   = p2;
    back.normal   = -nrm;
    back.shadeDir = shadeDir;
    assignFaceUvs(back.uv, u0, v0, u1, v1, 0u);
    back.texLayer = texLayer;
    back.flags    = flags;
    out.push_back(back);
}

// Builds authentic 3D Minecraft 2x10x2 torch stick (standing or exact flush 22.5-deg wall-mounted).
// Matches vanilla template_torch_wall.json: base embeds 1px into the supporting wall so there is zero gap!
void appendTorchModel(std::vector<ModelQuad>& out, const BlockDef& def, uint32_t flags) {
    const uint16_t layer  = def.faceLayers[static_cast<size_t>(FaceDir::PosX)];
    const uint32_t tFlags = flags | VERTEX_FLAG_EMISSIVE;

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
        // Exact Minecraft template_torch_wall.json: anchored right on wall plane (0 or 16) with 1px embed
        from16.y = 3.5f;
        to16.y   = 13.5f;
        switch (def.state.facing) {
            case HorizontalFacing::East: // Attached to -X wall (x=0), tilts toward +X
                from16.x = -1.0f;
                to16.x   =  1.0f;
                pivot16  = { 0.0f, 3.5f, 8.0f };
                rotAxis  = { 0.0f, 0.0f, 1.0f };
                angleDeg = -22.5f;
                break;
            case HorizontalFacing::West: // Attached to +X wall (x=16), tilts toward -X
                from16.x = 15.0f;
                to16.x   = 17.0f;
                pivot16  = { 16.0f, 3.5f, 8.0f };
                rotAxis  = { 0.0f, 0.0f, 1.0f };
                angleDeg = 22.5f;
                break;
            case HorizontalFacing::South: // Attached to -Z wall (z=0), tilts toward +Z
                from16.z = -1.0f;
                to16.z   =  1.0f;
                pivot16  = { 8.0f, 3.5f, 0.0f };
                rotAxis  = { 1.0f, 0.0f, 0.0f };
                angleDeg = 22.5f;
                break;
            case HorizontalFacing::North: // Attached to +Z wall (z=16), tilts toward -Z
                from16.z = 15.0f;
                to16.z   = 17.0f;
                pivot16  = { 8.0f, 3.5f, 16.0f };
                rotAxis  = { 1.0f, 0.0f, 0.0f };
                angleDeg = -22.5f;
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

    pushDoubleSidedQuad(out,
                        { 0.15f, 0.0f, 0.15f }, { 0.85f, 0.0f, 0.85f },
                        { 0.85f, 1.0f, 0.85f }, { 0.15f, 1.0f, 0.15f },
                        { -0.7071f, 0.0f, 0.7071f }, FaceDir::PosY,
                        0.0f, 0.0f, 1.0f, 1.0f, layer, cFlags);
    pushDoubleSidedQuad(out,
                        { 0.85f, 0.0f, 0.15f }, { 0.15f, 0.0f, 0.85f },
                        { 0.15f, 1.0f, 0.85f }, { 0.85f, 1.0f, 0.15f },
                        { -0.7071f, 0.0f, -0.7071f }, FaceDir::PosY,
                        0.0f, 0.0f, 1.0f, 1.0f, layer, cFlags);
}

// Returns the 1..2 stair riser boxes in 0..16 pixel coordinates for any facing x half x StairShape.
void collectStairRiserBoxes16(HorizontalFacing facing,
                              BlockHalf        half,
                              StairShape       shape,
                              glm::vec3        outFrom[2],
                              glm::vec3        outTo[2],
                              int&             outCount) noexcept {
    const bool  isTop = (half == BlockHalf::Top);
    const float sy0   = isTop ? 0.0f : 8.0f;
    const float sy1   = isTop ? 8.0f : 16.0f;

    // Start in canonical facing=North (-Z) local space, then rotate around (8, y, 8) CW by facing!
    // North: Front=-Z (z=0..8), Back=+Z (z=8..16), Left=-X (x=0..8), Right=+X (x=8..16)
    outCount = 0;
    switch (shape) {
        case StairShape::Straight:
            outFrom[outCount] = { 0.0f, sy0, 0.0f };
            outTo[outCount]   = { 16.0f, sy1, 8.0f };
            ++outCount;
            break;
        case StairShape::OuterLeft:
            outFrom[outCount] = { 0.0f, sy0, 0.0f };
            outTo[outCount]   = { 8.0f, sy1, 8.0f };
            ++outCount;
            break;
        case StairShape::OuterRight:
            outFrom[outCount] = { 8.0f, sy0, 0.0f };
            outTo[outCount]   = { 16.0f, sy1, 8.0f };
            ++outCount;
            break;
        case StairShape::InnerLeft:
            outFrom[outCount] = { 0.0f, sy0, 0.0f };
            outTo[outCount]   = { 16.0f, sy1, 8.0f };
            ++outCount;
            outFrom[outCount] = { 0.0f, sy0, 8.0f };
            outTo[outCount]   = { 8.0f, sy1, 16.0f };
            ++outCount;
            break;
        case StairShape::InnerRight:
            outFrom[outCount] = { 0.0f, sy0, 0.0f };
            outTo[outCount]   = { 16.0f, sy1, 8.0f };
            ++outCount;
            outFrom[outCount] = { 8.0f, sy0, 8.0f };
            outTo[outCount]   = { 16.0f, sy1, 16.0f };
            ++outCount;
            break;
    }

    const int turns = static_cast<int>(facing);
    for (int i = 0; i < outCount; ++i) {
        rotateBox16Y90(outFrom[i], outTo[i], turns);
    }
}

void appendLanternModel(std::vector<ModelQuad>& out, const BlockDef& def, uint32_t flags) {
    const uint16_t layer  = def.faceLayers[static_cast<size_t>(FaceDir::PosX)];
    const uint32_t lFlags = flags | VERTEX_FLAG_ALPHA_TEST | VERTEX_FLAG_EMISSIVE;
    const float    yShift = def.state.hanging ? 1.0f : 0.0f;

    // Vanilla Minecraft template_lantern.json exact UV rects (16x16 texture atlas)
    // Body: [5, y0, 5]..[11, y0+7, 11], sides u=[0..6], v=[2..9]; top/bot u=[0..6], v=[9..15]
    appendCustomUvBox(out,
                      { 5.0f, yShift, 5.0f }, { 11.0f, yShift + 7.0f, 11.0f },
                      layer, lFlags,
                      { 0.0f, 2.0f, 6.0f, 9.0f },
                      { 0.0f, 9.0f, 6.0f, 15.0f },
                      { 0.0f, 9.0f, 6.0f, 15.0f });

    // Cap: [6, y0+7, 6]..[10, y0+9, 10], sides u=[1..5], v=[0..2]; top/bot u=[1..5], v=[10..14]
    appendCustomUvBox(out,
                      { 6.0f, yShift + 7.0f, 6.0f }, { 10.0f, yShift + 9.0f, 10.0f },
                      layer, lFlags,
                      { 1.0f, 0.0f, 5.0f, 2.0f },
                      { 1.0f, 10.0f, 5.0f, 14.0f },
                      { 1.0f, 10.0f, 5.0f, 14.0f });

    // Top ring (standing: y=9..11) or ceiling chain (hanging: y=10..16), crossed +-45 deg planes
    const float cy0 = (yShift + 9.0f) / 16.0f;
    const float cy1 = def.state.hanging ? 1.0f : ((yShift + 11.0f) / 16.0f);
    const float cv0 = def.state.hanging ? (1.0f / 16.0f) : (1.0f / 16.0f);
    const float cv1 = def.state.hanging ? (7.0f / 16.0f) : (3.0f / 16.0f);
    const float cu0 = 11.0f / 16.0f;
    const float cu1 = 14.0f / 16.0f;
    constexpr float kHalf = 1.5f / 16.0f * 0.70710678f;

    pushDoubleSidedQuad(out,
                        { 0.5f - kHalf, cy0, 0.5f - kHalf }, { 0.5f + kHalf, cy0, 0.5f + kHalf },
                        { 0.5f + kHalf, cy1, 0.5f + kHalf }, { 0.5f - kHalf, cy1, 0.5f - kHalf },
                        { -0.7071f, 0.0f, 0.7071f }, FaceDir::PosY,
                        cu0, cv0, cu1, cv1, layer, lFlags);
    pushDoubleSidedQuad(out,
                        { 0.5f + kHalf, cy0, 0.5f - kHalf }, { 0.5f - kHalf, cy0, 0.5f + kHalf },
                        { 0.5f - kHalf, cy1, 0.5f + kHalf }, { 0.5f + kHalf, cy1, 0.5f - kHalf },
                        { -0.7071f, 0.0f, -0.7071f }, FaceDir::PosY,
                        cu0, cv0, cu1, cv1, layer, lFlags);
}

void appendChainModel(std::vector<ModelQuad>& out, const BlockDef& def, uint32_t flags) {
    const uint16_t layer  = def.faceLayers[static_cast<size_t>(FaceDir::PosX)];
    const uint32_t cFlags = flags | VERTEX_FLAG_ALPHA_TEST;
    constexpr float kHalf = 1.5f / 16.0f * 0.70710678f;

    auto transformAxis = [&](const glm::vec3& p) noexcept -> glm::vec3 {
        if (def.state.axis == BlockAxis::X) {
            return { p.y, p.x, p.z };
        }
        if (def.state.axis == BlockAxis::Z) {
            return { p.x, p.z, p.y };
        }
        return p;
    };

    const glm::vec3 a0 = transformAxis({ 0.5f - kHalf, 0.0f, 0.5f - kHalf });
    const glm::vec3 a1 = transformAxis({ 0.5f + kHalf, 0.0f, 0.5f + kHalf });
    const glm::vec3 a2 = transformAxis({ 0.5f + kHalf, 1.0f, 0.5f + kHalf });
    const glm::vec3 a3 = transformAxis({ 0.5f - kHalf, 1.0f, 0.5f - kHalf });
    const glm::vec3 na = glm::normalize(glm::cross(a1 - a0, a3 - a0));
    pushDoubleSidedQuad(out, a0, a1, a2, a3, na, FaceDir::PosY,
                        0.0f / 16.0f, 0.0f, 3.0f / 16.0f, 1.0f, layer, cFlags);

    const glm::vec3 b0 = transformAxis({ 0.5f + kHalf, 0.0f, 0.5f - kHalf });
    const glm::vec3 b1 = transformAxis({ 0.5f - kHalf, 0.0f, 0.5f + kHalf });
    const glm::vec3 b2 = transformAxis({ 0.5f - kHalf, 1.0f, 0.5f + kHalf });
    const glm::vec3 b3 = transformAxis({ 0.5f + kHalf, 1.0f, 0.5f - kHalf });
    const glm::vec3 nb = glm::normalize(glm::cross(b1 - b0, b3 - b0));
    pushDoubleSidedQuad(out, b0, b1, b2, b3, nb, FaceDir::PosY,
                        3.0f / 16.0f, 0.0f, 6.0f / 16.0f, 1.0f, layer, cFlags);
}

void appendLadderModel(std::vector<ModelQuad>& out, const BlockDef& def, uint32_t flags) {
    const uint16_t layer  = def.faceLayers[static_cast<size_t>(FaceDir::PosX)];
    const uint32_t lFlags = flags | VERTEX_FLAG_ALPHA_TEST;
    constexpr float kOff  = 0.8f / 16.0f;

    switch (def.state.facing) {
        case HorizontalFacing::North: // Attached to +Z wall, faces -Z
            pushDoubleSidedQuad(out,
                                { 1.0f, 0.0f, 1.0f - kOff }, { 0.0f, 0.0f, 1.0f - kOff },
                                { 0.0f, 1.0f, 1.0f - kOff }, { 1.0f, 1.0f, 1.0f - kOff },
                                { 0, 0, -1 }, FaceDir::NegZ, 0, 0, 1, 1, layer, lFlags);
            break;
        case HorizontalFacing::South: // Attached to -Z wall, faces +Z
            pushDoubleSidedQuad(out,
                                { 0.0f, 0.0f, kOff }, { 1.0f, 0.0f, kOff },
                                { 1.0f, 1.0f, kOff }, { 0.0f, 1.0f, kOff },
                                { 0, 0, 1 }, FaceDir::PosZ, 0, 0, 1, 1, layer, lFlags);
            break;
        case HorizontalFacing::East: // Attached to -X wall, faces +X
            pushDoubleSidedQuad(out,
                                { kOff, 0.0f, 1.0f }, { kOff, 0.0f, 0.0f },
                                { kOff, 1.0f, 0.0f }, { kOff, 1.0f, 1.0f },
                                { 1, 0, 0 }, FaceDir::PosX, 0, 0, 1, 1, layer, lFlags);
            break;
        case HorizontalFacing::West: // Attached to +X wall, faces -X
            pushDoubleSidedQuad(out,
                                { 1.0f - kOff, 0.0f, 0.0f }, { 1.0f - kOff, 0.0f, 1.0f },
                                { 1.0f - kOff, 1.0f, 1.0f }, { 1.0f - kOff, 1.0f, 0.0f },
                                { -1, 0, 0 }, FaceDir::NegX, 0, 0, 1, 1, layer, lFlags);
            break;
    }
}

void appendFenceGateModel(std::vector<ModelQuad>& out, const BlockDef& def, uint32_t flags) {
    const int turns = static_cast<int>(def.state.facing);

    auto pushRotBox = [&](glm::vec3 f16, glm::vec3 t16) {
        rotateBox16Y90(f16, t16, turns);
        appendElementBox(out, f16, t16, def.faceLayers, kNoRot, flags, true);
    };

    // Side hinge posts (always present)
    pushRotBox({ 0.0f, 5.0f, 7.0f },  { 2.0f, 16.0f, 9.0f });
    pushRotBox({ 14.0f, 5.0f, 7.0f }, { 16.0f, 16.0f, 9.0f });

    if (!def.state.open) {
        // Closed gate bars spanning x=[2..14], z=[7..9]
        pushRotBox({ 6.0f, 6.0f, 7.0f },  { 10.0f, 15.0f, 9.0f });
        pushRotBox({ 2.0f, 6.0f, 7.0f },  { 6.0f, 9.0f, 9.0f });
        pushRotBox({ 2.0f, 12.0f, 7.0f }, { 6.0f, 15.0f, 9.0f });
        pushRotBox({ 10.0f, 6.0f, 7.0f }, { 14.0f, 9.0f, 9.0f });
        pushRotBox({ 10.0f, 12.0f, 7.0f },{ 14.0f, 15.0f, 9.0f });
    } else {
        // Open gate wings swung 90 deg outward toward -Z (North in local space)
        pushRotBox({ 0.0f, 6.0f, 1.0f },  { 2.0f, 9.0f, 7.0f });
        pushRotBox({ 0.0f, 12.0f, 1.0f }, { 2.0f, 15.0f, 7.0f });
        pushRotBox({ 0.0f, 9.0f, 1.0f },  { 2.0f, 12.0f, 3.0f });
        pushRotBox({ 14.0f, 6.0f, 1.0f }, { 16.0f, 9.0f, 7.0f });
        pushRotBox({ 14.0f, 12.0f, 1.0f },{ 16.0f, 15.0f, 7.0f });
        pushRotBox({ 14.0f, 9.0f, 1.0f }, { 16.0f, 12.0f, 3.0f });
    }
}

void getTrapdoorBox16(const BlockDef& def, glm::vec3& outFrom16, glm::vec3& outTo16) noexcept {
    if (!def.state.open) {
        if (def.state.half == BlockHalf::Top) {
            outFrom16 = { 0.0f, 13.0f, 0.0f };
            outTo16   = { 16.0f, 16.0f, 16.0f };
        } else {
            outFrom16 = { 0.0f, 0.0f, 0.0f };
            outTo16   = { 16.0f, 3.0f, 16.0f };
        }
        return;
    }

    // Open vertical trapdoor sits flush against the hinged side (MC convention)
    switch (def.state.facing) {
        case HorizontalFacing::North:
            outFrom16 = { 0.0f, 0.0f, 13.0f };
            outTo16   = { 16.0f, 16.0f, 16.0f };
            break;
        case HorizontalFacing::South:
            outFrom16 = { 0.0f, 0.0f, 0.0f };
            outTo16   = { 16.0f, 16.0f, 3.0f };
            break;
        case HorizontalFacing::East:
            outFrom16 = { 0.0f, 0.0f, 0.0f };
            outTo16   = { 3.0f, 16.0f, 16.0f };
            break;
        case HorizontalFacing::West:
            outFrom16 = { 13.0f, 0.0f, 0.0f };
            outTo16   = { 16.0f, 16.0f, 16.0f };
            break;
    }
}

} // namespace

uint32_t BlockModel::vertexFlagsForBlock(const BlockDef& def) noexcept {
    uint32_t f = 0u;
    if (def.renderLayer == BlockRenderLayer::AlphaTest) f |= VERTEX_FLAG_ALPHA_TEST;
    if (def.baseStateId == Block::Water)                f |= VERTEX_FLAG_WATER;
    if (def.emission > 0)                               f |= VERTEX_FLAG_EMISSIVE;
    return f;
}

bool BlockModel::usesIsometricModelIcon(BlockShape shape) noexcept {
    switch (shape) {
        case BlockShape::Slab:
        case BlockShape::Stairs:
        case BlockShape::Fence:
        case BlockShape::Wall:
        case BlockShape::FenceGate:
        case BlockShape::Trapdoor:
        case BlockShape::Lantern:
        case BlockShape::Chain:
        case BlockShape::Carpet:
            return true;
        case BlockShape::Cube:
        case BlockShape::CrossQuad:
        case BlockShape::Torch:
        case BlockShape::Pane:
        case BlockShape::Ladder:
            return false;
    }
    return false;
}

bool BlockModel::needsNeighborContext(BlockShape shape) noexcept {
    return shape == BlockShape::Stairs ||
           shape == BlockShape::Fence  ||
           shape == BlockShape::Wall   ||
           shape == BlockShape::Pane;
}

BlockModelContext BlockModel::computeContext(const BlockDef&            def,
                                             const BlockModelNeighbors& nb,
                                             const BlockRegistry&       registry) noexcept {
    BlockModelContext ctx{};

    if (def.shape == BlockShape::Stairs) {
        const HorizontalFacing f = def.state.facing;
        const BlockHalf        h = def.state.half;

        auto isSameStair = [&](BlockId id) noexcept -> bool {
            const BlockDef& d = registry.get(id);
            return d.shape == BlockShape::Stairs && d.state.facing == f && d.state.half == h;
        };

        // 1. Check Front neighbor (pos + facing) for Outer corner
        const BlockDef& frontDef = registry.get(neighborForFacing(nb, f));
        if (frontDef.shape == BlockShape::Stairs && frontDef.state.half == h) {
            const HorizontalFacing ff = frontDef.state.facing;
            if (ff != f && ff != oppositeFacing(f)) {
                const BlockId sideCheck = neighborForFacing(nb, oppositeFacing(ff));
                if (!isSameStair(sideCheck)) {
                    ctx.stairShape = (ff == rotateFacingCCW(f)) ? StairShape::OuterLeft : StairShape::OuterRight;
                    return ctx;
                }
            }
        }

        // 2. Check Back neighbor (pos - facing) for Inner corner
        const BlockDef& backDef = registry.get(neighborForFacing(nb, oppositeFacing(f)));
        if (backDef.shape == BlockShape::Stairs && backDef.state.half == h) {
            const HorizontalFacing bf = backDef.state.facing;
            if (bf != f && bf != oppositeFacing(f)) {
                const BlockId sideCheck = neighborForFacing(nb, bf);
                if (!isSameStair(sideCheck)) {
                    ctx.stairShape = (bf == rotateFacingCCW(f)) ? StairShape::InnerLeft : StairShape::InnerRight;
                    return ctx;
                }
            }
        }

        ctx.stairShape = StairShape::Straight;
        return ctx;
    }

    if (def.shape == BlockShape::Fence) {
        auto connects = [&](BlockId nid, HorizontalFacing dir) noexcept -> bool {
            const BlockDef& nd = registry.get(nid);
            return nd.isSolid || nd.shape == BlockShape::Fence || fenceGateConnectsFrom(nd, dir);
        };
        if (connects(nb.north, HorizontalFacing::North)) ctx.connectMask |= BlockModelContext::CONNECT_NORTH;
        if (connects(nb.east,  HorizontalFacing::East))  ctx.connectMask |= BlockModelContext::CONNECT_EAST;
        if (connects(nb.south, HorizontalFacing::South)) ctx.connectMask |= BlockModelContext::CONNECT_SOUTH;
        if (connects(nb.west,  HorizontalFacing::West))  ctx.connectMask |= BlockModelContext::CONNECT_WEST;
        return ctx;
    }

    if (def.shape == BlockShape::Wall) {
        auto connects = [&](BlockId nid, HorizontalFacing dir) noexcept -> bool {
            const BlockDef& nd = registry.get(nid);
            return nd.isSolid || nd.shape == BlockShape::Wall || nd.shape == BlockShape::Pane ||
                   fenceGateConnectsFrom(nd, dir);
        };
        if (connects(nb.north, HorizontalFacing::North)) ctx.connectMask |= BlockModelContext::CONNECT_NORTH;
        if (connects(nb.east,  HorizontalFacing::East))  ctx.connectMask |= BlockModelContext::CONNECT_EAST;
        if (connects(nb.south, HorizontalFacing::South)) ctx.connectMask |= BlockModelContext::CONNECT_SOUTH;
        if (connects(nb.west,  HorizontalFacing::West))  ctx.connectMask |= BlockModelContext::CONNECT_WEST;

        const BlockDef& upDef = registry.get(nb.up);
        const bool straightNS = (ctx.connectMask == (BlockModelContext::CONNECT_NORTH | BlockModelContext::CONNECT_SOUTH));
        const bool straightEW = (ctx.connectMask == (BlockModelContext::CONNECT_EAST | BlockModelContext::CONNECT_WEST));
        const bool hasTopPostTrigger = (nb.up != Block::Air);
        ctx.wallUp   = !(straightNS || straightEW) || hasTopPostTrigger;
        ctx.wallTall = (upDef.shape == BlockShape::Wall || upDef.isSolid);
        return ctx;
    }

    if (def.shape == BlockShape::Pane) {
        auto connects = [&](BlockId nid) noexcept -> bool {
            const BlockDef& nd = registry.get(nid);
            return nd.isSolid || nd.shape == BlockShape::Pane || nd.shape == BlockShape::Wall ||
                   nd.baseStateId == Block::Glass ||
                   (nd.shape == BlockShape::Cube && nd.renderLayer == BlockRenderLayer::Transparent && nd.selectable);
        };
        if (connects(nb.north)) ctx.connectMask |= BlockModelContext::CONNECT_NORTH;
        if (connects(nb.east))  ctx.connectMask |= BlockModelContext::CONNECT_EAST;
        if (connects(nb.south)) ctx.connectMask |= BlockModelContext::CONNECT_SOUTH;
        if (connects(nb.west))  ctx.connectMask |= BlockModelContext::CONNECT_WEST;
        return ctx;
    }

    return ctx;
}

void BlockModel::buildQuads(const BlockDef&          def,
                            std::vector<ModelQuad>&  outQuads,
                            const BlockModelContext* optCtx) {
    outQuads.clear();
    if (def.renderLayer == BlockRenderLayer::None) return;

    const uint32_t flags = vertexFlagsForBlock(def);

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
            const bool       isTop = (def.state.half == BlockHalf::Top);
            const StairShape shape = optCtx ? optCtx->stairShape : def.state.stairShape;

            // 1. Base half-slab
            if (isTop) {
                appendElementBox(outQuads, { 0, 8, 0 }, { 16, 16, 16 }, def.faceLayers, kNoRot, flags, true);
            } else {
                appendElementBox(outQuads, { 0, 0, 0 }, { 16, 8, 16 }, def.faceLayers, kNoRot, flags, true);
            }

            // 2. Step riser box(es) supporting Straight, InnerLeft/Right & OuterLeft/Right corners
            glm::vec3 riserFrom[2]{};
            glm::vec3 riserTo[2]{};
            int       riserCount = 0;
            collectStairRiserBoxes16(def.state.facing, def.state.half, shape, riserFrom, riserTo, riserCount);
            for (int i = 0; i < riserCount; ++i) {
                appendElementBox(outQuads, riserFrom[i], riserTo[i], def.faceLayers, kNoRot, flags, true);
            }
            break;
        }

        case BlockShape::Torch:
            appendTorchModel(outQuads, def, flags);
            break;

        case BlockShape::Fence: {
            if (!optCtx) {
                // Standalone inventory/hand icon: iconic Minecraft 2-post + 2-rail fence preview
                appendElementBox(outQuads, { 0, 0, 6 },   { 4, 16, 10 },  def.faceLayers, kNoRot, flags, false);
                appendElementBox(outQuads, { 12, 0, 6 },  { 16, 16, 10 }, def.faceLayers, kNoRot, flags, false);
                appendElementBox(outQuads, { 4, 6, 7 },   { 12, 9, 9 },   def.faceLayers, kNoRot, flags, false);
                appendElementBox(outQuads, { 4, 12, 7 },  { 12, 15, 9 },  def.faceLayers, kNoRot, flags, false);
                break;
            }
            // World block: 4x16x4 center post + dynamic horizontal connecting rails
            appendElementBox(outQuads, { 6, 0, 6 }, { 10, 16, 10 }, def.faceLayers, kNoRot, flags, true);
            const uint8_t m = optCtx->connectMask;
            if ((m & BlockModelContext::CONNECT_NORTH) != 0u) {
                appendElementBox(outQuads, { 7, 6, 0 },  { 9, 9, 6 },  def.faceLayers, kNoRot, flags, true);
                appendElementBox(outQuads, { 7, 12, 0 }, { 9, 15, 6 }, def.faceLayers, kNoRot, flags, true);
            }
            if ((m & BlockModelContext::CONNECT_SOUTH) != 0u) {
                appendElementBox(outQuads, { 7, 6, 10 },  { 9, 9, 16 },  def.faceLayers, kNoRot, flags, true);
                appendElementBox(outQuads, { 7, 12, 10 }, { 9, 15, 16 }, def.faceLayers, kNoRot, flags, true);
            }
            if ((m & BlockModelContext::CONNECT_WEST) != 0u) {
                appendElementBox(outQuads, { 0, 6, 7 },  { 6, 9, 9 },  def.faceLayers, kNoRot, flags, true);
                appendElementBox(outQuads, { 0, 12, 7 }, { 6, 15, 9 }, def.faceLayers, kNoRot, flags, true);
            }
            if ((m & BlockModelContext::CONNECT_EAST) != 0u) {
                appendElementBox(outQuads, { 10, 6, 7 },  { 16, 9, 9 },  def.faceLayers, kNoRot, flags, true);
                appendElementBox(outQuads, { 10, 12, 7 }, { 16, 15, 9 }, def.faceLayers, kNoRot, flags, true);
            }
            break;
        }

        case BlockShape::Wall: {
            const uint8_t m      = optCtx ? optCtx->connectMask
                                          : (BlockModelContext::CONNECT_EAST | BlockModelContext::CONNECT_WEST);
            const bool    upPost = optCtx ? optCtx->wallUp : true;
            const float   armTop = (optCtx && optCtx->wallTall) ? 16.0f : 14.0f;

            if (upPost) {
                appendElementBox(outQuads, { 4, 0, 4 }, { 12, 16, 12 }, def.faceLayers, kNoRot, flags, true);
            }
            const float innerLo = upPost ? 4.0f : 8.0f;
            const float innerHi = upPost ? 12.0f : 8.0f;
            if ((m & BlockModelContext::CONNECT_NORTH) != 0u) {
                appendElementBox(outQuads, { 5, 0, 0 }, { 11, armTop, innerLo }, def.faceLayers, kNoRot, flags, true);
            }
            if ((m & BlockModelContext::CONNECT_SOUTH) != 0u) {
                appendElementBox(outQuads, { 5, 0, innerHi }, { 11, armTop, 16 }, def.faceLayers, kNoRot, flags, true);
            }
            if ((m & BlockModelContext::CONNECT_WEST) != 0u) {
                appendElementBox(outQuads, { 0, 0, 5 }, { innerLo, armTop, 11 }, def.faceLayers, kNoRot, flags, true);
            }
            if ((m & BlockModelContext::CONNECT_EAST) != 0u) {
                appendElementBox(outQuads, { innerHi, 0, 5 }, { 16, armTop, 11 }, def.faceLayers, kNoRot, flags, true);
            }
            break;
        }

        case BlockShape::Pane: {
            const uint8_t m = optCtx ? optCtx->connectMask
                                     : (BlockModelContext::CONNECT_EAST | BlockModelContext::CONNECT_WEST);
            const bool hasN = (m & BlockModelContext::CONNECT_NORTH) != 0u;
            const bool hasS = (m & BlockModelContext::CONNECT_SOUTH) != 0u;
            const bool hasW = (m & BlockModelContext::CONNECT_WEST)  != 0u;
            const bool hasE = (m & BlockModelContext::CONNECT_EAST)  != 0u;

            // Merge straight N-S or E-W panes into a single box to eliminate internal coplanar seams
            // on translucent stained glass panes while keeping full 0..1 texture continuity.
            if (hasN && hasS && !hasE && !hasW) {
                appendElementBox(outQuads, { 7, 0, 0 }, { 9, 16, 16 }, def.faceLayers, kNoRot, flags, true);
            } else if (hasE && hasW && !hasN && !hasS) {
                appendElementBox(outQuads, { 0, 0, 7 }, { 16, 16, 9 }, def.faceLayers, kNoRot, flags, true);
            } else {
                uint8_t postSkip = 0u;
                if (hasN) postSkip |= faceBit(FaceDir::NegZ);
                if (hasS) postSkip |= faceBit(FaceDir::PosZ);
                if (hasW) postSkip |= faceBit(FaceDir::NegX);
                if (hasE) postSkip |= faceBit(FaceDir::PosX);
                appendElementBox(outQuads, { 7, 0, 7 }, { 9, 16, 9 }, def.faceLayers, kNoRot, flags, true,
                                 nullptr, nullptr, 0.0f, postSkip);
                if (hasN) {
                    appendElementBox(outQuads, { 7, 0, 0 }, { 9, 16, 7 }, def.faceLayers, kNoRot, flags, true,
                                     nullptr, nullptr, 0.0f, faceBit(FaceDir::PosZ));
                }
                if (hasS) {
                    appendElementBox(outQuads, { 7, 0, 9 }, { 9, 16, 16 }, def.faceLayers, kNoRot, flags, true,
                                     nullptr, nullptr, 0.0f, faceBit(FaceDir::NegZ));
                }
                if (hasW) {
                    appendElementBox(outQuads, { 0, 0, 7 }, { 7, 16, 9 }, def.faceLayers, kNoRot, flags, true,
                                     nullptr, nullptr, 0.0f, faceBit(FaceDir::PosX));
                }
                if (hasE) {
                    appendElementBox(outQuads, { 9, 0, 7 }, { 16, 16, 9 }, def.faceLayers, kNoRot, flags, true,
                                     nullptr, nullptr, 0.0f, faceBit(FaceDir::NegX));
                }
            }
            break;
        }

        case BlockShape::FenceGate:
            appendFenceGateModel(outQuads, def, flags);
            break;

        case BlockShape::Trapdoor: {
            glm::vec3 f16{}, t16{};
            getTrapdoorBox16(def, f16, t16);
            appendElementBox(outQuads, f16, t16, def.faceLayers, kNoRot, flags, true);
            break;
        }

        case BlockShape::Lantern:
            appendLanternModel(outQuads, def, flags);
            break;

        case BlockShape::Chain:
            appendChainModel(outQuads, def, flags);
            break;

        case BlockShape::Ladder:
            appendLadderModel(outQuads, def, flags);
            break;

        case BlockShape::Carpet:
            appendElementBox(outQuads, { 0, 0, 0 }, { 16, 1, 16 }, def.faceLayers, kNoRot, flags, true);
            break;
    }
}

void BlockModel::buildSelectionBoxes(const BlockDef&          def,
                                     std::vector<ModelBox>&   outBoxes,
                                     const BlockModelContext* optCtx) {
    outBoxes.clear();
    if (def.renderLayer == BlockRenderLayer::None) return;

    switch (def.shape) {
        case BlockShape::Cube:
            outBoxes.push_back(ModelBox{ { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } });
            break;

        case BlockShape::CrossQuad:
            outBoxes.push_back(boxFrom16({ 2, 0, 2 }, { 14, 13, 14 }));
            break;

        case BlockShape::Slab:
            if (def.state.slabType == SlabType::Top) {
                outBoxes.push_back(boxFrom16({ 0, 8, 0 }, { 16, 16, 16 }));
            } else if (def.state.slabType == SlabType::Double) {
                outBoxes.push_back(boxFrom16({ 0, 0, 0 }, { 16, 16, 16 }));
            } else {
                outBoxes.push_back(boxFrom16({ 0, 0, 0 }, { 16, 8, 16 }));
            }
            break;

        case BlockShape::Stairs: {
            const bool       isTop = (def.state.half == BlockHalf::Top);
            const StairShape shape = optCtx ? optCtx->stairShape : def.state.stairShape;
            outBoxes.push_back(isTop ? boxFrom16({ 0, 8, 0 }, { 16, 16, 16 })
                                     : boxFrom16({ 0, 0, 0 }, { 16, 8, 16 }));
            glm::vec3 riserFrom[2]{};
            glm::vec3 riserTo[2]{};
            int       riserCount = 0;
            collectStairRiserBoxes16(def.state.facing, def.state.half, shape, riserFrom, riserTo, riserCount);
            for (int i = 0; i < riserCount; ++i) {
                outBoxes.push_back(boxFrom16(riserFrom[i], riserTo[i]));
            }
            break;
        }

        case BlockShape::Torch:
            if (!def.state.wallMounted) {
                outBoxes.push_back(boxFrom16({ 6, 0, 6 }, { 10, 10, 10 }));
            } else {
                switch (def.state.facing) {
                    case HorizontalFacing::East:  outBoxes.push_back(boxFrom16({ 0, 3, 5.5f },  { 5, 13, 10.5f })); break;
                    case HorizontalFacing::West:  outBoxes.push_back(boxFrom16({ 11, 3, 5.5f }, { 16, 13, 10.5f })); break;
                    case HorizontalFacing::South: outBoxes.push_back(boxFrom16({ 5.5f, 3, 0 },  { 10.5f, 13, 5 })); break;
                    case HorizontalFacing::North: outBoxes.push_back(boxFrom16({ 5.5f, 3, 11 }, { 10.5f, 13, 16 })); break;
                }
            }
            break;

        case BlockShape::Fence: {
            const uint8_t m = optCtx ? optCtx->connectMask : 0u;
            const float x0 = ((m & BlockModelContext::CONNECT_WEST) != 0u)  ? 0.0f  : 6.0f;
            const float x1 = ((m & BlockModelContext::CONNECT_EAST) != 0u)  ? 16.0f : 10.0f;
            const float z0 = ((m & BlockModelContext::CONNECT_NORTH) != 0u) ? 0.0f  : 6.0f;
            const float z1 = ((m & BlockModelContext::CONNECT_SOUTH) != 0u) ? 16.0f : 10.0f;
            outBoxes.push_back(boxFrom16({ x0, 0, z0 }, { x1, 16, z1 }));
            break;
        }

        case BlockShape::Wall: {
            const uint8_t m = optCtx ? optCtx->connectMask : 0u;
            const float x0 = ((m & BlockModelContext::CONNECT_WEST) != 0u)  ? 0.0f  : 4.0f;
            const float x1 = ((m & BlockModelContext::CONNECT_EAST) != 0u)  ? 16.0f : 12.0f;
            const float z0 = ((m & BlockModelContext::CONNECT_NORTH) != 0u) ? 0.0f  : 4.0f;
            const float z1 = ((m & BlockModelContext::CONNECT_SOUTH) != 0u) ? 16.0f : 12.0f;
            const float y1 = (optCtx && !optCtx->wallUp && !optCtx->wallTall) ? 14.0f : 16.0f;
            outBoxes.push_back(boxFrom16({ x0, 0, z0 }, { x1, y1, z1 }));
            break;
        }

        case BlockShape::Pane: {
            const uint8_t m = optCtx ? optCtx->connectMask : 0u;
            outBoxes.push_back(boxFrom16({ 7, 0, 7 }, { 9, 16, 9 }));
            if ((m & BlockModelContext::CONNECT_NORTH) != 0u) outBoxes.push_back(boxFrom16({ 7, 0, 0 }, { 9, 16, 7 }));
            if ((m & BlockModelContext::CONNECT_SOUTH) != 0u) outBoxes.push_back(boxFrom16({ 7, 0, 9 }, { 9, 16, 16 }));
            if ((m & BlockModelContext::CONNECT_WEST) != 0u)  outBoxes.push_back(boxFrom16({ 0, 0, 7 }, { 7, 16, 9 }));
            if ((m & BlockModelContext::CONNECT_EAST) != 0u)  outBoxes.push_back(boxFrom16({ 9, 0, 7 }, { 16, 16, 9 }));
            break;
        }

        case BlockShape::FenceGate: {
            glm::vec3 f16{ 0.0f, 0.0f, 6.0f };
            glm::vec3 t16{ 16.0f, 16.0f, 10.0f };
            rotateBox16Y90(f16, t16, static_cast<int>(def.state.facing));
            outBoxes.push_back(boxFrom16(f16, t16));
            break;
        }

        case BlockShape::Trapdoor: {
            glm::vec3 f16{}, t16{};
            getTrapdoorBox16(def, f16, t16);
            outBoxes.push_back(boxFrom16(f16, t16));
            break;
        }

        case BlockShape::Lantern: {
            const float y0 = def.state.hanging ? 1.0f : 0.0f;
            outBoxes.push_back(boxFrom16({ 5, y0, 5 }, { 11, y0 + 9.0f, 11 }));
            break;
        }

        case BlockShape::Chain:
            if (def.state.axis == BlockAxis::X)      outBoxes.push_back(boxFrom16({ 0, 6.5f, 6.5f }, { 16, 9.5f, 9.5f }));
            else if (def.state.axis == BlockAxis::Z) outBoxes.push_back(boxFrom16({ 6.5f, 6.5f, 0 }, { 9.5f, 9.5f, 16 }));
            else                                     outBoxes.push_back(boxFrom16({ 6.5f, 0, 6.5f }, { 9.5f, 16, 9.5f }));
            break;

        case BlockShape::Ladder:
            switch (def.state.facing) {
                case HorizontalFacing::North: outBoxes.push_back(boxFrom16({ 0, 0, 13 }, { 16, 16, 16 })); break;
                case HorizontalFacing::South: outBoxes.push_back(boxFrom16({ 0, 0, 0 },  { 16, 16, 3 }));  break;
                case HorizontalFacing::East:  outBoxes.push_back(boxFrom16({ 0, 0, 0 },  { 3, 16, 16 }));  break;
                case HorizontalFacing::West:  outBoxes.push_back(boxFrom16({ 13, 0, 0 }, { 16, 16, 16 })); break;
            }
            break;

        case BlockShape::Carpet:
            outBoxes.push_back(boxFrom16({ 0, 0, 0 }, { 16, 1, 16 }));
            break;
    }
}

void BlockModel::buildCollisionBoxes(const BlockDef&          def,
                                     std::vector<ModelBox>&   outBoxes,
                                     const BlockModelContext* optCtx) {
    outBoxes.clear();
    if (def.renderLayer == BlockRenderLayer::None) return;

    // Non-collidable pass-through shapes
    if (def.shape == BlockShape::CrossQuad ||
        def.shape == BlockShape::Torch ||
        def.shape == BlockShape::Ladder ||
        def.id == Block::Water ||
        def.id == Block::Lava) {
        return;
    }

    if (def.shape == BlockShape::Cube) {
        if (def.isSolid || def.selectable) {
            outBoxes.push_back(ModelBox{ { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } });
        }
        return;
    }

    if (def.shape == BlockShape::FenceGate) {
        if (def.state.open) return; // Walk right through open fence gates!
        glm::vec3 f16{ 0.0f, 0.0f, 6.0f };
        glm::vec3 t16{ 16.0f, 24.0f, 10.0f }; // 1.5 blocks tall like Minecraft!
        rotateBox16Y90(f16, t16, static_cast<int>(def.state.facing));
        outBoxes.push_back(boxFrom16(f16, t16));
        return;
    }

    if (def.shape == BlockShape::Fence) {
        const uint8_t m = optCtx ? optCtx->connectMask : 0u;
        outBoxes.push_back(boxFrom16({ 6, 0, 6 }, { 10, 24, 10 })); // 1.5 blocks tall
        if ((m & BlockModelContext::CONNECT_NORTH) != 0u) outBoxes.push_back(boxFrom16({ 6, 0, 0 },  { 10, 24, 6 }));
        if ((m & BlockModelContext::CONNECT_SOUTH) != 0u) outBoxes.push_back(boxFrom16({ 6, 0, 10 }, { 10, 24, 16 }));
        if ((m & BlockModelContext::CONNECT_WEST) != 0u)  outBoxes.push_back(boxFrom16({ 0, 0, 6 },  { 6, 24, 10 }));
        if ((m & BlockModelContext::CONNECT_EAST) != 0u)  outBoxes.push_back(boxFrom16({ 10, 0, 6 }, { 16, 24, 10 }));
        return;
    }

    if (def.shape == BlockShape::Wall) {
        const uint8_t m = optCtx ? optCtx->connectMask : 0u;
        outBoxes.push_back(boxFrom16({ 4, 0, 4 }, { 12, 24, 12 })); // 1.5 blocks tall
        if ((m & BlockModelContext::CONNECT_NORTH) != 0u) outBoxes.push_back(boxFrom16({ 5, 0, 0 },  { 11, 24, 4 }));
        if ((m & BlockModelContext::CONNECT_SOUTH) != 0u) outBoxes.push_back(boxFrom16({ 5, 0, 12 }, { 11, 24, 16 }));
        if ((m & BlockModelContext::CONNECT_WEST) != 0u)  outBoxes.push_back(boxFrom16({ 0, 0, 5 },  { 4, 24, 11 }));
        if ((m & BlockModelContext::CONNECT_EAST) != 0u)  outBoxes.push_back(boxFrom16({ 12, 0, 5 }, { 16, 24, 11 }));
        return;
    }

    // All other shapes (Slab, Stairs, Pane, Trapdoor, Lantern, Chain, Carpet) match selection boxes 1:1
    buildSelectionBoxes(def, outBoxes, optCtx);
}

} // namespace voxel
