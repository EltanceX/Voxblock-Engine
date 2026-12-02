#include "voxel/editor/voxel_buffer.h"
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
                   uint32_t                       flags) {
    const GhostVoxelVertex v0{ p0, normal, { 0.0f, 1.0f }, texLayer, flags };
    const GhostVoxelVertex v1{ p1, normal, { 1.0f, 1.0f }, texLayer, flags };
    const GhostVoxelVertex v2{ p2, normal, { 1.0f, 0.0f }, texLayer, flags };
    const GhostVoxelVertex v3{ p3, normal, { 0.0f, 0.0f }, texLayer, flags };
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

void VoxelBuffer::rotateY90(int quarterTurnsCW) {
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
                    nextVox[di]     = m_voxels[si];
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

void VoxelBuffer::flipAxis(int axis) {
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
                nextVox[di]     = m_voxels[si];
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
    const uint32_t modified = SymmetryState::applyEditsOptional(optSymmetry, world, edits, &undoEntries);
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

                if (def.shape == BlockShape::CrossQuad) {
                    const uint32_t layer  = def.faceLayers[static_cast<size_t>(FaceDir::PosX)];
                    const uint32_t qFlags = flags | 1u;
                    if (emittedQuads + 4u > maxQuads) break;
                    // Emit both sides of each diagonal cross-quad so flora/torches remain visible under back-face culling.
                    pushGhostQuad(mesh.vertices,
                                  { fx + 0.15f, fy, fz + 0.15f }, { fx + 0.85f, fy, fz + 0.85f },
                                  { fx + 0.85f, fy + 1.0f, fz + 0.85f }, { fx + 0.15f, fy + 1.0f, fz + 0.15f },
                                  { -0.707f, 0.0f, 0.707f }, layer, qFlags);
                    pushGhostQuad(mesh.vertices,
                                  { fx + 0.85f, fy, fz + 0.85f }, { fx + 0.15f, fy, fz + 0.15f },
                                  { fx + 0.15f, fy + 1.0f, fz + 0.15f }, { fx + 0.85f, fy + 1.0f, fz + 0.85f },
                                  { 0.707f, 0.0f, -0.707f }, layer, qFlags);
                    pushGhostQuad(mesh.vertices,
                                  { fx + 0.85f, fy, fz + 0.15f }, { fx + 0.15f, fy, fz + 0.85f },
                                  { fx + 0.15f, fy + 1.0f, fz + 0.85f }, { fx + 0.85f, fy + 1.0f, fz + 0.15f },
                                  { -0.707f, 0.0f, -0.707f }, layer, qFlags);
                    pushGhostQuad(mesh.vertices,
                                  { fx + 0.15f, fy, fz + 0.85f }, { fx + 0.85f, fy, fz + 0.15f },
                                  { fx + 0.85f, fy + 1.0f, fz + 0.15f }, { fx + 0.15f, fy + 1.0f, fz + 0.85f },
                                  { 0.707f, 0.0f, 0.707f }, layer, qFlags);
                    emittedQuads += 4u;
                    continue;
                }

                // +X
                if (emittedQuads < maxQuads && registry.shouldRenderFace(id, sampleNeighbor(x + 1, y, z))) {
                    pushGhostQuad(mesh.vertices,
                                  { fx + 1, fy, fz + 1 }, { fx + 1, fy, fz },
                                  { fx + 1, fy + 1, fz }, { fx + 1, fy + 1, fz + 1 },
                                  { 1, 0, 0 }, def.faceLayers[static_cast<size_t>(FaceDir::PosX)], flags);
                    emittedQuads++;
                }
                // -X
                if (emittedQuads < maxQuads && registry.shouldRenderFace(id, sampleNeighbor(x - 1, y, z))) {
                    pushGhostQuad(mesh.vertices,
                                  { fx, fy, fz }, { fx, fy, fz + 1 },
                                  { fx, fy + 1, fz + 1 }, { fx, fy + 1, fz },
                                  { -1, 0, 0 }, def.faceLayers[static_cast<size_t>(FaceDir::NegX)], flags);
                    emittedQuads++;
                }
                // +Y
                if (emittedQuads < maxQuads && registry.shouldRenderFace(id, sampleNeighbor(x, y + 1, z))) {
                    pushGhostQuad(mesh.vertices,
                                  { fx, fy + 1, fz + 1 }, { fx + 1, fy + 1, fz + 1 },
                                  { fx + 1, fy + 1, fz }, { fx, fy + 1, fz },
                                  { 0, 1, 0 }, def.faceLayers[static_cast<size_t>(FaceDir::PosY)], flags);
                    emittedQuads++;
                }
                // -Y
                if (emittedQuads < maxQuads && registry.shouldRenderFace(id, sampleNeighbor(x, y - 1, z))) {
                    pushGhostQuad(mesh.vertices,
                                  { fx, fy, fz }, { fx + 1, fy, fz },
                                  { fx + 1, fy, fz + 1 }, { fx, fy, fz + 1 },
                                  { 0, -1, 0 }, def.faceLayers[static_cast<size_t>(FaceDir::NegY)], flags);
                    emittedQuads++;
                }
                // +Z
                if (emittedQuads < maxQuads && registry.shouldRenderFace(id, sampleNeighbor(x, y, z + 1))) {
                    pushGhostQuad(mesh.vertices,
                                  { fx, fy, fz + 1 }, { fx + 1, fy, fz + 1 },
                                  { fx + 1, fy + 1, fz + 1 }, { fx, fy + 1, fz + 1 },
                                  { 0, 0, 1 }, def.faceLayers[static_cast<size_t>(FaceDir::PosZ)], flags);
                    emittedQuads++;
                }
                // -Z
                if (emittedQuads < maxQuads && registry.shouldRenderFace(id, sampleNeighbor(x, y, z - 1))) {
                    pushGhostQuad(mesh.vertices,
                                  { fx + 1, fy, fz }, { fx, fy, fz },
                                  { fx, fy + 1, fz }, { fx + 1, fy + 1, fz },
                                  { 0, 0, -1 }, def.faceLayers[static_cast<size_t>(FaceDir::NegZ)], flags);
                    emittedQuads++;
                }
            }
        }
    }

    return mesh;
}

} // namespace voxel
