#pragma once

#include "assets/block_registry.h"
#include "io/blueprint_codec.h"
#include "voxel/editor/voxel_buffer.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace voxel {

struct SchematicStats {
    uint32_t mappedBlocks   = 0;
    uint32_t unmappedBlocks = 0;
    int32_t  formatVersion  = 0;
};

// Phase A4: External Minecraft blueprint interop codec.
// Supports importing & exporting Sponge Schematic v2/v3 (.schem) and Litematica (.litematic)
// using the engine's NBT + miniz layer and MinecraftAnvilCodec's canonical MC 1.20.1 blockstate mapping.
class SchematicCodec {
public:
    static bool loadSchem(const std::filesystem::path& filePath,
                          const BlockRegistry&         registry,
                          VoxelBuffer&                 outBuffer,
                          BlueprintInfo*               outInfo     = nullptr,
                          SchematicStats*              outStats    = nullptr,
                          std::string*                 outErrorMsg = nullptr);

    static bool saveSchem(const std::filesystem::path& filePath,
                          const VoxelBuffer&           buffer,
                          const BlockRegistry&         registry,
                          const std::string&           displayName,
                          const std::string&           author      = "Player",
                          std::string*                 outErrorMsg = nullptr);

    static bool loadLitematic(const std::filesystem::path& filePath,
                              const BlockRegistry&         registry,
                              VoxelBuffer&                 outBuffer,
                              BlueprintInfo*               outInfo     = nullptr,
                              SchematicStats*              outStats    = nullptr,
                              std::string*                 outErrorMsg = nullptr);

    static bool saveLitematic(const std::filesystem::path& filePath,
                              const VoxelBuffer&           buffer,
                              const BlockRegistry&         registry,
                              const std::string&           displayName,
                              const std::string&           author      = "Player",
                              std::string*                 outErrorMsg = nullptr);

    static bool readSchemMetadata(const std::filesystem::path& filePath, BlueprintInfo& outInfo);
    static bool readLitematicMetadata(const std::filesystem::path& filePath, BlueprintInfo& outInfo);
};

} // namespace voxel
