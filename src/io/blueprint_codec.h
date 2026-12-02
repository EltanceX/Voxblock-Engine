#pragma once

#include "assets/block_registry.h"
#include "voxel/editor/voxel_buffer.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace voxel {

struct BlueprintInfo {
    std::filesystem::path path;
    std::string           name;
    std::string           author;
    glm::ivec3            size{ 0, 0, 0 };
    uint32_t              nonAirCount = 0;
};

// Native compressed blueprint persistence (blueprints/*.vxstruct).
// Uses miniz deflate + RLE + engine:* block namespace palette for full cross-version compatibility.
class BlueprintCodec {
public:
    static bool saveFile(const std::filesystem::path& filePath,
                         const VoxelBuffer&           buffer,
                         const BlockRegistry&         registry,
                         const std::string&           displayName,
                         const std::string&           author      = "Player",
                         std::string*                 outErrorMsg = nullptr);

    static bool loadFile(const std::filesystem::path& filePath,
                         const BlockRegistry&         registry,
                         VoxelBuffer&                 outBuffer,
                         BlueprintInfo*               outInfo     = nullptr,
                         std::string*                 outErrorMsg = nullptr);

    static bool readHeaderOnly(const std::filesystem::path& filePath, BlueprintInfo& outInfo);

    static std::vector<BlueprintInfo> scanDirectory(const std::filesystem::path& blueprintsDir);
};

} // namespace voxel
