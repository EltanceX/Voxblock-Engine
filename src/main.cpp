#include "app/application.h"
#include "core/config.h"
#include "core/log.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace {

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
    for (size_t i = 1; i < args.size(); ++i) {
        std::string_view arg = args[i];
        if (arg == "--pack" && i + 1 < args.size()) {
            cfg.resourcePackPath = args[++i];
        } else if (arg == "--shaders" && i + 1 < args.size()) {
            cfg.shaderDir = args[++i];
        } else if (arg == "--validation") {
            cfg.enableValidation = true;
        } else if (arg == "--no-validation") {
            cfg.enableValidation = false;
        } else if (arg == "--no-vsync") {
            cfg.vsync = false;
        } else if (arg == "--vram-pool-mb" && i + 1 < args.size()) {
            cfg.vramPoolMB = static_cast<uint32_t>(std::strtoul(args[++i].c_str(), nullptr, 10));
        } else if (arg == "--saves-dir" && i + 1 < args.size()) {
            cfg.savesRootDir = args[++i];
        } else if (arg == "--world" && i + 1 < args.size()) {
            cfg.worldName = args[++i];
        } else if (arg == "--mc-saves-dir" && i + 1 < args.size()) {
            cfg.mcSavesRootDir = args[++i];
        } else if (arg == "--import-mc" && i + 1 < args.size()) {
            cfg.importMcSavePath = args[++i];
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
