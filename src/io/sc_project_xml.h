#pragma once

#include <glm/vec3.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace voxel {

struct ScProjectMeta {
    std::string version           = "2.4";
    std::string apiVersion        = "1.9.5.1";
    std::string worldName         = "Survivalcraft World";
    std::string gameMode          = "Creative";
    std::string terrainGenMode    = "Continent";
    int32_t     worldSeed         = 0;
    int32_t     terrainLevel      = 64;
    glm::vec3   globalSpawnPos    = { 0.0f, 80.0f, 0.0f };
    bool        hasGlobalSpawnPos = false;
    glm::vec3   playerPos         = { 0.0f, 80.0f, 0.0f };
    float       playerYawDeg      = 45.0f;
    bool        hasPlayerPos      = false;
    bool        hasPlayerRotation = false;
};

struct ScStandaloneProjectParams {
    std::string worldName      = "VoxelEngine_SC";
    std::string gameMode       = "Creative"; // "Creative" or "Survival"
    std::string terrainGenMode = "Continent";
    int32_t     worldSeed      = 1337;
    int32_t     terrainLevel   = 64;
    glm::vec3   spawnPos       = { 16.0f, 96.0f, 16.0f };
};

// Pure C++20 lightweight XML escape/unescape helpers
std::string xmlEscapeAttr(std::string_view text);
std::string xmlUnescapeAttr(std::string_view text);

// Parse Survivalcraft Project.xml from in-memory UTF-8 text or file path
bool parseScProjectXml(std::string_view xmlText, ScProjectMeta& outMeta);
bool loadScProjectXml(const std::filesystem::path& projectXmlPath, ScProjectMeta& outMeta);

// Build and write a minimal Survivalcraft 2.4 / API 1.9.5.1 Project.xml (matches WorldsManager.CreateWorld)
std::string buildStandaloneScProjectXml(const ScStandaloneProjectParams& params);
bool        writeStandaloneScProjectXml(const std::filesystem::path&     projectXmlPath,
                                        const ScStandaloneProjectParams& params);

// Non-destructive patch helper: replaces only Subsystems/GameInfo/WorldName while preserving
// all remaining XML bytes (entities, inventories, furniture, wiring, weather, etc.) intact.
bool patchScProjectXmlWorldName(std::string_view originalXml,
                                std::string_view newWorldName,
                                std::string&     outXml);
bool patchScProjectXmlFile(const std::filesystem::path& srcProjectXml,
                           const std::filesystem::path& dstProjectXml,
                           std::string_view             newWorldName);

} // namespace voxel
