#include "voxel/chunk_mesher.h"
#include "voxel/chunk.h"
#include "assets/block_registry.h"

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
    int     t2x, t2y, t2z;  // Tangent along -V / Up (v0 -> v3)
    int     corners[4][3];  // Local corner offsets in {0, 1} for BL, BR, TR, TL
};

// Verified right-handed CCW winding (cross(v1 - v0, v2 - v0) == +N)
// Corners: 0=BL (uv 0,1), 1=BR (uv 1,1), 2=TR (uv 1,0), 3=TL (uv 0,0)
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

    // Copy center 32x32x32 into [1..32]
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

    // Fill 1-voxel outer border from neighbor pointers (for seamless cross-chunk culling & AO)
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

} // namespace

ChunkMeshData buildChunkMesh(const ChunkVoxelData&        center,
                             const BlockRegistry&         registry,
                             const ChunkNeighborPointers* neighbors) {
    ChunkMeshData out;
    if (center.nonAirCount == 0) {
        return out;
    }

    thread_local std::array<BlockId, PAD_VOLUME> padded{};
    fillPaddedVolume(padded, center, neighbors);

    out.opaqueVertices.reserve(8192);
    out.waterVertices.reserve(1024);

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

                auto& targetVerts = isWater ? out.waterVertices : out.opaqueVertices;

                for (const FaceSpec& face : FACE_SPECS) {
                    const int npx = px + face.nx;
                    const int npy = py + face.ny;
                    const int npz = pz + face.nz;
                    const BlockId nbId = padded[padIndex(npx, npy, npz)];

                    if (!registry.shouldRenderFace(selfId, nbId)) {
                        continue;
                    }

                    const uint16_t texLayer = selfDef.faceLayers[static_cast<size_t>(face.dir)];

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

                    PackedVoxelVertex verts[4];
                    for (int c = 0; c < 4; ++c) {
                        verts[c] = PackedVoxelVertex::pack(
                            static_cast<uint32_t>(x + face.corners[c][0]),
                            static_cast<uint32_t>(y + face.corners[c][1]),
                            static_cast<uint32_t>(z + face.corners[c][2]),
                            face.dir,
                            ao[c],
                            static_cast<uint32_t>(c),
                            texLayer,
                            vFlags,
                            1u, 1u, 15u);
                    }

                    // Flip quad diagonal when needed to eliminate AO interpolation anisotropy
                    if (ao[0] + ao[2] > ao[1] + ao[3]) {
                        targetVerts.push_back(verts[0]);
                        targetVerts.push_back(verts[1]);
                        targetVerts.push_back(verts[2]);
                        targetVerts.push_back(verts[3]);
                    } else {
                        targetVerts.push_back(verts[1]);
                        targetVerts.push_back(verts[2]);
                        targetVerts.push_back(verts[3]);
                        targetVerts.push_back(verts[0]);
                    }
                }
            }
        }
    }

    return out;
}

} // namespace voxel
