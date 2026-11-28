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

// 8-byte tightly packed voxel vertex (see docs/02-rendering-vulkan.md)
struct PackedVoxelVertex {
    uint32_t word0 = 0; // [0..5] lx, [6..11] ly, [12..17] lz, [18..20] faceDir, [21..22] ao, [23..24] uvCorner
    uint32_t word1 = 0; // [0..11] texLayer, [12..15] flags, [16..21] quadW, [22..27] quadH, [28..31] light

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
                                            uint32_t lightLvl = 15) noexcept {
        PackedVoxelVertex v{};
        v.word0 = (lx & 0x3Fu)
                | ((ly & 0x3Fu) << 6)
                | ((lz & 0x3Fu) << 12)
                | ((static_cast<uint32_t>(faceDir) & 0x7u) << 18)
                | ((aoLevel & 0x3u) << 21)
                | ((uvCorner & 0x3u) << 23);
        v.word1 = (texLayer & 0xFFFu)
                | ((flags & 0xFu) << 12)
                | ((quadW & 0x3Fu) << 16)
                | ((quadH & 0x3Fu) << 22)
                | ((lightLvl & 0xFu) << 28);
        return v;
    }
};
static_assert(sizeof(PackedVoxelVertex) == 8);

} // namespace voxel
