#include "voxel/editor/block_mask.h"
#include "voxel/editor/voxel_selection.h"
#include "voxel/world.h"

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace voxel {

namespace {

bool isExposedToNonSolid(const glm::ivec3& pos, const BlockRegistry& registry, const World& world) {
    static constexpr glm::ivec3 kDirs[6] = {
        {  1,  0,  0 }, { -1,  0,  0 },
        {  0,  1,  0 }, {  0, -1,  0 },
        {  0,  0,  1 }, {  0,  0, -1 }
    };
    for (const auto& d : kDirs) {
        const BlockId nb = world.getBlock(pos + d);
        if (nb == Block::Air || !registry.get(nb).isSolid) {
            return true;
        }
    }
    return false;
}

bool hasMatchingNeighbor(const glm::ivec3& pos, BlockId targetId, const World& world) {
    static constexpr glm::ivec3 kDirs[6] = {
        {  1,  0,  0 }, { -1,  0,  0 },
        {  0,  1,  0 }, {  0, -1,  0 },
        {  0,  0,  1 }, {  0,  0, -1 }
    };
    for (const auto& d : kDirs) {
        if (world.getBlock(pos + d) == targetId) {
            return true;
        }
    }
    return false;
}

float estimateLocalSlopeDeg(const glm::ivec3& pos, const BlockRegistry& registry, const World& world) {
    glm::vec3 accum(0.0f);
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                const BlockId id    = world.getBlock(pos + glm::ivec3(dx, dy, dz));
                const bool    solid = (id != Block::Air && registry.get(id).isSolid);
                const float   sign  = solid ? -1.0f : 1.0f;
                const float   d2    = static_cast<float>(dx * dx + dy * dy + dz * dz);
                accum += glm::vec3(static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz)) * (sign / d2);
            }
        }
    }
    if (glm::dot(accum, accum) <= 1e-6f) {
        return 0.0f;
    }
    return BlockMask::slopeDegFromNormal(glm::normalize(accum));
}

} // namespace

const char* BlockMask::blockModeName(MaskBlockMode mode) noexcept {
    switch (mode) {
        case MaskBlockMode::Any:       return "Any Block";
        case MaskBlockMode::AirOnly:   return "Air Only";
        case MaskBlockMode::SolidOnly: return "Solid Only";
        case MaskBlockMode::Whitelist: return "Only Listed (Whitelist)";
        case MaskBlockMode::Blacklist: return "Exclude Listed (Blacklist)";
    }
    return "Any Block";
}

const char* BlockMask::surfaceFilterName(MaskSurfaceFilter filter) noexcept {
    switch (filter) {
        case MaskSurfaceFilter::Any:          return "Any";
        case MaskSurfaceFilter::SurfaceOnly:  return "Exposed Surface Only";
        case MaskSurfaceFilter::InteriorOnly: return "Interior Solid Only";
    }
    return "Any";
}

float BlockMask::slopeDegFromNormal(const glm::vec3& normal) noexcept {
    const float lenSq = glm::dot(normal, normal);
    if (lenSq <= 1e-6f) return 0.0f;
    const float ny = std::clamp(normal.y / std::sqrt(lenSq), -1.0f, 1.0f);
    return glm::degrees(std::acos(ny));
}

bool BlockMask::isActive() const noexcept {
    if (!enabled) return false;
    return invertAll ||
           blockMode != MaskBlockMode::Any ||
           surfaceFilter != MaskSurfaceFilter::Any ||
           enableYRange ||
           enableSlopeRange ||
           enableNeighbor ||
           restrictToSelection;
}

void BlockMask::reset() noexcept {
    enabled             = false;
    invertAll           = false;
    blockMode           = MaskBlockMode::Any;
    blockList.clear();
    surfaceFilter       = MaskSurfaceFilter::Any;
    enableYRange        = false;
    minY                = -64;
    maxY                = 319;
    enableSlopeRange    = false;
    minSlopeDeg         = 0.0f;
    maxSlopeDeg         = 45.0f;
    enableNeighbor      = false;
    requiredNeighbor    = Block::Air;
    invertNeighbor      = false;
    restrictToSelection = false;
}

bool BlockMask::containsBlock(BlockId id) const noexcept {
    return std::find(blockList.begin(), blockList.end(), id) != blockList.end();
}

bool BlockMask::addBlock(BlockId id) {
    if (containsBlock(id)) return false;
    blockList.push_back(id);
    return true;
}

bool BlockMask::removeBlock(BlockId id) noexcept {
    const auto it = std::find(blockList.begin(), blockList.end(), id);
    if (it == blockList.end()) return false;
    blockList.erase(it);
    return true;
}

bool BlockMask::matches(const glm::ivec3&     pos,
                        BlockId               currentBlock,
                        float                 optSlopeDeg,
                        int                   optExposedSurface,
                        const BlockRegistry&  registry,
                        const World&          world,
                        const VoxelSelection* optSelection) const {
    if (!enabled) {
        return true;
    }

    bool pass = true;

    // 0. Selection clipping (Phase A1: restricts edits strictly inside active VoxelSelection)
    if (restrictToSelection && optSelection && !optSelection->empty()) {
        pass = optSelection->contains(pos);
    }

    // 1. Block type filter
    if (pass) {
        switch (blockMode) {
            case MaskBlockMode::Any:
                break;
            case MaskBlockMode::AirOnly:
                pass = (currentBlock == Block::Air);
                break;
            case MaskBlockMode::SolidOnly:
                pass = (currentBlock != Block::Air && registry.get(currentBlock).isSolid);
                break;
            case MaskBlockMode::Whitelist:
                pass = containsBlock(currentBlock);
                break;
            case MaskBlockMode::Blacklist:
                pass = !containsBlock(currentBlock);
                break;
        }
    }

    // 2. World Y height interval
    if (pass && enableYRange) {
        const int lo = std::min(minY, maxY);
        const int hi = std::max(minY, maxY);
        pass = (pos.y >= lo && pos.y <= hi);
    }

    // 3. Exposed surface / interior shell filter
    if (pass && surfaceFilter != MaskSurfaceFilter::Any) {
        const bool exposed = (optExposedSurface >= 0)
            ? (optExposedSurface != 0)
            : isExposedToNonSolid(pos, registry, world);
        if (surfaceFilter == MaskSurfaceFilter::SurfaceOnly) {
            pass = exposed;
        } else {
            pass = !exposed;
        }
    }

    // 4. Local surface slope filter (0 deg = flat, 90 deg = cliff, 180 deg = ceiling)
    if (pass && enableSlopeRange) {
        const float slope = (optSlopeDeg >= 0.0f)
            ? optSlopeDeg
            : estimateLocalSlopeDeg(pos, registry, world);
        const float lo = std::min(minSlopeDeg, maxSlopeDeg);
        const float hi = std::max(minSlopeDeg, maxSlopeDeg);
        pass = (slope >= lo && slope <= hi);
    }

    // 5. 6-connected neighbor filter
    if (pass && enableNeighbor) {
        const bool hasNb = hasMatchingNeighbor(pos, requiredNeighbor, world);
        pass = invertNeighbor ? !hasNb : hasNb;
    }

    return invertAll ? !pass : pass;
}

std::string BlockMask::summary(const BlockRegistry& registry) const {
    if (!enabled) return "OFF";
    std::string out;
    auto append = [&](const std::string& part) {
        if (!out.empty()) out += " & ";
        out += part;
    };

    if (blockMode == MaskBlockMode::AirOnly) {
        append("Air");
    } else if (blockMode == MaskBlockMode::SolidOnly) {
        append("Solid");
    } else if (blockMode == MaskBlockMode::Whitelist) {
        append("Only(" + std::to_string(blockList.size()) + ")");
    } else if (blockMode == MaskBlockMode::Blacklist) {
        append("Not(" + std::to_string(blockList.size()) + ")");
    }

    if (surfaceFilter == MaskSurfaceFilter::SurfaceOnly) {
        append("Surface");
    } else if (surfaceFilter == MaskSurfaceFilter::InteriorOnly) {
        append("Interior");
    }

    if (enableYRange) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "Y[%d..%d]", std::min(minY, maxY), std::max(minY, maxY));
        append(buf);
    }
    if (enableSlopeRange) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "Slope[%.0f..%.0f]", std::min(minSlopeDeg, maxSlopeDeg), std::max(minSlopeDeg, maxSlopeDeg));
        append(buf);
    }
    if (enableNeighbor) {
        const std::string nbName = (requiredNeighbor < registry.count())
            ? registry.get(requiredNeighbor).name
            : std::string("Block");
        append(std::string(invertNeighbor ? "!Near:" : "Near:") + nbName);
    }
    if (restrictToSelection) {
        append("InSel");
    }
    if (out.empty()) {
        out = "All";
    }
    if (invertAll) {
        out = "!(" + out + ")";
    }
    return out;
}

} // namespace voxel
