#include "app/application.h"
#include "core/config.h"
#include "core/log.h"
#include "io/world_codec.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::filesystem::path getExecutableDir() {
#ifdef _WIN32
    std::wstring buf(MAX_PATH, L'\0');
    while (true) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return std::filesystem::current_path();
        if (len < buf.size()) {
            buf.resize(len);
            return std::filesystem::path(buf).parent_path();
        }
        buf.resize(buf.size() * 2);
    }
#else
    return std::filesystem::current_path();
#endif
}

std::vector<std::string> getUtf8Args(int argc, char** argv) {
    std::vector<std::string> out;
#ifdef _WIN32
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv && wargc > 0) {
        out.reserve(static_cast<size_t>(wargc));
        for (int i = 0; i < wargc; ++i) {
            const int len = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
            if (len > 1) {
                std::string s(static_cast<size_t>(len - 1), '\0');
                WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s.data(), len, nullptr, nullptr);
                out.push_back(std::move(s));
            } else {
                out.emplace_back();
            }
        }
        LocalFree(wargv);
        return out;
    }
#endif
    out.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        out.emplace_back(argv[i] ? argv[i] : "");
    }
    return out;
}

voxel::EngineConfig parseArgs(const std::vector<std::string>& args) {
    voxel::EngineConfig cfg;
    bool explicitPack     = false;
    bool explicitPacksDir = false;
    bool explicitShaders  = false;
    bool explicitSavesDir = false;

    for (size_t i = 1; i < args.size(); ++i) {
        std::string_view arg = args[i];
        if (arg == "--pack" && i + 1 < args.size()) {
            cfg.resourcePackPath = args[++i];
            explicitPack = true;
        } else if (arg == "--packs-dir" && i + 1 < args.size()) {
            cfg.packsRootDir = args[++i];
            explicitPacksDir = true;
        } else if (arg == "--smoke-switch-pack" && i + 1 < args.size()) {
            cfg.smokeSwitchPackPath = args[++i];
        } else if (arg == "--shaders" && i + 1 < args.size()) {
            cfg.shaderDir = args[++i];
            explicitShaders = true;
        } else if (arg == "--validation") {
            cfg.enableValidation = true;
        } else if (arg == "--no-validation") {
            cfg.enableValidation = false;
        } else if (arg == "--no-vsync") {
            cfg.vsync = false;
        } else if (arg == "--vram-pool-mb" && i + 1 < args.size()) {
            cfg.vramPoolMB = static_cast<uint32_t>(std::strtoul(args[++i].c_str(), nullptr, 10));
        } else if (arg == "--render-distance" && i + 1 < args.size()) {
            cfg.renderDistance = static_cast<int>(std::strtol(args[++i].c_str(), nullptr, 10));
        } else if (arg == "--saves-dir" && i + 1 < args.size()) {
            cfg.savesRootDir = args[++i];
            explicitSavesDir = true;
        } else if (arg == "--world" && i + 1 < args.size()) {
            cfg.worldName = args[++i];
        } else if (arg == "--mc-saves-dir" && i + 1 < args.size()) {
            cfg.mcSavesRootDir = args[++i];
        } else if (arg == "--import-mc" && i + 1 < args.size()) {
            cfg.importMcSavePath = args[++i];
        } else if (arg == "--sc-saves-dir" && i + 1 < args.size()) {
            cfg.scSavesRootDir = args[++i];
        } else if (arg == "--import-sc" && i + 1 < args.size()) {
            cfg.importScSavePath = args[++i];
        } else if ((arg == "--export-sc" || arg == "--smoke-export-sc") && i + 1 < args.size()) {
            cfg.smokeExportScPath = args[++i];
        } else if ((arg == "--patch-sc" || arg == "--smoke-patch-sc") && i + 1 < args.size()) {
            cfg.smokePatchScPath = args[++i];
        } else if (arg == "--scworld") {
            cfg.exportScAsZip = true;
        } else if (arg == "--no-save") {
            cfg.disablePersistence = true;
        } else if (arg == "--smoke-verify-loaded") {
            cfg.smokeVerifyLoaded = true;
        } else if (arg == "--smoke-export-mc" && i + 1 < args.size()) {
            cfg.smokeExportMcDir = args[++i];
        } else if (arg == "--smoke-frames" && i + 1 < args.size()) {
            cfg.smokeTestFrames = static_cast<uint32_t>(std::strtoul(args[++i].c_str(), nullptr, 10));
        } else if (arg == "--width" && i + 1 < args.size()) {
            cfg.windowWidth = static_cast<uint32_t>(std::strtoul(args[++i].c_str(), nullptr, 10));
        } else if (arg == "--height" && i + 1 < args.size()) {
            cfg.windowHeight = static_cast<uint32_t>(std::strtoul(args[++i].c_str(), nullptr, 10));
        }
    }

    // Portable relative-path discovery next to voxel_engine.exe (for running on any other PC)
    const std::filesystem::path exeDir = getExecutableDir();
    std::error_code ec;

    if (!explicitShaders) {
        const std::filesystem::path localShaders = exeDir / "shaders";
        if (std::filesystem::is_regular_file(localShaders / "sky.vert.spv", ec)) {
            cfg.shaderDir = voxel::pathToUtf8(localShaders);
        }
    }

    if (!explicitPack) {
        const std::filesystem::path assetsDir = exeDir / "assets";
        const std::filesystem::path bundledPack = assetsDir / "1.21.4-Quadral v.6.3.01.zip";
        if (std::filesystem::is_regular_file(bundledPack, ec)) {
            cfg.resourcePackPath = voxel::pathToUtf8(bundledPack);
        } else if (std::filesystem::is_directory(assetsDir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(assetsDir, ec)) {
                if (entry.is_regular_file(ec) && entry.path().extension() == ".zip") {
                    cfg.resourcePackPath = voxel::pathToUtf8(entry.path());
                    break;
                }
            }
        }
    }

    if (!explicitSavesDir) {
        // In portable package (shaders/ sits next to exe), store saves/ next to exe too
        if (std::filesystem::is_regular_file(exeDir / "shaders" / "sky.vert.spv", ec) &&
            !std::filesystem::is_regular_file(exeDir / "CMakeCache.txt", ec)) {
            cfg.savesRootDir = voxel::pathToUtf8(exeDir / "saves");
        }
    }

    if (!explicitPacksDir) {
        if (std::filesystem::is_regular_file(exeDir / "shaders" / "sky.vert.spv", ec) &&
            !std::filesystem::is_regular_file(exeDir / "CMakeCache.txt", ec)) {
            cfg.packsRootDir = voxel::pathToUtf8(exeDir / "packs");
        }
    }

    return cfg;
}

} // namespace

int main(int argc, char** argv) {
    const auto args = getUtf8Args(argc, argv);
    const voxel::EngineConfig config = parseArgs(args);

    voxel::Application app;
    if (!app.init(config)) {
        voxel::log::error("Application initialization failed");
        return EXIT_FAILURE;
    }

    const int exitCode = app.run();
    app.shutdown();
    return exitCode;
}
