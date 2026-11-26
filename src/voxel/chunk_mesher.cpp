#include "voxel/chunk_mesher.h"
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

// Verified right-handed CCW winding (cross(v1 - v0, v2 - v0) == +N)
// Corners: 0=BL (uv 0,h), 1=BR (uv w,h), 2=TR (uv w,0), 3=TL (uv 0,0)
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

// Signs along (T1, T2) for each of the 4 quad corners: BL(-,-), BR(+,-), TR(+,+), TL(-,+)
constexpr int CORNER_T1_SIGN[4] = { -1, +1, +1, -1 };
constexpr int CORNER_T2_SIGN[4] = { -1, -1, +1, +1 };

inline uint32_t computeVertexAO(bool side1, bool side2, bool corner) noexcept {
    if (side1 && side2) return 0u;
    return 3u - (static_cast<uint32_t>(side1) + static_cast<uint32_t>(side2) + static_cast<uint32_t>(corner));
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
    uint16_t texLayer = 0;
    uint8_t  flags    = 0;
    uint8_t  aoPacked = 0; // 2 bits per corner: [0..1] ao0, [2..3] ao1, [4..5] ao2, [6..7] ao3
    bool     visible  = false;
    bool     isWater  = false;

    bool operator==(const GreedyCell& o) const noexcept {
        return visible == o.visible &&
               isWater == o.isWater &&
               texLayer == o.texLayer &&
               flags == o.flags &&
               aoPacked == o.aoPacked;
    }
};

// Map (faceDir, slice s, mask u, mask v) -> voxel (x, y, z) in [0..31]
// Guaranteed: incrementing u moves +T1, incrementing v moves +T2.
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
              const uint32_t                  ao[4]) {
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
            15u);
    }

    // Flip quad diagonal when needed to eliminate AO interpolation anisotropy
    if (ao[0] + ao[2] > ao[1] + ao[3]) {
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
                const bool isWater      = (selfDef.renderLayer == BlockRenderLayer::Transparent);
                const uint32_t vFlags   = (selfDef.renderLayer == BlockRenderLayer::AlphaTest ? VERTEX_FLAG_ALPHA_TEST : 0u)
                                        | (isWater ? VERTEX_FLAG_WATER : 0u);
                auto& targetVerts       = isWater ? out.waterVertices : out.opaqueVertices;

                for (const FaceSpec& face : FACE_SPECS) {
                    const int npx = px + face.nx;
                    const int npy = py + face.ny;
                    const int npz = pz + face.nz;
                    if (!registry.shouldRenderFace(selfId, padded[padIndex(npx, npy, npz)])) {
                        continue;
                    }

                    uint32_t ao[4] = { 3u, 3u, 3u, 3u };
                    if (!isWater) {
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
                    emitQuad(targetVerts, face, x, y, z, 1, 1, texLayer, vFlags, ao);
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
            // 1. Populate 32x32 slice mask for this face direction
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

                    const int npx = px + face.nx;
                    const int npy = py + face.ny;
                    const int npz = pz + face.nz;
                    if (!registry.shouldRenderFace(selfId, padded[padIndex(npx, npy, npz)])) {
                        continue;
                    }

                    const BlockDef& selfDef = registry.get(selfId);
                    const bool isWater      = (selfDef.renderLayer == BlockRenderLayer::Transparent);
                    const uint8_t vFlags    = static_cast<uint8_t>(
                        (selfDef.renderLayer == BlockRenderLayer::AlphaTest ? VERTEX_FLAG_ALPHA_TEST : 0u)
                        | (isWater ? VERTEX_FLAG_WATER : 0u));

                    uint32_t ao[4] = { 3u, 3u, 3u, 3u };
                    if (!isWater) {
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

                    cell.visible  = true;
                    cell.isWater  = isWater;
                    cell.texLayer = selfDef.faceLayers[static_cast<size_t>(face.dir)];
                    cell.flags    = vFlags;
                    cell.aoPacked = static_cast<uint8_t>(ao[0] | (ao[1] << 2) | (ao[2] << 4) | (ao[3] << 6));
                    sliceHasVisible = true;
                }
            }

            if (!sliceHasVisible) continue;

            // 2. Greedy rectangle merge on the 32x32 slice (AO-exact: never stretches AO gradients)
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

                    // Can expand horizontally only if AO is constant along U (prevents stretching corner shadows)
                    const bool canExpandU = (ao[0] == ao[1]) && (ao[3] == ao[2]);
                    // Can expand vertically only if AO is constant along V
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
                            if (canGrow) {
                                ++h;
                            }
                        }
                    }

                    // Mark consumed cells
                    for (int dv = 0; dv < h; ++dv) {
                        const size_t rowBase = static_cast<size_t>((v + dv) * CHUNK_SIZE + u);
                        for (int du = 0; du < w; ++du) {
                            mask[rowBase + static_cast<size_t>(du)].visible = false;
                        }
                    }

                    int x0 = 0, y0 = 0, z0 = 0;
                    sliceUVToVoxel(face.dir, s, u, v, x0, y0, z0);

                    auto& targetVerts = start.isWater ? out.waterVertices : out.opaqueVertices;
                    emitQuad(targetVerts, face, x0, y0, z0, w, h, start.texLayer, start.flags, ao);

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

    return out;
}

} // namespace voxel
