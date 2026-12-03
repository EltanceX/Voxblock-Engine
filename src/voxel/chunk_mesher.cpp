#include "voxel/chunk_mesher.h"
#include "voxel/block_model.h"
#include "voxel/chunk.h"
#include "assets/block_registry.h"

#include <algorithm>
#include <array>

namespace voxel {

namespace {

constexpr int PAD_SIZE   = CHUNK_SIZE + 2; // 34
constexpr int PAD_AREA   = PAD_SIZE * PAD_SIZE;
constexpr int PAD_VOLUME = PAD_SIZE * PAD_SIZE * PAD_SIZE;

inline size_t padIndex(int px, int py, int pz) noexcept {
    return static_cast<size_t>(px + pz * PAD_SIZE + py * PAD_AREA);
}

struct FaceSpec {
    FaceDir dir;
    int     nx, ny, nz;     // Outward unit normal
    int     t1x, t1y, t1z;  // Tangent along +U (v0 -> v1)
    int     t2x, t2y, t2z;  // Tangent along +V / Up (v0 -> v3)
    int     corners[4][3];  // Local corner offsets in {0, 1} for BL, BR, TR, TL
};

constexpr FaceSpec FACE_SPECS[6] = {
    // +X (East): right=-Z, up=+Y
    { FaceDir::PosX,  1,  0,  0,   0,  0, -1,   0,  1,  0,
      { {1, 0, 1}, {1, 0, 0}, {1, 1, 0}, {1, 1, 1} } },
    // -X (West): right=+Z, up=+Y
    { FaceDir::NegX, -1,  0,  0,   0,  0,  1,   0,  1,  0,
      { {0, 0, 0}, {0, 0, 1}, {0, 1, 1}, {0, 1, 0} } },
    // +Y (Up): right=+X, up=-Z
    { FaceDir::PosY,  0,  1,  0,   1,  0,  0,   0,  0, -1,
      { {0, 1, 1}, {1, 1, 1}, {1, 1, 0}, {0, 1, 0} } },
    // -Y (Down): right=+X, up=+Z
    { FaceDir::NegY,  0, -1,  0,   1,  0,  0,   0,  0,  1,
      { {0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1} } },
    // +Z (South): right=+X, up=+Y
    { FaceDir::PosZ,  0,  0,  1,   1,  0,  0,   0,  1,  0,
      { {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1} } },
    // -Z (North): right=-X, up=+Y
    { FaceDir::NegZ,  0,  0, -1,  -1,  0,  0,   0,  1,  0,
      { {1, 0, 0}, {0, 0, 0}, {0, 1, 0}, {1, 1, 0} } },
};

constexpr int CORNER_T1_SIGN[4] = { -1, +1, +1, -1 };
constexpr int CORNER_T2_SIGN[4] = { -1, -1, +1, +1 };

inline uint32_t computeVertexAO(bool side1, bool side2, bool corner) noexcept {
    if (side1 && side2) return 0u;
    return 3u - (static_cast<uint32_t>(side1) + static_cast<uint32_t>(side2) + static_cast<uint32_t>(corner));
}

inline uint32_t blockVertexFlags(const BlockDef& def) noexcept {
    uint32_t f = 0u;
    if (def.renderLayer == BlockRenderLayer::AlphaTest) f |= VERTEX_FLAG_ALPHA_TEST;
    if (def.baseStateId == Block::Water)                f |= VERTEX_FLAG_WATER;
    if (def.emission > 0)                               f |= VERTEX_FLAG_EMISSIVE;
    return f;
}

void fillPaddedVolume(std::array<BlockId, PAD_VOLUME>& padded,
                      const ChunkVoxelData&            center,
                      const ChunkNeighborPointers*     neighbors) {
    padded.fill(Block::Air);

    for (int y = 0; y < CHUNK_SIZE; ++y) {
        for (int z = 0; z < CHUNK_SIZE; ++z) {
            const size_t srcOffset = ChunkVoxelData::indexOf(0, y, z);
            const size_t dstOffset = padIndex(1, y + 1, z + 1);
            std::copy_n(center.blocks.data() + srcOffset, CHUNK_SIZE, padded.data() + dstOffset);
        }
    }

    if (!neighbors) {
        return;
    }

    for (int py = 0; py < PAD_SIZE; ++py) {
        const int dy = (py == 0) ? -1 : (py == PAD_SIZE - 1 ? 1 : 0);
        const int ly = (py == 0) ? CHUNK_SIZE - 1 : (py == PAD_SIZE - 1 ? 0 : py - 1);

        for (int pz = 0; pz < PAD_SIZE; ++pz) {
            const int dz = (pz == 0) ? -1 : (pz == PAD_SIZE - 1 ? 1 : 0);
            const int lz = (pz == 0) ? CHUNK_SIZE - 1 : (pz == PAD_SIZE - 1 ? 0 : pz - 1);

            for (int px = 0; px < PAD_SIZE; ++px) {
                const int dx = (px == 0) ? -1 : (px == PAD_SIZE - 1 ? 1 : 0);
                if (dx == 0 && dy == 0 && dz == 0) continue;

                const ChunkVoxelData* nb = neighbors->get(dx, dy, dz);
                if (!nb) continue;

                const int lx = (px == 0) ? CHUNK_SIZE - 1 : (px == PAD_SIZE - 1 ? 0 : px - 1);
                padded[padIndex(px, py, pz)] = nb->blocks[ChunkVoxelData::indexOf(lx, ly, lz)];
            }
        }
    }
}

struct GreedyCell {
    uint16_t texLayer    = 0;
    uint8_t  flags       = 0;
    uint8_t  aoPacked    = 0;
    uint8_t  uvRot       = 0;
    bool     visible     = false;
    bool     isWater     = false;
    bool     doubleSided = false;

    bool operator==(const GreedyCell& o) const noexcept {
        return visible == o.visible &&
               isWater == o.isWater &&
               doubleSided == o.doubleSided &&
               texLayer == o.texLayer &&
               flags == o.flags &&
               aoPacked == o.aoPacked &&
               uvRot == o.uvRot;
    }
};

inline void sliceUVToVoxel(FaceDir dir, int s, int u, int v, int& x, int& y, int& z) noexcept {
    switch (dir) {
        case FaceDir::PosX: x = s;          y = v;          z = 31 - u;     break;
        case FaceDir::NegX: x = s;          y = v;          z = u;          break;
        case FaceDir::PosY: x = u;          y = s;          z = 31 - v;     break;
        case FaceDir::NegY: x = u;          y = s;          z = v;          break;
        case FaceDir::PosZ: x = u;          y = v;          z = s;          break;
        case FaceDir::NegZ: x = 31 - u;     y = v;          z = s;          break;
    }
}

void emitQuad(std::vector<PackedVoxelVertex>& outVerts,
              const FaceSpec&                 face,
              int                             x0,
              int                             y0,
              int                             z0,
              int                             quadW,
              int                             quadH,
              uint16_t                        texLayer,
              uint32_t                        vFlags,
              const uint32_t                  ao[4],
              uint8_t                         uvRot       = 0,
              bool                            reverseWind = false) {
    const int bx = x0 + face.corners[0][0];
    const int by = y0 + face.corners[0][1];
    const int bz = z0 + face.corners[0][2];

    const int cx[4] = {
        bx,
        bx + quadW * face.t1x,
        bx + quadW * face.t1x + quadH * face.t2x,
        bx + quadH * face.t2x
    };
    const int cy[4] = {
        by,
        by + quadW * face.t1y,
        by + quadW * face.t1y + quadH * face.t2y,
        by + quadH * face.t2y
    };
    const int cz[4] = {
        bz,
        bz + quadW * face.t1z,
        bz + quadW * face.t1z + quadH * face.t2z,
        bz + quadH * face.t2z
    };

    PackedVoxelVertex verts[4];
    for (int c = 0; c < 4; ++c) {
        verts[c] = PackedVoxelVertex::pack(
            static_cast<uint32_t>(cx[c]),
            static_cast<uint32_t>(cy[c]),
            static_cast<uint32_t>(cz[c]),
            face.dir,
            ao[c],
            static_cast<uint32_t>(c),
            texLayer,
            vFlags,
            static_cast<uint32_t>(quadW),
            static_cast<uint32_t>(quadH),
            15u,
            uvRot);
    }

    if (reverseWind) {
        // Reversed winding so inward water surfaces are CCW front-facing from underwater
        // under hardware VK_CULL_MODE_BACK_BIT without double-blending from outside.
        outVerts.push_back(verts[3]);
        outVerts.push_back(verts[2]);
        outVerts.push_back(verts[1]);
        outVerts.push_back(verts[0]);
    } else if (ao[0] + ao[2] > ao[1] + ao[3]) {
        outVerts.push_back(verts[0]);
        outVerts.push_back(verts[1]);
        outVerts.push_back(verts[2]);
        outVerts.push_back(verts[3]);
    } else {
        outVerts.push_back(verts[1]);
        outVerts.push_back(verts[2]);
        outVerts.push_back(verts[3]);
        outVerts.push_back(verts[0]);
    }
}

void faceDirStep(FaceDir dir, int& dx, int& dy, int& dz) noexcept {
    switch (dir) {
        case FaceDir::PosX: dx =  1; dy =  0; dz =  0; break;
        case FaceDir::NegX: dx = -1; dy =  0; dz =  0; break;
        case FaceDir::PosY: dx =  0; dy =  1; dz =  0; break;
        case FaceDir::NegY: dx =  0; dy = -1; dz =  0; break;
        case FaceDir::PosZ: dx =  0; dy =  0; dz =  1; break;
        case FaceDir::NegZ: dx =  0; dy =  0; dz = -1; break;
    }
}

// Emits all non-full-cube models (CrossQuad flora, Slabs, Stairs, 3D Torches & tilted Wall Torches)
// via the unified BlockModel Box-Element generator into 16B PackedVoxelVertex quads.
void emitAllNonCubeModels(const std::array<BlockId, PAD_VOLUME>& padded,
                          const BlockRegistry&                   registry,
                          ChunkMeshData&                         out) {
    std::vector<ModelQuad> quads;
    quads.reserve(24);

    for (int y = 0; y < CHUNK_SIZE; ++y) {
        const int py = y + 1;
        for (int z = 0; z < CHUNK_SIZE; ++z) {
            const int pz = z + 1;
            for (int x = 0; x < CHUNK_SIZE; ++x) {
                const int     px = x + 1;
                const BlockId id = padded[padIndex(px, py, pz)];
                if (id == Block::Air) continue;

                const BlockDef& def = registry.get(id);
                if (def.shape == BlockShape::Cube || def.renderLayer == BlockRenderLayer::None) continue;

                BlockModelContext        ctx{};
                const BlockModelContext* ctxPtr = nullptr;
                if (BlockModel::needsNeighborContext(def.shape)) {
                    BlockModelNeighbors nb{};
                    nb.north = padded[padIndex(px, py, pz - 1)];
                    nb.east  = padded[padIndex(px + 1, py, pz)];
                    nb.south = padded[padIndex(px, py, pz + 1)];
                    nb.west  = padded[padIndex(px - 1, py, pz)];
                    nb.up    = padded[padIndex(px, py + 1, pz)];
                    nb.down  = padded[padIndex(px, py - 1, pz)];
                    ctx    = BlockModel::computeContext(def, nb, registry);
                    ctxPtr = &ctx;
                }

                BlockModel::buildQuads(def, quads, ctxPtr);
                auto& target = (def.renderLayer == BlockRenderLayer::Transparent)
                                   ? out.waterVertices
                                   : out.opaqueVertices;

                const float fx = static_cast<float>(x);
                const float fy = static_cast<float>(y);
                const float fz = static_cast<float>(z);

                const bool allowSoftAo = (def.emission == 0 &&
                                          def.shape != BlockShape::CrossQuad &&
                                          def.shape != BlockShape::Torch &&
                                          def.shape != BlockShape::Lantern &&
                                          def.shape != BlockShape::Chain &&
                                          def.shape != BlockShape::Ladder &&
                                          def.shape != BlockShape::Pane);

                for (const ModelQuad& q : quads) {
                    if (q.cullable) {
                        int dx = 0, dy = 0, dz = 0;
                        faceDirStep(q.cullFace, dx, dy, dz);
                        const BlockId   nbId  = padded[padIndex(px + dx, py + dy, pz + dz)];
                        const BlockDef& nbDef = registry.get(nbId);
                        if (nbDef.isSolid) {
                            continue;
                        }
                        if (def.shape == BlockShape::Pane) {
                            const bool isHoriz = (q.cullFace == FaceDir::PosX || q.cullFace == FaceDir::NegX ||
                                                  q.cullFace == FaceDir::PosZ || q.cullFace == FaceDir::NegZ);
                            if (isHoriz) {
                                // Cull flush end caps against identical panes or connected glass/translucent cubes
                                // so stained glass pane walls and pane-to-glass joints have zero coplanar seams.
                                const bool connectsGlassCube =
                                    (nbDef.shape == BlockShape::Cube &&
                                     (nbDef.baseStateId == Block::Glass ||
                                      (nbDef.renderLayer == BlockRenderLayer::Transparent && nbDef.selectable)));
                                if (nbId == id || connectsGlassCube) {
                                    continue;
                                }
                            } else if (nbId == id) {
                                // Vertical pane seam culling when vertically adjacent identical pane has matching arms.
                                BlockModelNeighbors vNb{};
                                const int vpy = py + dy;
                                vNb.north = padded[padIndex(px, vpy, pz - 1)];
                                vNb.east  = padded[padIndex(px + 1, vpy, pz)];
                                vNb.south = padded[padIndex(px, vpy, pz + 1)];
                                vNb.west  = padded[padIndex(px - 1, vpy, pz)];
                                const BlockModelContext vCtx = BlockModel::computeContext(nbDef, vNb, registry);
                                if (vCtx.connectMask == ctx.connectMask) {
                                    continue;
                                }
                            }
                        }
                    }

                    // Mild grounded AO for solid architectural models (slabs/stairs/walls/fences)
                    uint32_t aoLevel = 3u;
                    if (allowSoftAo) {
                        int dx = 0, dy = 0, dz = 0;
                        faceDirStep(q.shadeDir, dx, dy, dz);
                        const BlockId adj = padded[padIndex(px + dx, py + dy, pz + dz)];
                        if (registry.get(adj).castsAO) {
                            aoLevel = 2u;
                        }
                    }

                    for (int c = 0; c < 4; ++c) {
                        target.push_back(PackedVoxelVertex::packSubVoxel(
                            fx + q.pos[c].x,
                            fy + q.pos[c].y,
                            fz + q.pos[c].z,
                            q.uv[c].x,
                            q.uv[c].y,
                            q.shadeDir,
                            aoLevel,
                            q.texLayer,
                            q.flags,
                            1u,
                            1u,
                            15u,
                            0u));
                    }
                }
            }
        }
    }
}

void buildNaiveMesh(const std::array<BlockId, PAD_VOLUME>& padded,
                    const BlockRegistry&                   registry,
                    ChunkMeshData&                         out) {
    auto castsAO = [&](int px, int py, int pz) -> bool {
        return registry.get(padded[padIndex(px, py, pz)]).castsAO;
    };

    for (int y = 0; y < CHUNK_SIZE; ++y) {
        const int py = y + 1;
        for (int z = 0; z < CHUNK_SIZE; ++z) {
            const int pz = z + 1;
            for (int x = 0; x < CHUNK_SIZE; ++x) {
                const int px = x + 1;
                const BlockId selfId = padded[padIndex(px, py, pz)];
                if (selfId == Block::Air) continue;

                const BlockDef& selfDef = registry.get(selfId);
                if (selfDef.shape != BlockShape::Cube) continue;

                const bool     isWater = (selfDef.renderLayer == BlockRenderLayer::Transparent);
                const uint32_t vFlags  = blockVertexFlags(selfDef);
                auto&          target  = isWater ? out.waterVertices : out.opaqueVertices;

                for (const FaceSpec& face : FACE_SPECS) {
                    const int npx = px + face.nx;
                    const int npy = py + face.ny;
                    const int npz = pz + face.nz;
                    const BlockId nbId = padded[padIndex(npx, npy, npz)];
                    if (!registry.shouldRenderFace(selfId, nbId)) {
                        continue;
                    }

                    uint32_t ao[4] = { 3u, 3u, 3u, 3u };
                    if (!isWater && selfDef.emission == 0) {
                        for (int c = 0; c < 4; ++c) {
                            const int s1 = CORNER_T1_SIGN[c];
                            const int s2 = CORNER_T2_SIGN[c];
                            const bool bSide1  = castsAO(npx + s1 * face.t1x, npy + s1 * face.t1y, npz + s1 * face.t1z);
                            const bool bSide2  = castsAO(npx + s2 * face.t2x, npy + s2 * face.t2y, npz + s2 * face.t2z);
                            const bool bCorner = castsAO(npx + s1 * face.t1x + s2 * face.t2x,
                                                         npy + s1 * face.t1y + s2 * face.t2y,
                                                         npz + s1 * face.t1z + s2 * face.t2z);
                            ao[c] = computeVertexAO(bSide1, bSide2, bCorner);
                        }
                    }

                    const uint16_t texLayer = selfDef.faceLayers[static_cast<size_t>(face.dir)];
                    const uint8_t  uvRot    = selfDef.faceUvRot[static_cast<size_t>(face.dir)];
                    emitQuad(target, face, x, y, z, 1, 1, texLayer, vFlags, ao, uvRot, false);
                    if (selfDef.baseStateId == Block::Water &&
                        registry.get(nbId).renderLayer != BlockRenderLayer::Transparent) {
                        emitQuad(target, face, x, y, z, 1, 1, texLayer, vFlags, ao, uvRot, true);
                    }
                }
            }
        }
    }
}

void buildGreedyMesh(const std::array<BlockId, PAD_VOLUME>& padded,
                     const BlockRegistry&                   registry,
                     ChunkMeshData&                         out) {
    auto castsAO = [&](int px, int py, int pz) -> bool {
        return registry.get(padded[padIndex(px, py, pz)]).castsAO;
    };

    std::array<GreedyCell, CHUNK_AREA> mask{};

    for (const FaceSpec& face : FACE_SPECS) {
        for (int s = 0; s < CHUNK_SIZE; ++s) {
            bool sliceHasVisible = false;
            for (int v = 0; v < CHUNK_SIZE; ++v) {
                for (int u = 0; u < CHUNK_SIZE; ++u) {
                    GreedyCell& cell = mask[static_cast<size_t>(v * CHUNK_SIZE + u)];
                    cell.visible = false;

                    int x = 0, y = 0, z = 0;
                    sliceUVToVoxel(face.dir, s, u, v, x, y, z);
                    const int px = x + 1;
                    const int py = y + 1;
                    const int pz = z + 1;

                    const BlockId selfId = padded[padIndex(px, py, pz)];
                    if (selfId == Block::Air) continue;

                    const BlockDef& selfDef = registry.get(selfId);
                    if (selfDef.shape != BlockShape::Cube) continue;

                    const int npx = px + face.nx;
                    const int npy = py + face.ny;
                    const int npz = pz + face.nz;
                    const BlockId nbId = padded[padIndex(npx, npy, npz)];
                    if (!registry.shouldRenderFace(selfId, nbId)) {
                        continue;
                    }

                    const bool    isWater     = (selfDef.renderLayer == BlockRenderLayer::Transparent);
                    const bool    doubleSided = (selfDef.baseStateId == Block::Water) &&
                                                (registry.get(nbId).renderLayer != BlockRenderLayer::Transparent);
                    const uint8_t vFlags      = static_cast<uint8_t>(blockVertexFlags(selfDef));

                    uint32_t ao[4] = { 3u, 3u, 3u, 3u };
                    if (!isWater && selfDef.emission == 0) {
                        for (int c = 0; c < 4; ++c) {
                            const int s1 = CORNER_T1_SIGN[c];
                            const int s2 = CORNER_T2_SIGN[c];
                            const bool bSide1  = castsAO(npx + s1 * face.t1x, npy + s1 * face.t1y, npz + s1 * face.t1z);
                            const bool bSide2  = castsAO(npx + s2 * face.t2x, npy + s2 * face.t2y, npz + s2 * face.t2z);
                            const bool bCorner = castsAO(npx + s1 * face.t1x + s2 * face.t2x,
                                                         npy + s1 * face.t1y + s2 * face.t2y,
                                                         npz + s1 * face.t1z + s2 * face.t2z);
                            ao[c] = computeVertexAO(bSide1, bSide2, bCorner);
                        }
                    }

                    cell.visible     = true;
                    cell.isWater     = isWater;
                    cell.doubleSided = doubleSided;
                    cell.texLayer    = selfDef.faceLayers[static_cast<size_t>(face.dir)];
                    cell.flags       = vFlags;
                    cell.aoPacked    = static_cast<uint8_t>(ao[0] | (ao[1] << 2) | (ao[2] << 4) | (ao[3] << 6));
                    cell.uvRot       = selfDef.faceUvRot[static_cast<size_t>(face.dir)];
                    sliceHasVisible  = true;
                }
            }

            if (!sliceHasVisible) continue;

            for (int v = 0; v < CHUNK_SIZE; ++v) {
                for (int u = 0; u < CHUNK_SIZE;) {
                    const GreedyCell start = mask[static_cast<size_t>(v * CHUNK_SIZE + u)];
                    if (!start.visible) {
                        ++u;
                        continue;
                    }

                    const uint32_t ao[4] = {
                        static_cast<uint32_t>( start.aoPacked       & 3u),
                        static_cast<uint32_t>((start.aoPacked >> 2) & 3u),
                        static_cast<uint32_t>((start.aoPacked >> 4) & 3u),
                        static_cast<uint32_t>((start.aoPacked >> 6) & 3u)
                    };

                    const bool canExpandU = (ao[0] == ao[1]) && (ao[3] == ao[2]);
                    const bool canExpandV = (ao[0] == ao[3]) && (ao[1] == ao[2]);

                    int w = 1;
                    if (canExpandU) {
                        while (u + w < CHUNK_SIZE && mask[static_cast<size_t>(v * CHUNK_SIZE + (u + w))] == start) {
                            ++w;
                        }
                    }

                    int h = 1;
                    if (canExpandV) {
                        bool canGrow = true;
                        while (v + h < CHUNK_SIZE && canGrow) {
                            const size_t rowBase = static_cast<size_t>((v + h) * CHUNK_SIZE + u);
                            for (int du = 0; du < w; ++du) {
                                if (!(mask[rowBase + static_cast<size_t>(du)] == start)) {
                                    canGrow = false;
                                    break;
                                }
                            }
                            if (canGrow) ++h;
                        }
                    }

                    for (int dv = 0; dv < h; ++dv) {
                        const size_t rowBase = static_cast<size_t>((v + dv) * CHUNK_SIZE + u);
                        for (int du = 0; du < w; ++du) {
                            mask[rowBase + static_cast<size_t>(du)].visible = false;
                        }
                    }

                    int x0 = 0, y0 = 0, z0 = 0;
                    sliceUVToVoxel(face.dir, s, u, v, x0, y0, z0);

                    auto& targetVerts = start.isWater ? out.waterVertices : out.opaqueVertices;
                    emitQuad(targetVerts, face, x0, y0, z0, w, h, start.texLayer, start.flags, ao, start.uvRot, false);
                    if (start.doubleSided) {
                        emitQuad(targetVerts, face, x0, y0, z0, w, h, start.texLayer, start.flags, ao, start.uvRot, true);
                    }

                    u += w;
                }
            }
        }
    }
}

} // namespace

ChunkMeshData buildChunkMesh(const ChunkVoxelData&        center,
                             const BlockRegistry&         registry,
                             const ChunkNeighborPointers* neighbors,
                             MeshingMode                  mode) {
    ChunkMeshData out;
    if (center.nonAirCount == 0) {
        return out;
    }

    thread_local std::array<BlockId, PAD_VOLUME> padded{};
    fillPaddedVolume(padded, center, neighbors);

    if (mode == MeshingMode::Greedy) {
        out.opaqueVertices.reserve(3072);
        out.waterVertices.reserve(256);
        buildGreedyMesh(padded, registry, out);
    } else {
        out.opaqueVertices.reserve(8192);
        out.waterVertices.reserve(1024);
        buildNaiveMesh(padded, registry, out);
    }

    emitAllNonCubeModels(padded, registry, out);
    return out;
}

} // namespace voxel
