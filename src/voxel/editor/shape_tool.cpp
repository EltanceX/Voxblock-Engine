#include "voxel/editor/shape_tool.h"

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <queue>
#include <string>
#include <vector>

namespace voxel {

namespace {

uint64_t fnvMix(uint64_t h, uint64_t v) noexcept {
    h ^= v;
    h *= 1099511628211ull;
    return h;
}

uint64_t floatBits(float f) noexcept {
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return static_cast<uint64_t>(u);
}

glm::vec3 rotateInvYawPitch(const glm::vec3& p, float cosYaw, float sinYaw, float cosPitch, float sinPitch) noexcept {
    // Inverse yaw around +Y (rotate by -yaw):
    // x' =  x * cosY - z * sinY
    // z' =  x * sinY + z * cosY
    const float x1 = p.x * cosYaw - p.z * sinYaw;
    const float y1 = p.y;
    const float z1 = p.x * sinYaw + p.z * cosYaw;

    // Inverse pitch around +X (rotate by -pitch):
    // y'' = y1 * cosP + z1 * sinP
    // z'' = -y1 * sinP + z1 * cosP
    return {
        x1,
        y1 * cosPitch + z1 * sinPitch,
        -y1 * sinPitch + z1 * cosPitch
    };
}

} // namespace

ShapeTool::ShapeTool() {
    m_gizmo.setMode(GizmoMode::MoveAndResize);
}

const char* ShapeTool::shapeKindName(ShapeKind kind) noexcept {
    switch (kind) {
        case ShapeKind::Sphere:    return "Sphere";
        case ShapeKind::Ellipsoid: return "Ellipsoid";
        case ShapeKind::Cylinder:  return "Cylinder";
        case ShapeKind::Cone:      return "Cone";
        case ShapeKind::Torus:     return "Torus";
        case ShapeKind::Arch:      return "Arch";
        case ShapeKind::Pyramid:   return "Pyramid";
        case ShapeKind::Box:       return "Box";
    }
    return "Sphere";
}

void ShapeTool::onReset() {
    m_gizmo.reset();
    clearPlacement();
    m_lastHoverHit = {};
}

void ShapeTool::setCenter(const glm::ivec3& center) noexcept {
    if (!m_hasCenter || m_center != center) {
        m_center       = center;
        m_hasCenter    = true;
        m_previewDirty = true;
    }
}

void ShapeTool::clearPlacement() noexcept {
    m_hasCenter    = false;
    m_previewDirty = true;
    m_previewBuffer.clear();
    m_gizmo.reset();
}

void ShapeTool::rotateYaw(float deltaDeg) noexcept {
    m_settings.yawDeg += deltaDeg;
    while (m_settings.yawDeg > 180.0f) m_settings.yawDeg -= 360.0f;
    while (m_settings.yawDeg < -180.0f) m_settings.yawDeg += 360.0f;
    m_previewDirty = true;
}

bool ShapeTool::onAdjustSize(float delta) {
    const int step = (delta > 0.0f) ? 1 : ((delta < 0.0f) ? -1 : 0);
    if (step == 0) return false;
    m_settings.halfExtents.x = std::clamp(m_settings.halfExtents.x + step, 1, 32);
    m_settings.halfExtents.y = std::clamp(m_settings.halfExtents.y + step, 1, 32);
    m_settings.halfExtents.z = std::clamp(m_settings.halfExtents.z + step, 1, 32);
    m_previewDirty           = true;
    return true;
}

bool ShapeTool::evaluateLocalSolid(const glm::vec3& p) const noexcept {
    const float rx = static_cast<float>(std::clamp(m_settings.halfExtents.x, 1, 32));
    const float ry = (m_settings.kind == ShapeKind::Sphere)
                         ? rx
                         : static_cast<float>(std::clamp(m_settings.halfExtents.y, 1, 32));
    const float rz = (m_settings.kind == ShapeKind::Sphere)
                         ? rx
                         : static_cast<float>(std::clamp(m_settings.halfExtents.z, 1, 32));

    // Half-voxel tolerance gives crisp symmetric voxelization for small radii
    const float eps = 0.25f;

    switch (m_settings.kind) {
        case ShapeKind::Sphere: {
            const float r = rx + eps;
            return glm::dot(p, p) <= r * r;
        }
        case ShapeKind::Ellipsoid: {
            const float nx = p.x / (rx + eps);
            const float ny = p.y / (ry + eps);
            const float nz = p.z / (rz + eps);
            return (nx * nx + ny * ny + nz * nz) <= 1.0f;
        }
        case ShapeKind::Cylinder: {
            if (std::abs(p.y) > ry + 0.01f) return false;
            const float nx = p.x / (rx + eps);
            const float nz = p.z / (rz + eps);
            return (nx * nx + nz * nz) <= 1.0f;
        }
        case ShapeKind::Cone: {
            if (p.y < -ry - 0.01f || p.y > ry + 0.01f) return false;
            const float t = std::clamp((p.y + ry) / std::max(1.0f, 2.0f * ry), 0.0f, 1.0f);
            const float s = std::max(0.0f, 1.0f - t);
            const float curRx = rx * s + 0.35f;
            const float curRz = rz * s + 0.35f;
            const float nx    = p.x / curRx;
            const float nz    = p.z / curRz;
            return (nx * nx + nz * nz) <= 1.0f;
        }
        case ShapeKind::Torus: {
            const float tr    = static_cast<float>(std::clamp(m_settings.tubeRadius, 1, std::max(1, static_cast<int>(rx) - 1)));
            const float major = std::max(1.0f, rx - tr);
            const float vr    = std::max(1.0f, std::min(ry, tr));
            const float q     = std::sqrt(p.x * p.x + p.z * p.z) - major;
            const float nq    = q / (tr + eps);
            const float ny    = p.y / (vr + eps);
            return (nq * nq + ny * ny) <= 1.0f;
        }
        case ShapeKind::Arch: {
            if (std::abs(p.z) > rz + 0.01f) return false;
            if (p.y < -ry - 0.01f || p.y > ry + 0.01f) return false;
            const float thick  = static_cast<float>(std::clamp(m_settings.tubeRadius, 1, std::max(1, static_cast<int>(std::min(rx, ry)) - 1)));
            const float innerX = std::max(0.5f, rx - thick);
            const float innerY = std::max(0.5f, ry - thick);
            if (p.y <= 0.0f) {
                // Vertical supporting piers below springline
                const float ax = std::abs(p.x);
                return ax <= rx + 0.01f && ax >= innerX - 0.01f;
            }
            // Upper semicircular / elliptical arch vault
            const float ox = p.x / (rx + eps);
            const float oy = p.y / (ry + eps);
            if (ox * ox + oy * oy > 1.0f) return false;
            const float ix = p.x / std::max(0.25f, innerX - 0.15f);
            const float iy = p.y / std::max(0.25f, innerY - 0.15f);
            return (ix * ix + iy * iy) >= 1.0f;
        }
        case ShapeKind::Pyramid: {
            if (p.y < -ry - 0.01f || p.y > ry + 0.01f) return false;
            const float t     = std::clamp((p.y + ry) / std::max(1.0f, 2.0f * ry), 0.0f, 1.0f);
            const float s     = std::max(0.0f, 1.0f - t);
            const float curRx = rx * s + 0.35f;
            const float curRz = rz * s + 0.35f;
            return std::abs(p.x) <= curRx && std::abs(p.z) <= curRz;
        }
        case ShapeKind::Box: {
            return std::abs(p.x) <= rx + 0.01f &&
                   std::abs(p.y) <= ry + 0.01f &&
                   std::abs(p.z) <= rz + 0.01f;
        }
    }
    return false;
}

uint64_t ShapeTool::computeStateHash(const BlockPalette& palette, BlockId activeHotbarBlock) const noexcept {
    uint64_t h = 14695981039346656037ull;
    h = fnvMix(h, static_cast<uint64_t>(m_settings.kind));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.halfExtents.x));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.halfExtents.y));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.halfExtents.z));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.tubeRadius));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.hollow ? 1u : 0u));
    h = fnvMix(h, static_cast<uint64_t>(m_settings.wallThickness));
    h = fnvMix(h, floatBits(m_settings.yawDeg));
    h = fnvMix(h, floatBits(m_settings.pitchDeg));
    h = fnvMix(h, static_cast<uint64_t>(activeHotbarBlock));
    h = fnvMix(h, static_cast<uint64_t>(palette.mode));
    h = fnvMix(h, floatBits(palette.noiseScale));
    h = fnvMix(h, floatBits(palette.slopeJitterDeg));
    h = fnvMix(h, static_cast<uint64_t>(palette.seed));
    h = fnvMix(h, static_cast<uint64_t>(palette.entries.size()));
    for (const auto& e : palette.entries) {
        h = fnvMix(h, static_cast<uint64_t>(e.blockId));
        h = fnvMix(h, floatBits(e.weight));
    }
    if (palette.isMultiBlockActive()) {
        // World-space noise/hash palettes depend on world placement coordinates
        h = fnvMix(h, static_cast<uint64_t>(static_cast<uint32_t>(m_center.x)));
        h = fnvMix(h, static_cast<uint64_t>(static_cast<uint32_t>(m_center.y)));
        h = fnvMix(h, static_cast<uint64_t>(static_cast<uint32_t>(m_center.z)));
    }
    return h;
}

void ShapeTool::rebuildPreviewBuffer(const BlockPalette&  palette,
                                     BlockId              activeHotbarBlock,
                                     const BlockRegistry& registry) {
    if (!m_hasCenter) {
        m_previewBuffer.clear();
        m_previewDirty = false;
        return;
    }

    const int rx = std::clamp(m_settings.halfExtents.x, 1, 32);
    const int ry = (m_settings.kind == ShapeKind::Sphere) ? rx : std::clamp(m_settings.halfExtents.y, 1, 32);
    const int rz = (m_settings.kind == ShapeKind::Sphere) ? rx : std::clamp(m_settings.halfExtents.z, 1, 32);

    const float yawRad   = glm::radians(m_settings.yawDeg);
    const float pitchRad = glm::radians(m_settings.pitchDeg);
    const float cosYaw   = std::cos(yawRad);
    const float sinYaw   = std::sin(yawRad);
    const float cosPitch = std::cos(pitchRad);
    const float sinPitch = std::sin(pitchRad);

    // Compute conservative axis-aligned bounding half-extents after rotation
    int boundX = rx;
    int boundY = ry;
    int boundZ = rz;
    if (std::abs(m_settings.yawDeg) > 0.01f || std::abs(m_settings.pitchDeg) > 0.01f) {
        const float maxR = std::ceil(std::sqrt(static_cast<float>(rx * rx + ry * ry + rz * rz)));
        const int   mr   = std::clamp(static_cast<int>(maxR), 1, 44);
        boundX = mr;
        boundY = mr;
        boundZ = mr;
    }

    const int sx = boundX * 2 + 1;
    const int sy = boundY * 2 + 1;
    const int sz = boundZ * 2 + 1;
    const size_t total = static_cast<size_t>(sx) * static_cast<size_t>(sy) * static_cast<size_t>(sz);
    if (total == 0 || total > VoxelBuffer::MAX_VOLUME_VOXELS) {
        m_previewBuffer.clear();
        m_previewDirty = false;
        return;
    }

    auto idx3 = [sx, sz](int x, int y, int z) noexcept -> size_t {
        return static_cast<size_t>((y * sz + z) * sx + x);
    };

    std::vector<uint8_t> solid(total, 0u);
    glm::ivec3 minFilled{ sx, sy, sz };
    glm::ivec3 maxFilled{ -1, -1, -1 };

    const bool hasRotation = (std::abs(m_settings.yawDeg) > 0.01f || std::abs(m_settings.pitchDeg) > 0.01f);

    for (int ly = 0; ly < sy; ++ly) {
        const float dy = static_cast<float>(ly - boundY);
        for (int lz = 0; lz < sz; ++lz) {
            const float dz = static_cast<float>(lz - boundZ);
            for (int lx = 0; lx < sx; ++lx) {
                const float dx = static_cast<float>(lx - boundX);
                const glm::vec3 p = hasRotation
                                        ? rotateInvYawPitch({ dx, dy, dz }, cosYaw, sinYaw, cosPitch, sinPitch)
                                        : glm::vec3{ dx, dy, dz };
                if (evaluateLocalSolid(p)) {
                    solid[idx3(lx, ly, lz)] = 1u;
                    minFilled = glm::min(minFilled, glm::ivec3(lx, ly, lz));
                    maxFilled = glm::max(maxFilled, glm::ivec3(lx, ly, lz));
                }
            }
        }
    }

    if (maxFilled.x < minFilled.x) {
        m_previewBuffer.clear();
        m_previewDirty = false;
        return;
    }

    // Optional watertight hollow shell via exact 6-neighbor distance-to-outside BFS
    std::vector<uint8_t> keep = solid;
    if (m_settings.hollow) {
        const int maxWall = std::clamp(m_settings.wallThickness, 1, 8);
        std::vector<int16_t> dist(total, -1);
        std::queue<size_t>   q;

        auto isSolidAt = [&](int x, int y, int z) noexcept -> bool {
            if (x < 0 || y < 0 || z < 0 || x >= sx || y >= sy || z >= sz) return false;
            return solid[idx3(x, y, z)] != 0u;
        };

        // Seed all surface voxels (distance = 1 from exterior air)
        for (int y = minFilled.y; y <= maxFilled.y; ++y) {
            for (int z = minFilled.z; z <= maxFilled.z; ++z) {
                for (int x = minFilled.x; x <= maxFilled.x; ++x) {
                    const size_t i = idx3(x, y, z);
                    if (solid[i] == 0u) continue;
                    const bool exposed = !isSolidAt(x + 1, y, z) || !isSolidAt(x - 1, y, z) ||
                                         !isSolidAt(x, y + 1, z) || !isSolidAt(x, y - 1, z) ||
                                         !isSolidAt(x, y, z + 1) || !isSolidAt(x, y, z - 1);
                    if (exposed) {
                        dist[i] = 1;
                        if (maxWall > 1) q.push(i);
                    }
                }
            }
        }

        static constexpr int kDirs[6][3] = {
            { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }
        };
        while (!q.empty()) {
            const size_t cur = q.front();
            q.pop();
            const int16_t curD = dist[cur];
            if (curD >= maxWall) continue;

            const int cx = static_cast<int>(cur % static_cast<size_t>(sx));
            const int cz = static_cast<int>((cur / static_cast<size_t>(sx)) % static_cast<size_t>(sz));
            const int cy = static_cast<int>(cur / (static_cast<size_t>(sx) * static_cast<size_t>(sz)));
            for (const auto& d : kDirs) {
                const int nx = cx + d[0];
                const int ny = cy + d[1];
                const int nz = cz + d[2];
                if (nx < minFilled.x || ny < minFilled.y || nz < minFilled.z ||
                    nx > maxFilled.x || ny > maxFilled.y || nz > maxFilled.z) {
                    continue;
                }
                const size_t ni = idx3(nx, ny, nz);
                if (solid[ni] != 0u && dist[ni] < 0) {
                    dist[ni] = static_cast<int16_t>(curD + 1);
                    if (dist[ni] < maxWall) q.push(ni);
                }
            }
        }

        for (int y = minFilled.y; y <= maxFilled.y; ++y) {
            for (int z = minFilled.z; z <= maxFilled.z; ++z) {
                for (int x = minFilled.x; x <= maxFilled.x; ++x) {
                    const size_t i = idx3(x, y, z);
                    if (solid[i] != 0u && (dist[i] < 0 || dist[i] > maxWall)) {
                        keep[i] = 0u;
                    }
                }
            }
        }
    }

    const glm::ivec3 tightSize = maxFilled - minFilled + glm::ivec3(1);
    const glm::ivec3 origin    = m_center - glm::ivec3(boundX, boundY, boundZ) + minFilled;
    if (!m_previewBuffer.allocate(tightSize)) {
        m_previewBuffer.clear();
        m_previewDirty = false;
        return;
    }
    m_previewOrigin = origin;

    auto solidVal = [&](int x, int y, int z) noexcept -> float {
        if (x < 0 || y < 0 || z < 0 || x >= sx || y >= sy || z >= sz) return 0.0f;
        return solid[idx3(x, y, z)] != 0u ? 1.0f : 0.0f;
    };

    const bool needSlope = (palette.mode == PaletteSampleMode::SlopeGradient && !palette.entries.empty());

    for (int y = minFilled.y; y <= maxFilled.y; ++y) {
        for (int z = minFilled.z; z <= maxFilled.z; ++z) {
            for (int x = minFilled.x; x <= maxFilled.x; ++x) {
                if (keep[idx3(x, y, z)] == 0u) continue;

                const glm::ivec3 localPos = glm::ivec3(x, y, z) - minFilled;
                const glm::ivec3 worldPos = origin + localPos;

                float slopeDeg = 0.0f;
                if (needSlope) {
                    const glm::vec3 grad{
                        solidVal(x - 1, y, z) - solidVal(x + 1, y, z),
                        solidVal(x, y - 1, z) - solidVal(x, y + 1, z),
                        solidVal(x, y, z - 1) - solidVal(x, y, z + 1)
                    };
                    if (glm::dot(grad, grad) > 1e-4f) {
                        slopeDeg = BlockMask::slopeDegFromNormal(glm::normalize(grad));
                    } else {
                        const glm::vec3 radial{
                            static_cast<float>(x - boundX),
                            static_cast<float>(y - boundY),
                            static_cast<float>(z - boundZ)
                        };
                        if (glm::dot(radial, radial) > 1e-4f) {
                            slopeDeg = BlockMask::slopeDegFromNormal(glm::normalize(radial));
                        }
                    }
                }

                const BlockId bid = palette.sample(worldPos, slopeDeg, activeHotbarBlock, Block::Stone, registry);
                m_previewBuffer.setVoxel(localPos, bid, true);
            }
        }
    }

    m_lastBuiltHash = computeStateHash(palette, activeHotbarBlock);
    m_previewDirty  = false;
}

void ShapeTool::ensurePreviewBuilt(const BlockPalette&  palette,
                                   BlockId              activeHotbarBlock,
                                   const BlockRegistry& registry) {
    if (!m_hasCenter) return;
    const uint64_t curHash = computeStateHash(palette, activeHotbarBlock);
    if (m_previewDirty || curHash != m_lastBuiltHash || m_previewBuffer.empty()) {
        rebuildPreviewBuffer(palette, activeHotbarBlock, registry);
    }
}

uint32_t ShapeTool::commitShape(World&                world,
                                const BlockPalette&   palette,
                                BlockId               activeHotbarBlock,
                                const BlockMask&      mask,
                                const VoxelSelection& selection,
                                const BlockRegistry&  registry,
                                EditHistory&          history,
                                const SymmetryState*  optSymmetry) {
    if (!m_hasCenter) return 0;
    ensurePreviewBuilt(palette, activeHotbarBlock, registry);
    if (m_previewBuffer.empty()) return 0;

    const BlockMask*      useMask = (m_settings.respectMask && mask.enabled) ? &mask : nullptr;
    const VoxelSelection* useSel  = (!selection.empty()) ? &selection : nullptr;
    const std::string     label   = std::string("Shape: ") + shapeKindName(m_settings.kind);

    const uint32_t modified = m_previewBuffer.commitToWorld(
        world,
        m_previewOrigin,
        true,
        useMask,
        registry,
        history,
        label,
        1,
        { 0, 0, 0 },
        useSel,
        optSymmetry);

    if (!m_settings.keepActiveAfterStamp) {
        clearPlacement();
    }
    return modified;
}

void ShapeTool::onUpdate(const EditorFrameInput& input, EditorContext& ctx) {
    m_lastCamPos   = input.cameraPos;
    m_lastHoverHit = input.hoverHit;

    // Update 3D Move/Resize Gizmo if shape placement is active
    if (m_hasCenter && !m_previewBuffer.empty()) {
        const glm::vec3 boxMin = glm::vec3(m_previewOrigin);
        const glm::vec3 boxMax = glm::vec3(m_previewOrigin + m_previewBuffer.size());

        const GizmoDragDelta drag = m_gizmo.update(
            boxMin,
            boxMax,
            true,
            input.cameraPos,
            input.rayOrigin,
            input.rayDir,
            input.lmbDown,
            input.lmbPressed,
            input.allowStartAction);

        if (drag.handle != GizmoHandle::None && drag.intDelta != 0) {
            if (TransformGizmo3D::isMoveHandle(drag.handle)) {
                const glm::ivec3 step = glm::ivec3(glm::round(TransformGizmo3D::handleAxis(drag.handle))) * drag.intDelta;
                m_center += step;
                m_previewOrigin += step;
                if (ctx.palette.isMultiBlockActive()) {
                    m_previewDirty = true;
                }
            } else if (TransformGizmo3D::isResizeHandle(drag.handle)) {
                const FaceDir f = TransformGizmo3D::resizeHandleToFace(drag.handle);
                if (f == FaceDir::PosX || f == FaceDir::NegX) {
                    m_settings.halfExtents.x = std::clamp(m_settings.halfExtents.x + drag.intDelta, 1, 32);
                    if (m_settings.kind == ShapeKind::Sphere) {
                        m_settings.halfExtents.y = m_settings.halfExtents.x;
                        m_settings.halfExtents.z = m_settings.halfExtents.x;
                    }
                } else if (f == FaceDir::PosY || f == FaceDir::NegY) {
                    m_settings.halfExtents.y = std::clamp(m_settings.halfExtents.y + drag.intDelta, 1, 32);
                    if (m_settings.kind == ShapeKind::Sphere) {
                        m_settings.halfExtents.x = m_settings.halfExtents.y;
                        m_settings.halfExtents.z = m_settings.halfExtents.y;
                    }
                } else {
                    m_settings.halfExtents.z = std::clamp(m_settings.halfExtents.z + drag.intDelta, 1, 32);
                    if (m_settings.kind == ShapeKind::Sphere) {
                        m_settings.halfExtents.x = m_settings.halfExtents.z;
                        m_settings.halfExtents.y = m_settings.halfExtents.z;
                    }
                }
                m_previewDirty = true;
            }
            ensurePreviewBuilt(ctx.palette, input.activeHotbarBlock, ctx.registry);
            return;
        }
        if (m_gizmo.isDragging()) {
            ensurePreviewBuilt(ctx.palette, input.activeHotbarBlock, ctx.registry);
            return;
        }
    } else {
        m_gizmo.reset();
    }

    // LMB on world surface snaps shape placement cleanly onto the hit face
    if (input.allowStartAction && input.lmbPressed && !m_gizmo.isHoveredOrDragging() && input.hoverHit.hit) {
        const int ry = (m_settings.kind == ShapeKind::Sphere)
                           ? std::clamp(m_settings.halfExtents.x, 1, 32)
                           : std::clamp(m_settings.halfExtents.y, 1, 32);
        glm::ivec3 nextCenter = input.hoverHit.blockPos + input.hoverHit.faceNormal;
        if (!input.shiftDown) {
            // Rest bottom of shape onto ground when clicking top face, or center on side/bottom
            if (input.hoverHit.faceNormal.y > 0) {
                nextCenter.y += ry;
            } else if (input.hoverHit.faceNormal.y < 0) {
                nextCenter.y -= ry;
            }
        }
        setCenter(nextCenter);
    }

    ensurePreviewBuilt(ctx.palette, input.activeHotbarBlock, ctx.registry);
}

void ShapeTool::appendPreviewLines(const World& /*world*/, DebugLineBatch& outLines) const {
    if (m_hasCenter && !m_previewBuffer.empty()) {
        const glm::vec3 bMin = glm::vec3(m_previewOrigin);
        const glm::vec3 bMax = glm::vec3(m_previewOrigin + m_previewBuffer.size());
        outLines.addBox(bMin - glm::vec3(0.02f), bMax + glm::vec3(0.02f), { 0.25f, 0.96f, 0.72f, 0.92f });

        // Center crosshair inside shape
        const glm::vec3 c = glm::vec3(m_center) + glm::vec3(0.5f);
        outLines.addLine(c - glm::vec3(0.6f, 0, 0), c + glm::vec3(0.6f, 0, 0), { 1.0f, 0.90f, 0.30f, 0.95f });
        outLines.addLine(c - glm::vec3(0, 0.6f, 0), c + glm::vec3(0, 0.6f, 0), { 1.0f, 0.90f, 0.30f, 0.95f });
        outLines.addLine(c - glm::vec3(0, 0, 0.6f), c + glm::vec3(0, 0, 0.6f), { 1.0f, 0.90f, 0.30f, 0.95f });

        m_gizmo.appendLines(bMin, bMax, true, m_lastCamPos, outLines);
    } else if (m_lastHoverHit.hit) {
        const glm::vec3 p = glm::vec3(m_lastHoverHit.blockPos + m_lastHoverHit.faceNormal);
        outLines.addBox(p, p + glm::vec3(1.0f), { 0.25f, 0.96f, 0.72f, 0.85f });
    }
}

} // namespace voxel
