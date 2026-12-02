#pragma once

#include <glm/vec3.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>

namespace voxel {

using BlockId = uint16_t;

enum class EngineMode : uint8_t {
    Play = 0, // Minecraft Creative-style gameplay: AABB collision, gravity, jump, water buoyancy, double-Space flight
    Edit = 1  // Unreal Landscape-style terrain editor: free noclip camera & voxel terrain brushes
};

constexpr int CHUNK_SIZE   = 32;
constexpr int CHUNK_AREA   = CHUNK_SIZE * CHUNK_SIZE;
constexpr int CHUNK_VOLUME = CHUNK_SIZE * CHUNK_SIZE * CHUNK_SIZE;

using ChunkCoord = glm::ivec3;

inline constexpr int floorDiv(int a, int b) noexcept {
    const int q = a / b;
    const int r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? (q - 1) : q;
}

inline constexpr int floorMod(int a, int b) noexcept {
    const int r = a % b;
    return (r < 0) ? (r + (b < 0 ? -b : b)) : r;
}

inline constexpr ChunkCoord worldToChunkCoord(const glm::ivec3& wp) noexcept {
    return { floorDiv(wp.x, CHUNK_SIZE), floorDiv(wp.y, CHUNK_SIZE), floorDiv(wp.z, CHUNK_SIZE) };
}

inline constexpr glm::ivec3 worldToLocalCoord(const glm::ivec3& wp) noexcept {
    return { floorMod(wp.x, CHUNK_SIZE), floorMod(wp.y, CHUNK_SIZE), floorMod(wp.z, CHUNK_SIZE) };
}

struct ChunkCoordHash {
    size_t operator()(const ChunkCoord& c) const noexcept {
        const uint64_t x = static_cast<uint64_t>(static_cast<uint32_t>(c.x));
        const uint64_t y = static_cast<uint64_t>(static_cast<uint32_t>(c.y));
        const uint64_t z = static_cast<uint64_t>(static_cast<uint32_t>(c.z));
        uint64_t h = x * 73856093ULL ^ y * 19349663ULL ^ z * 83492791ULL;
        h ^= (h >> 33);
        h *= 0xff51afd7ed558ccdULL;
        h ^= (h >> 33);
        return static_cast<size_t>(h);
    }
};

enum class FaceDir : uint8_t {
    PosX = 0, // +X East
    NegX = 1, // -X West
    PosY = 2, // +Y Up
    NegY = 3, // -Y Down
    PosZ = 4, // +Z South
    NegZ = 5  // -Z North
};

constexpr uint32_t VERTEX_FLAG_ALPHA_TEST = 1u << 0;
constexpr uint32_t VERTEX_FLAG_WATER      = 1u << 1;
constexpr uint32_t VERTEX_FLAG_EMISSIVE   = 1u << 2;

// 16-byte naturally aligned sub-voxel vertex (Phase B0, see docs/v3/05-blockstates-and-mc-catalog.md).
// Supports 1/64-voxel fixed-point coordinates (1/16 MC pixel = 4 units, plus smooth 22.5-deg tilted wall torches)
// and 1/256-tile fixed-point UVs (arbitrary sub-tile cropping, 90-deg UV rotation, and 32x32 Greedy tiling).
struct PackedVoxelVertex {
    static constexpr int32_t POS_SCALE = 64;
    static constexpr int32_t POS_BIAS  = 64;  // raw = round(pos * 64) + 64 -> supports [-1.0 .. +1022.98]
    static constexpr int32_t UV_SCALE  = 256; // raw = round(uv * 256)      -> supports [0.0 .. 255.99]

    uint32_t word0 = 0; // [0..15] posX (u16), [16..31] posY (u16)
    uint32_t word1 = 0; // [0..15] posZ (u16), [16..18] faceDir(3b), [19..20] ao(2b), [21..24] flags(4b), [25..28] light(4b)
    uint32_t word2 = 0; // [0..15] uvU (u16),  [16..31] uvV (u16)
    uint32_t word3 = 0; // [0..11] texLayer(12b), [12..17] quadW(6b), [18..23] quadH(6b), [24..31] tintIdx(8b)

    static constexpr uint32_t encodePos(float coord) noexcept {
        const float scaled = coord * static_cast<float>(POS_SCALE) + static_cast<float>(POS_BIAS);
        const int32_t q    = static_cast<int32_t>(scaled >= 0.0f ? (scaled + 0.5f) : (scaled - 0.5f));
        return static_cast<uint32_t>(q < 0 ? 0 : (q > 65535 ? 65535 : q));
    }

    static constexpr uint32_t encodeUv(float uv) noexcept {
        const float scaled = uv * static_cast<float>(UV_SCALE);
        const int32_t q    = static_cast<int32_t>(scaled >= 0.0f ? (scaled + 0.5f) : (scaled - 0.5f));
        return static_cast<uint32_t>(q < 0 ? 0 : (q > 65535 ? 65535 : q));
    }

    static constexpr PackedVoxelVertex packSubVoxel(float    x,
                                                    float    y,
                                                    float    z,
                                                    float    u,
                                                    float    v,
                                                    FaceDir  faceDir,
                                                    uint32_t aoLevel,
                                                    uint32_t texLayer,
                                                    uint32_t flags    = 0,
                                                    uint32_t quadW    = 1,
                                                    uint32_t quadH    = 1,
                                                    uint32_t lightLvl = 15,
                                                    uint32_t tintIdx  = 0) noexcept {
        PackedVoxelVertex out{};
        const uint32_t px = encodePos(x);
        const uint32_t py = encodePos(y);
        const uint32_t pz = encodePos(z);
        const uint32_t pu = encodeUv(u);
        const uint32_t pv = encodeUv(v);

        out.word0 = (px & 0xFFFFu) | ((py & 0xFFFFu) << 16u);
        out.word1 = (pz & 0xFFFFu)
                  | ((static_cast<uint32_t>(faceDir) & 0x7u) << 16u)
                  | ((aoLevel & 0x3u) << 19u)
                  | ((flags & 0xFu) << 21u)
                  | ((lightLvl & 0xFu) << 25u);
        out.word2 = (pu & 0xFFFFu) | ((pv & 0xFFFFu) << 16u);
        out.word3 = (texLayer & 0xFFFu)
                  | ((quadW & 0x3Fu) << 12u)
                  | ((quadH & 0x3Fu) << 18u)
                  | ((tintIdx & 0xFFu) << 24u);
        return out;
    }

    static constexpr PackedVoxelVertex pack(uint32_t lx,
                                            uint32_t ly,
                                            uint32_t lz,
                                            FaceDir  faceDir,
                                            uint32_t aoLevel,
                                            uint32_t uvCorner,
                                            uint32_t texLayer,
                                            uint32_t flags    = 0,
                                            uint32_t quadW    = 1,
                                            uint32_t quadH    = 1,
                                            uint32_t lightLvl = 15,
                                            uint32_t uvRotCW  = 0) noexcept {
        const float w = static_cast<float>(quadW > 0u ? quadW : 1u);
        const float h = static_cast<float>(quadH > 0u ? quadH : 1u);
        float       u = 0.0f;
        float       v = 0.0f;
        const uint32_t c   = uvCorner & 3u;
        const uint32_t rot = uvRotCW & 3u;
        if (rot == 0u) {
            // 0=BL(0,h), 1=BR(w,h), 2=TR(w,0), 3=TL(0,0)
            u = (c == 1u || c == 2u) ? w : 0.0f;
            v = (c == 0u || c == 1u) ? h : 0.0f;
        } else if (rot == 1u) {
            // 90 deg CW: tile u along quadH, v along quadW
            u = (c == 2u || c == 3u) ? h : 0.0f;
            v = (c == 1u || c == 2u) ? w : 0.0f;
        } else if (rot == 2u) {
            u = (c == 0u || c == 3u) ? w : 0.0f;
            v = (c == 2u || c == 3u) ? h : 0.0f;
        } else {
            u = (c == 0u || c == 1u) ? h : 0.0f;
            v = (c == 0u || c == 3u) ? w : 0.0f;
        }
        const uint32_t dbgW = ((rot & 1u) != 0u) ? quadH : quadW;
        const uint32_t dbgH = ((rot & 1u) != 0u) ? quadW : quadH;
        return packSubVoxel(static_cast<float>(lx),
                            static_cast<float>(ly),
                            static_cast<float>(lz),
                            u, v, faceDir, aoLevel, texLayer, flags, dbgW, dbgH, lightLvl, 0u);
    }
};
static_assert(sizeof(PackedVoxelVertex) == 16);

} // namespace voxel
