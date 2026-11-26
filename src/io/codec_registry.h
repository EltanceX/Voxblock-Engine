#pragma once

#include "io/world_codec.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace voxel {

struct CodecDescriptor {
    std::string       formatId;
    std::string       displayName;
    CodecCapabilities capabilities{};
};

class WorldCodecRegistry {
public:
    using FactoryFn = std::function<std::unique_ptr<IVoxelWorldCodec>()>;

    void registerCodec(FactoryFn factory);

    std::unique_ptr<IVoxelWorldCodec> createByFormatId(std::string_view formatId) const;
    std::unique_ptr<IVoxelWorldCodec> createForPath(const std::filesystem::path& path) const;

    std::vector<CodecDescriptor> listFormats() const;

private:
    struct Entry {
        CodecDescriptor descriptor;
        FactoryFn       factory;
    };

    std::vector<Entry> m_entries;
};

void registerBuiltinWorldCodecs(WorldCodecRegistry& registry);

} // namespace voxel
