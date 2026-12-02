#pragma once

#include "assets/block_registry.h"

#include <string>
#include <string_view>
#include <unordered_map>

namespace voxel {

enum class UnknownBlockPolicy : uint8_t {
    MapToAir = 0,
    MapToFallback
};

// Bridges external voxel game block identifiers (e.g. Minecraft "minecraft:oak_planks",
// Luanti "default:wood", MagicaVoxel palette indices, etc.) to engine BlockIds.
class BlockMapper {
public:
    explicit BlockMapper(const BlockRegistry* registry      = nullptr,
                         UnknownBlockPolicy   unknownPolicy = UnknownBlockPolicy::MapToFallback,
                         BlockId              fallbackId    = Block::Stone)
        : m_registry(registry), m_unknownPolicy(unknownPolicy), m_fallbackId(fallbackId) {}

    void setRegistry(const BlockRegistry* registry) noexcept { m_registry = registry; }
    void setUnknownPolicy(UnknownBlockPolicy policy, BlockId fallbackId = Block::Stone) noexcept {
        m_unknownPolicy = policy;
        m_fallbackId    = fallbackId;
    }

    void addExternalToEngine(std::string externalName, BlockId engineId) {
        m_externalToEngine[std::move(externalName)] = engineId;
    }

    void addEngineToExternal(BlockId engineId, std::string externalName) {
        m_engineToExternal[engineId] = std::move(externalName);
    }

    void addBidirectional(const std::string& externalName, BlockId engineId) {
        m_externalToEngine[externalName] = engineId;
        m_engineToExternal[engineId]     = externalName;
    }

    BlockId fromExternal(std::string_view externalName, bool* outWasMapped = nullptr) const {
        // 1. Check format-specific explicit override table first
        if (!m_externalToEngine.empty()) {
            auto it = m_externalToEngine.find(std::string(externalName));
            if (it != m_externalToEngine.end()) {
                if (outWasMapped) *outWasMapped = true;
                return it->second;
            }
        }

        // 2. Fallback to engine BlockRegistry canonical state strings, names & aliases
        if (m_registry) {
            if (auto found = m_registry->findByStateString(externalName)) {
                if (outWasMapped) *outWasMapped = true;
                return *found;
            }
        }

        if (outWasMapped) *outWasMapped = false;
        return (m_unknownPolicy == UnknownBlockPolicy::MapToAir) ? Block::Air : m_fallbackId;
    }

    const std::string& toExternal(BlockId engineId) const {
        auto it = m_engineToExternal.find(engineId);
        if (it != m_engineToExternal.end()) {
            return it->second;
        }
        if (m_registry) {
            const BlockDef& def = m_registry->get(engineId);
            return def.stateString.empty() ? def.namespacedId : def.stateString;
        }
        static const std::string kAir = "engine:air";
        return kAir;
    }

private:
    const BlockRegistry*                     m_registry      = nullptr;
    UnknownBlockPolicy                       m_unknownPolicy = UnknownBlockPolicy::MapToFallback;
    BlockId                                  m_fallbackId    = Block::Stone;
    std::unordered_map<std::string, BlockId> m_externalToEngine;
    std::unordered_map<BlockId, std::string> m_engineToExternal;
};

} // namespace voxel
