#pragma once

#include "core/types.h"
#include "voxel/terrain_gen.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace voxel {

class BlockRegistry;
struct ChunkVoxelData;

// UTF-8 safe std::filesystem::path conversions (critical on Windows for CJK folder names like "新的世界")
inline std::filesystem::path pathFromUtf8(std::string_view utf8) {
    std::u8string u8(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size());
    return std::filesystem::path(u8);
}

inline std::string pathToUtf8(const std::filesystem::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

struct WorldMetadata {
    std::string           worldName               = "default_world";
    std::string           sourceFormat            = "voxel_native"; // e.g. "voxel_native", "minecraft_anvil"
    TerrainParams         terrainParams{};
    glm::vec3             spawnPos                = { 16.0f, 96.0f, 16.0f };
    glm::vec3             playerPos               = { 16.0f, 96.0f, 16.0f };
    float                 playerYawDeg            = 45.0f;
    float                 playerPitchDeg          = -24.0f;
    bool                  hasPlayerTransform      = false;
    bool                  allowProceduralFallback = true;
    int64_t               lastPlayedTs            = 0;
    std::filesystem::path sourceArchiveDir; // Optional original archive root for non-destructive patch export
};

struct CodecCapabilities {
    bool canRead            = true;
    bool canWrite           = true;
    bool supportsPatch      = false; // True if format supports non-destructive patch export
    bool isDirectoryArchive = true;  // True for directory saves (.vxr, MC saves), false for single files (.vox)
};

struct ImportExportStats {
    uint32_t                                      chunksProcessed = 0;
    uint32_t                                      chunksSkipped   = 0;
    uint64_t                                      blocksMapped    = 0;
    uint64_t                                      blocksUnmapped  = 0;
    float                                         elapsedMs       = 0.0f;
    std::vector<std::pair<std::string, uint64_t>> topUnmappedNames;
};

// Unified persistence/import/export interface for voxel worlds.
// Engine-native (.vxr), Minecraft Anvil (.mca, M8/M9), and future formats (Luanti,
// MagicaVoxel .vox, Litematica .litematic) all implement this single contract.
class IVoxelWorldCodec {
public:
    virtual ~IVoxelWorldCodec() = default;

    virtual std::string       formatId() const = 0;
    virtual std::string       displayName() const = 0;
    virtual CodecCapabilities capabilities() const = 0;

    // Detects whether a given directory or file matches this voxel world format.
    virtual bool probePath(const std::filesystem::path& path) const = 0;

    virtual bool open(const std::filesystem::path& path,
                      const BlockRegistry&         registry,
                      WorldMetadata&               ioMeta,
                      bool                         createIfMissing) = 0;
    virtual void close() = 0;

    virtual bool saveMetadata(const WorldMetadata& meta) = 0;

    // Thread-safe 32x32x32 chunk read/write in engine coordinates.
    virtual bool hasChunk32(const ChunkCoord& coord) const = 0;
    virtual bool readChunk32(const ChunkCoord& coord, ChunkVoxelData& outChunk) = 0;
    virtual bool writeChunk32(const ChunkCoord& coord, const ChunkVoxelData& chunk) = 0;

    virtual std::vector<ChunkCoord> listStoredChunks() const = 0;
    virtual void flush() = 0;
};

} // namespace voxel
