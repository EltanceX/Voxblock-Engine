#include "app/application.h"
#include "core/config.h"
#include "core/log.h"

#include <cstdlib>
#include <string_view>

namespace {

voxel::EngineConfig parseArgs(int argc, char** argv) {
    voxel::EngineConfig cfg;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--pack" && i + 1 < argc) {
            cfg.resourcePackPath = argv[++i];
        } else if (arg == "--shaders" && i + 1 < argc) {
            cfg.shaderDir = argv[++i];
        } else if (arg == "--validation") {
            cfg.enableValidation = true;
        } else if (arg == "--no-validation") {
            cfg.enableValidation = false;
        } else if (arg == "--no-vsync") {
            cfg.vsync = false;
        } else if (arg == "--vram-pool-mb" && i + 1 < argc) {
            cfg.vramPoolMB = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--smoke-frames" && i + 1 < argc) {
            cfg.smokeTestFrames = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--width" && i + 1 < argc) {
            cfg.windowWidth = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--height" && i + 1 < argc) {
            cfg.windowHeight = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        }
    }
    return cfg;
}

} // namespace

int main(int argc, char** argv) {
    const voxel::EngineConfig config = parseArgs(argc, argv);

    voxel::Application app;
    if (!app.init(config)) {
        voxel::log::error("Application initialization failed");
        return EXIT_FAILURE;
    }

    const int exitCode = app.run();
    app.shutdown();
    return exitCode;
}
