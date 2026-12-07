#pragma once

#include <cstdint>
#include <string>

namespace voxel {

struct EngineConfig {
    uint32_t    windowWidth      = 1280;
    uint32_t    windowHeight     = 720;
    std::string windowTitle      = "Voxblock Engine (Vulkan 1.3)";
    std::string packsRootDir          = "packs";
    std::string defaultResourcePackId = "amethyst_atelier_32";
    std::string resourcePackPath; // Empty = prefer defaultResourcePackId in packsRootDir, else first loadable pack
    std::string shaderDir        = VOXEL_SHADER_DIR;

#ifndef NDEBUG
    bool enableValidation = true;
#else
    bool enableValidation = false;
#endif
    bool vsync = true;

    // Mega Vertex Buffer pool size in MiB (0 = auto-size to ~40% of GPU VRAM budget, clamped 256..1024 MB)
    uint32_t vramPoolMB     = 0;
    int      renderDistance = 0; // 0 = use StreamingSettings default (10 Release / 6 Debug)

    // World persistence & external game import/export settings (UTF-8 strings)
    std::string savesRootDir       = "saves";
    std::string worldName          = "default_world";
    std::string mcSavesRootDir     = R"(C:\VD\Software\PCL\.minecraft\versions\1.20.1-Fabric 0.19.5\saves)";
    std::string importMcSavePath;  // Optional: import MC save on startup and open it immediately
    std::string scSavesRootDir     = R"(C:\VD\Projects\SurvivalcraftApi1951\Survivalcraft.Windows\bin\Debug\doc\Worlds)";
    std::string importScSavePath;  // Optional: import SC dir or .scworld on startup and open it immediately
    bool        disablePersistence = false;

    // Optional smoke-test limit: exit cleanly after N rendered frames (0 = run until closed)
    uint32_t    smokeTestFrames   = 0;
    bool        smokeVerifyLoaded = false;
    std::string smokeExportMcDir;   // Optional M9 automated MC export + round-trip verification target dir
    std::string smokeExportScPath;  // Optional SC Standalone export target (dir or .scworld)
    std::string smokePatchScPath;   // Optional SC Patch export target (dir or .scworld)
    bool        exportScAsZip     = false; // Force .scworld ZIP packaging for CLI SC export
    std::string smokeSwitchPackPath; // Optional P2 smoke test: hot-swap to this pack mid-run and switch back
};

} // namespace voxel
