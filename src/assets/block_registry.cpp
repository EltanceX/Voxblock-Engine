#include "assets/block_registry.h"

#include <algorithm>
#include <cctype>

namespace voxel {

namespace {

std::string toLowerCopy(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

HorizontalFacing rotateFacingCW(HorizontalFacing f, int turns) noexcept {
    const int idx = ((static_cast<int>(f) + turns) % 4 + 4) % 4;
    return static_cast<HorizontalFacing>(idx);
}

HorizontalFacing mirrorFacingX(HorizontalFacing f) noexcept {
    if (f == HorizontalFacing::East) return HorizontalFacing::West;
    if (f == HorizontalFacing::West) return HorizontalFacing::East;
    return f;
}

HorizontalFacing mirrorFacingZ(HorizontalFacing f) noexcept {
    if (f == HorizontalFacing::North) return HorizontalFacing::South;
    if (f == HorizontalFacing::South) return HorizontalFacing::North;
    return f;
}

StairShape mirrorStairShape(StairShape s) noexcept {
    switch (s) {
        case StairShape::InnerLeft:  return StairShape::InnerRight;
        case StairShape::InnerRight: return StairShape::InnerLeft;
        case StairShape::OuterLeft:  return StairShape::OuterRight;
        case StairShape::OuterRight: return StairShape::OuterLeft;
        case StairShape::Straight:   return StairShape::Straight;
    }
    return s;
}

} // namespace

const char* BlockRegistry::axisName(BlockAxis axis) noexcept {
    switch (axis) {
        case BlockAxis::Y: return "y";
        case BlockAxis::X: return "x";
        case BlockAxis::Z: return "z";
    }
    return "y";
}

const char* BlockRegistry::facingName(HorizontalFacing facing) noexcept {
    switch (facing) {
        case HorizontalFacing::North: return "north";
        case HorizontalFacing::East:  return "east";
        case HorizontalFacing::South: return "south";
        case HorizontalFacing::West:  return "west";
    }
    return "north";
}

const char* BlockRegistry::halfName(BlockHalf half) noexcept {
    return (half == BlockHalf::Top) ? "top" : "bottom";
}

const char* BlockRegistry::slabTypeName(SlabType type) noexcept {
    switch (type) {
        case SlabType::Bottom: return "bottom";
        case SlabType::Top:    return "top";
        case SlabType::Double: return "double";
    }
    return "bottom";
}

std::string BlockRegistry::buildCanonicalPropsSuffix(BlockStateKind kind, const BlockStateProps& props) {
    switch (kind) {
        case BlockStateKind::None:
            return {};
        case BlockStateKind::Axis:
            return std::string("[axis=") + axisName(props.axis) + "]";
        case BlockStateKind::Torch:
            if (!props.wallMounted) return {};
            return std::string("[facing=") + facingName(props.facing) + ",wall=true]";
        case BlockStateKind::Slab:
            return std::string("[type=") + slabTypeName(props.slabType) + "]";
        case BlockStateKind::Stairs:
            return std::string("[facing=") + facingName(props.facing) + ",half=" + halfName(props.half) + "]";
        case BlockStateKind::FenceGate:
            return std::string("[facing=") + facingName(props.facing) + ",open=" + (props.open ? "true" : "false") + "]";
        case BlockStateKind::Trapdoor:
            return std::string("[facing=") + facingName(props.facing) + ",half=" + halfName(props.half) +
                   ",open=" + (props.open ? "true" : "false") + "]";
        case BlockStateKind::Lantern:
            return std::string("[hanging=") + (props.hanging ? "true" : "false") + "]";
        case BlockStateKind::Ladder:
            return std::string("[facing=") + facingName(props.facing) + "]";
    }
    return {};
}

bool BlockRegistry::propsMatchForKind(BlockStateKind         kind,
                                      const BlockStateProps& a,
                                      const BlockStateProps& b) noexcept {
    switch (kind) {
        case BlockStateKind::None:
            return true;
        case BlockStateKind::Axis:
            return a.axis == b.axis;
        case BlockStateKind::Torch:
            return a.wallMounted == b.wallMounted && (!a.wallMounted || a.facing == b.facing);
        case BlockStateKind::Slab:
            return a.slabType == b.slabType;
        case BlockStateKind::Stairs:
            return a.facing == b.facing && a.half == b.half;
        case BlockStateKind::FenceGate:
            return a.facing == b.facing && a.open == b.open;
        case BlockStateKind::Trapdoor:
            return a.facing == b.facing && a.half == b.half && a.open == b.open;
        case BlockStateKind::Lantern:
            return a.hanging == b.hanging;
        case BlockStateKind::Ladder:
            return a.facing == b.facing;
    }
    return true;
}

BlockRegistry::BlockRegistry() {
    m_blocks.resize(Block::Count);
    BlockDef air{};
    air.id           = Block::Air;
    air.baseStateId  = Block::Air;
    air.name         = "Air";
    air.namespacedId = "engine:air";
    air.stateString  = "engine:air";
    air.renderLayer  = BlockRenderLayer::None;
    air.shape        = BlockShape::Cube;
    air.stateKind    = BlockStateKind::None;
    air.isSolid      = false;
    air.castsAO      = false;
    air.selectable   = false;
    air.cullSameType = false;
    air.emission     = 0;
    m_blocks[Block::Air] = air;
    m_idByNamespace[air.namespacedId]     = Block::Air;
    m_idByNamespace["minecraft:air"]      = Block::Air;
    m_idByNamespace["minecraft:cave_air"] = Block::Air;
    m_idByNamespace["minecraft:void_air"] = Block::Air;
    m_stateFamilies[Block::Air]           = { Block::Air };
}

void BlockRegistry::indexNamespaceAndAliases(const std::string& key, BlockId id) {
    if (key.empty()) return;
    m_idByNamespace[key] = id;
    constexpr std::string_view kEnginePrefix = "engine:";
    if (key.starts_with(kEnginePrefix)) {
        std::string mcAlias;
        mcAlias.reserve(10u + (key.size() - kEnginePrefix.size()));
        mcAlias.append("minecraft:");
        mcAlias.append(key.data() + kEnginePrefix.size(), key.size() - kEnginePrefix.size());
        m_idByNamespace[std::move(mcAlias)] = id;
    }
}

void BlockRegistry::registerBlock(BlockDef def) {
    if (def.id >= m_blocks.size()) {
        m_blocks.resize(static_cast<size_t>(def.id) + 1u);
    }
    if (def.baseStateId == Block::Air && def.id != Block::Air) {
        def.baseStateId = def.id;
    }
    const std::string suffix = buildCanonicalPropsSuffix(def.stateKind, def.state);
    if (def.stateString.empty() && !def.namespacedId.empty()) {
        def.stateString = def.namespacedId + suffix;
    }

    const BlockId id     = def.id;
    const BlockId baseId = def.baseStateId;

    if (def.isDefaultState()) {
        indexNamespaceAndAliases(def.namespacedId, id);
    }
    if (!def.stateString.empty() && def.stateString != def.namespacedId) {
        indexNamespaceAndAliases(def.stateString, id);
    }

    auto& fam = m_stateFamilies[baseId];
    if (std::find(fam.begin(), fam.end(), id) == fam.end()) {
        fam.push_back(id);
    }

    m_blocks[id] = std::move(def);
}

BlockId BlockRegistry::registerStateVariant(BlockId baseId, BlockDef variantDef) {
    const BlockId newId      = static_cast<BlockId>(m_blocks.size());
    variantDef.id            = newId;
    variantDef.baseStateId   = baseId;
    if (variantDef.namespacedId.empty() && baseId < m_blocks.size()) {
        variantDef.namespacedId = m_blocks[baseId].namespacedId;
    }
    if (variantDef.name.empty() && baseId < m_blocks.size()) {
        variantDef.name = m_blocks[baseId].name;
    }
    registerBlock(std::move(variantDef));
    return newId;
}

void BlockRegistry::registerAlias(const std::string& namespacedId, BlockId id) {
    m_idByNamespace[namespacedId] = id;
}

const std::vector<BlockId>& BlockRegistry::stateFamily(BlockId baseId) const noexcept {
    static const std::vector<BlockId> kEmpty;
    const BlockId b  = baseState(baseId);
    auto          it = m_stateFamilies.find(b);
    return (it != m_stateFamilies.end()) ? it->second : kEmpty;
}

BlockId BlockRegistry::findStateVariant(BlockId baseId, const BlockStateProps& desired) const noexcept {
    const BlockId b = baseState(baseId);
    if (b >= m_blocks.size()) return Block::Air;
    const BlockStateKind kind = m_blocks[b].stateKind;
    if (kind == BlockStateKind::None) return b;

    const auto& fam = stateFamily(b);
    for (BlockId cand : fam) {
        if (cand < m_blocks.size() && propsMatchForKind(kind, m_blocks[cand].state, desired)) {
            return cand;
        }
    }
    return b;
}

BlockId BlockRegistry::rotateStateY90(BlockId id, int quarterTurnsCW) const noexcept {
    const int turns = ((quarterTurnsCW % 4) + 4) % 4;
    if (turns == 0 || id >= m_blocks.size()) return id;

    const BlockDef& def = m_blocks[id];
    if (def.stateKind == BlockStateKind::None ||
        def.stateKind == BlockStateKind::Slab ||
        def.stateKind == BlockStateKind::Lantern) {
        return id;
    }

    BlockStateProps next = def.state;
    switch (def.stateKind) {
        case BlockStateKind::Axis:
            if ((turns & 1) != 0) {
                if (next.axis == BlockAxis::X) next.axis = BlockAxis::Z;
                else if (next.axis == BlockAxis::Z) next.axis = BlockAxis::X;
            }
            break;
        case BlockStateKind::Torch:
            if (!next.wallMounted) return id;
            next.facing = rotateFacingCW(next.facing, turns);
            break;
        case BlockStateKind::Stairs:
        case BlockStateKind::FenceGate:
        case BlockStateKind::Trapdoor:
        case BlockStateKind::Ladder:
            next.facing = rotateFacingCW(next.facing, turns);
            break;
        case BlockStateKind::None:
        case BlockStateKind::Slab:
        case BlockStateKind::Lantern:
            return id;
    }
    return findStateVariant(def.baseStateId, next);
}

BlockId BlockRegistry::mirrorState(BlockId id, int mirrorAxis) const noexcept {
    if (id >= m_blocks.size()) return id;
    const BlockDef& def = m_blocks[id];
    if (def.stateKind == BlockStateKind::None || def.stateKind == BlockStateKind::Axis) {
        return id;
    }

    BlockStateProps next = def.state;
    switch (def.stateKind) {
        case BlockStateKind::Torch:
            if (!next.wallMounted) return id;
            if (mirrorAxis == 0) next.facing = mirrorFacingX(next.facing);
            else if (mirrorAxis == 2) next.facing = mirrorFacingZ(next.facing);
            break;
        case BlockStateKind::Slab:
            if (mirrorAxis == 1) {
                if (next.slabType == SlabType::Bottom) next.slabType = SlabType::Top;
                else if (next.slabType == SlabType::Top) next.slabType = SlabType::Bottom;
            }
            break;
        case BlockStateKind::Stairs:
            if (mirrorAxis == 0) {
                next.facing     = mirrorFacingX(next.facing);
                next.stairShape = mirrorStairShape(next.stairShape);
            } else if (mirrorAxis == 2) {
                next.facing     = mirrorFacingZ(next.facing);
                next.stairShape = mirrorStairShape(next.stairShape);
            } else if (mirrorAxis == 1) {
                next.half = (next.half == BlockHalf::Bottom) ? BlockHalf::Top : BlockHalf::Bottom;
            }
            break;
        case BlockStateKind::FenceGate:
        case BlockStateKind::Ladder:
            if (mirrorAxis == 0) next.facing = mirrorFacingX(next.facing);
            else if (mirrorAxis == 2) next.facing = mirrorFacingZ(next.facing);
            break;
        case BlockStateKind::Trapdoor:
            if (mirrorAxis == 0) next.facing = mirrorFacingX(next.facing);
            else if (mirrorAxis == 2) next.facing = mirrorFacingZ(next.facing);
            else if (mirrorAxis == 1) next.half = (next.half == BlockHalf::Bottom) ? BlockHalf::Top : BlockHalf::Bottom;
            break;
        case BlockStateKind::Lantern:
            if (mirrorAxis == 1) next.hanging = !next.hanging;
            break;
        case BlockStateKind::None:
        case BlockStateKind::Axis:
            return id;
    }
    return findStateVariant(def.baseStateId, next);
}

std::string BlockRegistry::formatStateString(BlockId id) const {
    const BlockDef& def = get(id);
    if (!def.stateString.empty()) return def.stateString;
    return def.namespacedId.empty() ? std::string("engine:air") : def.namespacedId;
}

std::optional<BlockId> BlockRegistry::findByNamespace(std::string_view namespacedId) const {
    auto it = m_idByNamespace.find(std::string(namespacedId));
    if (it != m_idByNamespace.end()) {
        return it->second;
    }
    return std::nullopt;
}

std::optional<BlockId> BlockRegistry::findByStateString(std::string_view stateStr) const {
    if (stateStr.empty()) return std::nullopt;

    // 1. Fast exact lookup (hits default names AND canonically formatted state strings directly)
    if (auto exact = findByNamespace(stateStr)) {
        return exact;
    }

    // 2. Order-independent bracketed property parse: "engine:oak_stairs[half=top,facing=east]"
    const size_t lb = stateStr.find('[');
    if (lb == std::string_view::npos) {
        return std::nullopt;
    }
    const size_t rb = stateStr.rfind(']');
    if (rb == std::string_view::npos || rb <= lb) {
        return std::nullopt;
    }

    const std::string_view baseStr = stateStr.substr(0, lb);
    auto                   baseOpt = findByNamespace(baseStr);
    if (!baseOpt.has_value()) {
        return std::nullopt;
    }

    const BlockId   baseId  = baseState(*baseOpt);
    const BlockDef& baseDef = get(baseId);
    if (baseDef.stateKind == BlockStateKind::None) {
        return baseId;
    }

    BlockStateProps props = baseDef.state;
    const std::string_view body = stateStr.substr(lb + 1, rb - lb - 1);
    size_t cursor = 0;
    while (cursor < body.size()) {
        const size_t           comma = body.find(',', cursor);
        const std::string_view pair  = (comma == std::string_view::npos)
                                           ? body.substr(cursor)
                                           : body.substr(cursor, comma - cursor);
        const size_t eq = pair.find('=');
        if (eq != std::string_view::npos && eq > 0 && eq + 1 < pair.size()) {
            const std::string key = toLowerCopy(pair.substr(0, eq));
            const std::string val = toLowerCopy(pair.substr(eq + 1));

            if (key == "axis") {
                if (val == "x") props.axis = BlockAxis::X;
                else if (val == "z") props.axis = BlockAxis::Z;
                else props.axis = BlockAxis::Y;
            } else if (key == "facing") {
                if (val == "east") props.facing = HorizontalFacing::East;
                else if (val == "south") props.facing = HorizontalFacing::South;
                else if (val == "west") props.facing = HorizontalFacing::West;
                else props.facing = HorizontalFacing::North;
            } else if (key == "half") {
                props.half = (val == "top") ? BlockHalf::Top : BlockHalf::Bottom;
            } else if (key == "type") {
                if (val == "top") props.slabType = SlabType::Top;
                else if (val == "double") props.slabType = SlabType::Double;
                else props.slabType = SlabType::Bottom;
            } else if (key == "wall") {
                props.wallMounted = (val == "true" || val == "1");
            } else if (key == "open") {
                props.open = (val == "true" || val == "1");
            } else if (key == "hanging") {
                props.hanging = (val == "true" || val == "1");
            }
        }
        if (comma == std::string_view::npos) break;
        cursor = comma + 1;
    }

    return findStateVariant(baseId, props);
}

} // namespace voxel
