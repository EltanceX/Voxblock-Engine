#include "io/codec_registry.h"
#include "io/mc_anvil_codec.h"
#include "io/native_region_codec.h"
#include "io/sc_world_codec.h"

namespace voxel {

void WorldCodecRegistry::registerCodec(FactoryFn factory) {
    if (!factory) return;
    auto probe = factory();
    if (!probe) return;

    CodecDescriptor desc{};
    desc.formatId     = probe->formatId();
    desc.displayName  = probe->displayName();
    desc.capabilities = probe->capabilities();

    for (auto& existing : m_entries) {
        if (existing.descriptor.formatId == desc.formatId) {
            existing.descriptor = std::move(desc);
            existing.factory    = std::move(factory);
            return;
        }
    }
    m_entries.push_back(Entry{ std::move(desc), std::move(factory) });
}

std::unique_ptr<IVoxelWorldCodec> WorldCodecRegistry::createByFormatId(std::string_view formatId) const {
    for (const auto& entry : m_entries) {
        if (entry.descriptor.formatId == formatId) {
            return entry.factory();
        }
    }
    return nullptr;
}

std::unique_ptr<IVoxelWorldCodec> WorldCodecRegistry::createForPath(const std::filesystem::path& path) const {
    for (const auto& entry : m_entries) {
        auto codec = entry.factory();
        if (codec && codec->probePath(path)) {
            return codec;
        }
    }
    return nullptr;
}

std::vector<CodecDescriptor> WorldCodecRegistry::listFormats() const {
    std::vector<CodecDescriptor> out;
    out.reserve(m_entries.size());
    for (const auto& entry : m_entries) {
        out.push_back(entry.descriptor);
    }
    return out;
}

void registerBuiltinWorldCodecs(WorldCodecRegistry& registry) {
    registry.registerCodec([]() {
        return std::make_unique<NativeRegionCodec>();
    });
    registry.registerCodec([]() {
        return std::make_unique<MinecraftAnvilCodec>();
    });
    registry.registerCodec([]() {
        return std::make_unique<SurvivalcraftCodec>();
    });
    // Future v3 codecs: Luanti, MagicaVoxel (.vox), Litematica (.litematic), etc.
}

} // namespace voxel
