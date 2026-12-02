#include "voxel/editor/voxel_buffer.h"
#include "voxel/block_model.h"
#include "voxel/editor/symmetry.h"

#include <glm/common.hpp>

#include <algorithm>
#include <limits>

namespace voxel {

namespace {

void getWorldYBounds(const World& world, int& outMinY, int& outMaxY) noexcept {
    if (world.isDemoMode()) {
        outMinY = 0;
        outMaxY = CHUNK_SIZE - 1;
    } else {
        const auto& p = world.generator().params();
        outMinY       = p.minChunkY * CHUNK_SIZE;
        outMaxY       = (p.maxChunkY + 1) * CHUNK_SIZE - 1;
    }
}

void pushGhostQuad(std::vector<GhostVoxelVertex>& out,
                   const glm::vec3&               p0,
                   const glm::vec3&               p1,
                   const glm::vec3&               p2,
                   const glm::vec3&               p3,
                   const glm::vec3&               normal,
                   uint32_t                       texLayer,
                   uint32_t                       flags,
                   uint8_t                        uvRotCW = 0u) {
    static constexpr glm::vec2 kBaseUvs[4] = {
        { 0.0f, 1.0f },
        { 1.0f, 1.0f },
        { 1.0f, 0.0f },
        { 0.0f, 0.0f }
    };
    const uint8_t r = uvRotCW & 3u;
    const GhostVoxelVertex v0{ p0, normal, kBaseUvs[(0u + 4u - r) & 3u], texLayer, flags };
    const GhostVoxelVertex v1{ p1, normal, kBaseUvs[(1u + 4u - r) & 3u], texLayer, flags };
    const GhostVoxelVertex v2{ p2, normal, kBaseUvs[(2u + 4u - r) & 3u], texLayer, flags };
    const GhostVoxelVertex v3{ p3, normal, kBaseUvs[(3u + 4u - r) & 3u], texLayer, flags };
    out.push_back(v0);
    out.push_back(v1);
    out.push_back(v2);
    out.push_back(v0);
    out.push_back(v2);
    out.push_back(v3);
}

} // namespace

void VoxelBuffer::clear() noexcept {
    m_size          = { 0, 0, 0 };
    m_voxels.clear();
    m_present.clear();
    m_presentCount  = 0;
    m_nonEmptyCount = 0;
    m_revision++;
}

bool VoxelBuffer::allocate(const glm::ivec3& dimensions) {
    if (dimensions.x <= 0 || dimensions.y <= 0 || dimensions.z <= 0) {
        clear();
        return false;
    }
    const uint64_t vol = static_cast<uint64_t>(dimensions.x)
                       * static_cast<uint64_t>(dimensions.y)
                       * static_cast<uint64_t>(dimensions.z);
    if (vol > MAX_VOLUME_VOXELS) {
        return false;
    }
    m_size = dimensions;
    m_voxels.assign(static_cast<size_t>(vol), Block::Air);
    m_present.assign(static_cast<size_t>(vol), 0u);
    m_presentCount  = 0;
    m_nonEmptyCount = 0;
    m_revision++;
    return true;
}

bool VoxelBuffer::inBounds(const glm::ivec3& localPos) const noexcept {
    return localPos.x >= 0 && localPos.y >= 0 && localPos.z >= 0 &&
           localPos.x < m_size.x && localPos.y < m_size.y && localPos.z < m_size.z;
}

bool VoxelBuffer::isPresent(const glm::ivec3& localPos) const noexcept {
    if (!inBounds(localPos)) return false;
    return m_present[flatIndex(localPos.x, localPos.y, localPos.z)] != 0u;
}

BlockId VoxelBuffer::getVoxel(const glm::ivec3& localPos) const noexcept {
    if (!inBounds(localPos)) return Block::Air;
    const size_t i = flatIndex(localPos.x, localPos.y, localPos.z);
    return (m_present[i] != 0u) ? m_voxels[i] : Block::Air;
}

void VoxelBuffer::setVoxel(const glm::ivec3& localPos, BlockId id, bool present) noexcept {
    if (!inBounds(localPos)) return;
    const size_t  i          = flatIndex(localPos.x, localPos.y, localPos.z);
    const bool    wasPresent = (m_present[i] != 0u);
    const BlockId oldId      = wasPresent ? m_voxels[i] : Block::Air;

    if (wasPresent) {
        m_presentCount--;
        if (oldId != Block::Air) m_nonEmptyCount--;
    }

    m_present[i] = present ? 1u : 0u;
    m_voxels[i]  = present ? id : Block::Air;

    if (present) {
        m_presentCount++;
        if (id != Block::Air) m_nonEmptyCount++;
    }
    m_revision++;
}

void VoxelBuffer::recountStats() noexcept {
    uint32_t pres = 0;
    uint32_t nonA = 0;
    for (size_t i = 0; i < m_voxels.size(); ++i) {
        if (m_present[i] != 0u) {
            pres++;
            if (m_voxels[i] != Block::Air) nonA++;
        }
    }
    m_presentCount  = pres;
    m_nonEmptyCount = nonA;
}

bool VoxelBuffer::captureFromWorld(const World&          world,
                                   const VoxelSelection& selection,
                                   const BlockRegistry&  registry,
                                   bool                  ignoreAir) {
    if (selection.empty()) {
        clear();
        return false;
    }

    const glm::ivec3 lo = selection.minPos();
    const glm::ivec3 sz = selection.size();
    if (!allocate(sz)) {
        return false;
    }

    selection.forEachVoxel([&](const glm::ivec3& wp) {
        const BlockId id = world.getBlock(wp);
        if (ignoreAir && (id == Block::Air || registry.get(id).renderLayer == BlockRenderLayer::None)) {
            return;
        }
        const glm::ivec3 lp = wp - lo;
        const size_t     i  = flatIndex(lp.x, lp.y, lp.z);
        m_present[i]        = 1u;
        m_voxels[i]         = id;
    });

    recountStats();
    m_revision++;
    return m_presentCount > 0;
}

void VoxelBuffer::cropToNonAir() {
    if (m_nonEmptyCount == 0) {
        clear();
        return;
    }

    glm::ivec3 lo(std::numeric_limits<int>::max());
    glm::ivec3 hi(std::numeric_limits<int>::min());
    for (int y = 0; y < m_size.y; ++y) {
        for (int z = 0; z < m_size.z; ++z) {
            for (int x = 0; x < m_size.x; ++x) {
                const size_t i = flatIndex(x, y, z);
                if (m_present[i] != 0u && m_voxels[i] != Block::Air) {
                    lo = glm::min(lo, glm::ivec3{ x, y, z });
                    hi = glm::max(hi, glm::ivec3{ x, y, z });
                }
            }
        }
    }

    const glm::ivec3 newSz = (hi - lo) + glm::ivec3(1);
    if (lo == glm::ivec3(0) && newSz == m_size) {
        return;
    }

    const size_t         newVol = static_cast<size_t>(newSz.x) * newSz.y * newSz.z;
    std::vector<BlockId> nextVox(newVol, Block::Air);
    std::vector<uint8_t> nextPres(newVol, 0u);

    for (int y = 0; y < newSz.y; ++y) {
        for (int z = 0; z < newSz.z; ++z) {
            for (int x = 0; x < newSz.x; ++x) {
                const size_t si = flatIndex(lo.x + x, lo.y + y, lo.z + z);
                const size_t di = static_cast<size_t>((y * newSz.z + z) * newSz.x + x);
                nextVox[di]     = m_voxels[si];
                nextPres[di]    = m_present[si];
            }
        }
    }

    m_size    = newSz;
    m_voxels  = std::move(nextVox);
    m_present = std::move(nextPres);
    recountStats();
    m_revision++;
}

void VoxelBuffer::rotateY90(int quarterTurnsCW, const BlockRegistry* optRegistry) {
    if (empty()) return;
    const int turns = ((quarterTurnsCW % 4) + 4) % 4;
    if (turns == 0) return;

    for (int t = 0; t < turns; ++t) {
        const glm::ivec3     newSz{ m_size.z, m_size.y, m_size.x };
        const size_t         vol = static_cast<size_t>(newSz.x) * newSz.y * newSz.z;
        std::vector<BlockId> nextVox(vol, Block::Air);
        std::vector<uint8_t> nextPres(vol, 0u);

        // 90 deg CW looking down from +Y: (x, y, z) -> (sizeZ - 1 - z, y, x)
        for (int y = 0; y < m_size.y; ++y) {
            for (int z = 0; z < m_size.z; ++z) {
                for (int x = 0; x < m_size.x; ++x) {
                    const size_t si = flatIndex(x, y, z);
                    const int    nx = (m_size.z - 1) - z;
                    const int    nz = x;
                    const size_t di = static_cast<size_t>((y * newSz.z + nz) * newSz.x + nx);
                    const BlockId srcId = m_voxels[si];
                    nextVox[di]     = (optRegistry && m_present[si] != 0u) ? optRegistry->rotateStateY90(srcId, 1) : srcId;
                    nextPres[di]    = m_present[si];
                }
            }
        }
        m_size    = newSz;
        m_voxels  = std::move(nextVox);
        m_present = std::move(nextPres);
    }
    m_revision++;
}

void VoxelBuffer::flipAxis(int axis, const BlockRegistry* optRegistry) {
    if (empty() || axis < 0 || axis > 2) return;

    const size_t         vol = m_voxels.size();
    std::vector<BlockId> nextVox(vol, Block::Air);
    std::vector<uint8_t> nextPres(vol, 0u);

    for (int y = 0; y < m_size.y; ++y) {
        for (int z = 0; z < m_size.z; ++z) {
            for (int x = 0; x < m_size.x; ++x) {
                const int    nx = (axis == 0) ? (m_size.x - 1 - x) : x;
                const int    ny = (axis == 1) ? (m_size.y - 1 - y) : y;
                const int    nz = (axis == 2) ? (m_size.z - 1 - z) : z;
                const size_t si = flatIndex(x, y, z);
                const size_t di = flatIndex(nx, ny, nz);
                const BlockId srcId = m_voxels[si];
                nextVox[di]     = (optRegistry && m_present[si] != 0u) ? optRegistry->mirrorState(srcId, axis) : srcId;
                nextPres[di]    = m_present[si];
            }
        }
    }
    m_voxels  = std::move(nextVox);
    m_present = std::move(nextPres);
    m_revision++;
}

uint32_t VoxelBuffer::commitToWorld(World&                world,
                                    const glm::ivec3&     origin,
                                    bool                  ignoreAir,
                                    const BlockMask*      mask,
                                    const BlockRegistry&  registry,
                                    EditHistory&          history,
                                    const std::string&    txLabel,
                                    int                   stackCount,
                                    const glm::ivec3&     stackStep,
                                    const VoxelSelection* optSelection,
                                    const SymmetryState*  optSymmetry) const {
    if (m_presentCount == 0) return 0;

    int minWorldY = 0, maxWorldY = 0;
    getWorldYBounds(world, minWorldY, maxWorldY);

    const int copies = std::clamp(stackCount, 1, 32);
    std::vector<VoxelBlockEdit> edits;
    edits.reserve(std::min<size_t>(static_cast<size_t>(m_presentCount) * static_cast<size_t>(copies), 262144u));

    for (int c = 0; c < copies; ++c) {
        const glm::ivec3 baseOrigin = origin + stackStep * c;
        for (int y = 0; y < m_size.y; ++y) {
            const int wy = baseOrigin.y + y;
            if (wy < minWorldY || wy > maxWorldY) continue;
            for (int z = 0; z < m_size.z; ++z) {
                const int wz = baseOrigin.z + z;
                for (int x = 0; x < m_size.x; ++x) {
                    const size_t i = flatIndex(x, y, z);
                    if (m_present[i] == 0u) continue;
                    const BlockId targetId = m_voxels[i];
                    if (ignoreAir && targetId == Block::Air) continue;

                    const glm::ivec3 wp{ baseOrigin.x + x, wy, wz };
                    const BlockId    cur = world.getBlock(wp);
                    if (cur == targetId) continue;
                    if (mask && mask->enabled && !mask->matches(wp, cur, -1.0f, -1, registry, world, optSelection)) {
                        continue;
                    }
                    edits.push_back(VoxelBlockEdit{ wp, targetId });
                }
            }
        }
    }

    if (edits.empty()) return 0;

    std::vector<VoxelBlockUndoEntry> undoEntries;
    const uint32_t modified = SymmetryState::applyEditsOptional(optSymmetry, world, edits, &undoEntries, &registry);
    if (modified > 0 && !undoEntries.empty()) {
        history.pushEdits(txLabel, undoEntries);
    }
    return modified;
}

GhostVoxelMesh VoxelBuffer::buildGhostMesh(const BlockRegistry& registry, uint32_t maxQuads) const {
    GhostVoxelMesh mesh{};
    mesh.sourceRevision = m_revision;
    if (m_nonEmptyCount == 0 || maxQuads == 0) {
        return mesh;
    }

    mesh.vertices.reserve(std::min<size_t>(static_cast<size_t>(m_nonEmptyCount) * 18u,
                                           static_cast<size_t>(maxQuads) * 6u));
    uint32_t emittedQuads = 0;

    auto sampleNeighbor = [&](int x, int y, int z) noexcept -> BlockId {
        if (x < 0 || y < 0 || z < 0 || x >= m_size.x || y >= m_size.y || z >= m_size.z) {
            return Block::Air;
        }
        const size_t i = flatIndex(x, y, z);
        return (m_present[i] != 0u) ? m_voxels[i] : Block::Air;
    };

    for (int y = 0; y < m_size.y && emittedQuads < maxQuads; ++y) {
        for (int z = 0; z < m_size.z && emittedQuads < maxQuads; ++z) {
            for (int x = 0; x < m_size.x && emittedQuads < maxQuads; ++x) {
                const size_t i = flatIndex(x, y, z);
                if (m_present[i] == 0u) continue;
                const BlockId id = m_voxels[i];
                if (id == Block::Air) continue;

                const BlockDef& def = registry.get(id);
                if (def.renderLayer == BlockRenderLayer::None) continue;

                uint32_t flags = 0u;
                if (def.renderLayer == BlockRenderLayer::AlphaTest) flags |= 1u;
                if (def.emission > 0)                               flags |= 2u;

                const float fx = static_cast<float>(x);
                const float fy = static_cast<float>(y);
                const float fz = static_cast<float>(z);

                if (def.shape != BlockShape::Cube) {
                    BlockModelContext        ctx{};
                    const BlockModelContext* ctxPtr = nullptr;
                    if (BlockModel::needsNeighborContext(def.shape)) {
                        BlockModelNeighbors nb{};
                        nb.north = sampleNeighbor(x, y, z - 1);
                        nb.east  = sampleNeighbor(x + 1, y, z);
                        nb.south = sampleNeighbor(x, y, z + 1);
                        nb.west  = sampleNeighbor(x - 1, y, z);
                        nb.up    = sampleNeighbor(x, y + 1, z);
                        nb.down  = sampleNeighbor(x, y - 1, z);
                        ctx    = BlockModel::computeContext(def, nb, registry);
                        ctxPtr = &ctx;
                    }
                    std::vector<ModelQuad> quads;
                    BlockModel::buildQuads(def, quads, ctxPtr);
                    for (const ModelQuad& q : quads) {
                        if (emittedQuads >= maxQuads) break;
                        if (q.cullable) {
                            int dx = 0, dy = 0, dz = 0;
                            switch (q.cullFace) {
                                case FaceDir::PosX: dx =  1; break;
                                case FaceDir::NegX: dx = -1; break;
                                case FaceDir::PosY: dy =  1; break;
                                case FaceDir::NegY: dy = -1; break;
                                case FaceDir::PosZ: dz =  1; break;
                                case FaceDir::NegZ: dz = -1; break;
                            }
                            if (registry.get(sampleNeighbor(x + dx, y + dy, z + dz)).isSolid) {
                                continue;
                            }
                        }
                        uint32_t gFlags = 0u;
                        if ((q.flags & VERTEX_FLAG_ALPHA_TEST) != 0u) gFlags |= 1u;
                        if ((q.flags & VERTEX_FLAG_EMISSIVE) != 0u)   gFlags |= 2u;

                        const GhostVoxelVertex v0{ glm::vec3(fx, fy, fz) + q.pos[0], q.normal, q.uv[0], q.texLayer, gFlags };
                        const GhostVoxelVertex v1{ glm::vec3(fx, fy, fz) + q.pos[1], q.normal, q.uv[1], q.texLayer, gFlags };
                        const GhostVoxelVertex v2{ glm::vec3(fx, fy, fz) + q.pos[2], q.normal, q.uv[2], q.texLayer, gFlags };
                        const GhostVoxelVertex v3{ glm::vec3(fx, fy, fz) + q.pos[3], q.normal, q.uv[3], q.texLayer, gFlags };
                        mesh.vertices.push_back(v0);
                        mesh.vertices.push_back(v1);
                        mesh.vertices.push_back(v2);
                        mesh.vertices.push_back(v0);
                        mesh.vertices.push_back(v2);
                        mesh.vertices.push_back(v3);
                        emittedQuads++;
                    }
                    continue;
                }

                // +X
                if (emittedQuads < maxQuads && registry.shouldRenderFace(id, sampleNeighbor(x + 1, y, z))) {
                    const size_t f = static_cast<size_t>(FaceDir::PosX);
                    pushGhostQuad(mesh.vertices,
                                  { fx + 1, fy, fz + 1 }, { fx + 1, fy, fz },
                                  { fx + 1, fy + 1, fz }, { fx + 1, fy + 1, fz + 1 },
                                  { 1, 0, 0 }, def.faceLayers[f], flags, def.faceUvRot[f]);
                    emittedQuads++;
                }
                // -X
                if (emittedQuads < maxQuads && registry.shouldRenderFace(id, sampleNeighbor(x - 1, y, z))) {
                    const size_t f = static_cast<size_t>(FaceDir::NegX);
                    pushGhostQuad(mesh.vertices,
                                  { fx, fy, fz }, { fx, fy, fz + 1 },
                                  { fx, fy + 1, fz + 1 }, { fx, fy + 1, fz },
                                  { -1, 0, 0 }, def.faceLayers[f], flags, def.faceUvRot[f]);
                    emittedQuads++;
                }
                // +Y
                if (emittedQuads < maxQuads && registry.shouldRenderFace(id, sampleNeighbor(x, y + 1, z))) {
                    const size_t f = static_cast<size_t>(FaceDir::PosY);
                    pushGhostQuad(mesh.vertices,
                                  { fx, fy + 1, fz + 1 }, { fx + 1, fy + 1, fz + 1 },
                                  { fx + 1, fy + 1, fz }, { fx, fy + 1, fz },
                                  { 0, 1, 0 }, def.faceLayers[f], flags, def.faceUvRot[f]);
                    emittedQuads++;
                }
                // -Y
                if (emittedQuads < maxQuads && registry.shouldRenderFace(id, sampleNeighbor(x, y - 1, z))) {
                    const size_t f = static_cast<size_t>(FaceDir::NegY);
                    pushGhostQuad(mesh.vertices,
                                  { fx, fy, fz }, { fx + 1, fy, fz },
                                  { fx + 1, fy, fz + 1 }, { fx, fy, fz + 1 },
                                  { 0, -1, 0 }, def.faceLayers[f], flags, def.faceUvRot[f]);
                    emittedQuads++;
                }
                // +Z
                if (emittedQuads < maxQuads && registry.shouldRenderFace(id, sampleNeighbor(x, y, z + 1))) {
                    const size_t f = static_cast<size_t>(FaceDir::PosZ);
                    pushGhostQuad(mesh.vertices,
                                  { fx, fy, fz + 1 }, { fx + 1, fy, fz + 1 },
                                  { fx + 1, fy + 1, fz + 1 }, { fx, fy + 1, fz + 1 },
                                  { 0, 0, 1 }, def.faceLayers[f], flags, def.faceUvRot[f]);
                    emittedQuads++;
                }
                // -Z
                if (emittedQuads < maxQuads && registry.shouldRenderFace(id, sampleNeighbor(x, y, z - 1))) {
                    const size_t f = static_cast<size_t>(FaceDir::NegZ);
                    pushGhostQuad(mesh.vertices,
                                  { fx + 1, fy, fz }, { fx, fy, fz },
                                  { fx, fy + 1, fz }, { fx + 1, fy + 1, fz },
                                  { 0, 0, -1 }, def.faceLayers[f], flags, def.faceUvRot[f]);
                    emittedQuads++;
                }
            }
        }
    }

    return mesh;
}

} // namespace voxel
