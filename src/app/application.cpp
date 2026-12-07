#include "app/application.h"
#include "core/log.h"
#include "io/schematic_codec.h"
#include "voxel/block_model.h"
#include "voxel/raycast.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace voxel {

namespace {

std::string sanitizeWorldFolderName(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (ch < 32 || ch == '<' || ch == '>' || ch == ':' || ch == '"' ||
            ch == '/' || ch == '\\' || ch == '|' || ch == '?' || ch == '*') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }
    while (!out.empty() && (out.front() == ' ' || out.front() == '.')) out.erase(out.begin());
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    if (out.empty()) out = "new_world";
    return out;
}

} // namespace

Application::~Application() {
    shutdown();
}

void Application::resetCameraToWorldSpawn() {
    const glm::vec3 spawn = m_world.recommendedSpawnPosition();
    m_camera.setPosition(spawn);
    if (m_world.isDemoMode()) {
        m_camera.lookAt({ 16.0f, 13.0f, 16.0f });
    } else {
        m_camera.lookAt({ spawn.x + 32.0f, spawn.y - 12.0f, spawn.z + 32.0f });
    }
    syncPlayerFromCamera(m_world.isDemoMode());
}

void Application::syncPlayerFromCamera(bool startFlying) {
    m_player.setEyePosition(m_camera.position());
    m_player.resetMotion();
    m_player.setFlying(startFlying);
}

void Application::setEngineMode(EngineMode nextMode) {
    if (nextMode == m_mode) {
        return;
    }
    m_editorSession.finishActiveAction(m_editHistory);
    m_editorSession.reset();
    m_editLmbWasDown = false;

    m_mode = nextMode;
    m_spacePressedThisFrame = false;
    m_pendingBreakBlock     = false;
    m_pendingPlaceBlock     = false;
    m_pendingPickBlock      = false;

    if (m_mode == EngineMode::Play) {
        syncPlayerFromCamera(m_world.isDemoMode());
    } else {
        m_camera.setPosition(m_player.eyePosition());
        // Unlock cursor automatically on entering Edit mode for Unreal-style direct brush aiming & panel access
        if (m_camera.isCursorLocked()) {
            m_camera.setCursorLocked(m_window.handle(), false);
        }
    }

    log::info("Engine mode switched to: %s",
              m_mode == EngineMode::Play ? "Play (Physics)" : "Edit (Landscape Editor)");
}

void Application::syncFogToRenderDistance() {
    if (m_world.isDemoMode()) {
        m_renderSettings.enableFog = false;
        m_camera.setFarPlane(1000.0f);
        return;
    }
    const float maxDist = static_cast<float>(std::max(3, m_streamingSettings.renderDistance)) * CHUNK_SIZE;
    m_renderSettings.fogStart = std::max(32.0f, maxDist * 0.58f);
    m_renderSettings.fogEnd   = std::max(64.0f, maxDist * 0.96f);
    m_camera.setFarPlane(std::max(1000.0f, maxDist * 1.85f + 128.0f));
    m_lastRenderDistance      = m_streamingSettings.renderDistance;
}

WorldMetadata Application::buildCurrentWorldMetadata() const {
    WorldMetadata meta = m_activeWorldMeta;
    meta.terrainParams      = m_terrainParams;
    meta.playerPos          = m_camera.position();
    meta.playerYawDeg       = m_camera.yawDeg();
    meta.playerPitchDeg     = m_camera.pitchDeg();
    meta.hasPlayerTransform = true;
    meta.lastPlayedTs       = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return meta;
}

void Application::refreshSavedWorldsList() {
    m_savedWorlds = WorldPersistence::scanSavesDirectory(m_savesRootDir, m_codecRegistry);
}

void Application::refreshMinecraftSavesList() {
    m_mcSaves = MinecraftAnvilCodec::scanMinecraftSaves(m_mcSavesRootDir);
}

bool Application::importAndOpenMinecraftSave(const std::filesystem::path& mcSaveDir) {
    const std::string rawFolder  = pathToUtf8(mcSaveDir.filename());
    const std::string dstFolder  = sanitizeWorldFolderName(rawFolder + "_mc_import");
    const std::filesystem::path dstDir = m_savesRootDir / pathFromUtf8(dstFolder);

    // Pause current world streaming & flush outgoing save before heavy bulk import
    if (m_persistence.isOpen()) {
        if (!m_world.isDemoMode() && m_persistence.activeFormatId() == "voxel_native") {
            m_world.flushDirtyChunksToDisk();
            const WorldMetadata outgoingMeta = buildCurrentWorldMetadata();
            m_world.waitForWorkersIdle();
            m_persistence.closeWorld(&outgoingMeta);
        } else {
            m_world.waitForWorkersIdle();
            m_persistence.closeWorld(nullptr);
        }
    } else {
        m_world.waitForWorkersIdle();
    }

    WorldMetadata     importedMeta{};
    ImportExportStats stats{};
    if (!MinecraftAnvilCodec::importSaveToNative(mcSaveDir, dstDir, m_blockRegistry, importedMeta, stats)) {
        log::error("Failed to import Minecraft save from %s", pathToUtf8(mcSaveDir).c_str());
        return false;
    }

    m_hasMcImportReport     = true;
    m_lastMcImportWorldName = importedMeta.worldName;
    m_lastMcImportStats     = stats;

    return openOrCreateWorld(dstDir, importedMeta.worldName, false, nullptr);
}

bool Application::openMinecraftSaveReadOnly(const std::filesystem::path& mcSaveDir) {
    return openOrCreateWorld(mcSaveDir, pathToUtf8(mcSaveDir.filename()), false, nullptr);
}

void Application::refreshSurvivalcraftSavesList() {
    m_scSaves = SurvivalcraftCodec::scanSurvivalcraftSaves(m_scSavesRootDir);
}

bool Application::importAndOpenSurvivalcraftSave(const std::filesystem::path& scPath) {
    const std::string rawStem   = pathToUtf8(scPath.stem());
    const std::string dstFolder = sanitizeWorldFolderName(rawStem + "_sc_import");
    const std::filesystem::path dstDir = m_savesRootDir / pathFromUtf8(dstFolder);

    if (m_persistence.isOpen()) {
        if (!m_world.isDemoMode() && m_persistence.activeFormatId() == "voxel_native") {
            m_world.flushDirtyChunksToDisk();
            const WorldMetadata outgoingMeta = buildCurrentWorldMetadata();
            m_world.waitForWorkersIdle();
            m_persistence.closeWorld(&outgoingMeta);
        } else {
            m_world.waitForWorkersIdle();
            m_persistence.closeWorld(nullptr);
        }
    } else {
        m_world.waitForWorkersIdle();
    }

    WorldMetadata     importedMeta{};
    ImportExportStats stats{};
    if (!SurvivalcraftCodec::importSaveToNative(scPath, dstDir, m_blockRegistry, importedMeta, stats)) {
        log::error("Failed to import Survivalcraft save from %s", pathToUtf8(scPath).c_str());
        return false;
    }

    m_hasScImportReport     = true;
    m_lastScImportWorldName = importedMeta.worldName;
    m_lastScImportStats     = stats;

    return openOrCreateWorld(dstDir, importedMeta.worldName, false, nullptr);
}

bool Application::openSurvivalcraftSaveReadOnly(const std::filesystem::path& scPath) {
    return openOrCreateWorld(scPath, pathToUtf8(scPath.stem()), false, nullptr);
}

bool Application::exportCurrentWorldToSc(const std::filesystem::path& dstScPath,
                                         const ScExportOptions&       options,
                                         bool                         patchMode) {
    if (m_world.isDemoMode()) {
        log::warn("Export to Survivalcraft is not supported in M1 Demo mode");
        return false;
    }

    if (!m_config.disablePersistence && m_persistence.isOpen() &&
        m_persistence.activeFormatId() == "voxel_native") {
        saveCurrentWorld(true);
    }

    const auto loadedSnap = m_world.snapshotLoadedChunks();
    std::unordered_map<ChunkCoord, std::shared_ptr<const ChunkVoxelData>, ChunkCoordHash> loadedMap;
    loadedMap.reserve(loadedSnap.size());
    for (const auto& [coord, ptr] : loadedSnap) {
        loadedMap.emplace(coord, ptr);
    }

    auto readChunk = [&](const ChunkCoord& coord, ChunkVoxelData& outChunk) -> bool {
        auto it = loadedMap.find(coord);
        if (it != loadedMap.end() && it->second) {
            outChunk = *it->second;
            return true;
        }
        return m_persistence.tryLoadChunk(coord, outChunk);
    };

    ImportExportStats stats{};
    bool ok = false;

    if (patchMode) {
        if (m_activeWorldMeta.sourceArchiveDir.empty() ||
            !SurvivalcraftCodec{}.probePath(m_activeWorldMeta.sourceArchiveDir)) {
            log::error("SC Patch Export requires an imported Survivalcraft world with valid sourceArchiveDir");
            return false;
        }
        std::vector<ChunkCoord> editedList(m_world.editedChunks().begin(), m_world.editedChunks().end());
        ok = SurvivalcraftCodec::exportPatchSave(
            m_activeWorldMeta.sourceArchiveDir,
            dstScPath,
            editedList,
            readChunk,
            options,
            stats);
    } else {
        std::unordered_set<ChunkCoord, ChunkCoordHash> coordSet;
        coordSet.reserve(loadedSnap.size() + 256);
        for (const auto& [coord, ptr] : loadedSnap) {
            coordSet.insert(coord);
        }
        if (m_persistence.isOpen()) {
            for (const auto& c : m_persistence.listStoredChunks()) {
                coordSet.insert(c);
            }
        }
        std::vector<ChunkCoord> allCoords(coordSet.begin(), coordSet.end());
        const WorldMetadata curMeta = buildCurrentWorldMetadata();
        ok = SurvivalcraftCodec::exportStandaloneSave(
            allCoords,
            readChunk,
            curMeta,
            options,
            dstScPath,
            stats);
    }

    if (ok) {
        m_hasScExportReport    = true;
        m_lastScExportWasPatch = patchMode;
        m_lastScExportPathUtf8 = pathToUtf8(dstScPath);
        m_lastScExportStats    = stats;
        refreshSurvivalcraftSavesList();
    }
    return ok;
}

bool Application::exportCurrentWorldToMc(const std::filesystem::path& dstMcSaveDir,
                                         const std::string&           exportLevelName,
                                         bool                         patchMode) {
    if (m_world.isDemoMode()) {
        log::warn("Export to MC is not supported in M1 Demo mode");
        return false;
    }

    // Flush any unsaved dirty chunks to disk first so .vxr and edited_chunks.txt are up to date
    if (!m_config.disablePersistence && m_persistence.isOpen() &&
        m_persistence.activeFormatId() == "voxel_native") {
        saveCurrentWorld(true);
    }

    // Snapshot currently loaded chunks in RAM so fresh edits & unmodified procedural terrain are included
    const auto loadedSnap = m_world.snapshotLoadedChunks();
    std::unordered_map<ChunkCoord, std::shared_ptr<const ChunkVoxelData>, ChunkCoordHash> loadedMap;
    loadedMap.reserve(loadedSnap.size());
    for (const auto& [coord, ptr] : loadedSnap) {
        loadedMap.emplace(coord, ptr);
    }

    auto readChunk = [&](const ChunkCoord& coord, ChunkVoxelData& outChunk) -> bool {
        auto it = loadedMap.find(coord);
        if (it != loadedMap.end() && it->second) {
            outChunk = *it->second;
            return true;
        }
        return m_persistence.tryLoadChunk(coord, outChunk);
    };

    ImportExportStats stats{};
    bool ok = false;

    if (patchMode) {
        if (m_activeWorldMeta.sourceArchiveDir.empty()) {
            log::error("Patch Export requires an imported MC world with sourceArchiveDir");
            return false;
        }
        std::vector<ChunkCoord> editedList(m_world.editedChunks().begin(), m_world.editedChunks().end());
        ok = MinecraftAnvilCodec::exportPatchSave(
            m_activeWorldMeta.sourceArchiveDir,
            dstMcSaveDir,
            editedList,
            readChunk,
            m_blockRegistry,
            exportLevelName,
            stats);
    } else {
        // Standalone export: union of all currently loaded chunks + all stored .vxr chunks on disk
        std::unordered_set<ChunkCoord, ChunkCoordHash> coordSet;
        coordSet.reserve(loadedSnap.size() + 256);
        for (const auto& [coord, ptr] : loadedSnap) {
            coordSet.insert(coord);
        }
        if (m_persistence.isOpen()) {
            for (const auto& c : m_persistence.listStoredChunks()) {
                coordSet.insert(c);
            }
        }
        std::vector<ChunkCoord> allCoords(coordSet.begin(), coordSet.end());
        const WorldMetadata curMeta = buildCurrentWorldMetadata();
        ok = MinecraftAnvilCodec::exportStandaloneSave(
            allCoords,
            readChunk,
            m_blockRegistry,
            curMeta,
            exportLevelName,
            dstMcSaveDir,
            stats);
    }

    if (ok) {
        m_hasMcExportReport    = true;
        m_lastMcExportWasPatch = patchMode;
        m_lastMcExportPathUtf8 = pathToUtf8(dstMcSaveDir);
        m_lastMcExportStats    = stats;
        refreshMinecraftSavesList();
    }
    return ok;
}

void Application::saveCurrentWorld(bool syncFlush) {
    if (m_config.disablePersistence || !m_persistence.isOpen() || m_world.isDemoMode() ||
        m_persistence.activeFormatId() != "voxel_native") {
        return;
    }

    const uint32_t dirtyQueued = m_world.flushDirtyChunksToDisk();
    m_activeWorldMeta = buildCurrentWorldMetadata();
    m_persistence.saveMetadataNow(m_activeWorldMeta);
    WorldPersistence::saveEditedChunkList(m_persistence.worldDir(), m_world.editedChunks());
    if (syncFlush) {
        m_persistence.flushAllSync();
    }
    m_autoSaveAccumSec = 0.0f;

    if (dirtyQueued > 0 || syncFlush) {
        log::info("Saved world '%s' (queuedDirty=%u, sync=%s)",
                  m_activeWorldMeta.worldName.c_str(),
                  dirtyQueued,
                  syncFlush ? "YES" : "NO");
    }
}

bool Application::openOrCreateWorld(const std::filesystem::path& worldDir,
                                    const std::string&           displayName,
                                    bool                         createIfMissing,
                                    const TerrainParams*         newWorldParams) {
    // 1. Flush & safely close currently open world before switching
    if (m_persistence.isOpen()) {
        if (!m_world.isDemoMode()) {
            m_world.flushDirtyChunksToDisk();
            const WorldMetadata outgoingMeta = buildCurrentWorldMetadata();
            m_world.waitForWorkersIdle();
            m_persistence.closeWorld(&outgoingMeta);
        } else {
            m_world.waitForWorkersIdle();
            m_persistence.closeWorld(nullptr);
        }
    } else {
        m_world.waitForWorkersIdle();
    }

    // 2. Prepare default metadata (will be overwritten if world.meta already exists)
    WorldMetadata meta{};
    meta.worldName               = displayName.empty() ? pathToUtf8(worldDir.filename()) : displayName;
    meta.sourceFormat            = "voxel_native";
    meta.terrainParams           = newWorldParams ? *newWorldParams : TerrainParams{};
    meta.allowProceduralFallback = true;
    meta.hasPlayerTransform      = false;

    std::unique_ptr<IVoxelWorldCodec> codec = m_codecRegistry.createForPath(worldDir);
    if (!codec) {
        codec = m_codecRegistry.createByFormatId("voxel_native");
    }

    if (!m_persistence.openWorld(worldDir, m_blockRegistry, meta, createIfMissing, std::move(codec))) {
        log::error("Failed to open world at %s", pathToUtf8(worldDir).c_str());
        return false;
    }

    m_activeWorldMeta = meta;
    m_terrainParams   = meta.terrainParams;
    m_editorSession.reset();
    m_editHistory.clear();
    m_world.setAllowProceduralFallback(meta.allowProceduralFallback);
    m_world.resetTerrain(m_terrainParams);
    if (m_persistence.activeFormatId() == "voxel_native") {
        m_world.setEditedChunks(WorldPersistence::loadEditedChunkList(worldDir));
    } else {
        m_world.clearEditedChunks();
    }
    m_renderSettings.enableFog = true;
    syncFogToRenderDistance();

    if (meta.hasPlayerTransform) {
        m_camera.setPosition(meta.playerPos);
        m_camera.setYawPitch(meta.playerYawDeg, meta.playerPitchDeg);
        syncPlayerFromCamera(false);
    } else {
        resetCameraToWorldSpawn();
        m_activeWorldMeta.spawnPos = m_camera.position();
        m_activeWorldMeta          = buildCurrentWorldMetadata();
        m_persistence.saveMetadataNow(m_activeWorldMeta);
    }

    m_autoSaveAccumSec = 0.0f;
    refreshSavedWorldsList();
    return true;
}

void Application::regenerateCurrentWorld() {
    m_world.waitForWorkersIdle();

    if (!m_config.disablePersistence && m_persistence.isOpen()) {
        const std::filesystem::path dir   = m_persistence.worldDir();
        const std::string           wname = m_activeWorldMeta.worldName;
        m_persistence.closeWorld(nullptr);

        // Clear old region delta files so regenerated terrain isn't mixed with old seed chunks
        std::error_code ec;
        std::filesystem::remove_all(dir / "regions", ec);
        std::filesystem::remove(dir / "world.meta", ec);
        std::filesystem::remove(dir / "edited_chunks.txt", ec);
        m_world.clearEditedChunks();

        TerrainParams nextParams = m_terrainParams;
        openOrCreateWorld(dir, wname, true, &nextParams);
        return;
    }

    m_editorSession.reset();
    m_editHistory.clear();
    m_world.resetTerrain(m_terrainParams);
    m_renderSettings.enableFog = true;
    syncFogToRenderDistance();
}

void Application::processPendingBlockActions() {
    const bool doBreak = m_pendingBreakBlock;
    const bool doPlace = m_pendingPlaceBlock;
    const bool doPick  = m_pendingPickBlock;
    m_pendingBreakBlock = false;
    m_pendingPlaceBlock = false;
    m_pendingPickBlock  = false;

    if (m_mode != EngineMode::Play || !m_interaction.currentHit.hit) {
        return;
    }

    if (doBreak) {
        BlockId oldId = Block::Air;
        if (m_world.setBlock(m_interaction.currentHit.blockPos, Block::Air, &oldId)) {
            m_editHistory.pushSingleEdit("Break Block", m_interaction.currentHit.blockPos, oldId, Block::Air);
        }
    } else if (doPlace) {
        const RaycastHit& hit = m_interaction.currentHit;
        GLFWwindow*       win = m_window.handle();
        const bool shiftHeld = win && ((glfwGetKey(win, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS) ||
                                       (glfwGetKey(win, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS));

        // Phase B1: Right-click interactive Trapdoors & Fence Gates (Shift+RMB places a block instead)
        const BlockDef& hitDef = m_blockRegistry.get(hit.blockId);
        if (!shiftHeld && (hitDef.stateKind == BlockStateKind::Trapdoor ||
                           hitDef.stateKind == BlockStateKind::FenceGate)) {
            BlockStateProps nextProps = hitDef.state;
            nextProps.open            = !nextProps.open;
            const BlockId toggledId   = m_blockRegistry.findStateVariant(hitDef.baseStateId, nextProps);
            BlockId       oldId       = Block::Air;
            if (toggledId != hit.blockId && m_world.setBlock(hit.blockPos, toggledId, &oldId)) {
                const char* label = (hitDef.stateKind == BlockStateKind::Trapdoor) ? "Toggle Trapdoor" : "Toggle Fence Gate";
                m_editHistory.pushSingleEdit(label, hit.blockPos, oldId, toggledId);
            }
            return;
        }

        const BlockId heldId = m_interaction.activeBlock(m_itemRegistry);
        if (heldId == Block::Air) return;

        const BlockDef& heldDef = m_blockRegistry.get(heldId);
        const BlockId   baseId  = heldDef.baseStateId;

        glm::ivec3  targetPos = hit.blockPos + hit.faceNormal;
        BlockId     placeId   = heldId;
        const float hitFracY  = hit.hitFrac.y;

        auto horizontalFacingFromVec = [](const glm::vec3& v) noexcept -> HorizontalFacing {
            if (std::abs(v.x) >= std::abs(v.z)) {
                return (v.x >= 0.0f) ? HorizontalFacing::East : HorizontalFacing::West;
            }
            return (v.z >= 0.0f) ? HorizontalFacing::South : HorizontalFacing::North;
        };
        auto horizontalFacingFromNormal = [](const glm::ivec3& n) noexcept -> HorizontalFacing {
            if (n.x > 0) return HorizontalFacing::East;
            if (n.x < 0) return HorizontalFacing::West;
            if (n.z > 0) return HorizontalFacing::South;
            return HorizontalFacing::North;
        };
        auto oppositeHoriz = [](HorizontalFacing f) noexcept -> HorizontalFacing {
            return static_cast<HorizontalFacing>((static_cast<uint8_t>(f) + 2u) & 3u);
        };

        if (heldDef.stateKind == BlockStateKind::Axis) {
            BlockStateProps props{};
            if (hit.faceNormal.x != 0)      props.axis = BlockAxis::X;
            else if (hit.faceNormal.z != 0) props.axis = BlockAxis::Z;
            else                            props.axis = BlockAxis::Y;
            placeId = m_blockRegistry.findStateVariant(baseId, props);
        } else if (heldDef.stateKind == BlockStateKind::Torch) {
            if (hit.faceNormal.y < 0) {
                return; // Cannot stick a torch onto a ceiling underside
            }
            BlockStateProps props{};
            if (hit.faceNormal.y == 0) {
                props.wallMounted = true;
                props.facing      = horizontalFacingFromNormal(hit.faceNormal);
            } else {
                props.wallMounted = false;
            }
            placeId = m_blockRegistry.findStateVariant(baseId, props);
        } else if (heldDef.stateKind == BlockStateKind::Slab) {
            const bool mergeClickedHalf =
                (hitDef.stateKind == BlockStateKind::Slab && hitDef.baseStateId == baseId) &&
                ((hitDef.state.slabType == SlabType::Bottom && hit.faceNormal.y > 0) ||
                 (hitDef.state.slabType == SlabType::Top && hit.faceNormal.y < 0));

            BlockStateProps props{};
            if (mergeClickedHalf) {
                targetPos      = hit.blockPos;
                props.slabType = SlabType::Double;
            } else {
                const SlabType desired =
                    (hit.faceNormal.y < 0 || (hit.faceNormal.y == 0 && hitFracY >= 0.5f))
                        ? SlabType::Top
                        : SlabType::Bottom;
                const BlockDef& existingDef = m_blockRegistry.get(m_world.getBlock(targetPos));
                const bool mergeNeighborHalf =
                    (existingDef.stateKind == BlockStateKind::Slab && existingDef.baseStateId == baseId) &&
                    ((existingDef.state.slabType == SlabType::Bottom && desired == SlabType::Top) ||
                     (existingDef.state.slabType == SlabType::Top && desired == SlabType::Bottom));
                props.slabType = mergeNeighborHalf ? SlabType::Double : desired;
            }
            placeId = m_blockRegistry.findStateVariant(baseId, props);
        } else if (heldDef.stateKind == BlockStateKind::Stairs) {
            BlockStateProps props{};
            props.facing = horizontalFacingFromVec(m_camera.forward());
            props.half   = (hit.faceNormal.y < 0 || (hit.faceNormal.y == 0 && hitFracY >= 0.5f))
                               ? BlockHalf::Top
                               : BlockHalf::Bottom;
            placeId = m_blockRegistry.findStateVariant(baseId, props);
        } else if (heldDef.stateKind == BlockStateKind::FenceGate) {
            BlockStateProps props{};
            props.facing = horizontalFacingFromVec(m_camera.forward());
            props.open   = false;
            placeId      = m_blockRegistry.findStateVariant(baseId, props);
        } else if (heldDef.stateKind == BlockStateKind::Trapdoor) {
            BlockStateProps props{};
            props.open = false;
            if (hit.faceNormal.y == 0) {
                props.facing = horizontalFacingFromNormal(hit.faceNormal);
                props.half   = (hitFracY >= 0.5f) ? BlockHalf::Top : BlockHalf::Bottom;
            } else {
                props.facing = oppositeHoriz(horizontalFacingFromVec(m_camera.forward()));
                props.half   = (hit.faceNormal.y < 0) ? BlockHalf::Top : BlockHalf::Bottom;
            }
            placeId = m_blockRegistry.findStateVariant(baseId, props);
        } else if (heldDef.stateKind == BlockStateKind::Lantern) {
            BlockStateProps props{};
            if (hit.faceNormal.y < 0) {
                props.hanging = true;
            } else if (hit.faceNormal.y > 0) {
                props.hanging = false;
            } else {
                const bool hasFloor   = (m_world.getBlock(targetPos + glm::ivec3(0, -1, 0)) != Block::Air);
                const bool hasCeiling = (m_world.getBlock(targetPos + glm::ivec3(0, 1, 0)) != Block::Air);
                props.hanging         = (!hasFloor && hasCeiling);
            }
            placeId = m_blockRegistry.findStateVariant(baseId, props);
        } else if (heldDef.stateKind == BlockStateKind::Ladder) {
            if (hit.faceNormal.y != 0) {
                return; // Ladders mount only on vertical wall faces
            }
            BlockStateProps props{};
            props.facing = horizontalFacingFromNormal(hit.faceNormal);
            placeId      = m_blockRegistry.findStateVariant(baseId, props);
        }

        // Prevent placing a collidable block overlapping the player's 0.6 x 1.8 AABB (exact sub-voxel test)
        const BlockDef& placeDef = m_blockRegistry.get(placeId);
        const bool overlapsPlayer = m_player.intersectsBlockDef(
            targetPos, placeDef, m_blockRegistry,
            [this](const glm::ivec3& p) { return m_world.getBlock(p); });
        if (!overlapsPlayer) {
            BlockId oldId = Block::Air;
            if (m_world.setBlock(targetPos, placeId, &oldId)) {
                m_editHistory.pushSingleEdit("Place Block", targetPos, oldId, placeId);
            }
        }
    } else if (doPick) {
        const BlockId hitId = m_interaction.currentHit.blockId;
        const ItemId  pickedItem = m_itemRegistry.itemForBlock(hitId);
        if (pickedItem != Item::None) {
            // Minecraft-style pick: if already on hotbar, jump to that slot; else put in active slot
            int existingSlot = -1;
            for (size_t i = 0; i < InteractionState::HOTBAR_SIZE; ++i) {
                if (m_interaction.hotbar[i] == pickedItem) {
                    existingSlot = static_cast<int>(i);
                    break;
                }
            }
            if (existingSlot >= 0) {
                m_interaction.activeSlot = existingSlot;
            } else {
                m_interaction.hotbar[static_cast<size_t>(m_interaction.activeSlot)] = pickedItem;
            }
        }
    }
}

void Application::updateHeldItemViewmodel(float dt, float elapsedSeconds, HeldItemRenderParams& outParams) {
    outParams = HeldItemRenderParams{};
    if (m_mode != EngineMode::Play || !m_interaction.showHud) {
        return;
    }

    const ItemId activeItem = m_interaction.activeItem();
    const int    activeSlot = m_interaction.activeSlot;

    // Trigger equip raise-in animation when switching hotbar slots or replacing the item in the active slot
    if (activeItem != m_cachedHeldItem || activeSlot != m_cachedHeldSlot) {
        m_heldEquipProgress = 0.0f;
        m_cachedHeldSlot    = activeSlot;
    }

    // Rebuild 3D cube or 1-pixel-thick extruded item mesh lazily on item or resource pack change
    if (activeItem != m_cachedHeldItem || m_resourcePackEpoch != m_cachedHeldPackEpoch) {
        const HeldItemMesh mesh = buildHeldItemMesh(activeItem, m_itemRegistry, m_blockRegistry, m_texturePack);
        m_renderer.setHeldItemMesh(mesh);
        m_heldItemPose        = mesh.poseKind;
        m_cachedHeldItem      = activeItem;
        m_cachedHeldPackEpoch = m_resourcePackEpoch;
    }

    if (m_heldItemPose == HeldItemPoseKind::None || activeItem == Item::None) {
        return;
    }

    const float clampedDt = std::clamp(dt, 0.0f, 0.05f);

    // 1. Equip raise progress (0 -> 1 over ~0.16s, matching Minecraft ItemInHandRenderer equip dip)
    if (m_heldEquipProgress < 1.0f) {
        m_heldEquipProgress = std::min(1.0f, m_heldEquipProgress + clampedDt / 0.16f);
    }
    const float smoothEquip = m_heldEquipProgress * m_heldEquipProgress * (3.0f - 2.0f * m_heldEquipProgress);
    const float equipDipY   = (1.0f - smoothEquip) * -0.48f;

    // 2. Swing arc animation (0 -> 1 over ~0.24s, matching Minecraft ItemInHandRenderer.applyItemArmAttackTransform)
    float swingT = 0.0f;
    if (m_heldSwingTimer > 0.0f) {
        m_heldSwingTimer += clampedDt / 0.24f;
        if (m_heldSwingTimer >= 1.0f) {
            m_heldSwingTimer = 0.0f;
        } else {
            swingT = m_heldSwingTimer;
        }
    }
    const float pi       = glm::pi<float>();
    const float sqrtT    = std::sqrt(swingT);
    const float swingS   = std::sin(pi * swingT);
    const float swingS2  = std::sin(pi * sqrtT);
    const float swingSq  = std::sin(pi * swingT * swingT);
    const glm::vec3 swingPos(
        -0.40f * swingS2,
         0.20f * std::sin(pi * sqrtT * 2.0f),
        -0.20f * swingS);

    // 3. Walk bobbing (synced to horizontal movement on ground) + subtle idle breathing
    const glm::vec3 vel        = m_player.velocity();
    const float     horizSpeed = std::hypot(vel.x, vel.z);
    const bool      walking    = m_player.isOnGround() && !m_player.isFlying() && horizSpeed > 0.25f;
    const float     targetAmp  = walking ? std::clamp(horizSpeed / 6.0f, 0.25f, 1.0f) : 0.0f;
    m_heldBobAmp += (targetAmp - m_heldBobAmp) * std::min(1.0f, clampedDt * 12.0f);
    if (walking) {
        m_heldBobPhase += clampedDt * std::clamp(horizSpeed * 1.55f, 5.5f, 13.0f);
    }

    const float bobX  =  std::cos(m_heldBobPhase) * 0.030f * m_heldBobAmp;
    const float bobY  = -std::abs(std::sin(m_heldBobPhase)) * 0.034f * m_heldBobAmp +
                         std::sin(elapsedSeconds * 2.0f) * 0.004f;

    // 4. Compose exact Minecraft 1.20.1 firstperson_righthand transform:
    //    Base arm offset (ItemInHandRenderer.applyItemArmTransform): (+0.56, -0.52, -0.72), FOV = 70 deg
    //    + applyItemArmAttackTransform swing rotation
    //    + ItemTransform (block.json: rot=[0,45,0], trans=[0,0,0], scale=0.40;
    //                     handheld.json / generated.json: rot=[0,-90,25], trans=[1.13,3.2,1.13]/16, scale=0.68)
    glm::mat4 model(1.0f);
    model = glm::translate(model, glm::vec3(0.56f + bobX, -0.52f + bobY + equipDipY, -0.72f) + swingPos);
    if (swingT > 0.0f) {
        model = glm::rotate(model, glm::radians(45.0f - 20.0f * swingSq), glm::vec3(0.0f, 1.0f, 0.0f));
        model = glm::rotate(model, glm::radians(-20.0f * swingS2),        glm::vec3(0.0f, 0.0f, 1.0f));
        model = glm::rotate(model, glm::radians(-80.0f * swingS2),        glm::vec3(1.0f, 0.0f, 0.0f));
        model = glm::rotate(model, glm::radians(-45.0f),                  glm::vec3(0.0f, 1.0f, 0.0f));
    }

    if (m_heldItemPose == HeldItemPoseKind::CubeBlock) {
        model = glm::rotate(model, glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        model = glm::scale(model, glm::vec3(0.40f));
    } else {
        // Exact Minecraft 1.20.1 item/handheld.json & item/generated.json firstperson_righthand
        model = glm::translate(model, glm::vec3(1.13f / 16.0f, 3.2f / 16.0f, 1.13f / 16.0f));
        model = glm::rotate(model, glm::radians(-90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        model = glm::rotate(model, glm::radians( 25.0f), glm::vec3(0.0f, 0.0f, 1.0f));
        model = glm::scale(model, glm::vec3(0.68f));
    }

    outParams.visible     = true;
    outParams.modelMatrix = model;
    outParams.fovYDeg     = 70.0f;
}

void Application::refreshResourcePacksList() {
    std::vector<std::filesystem::path> extras;
    if (!m_defaultFallbackPackPath.empty()) extras.push_back(m_defaultFallbackPackPath);
    if (!m_activePackPath.empty())          extras.push_back(m_activePackPath);
    m_availablePacks = ResourcePackManager::scanPacks(m_packsRootDir, extras);
    log::info("Scanned resource packs in '%s': %zu pack(s) available",
              pathToUtf8(m_packsRootDir).c_str(), m_availablePacks.size());
}

void Application::refreshBlueprintsList() {
    m_availableBlueprints = BlueprintCodec::scanDirectory(m_blueprintsRootDir);
}

glm::ivec3 Application::suggestedPasteOrigin() const {
    const glm::ivec3 sz = m_editorSession.clipboard().size();
    if (m_interaction.currentHit.hit) {
        const glm::ivec3 anchor = m_interaction.currentHit.blockPos + m_interaction.currentHit.faceNormal;
        return { anchor.x - sz.x / 2, anchor.y, anchor.z - sz.z / 2 };
    }
    const glm::vec3 ahead = m_camera.position() + m_camera.forward() * 14.0f;
    return {
        static_cast<int>(std::floor(ahead.x)) - sz.x / 2,
        static_cast<int>(std::floor(ahead.y)) - sz.y / 2,
        static_cast<int>(std::floor(ahead.z)) - sz.z / 2
    };
}

bool Application::switchResourcePack(const std::filesystem::path& packPath, bool initialStartup) {
    if (!initialStartup) {
        m_editorSession.finishActiveAction(m_editHistory);
        // Stop background chunk meshers before mutating m_blockRegistry
        m_world.waitForWorkersIdle();
        // Wait for all GPU frames in flight and unregister old ImGui IconAtlas descriptor BEFORE destroying old GPU images
        m_renderer.context().waitIdle();
        m_debugUi.releaseIconAtlasTexture();
    }

    const bool packLoaded = ResourcePackManager::loadPack(
        packPath,
        m_defaultFallbackPackPath,
        m_packsRootDir,
        m_blockRegistry,
        m_texturePack,
        m_itemRegistry,
        m_activePackInfo);

    if (!m_renderer.uploadTexturePack(m_texturePack)) {
        log::error("Failed to upload Texture2DArray to GPU for pack '%s'", pathToUtf8(packPath).c_str());
        if (!initialStartup) {
            m_debugUi.refreshIconAtlasTexture(m_renderer);
        }
        return false;
    }

    if (initialStartup) {
        m_interaction.initDefaultHotbar(m_itemRegistry);
    }

    if (!m_renderer.uploadIconAtlas(m_blockRegistry, m_texturePack, m_itemRegistry)) {
        log::warn("IconAtlas upload failed; UI will continue without 3D/2D item icons");
    }

    if (!initialStartup) {
        m_debugUi.refreshIconAtlasTexture(m_renderer);
        m_world.rebuildAllMeshes();
    }

    m_resourcePackLoaded      = packLoaded;
    m_activePackPath          = packLoaded ? packPath : std::filesystem::path{};
    m_config.resourcePackPath = pathToUtf8(m_activePackPath);
    ++m_resourcePackEpoch;

    if (packLoaded) {
        log::info("Active resource pack: '%s' [%s] (%ux%u, filter=%s, tint=%s)",
                  m_activePackInfo.name.empty() ? m_config.resourcePackPath.c_str() : m_activePackInfo.name.c_str(),
                  ResourcePackManager::formatBadge(m_activePackInfo.format),
                  m_activePackInfo.tileSize, m_activePackInfo.tileSize,
                  ResourcePackManager::filterName(m_activePackInfo.filter),
                  ResourcePackManager::tintModeName(m_activePackInfo.tintMode));
    } else {
        log::warn("No valid resource pack loaded (packs dir='%s'); all textures set to missing magenta/black checkerboard",
                  pathToUtf8(m_packsRootDir).c_str());
    }
    return true;
}

bool Application::reloadCurrentResourcePack() {
    if (m_activePackPath.empty()) {
        refreshResourcePacksList();
        for (const ResourcePackInfo& candidate : m_availablePacks) {
            if (switchResourcePack(candidate.path, false) && m_resourcePackLoaded) {
                return true;
            }
        }
        return switchResourcePack({}, false);
    }
    log::info("Reloading active resource pack: %s", pathToUtf8(m_activePackPath).c_str());
    return switchResourcePack(m_activePackPath, false);
}

bool Application::init(const EngineConfig& config) {
    m_config = config;

    if (!m_window.init(m_config.windowWidth, m_config.windowHeight, m_config.windowTitle)) {
        return false;
    }

    m_window.setKeyCallback([this](int key, int action, int mods) {
        if (action == GLFW_PRESS) {
            if ((mods & GLFW_MOD_CONTROL) != 0 && !m_debugUi.wantsTextInput()) {
                if (key == GLFW_KEY_Z) {
                    if ((mods & GLFW_MOD_SHIFT) != 0) {
                        m_pendingRedo = true;
                    } else {
                        m_pendingUndo = true;
                    }
                    return;
                }
                if (key == GLFW_KEY_Y) {
                    m_pendingRedo = true;
                    return;
                }
                if (m_mode == EngineMode::Edit && !m_hudUi.isInventoryOpen()) {
                    if (key == GLFW_KEY_C) {
                        m_pendingCopySelection = true;
                        return;
                    }
                    if (key == GLFW_KEY_X) {
                        m_pendingCutSelection = true;
                        return;
                    }
                    if (key == GLFW_KEY_V) {
                        m_pendingBeginPaste = true;
                        return;
                    }
                }
            }

            if (key == GLFW_KEY_F1) {
                m_debugUi.toggleVisible();
            } else if (key == GLFW_KEY_F2) {
                if (!m_debugUi.wantsTextInput()) {
                    setEngineMode(m_mode == EngineMode::Play ? EngineMode::Edit : EngineMode::Play);
                }
            } else if (key == GLFW_KEY_T && !m_debugUi.wantsTextInput() &&
                       glfwGetKey(m_window.handle(), GLFW_KEY_F3) == GLFW_PRESS) {
                m_pendingReloadPack = true;
            } else if (key == GLFW_KEY_X && !m_debugUi.wantsTextInput() &&
                       glfwGetKey(m_window.handle(), GLFW_KEY_F3) == GLFW_PRESS) {
                m_renderSettings.enableOIT = !m_renderSettings.enableOIT;
                log::info("OIT Translucency toggled: %s [F3+X]",
                          m_renderSettings.enableOIT ? "ON (MC 26.3 16-Bin)" : "OFF (Legacy Single-Pass)");
            } else if (key == GLFW_KEY_E) {
                if (!m_debugUi.wantsTextInput()) {
                    m_editorSession.finishActiveAction(m_editHistory);
                    if (auto targetLock = m_hudUi.toggleInventory(m_camera.isCursorLocked())) {
                        m_camera.setCursorLocked(m_window.handle(), *targetLock);
                    }
                }
            } else if (key == GLFW_KEY_LEFT_BRACKET) {
                if (m_mode == EngineMode::Edit && !m_hudUi.isInventoryOpen() && !m_debugUi.wantsTextInput()) {
                    m_editorSession.adjustActiveToolSize(-1.0f);
                }
            } else if (key == GLFW_KEY_RIGHT_BRACKET) {
                if (m_mode == EngineMode::Edit && !m_hudUi.isInventoryOpen() && !m_debugUi.wantsTextInput()) {
                    m_editorSession.adjustActiveToolSize(1.0f);
                }
            } else if (key == GLFW_KEY_TAB) {
                if (!m_hudUi.isInventoryOpen()) {
                    m_camera.toggleCursorLock(m_window.handle());
                }
            } else if (key == GLFW_KEY_SPACE) {
                if (m_mode == EngineMode::Play && !m_hudUi.isInventoryOpen() &&
                    (m_camera.isCursorLocked() || m_camera.isRmbDragging() || !m_debugUi.wantsKeyboard())) {
                    m_spacePressedThisFrame = true;
                }
            } else if (key == GLFW_KEY_DELETE || key == GLFW_KEY_BACKSPACE) {
                if (m_mode == EngineMode::Edit && !m_hudUi.isInventoryOpen() && !m_debugUi.wantsTextInput()) {
                    if (m_editorSession.activeToolId() == EditorToolId::Spline &&
                        m_editorSession.splineTool().hasNodes()) {
                        m_pendingRemoveSplineNode = true;
                    } else if (!m_editorSession.selection().empty() &&
                               m_editorSession.activeToolId() != EditorToolId::PasteMove) {
                        m_pendingDeleteSelection = true;
                    }
                }
            } else if (key == GLFW_KEY_R) {
                if (m_mode == EngineMode::Edit && !m_hudUi.isInventoryOpen() && !m_debugUi.wantsTextInput()) {
                    const EditorToolId tid = m_editorSession.activeToolId();
                    if (tid == EditorToolId::PasteMove || tid == EditorToolId::Shape) {
                        m_pendingRotatePaste = true;
                    }
                }
            } else if (key == GLFW_KEY_F) {
                if (m_mode == EngineMode::Edit && !m_hudUi.isInventoryOpen() && !m_debugUi.wantsTextInput() &&
                    m_editorSession.activeToolId() == EditorToolId::PasteMove) {
                    m_pendingFlipPasteX = true;
                }
            } else if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) {
                if (m_mode == EngineMode::Edit && !m_hudUi.isInventoryOpen() && !m_debugUi.wantsTextInput()) {
                    const EditorToolId tid = m_editorSession.activeToolId();
                    if (tid == EditorToolId::PasteMove || tid == EditorToolId::Shape || tid == EditorToolId::Spline) {
                        m_pendingConfirmPaste = true;
                    }
                }
            } else if (key == GLFW_KEY_ESCAPE) {
                if (m_hudUi.isInventoryOpen()) {
                    if (auto targetLock = m_hudUi.closeInventory()) {
                        m_camera.setCursorLocked(m_window.handle(), *targetLock);
                    }
                } else if (m_camera.isCursorLocked()) {
                    m_camera.setCursorLocked(m_window.handle(), false);
                } else if (m_mode == EngineMode::Edit && m_editorSession.cancelActivePreview(m_editHistory)) {
                    // Cancelled Paste / Shape / Spline active preview
                } else if (m_mode == EngineMode::Edit && !m_editorSession.selection().empty()) {
                    m_editorSession.clearSelection();
                } else {
                    m_window.requestClose();
                }
            } else if (key >= GLFW_KEY_1 && key <= GLFW_KEY_9) {
                const int slot = key - GLFW_KEY_1;
                if (m_hudUi.isInventoryOpen()) {
                    if (!m_debugUi.wantsTextInput()) {
                        const ItemId hovered = m_hudUi.hoveredInventoryItem();
                        if (hovered != Item::None) {
                            m_interaction.hotbar[static_cast<size_t>(slot)] = hovered;
                        }
                        m_interaction.activeSlot = slot;
                    }
                } else if (m_camera.isCursorLocked() || !m_debugUi.wantsTextInput()) {
                    m_interaction.activeSlot = slot;
                }
            }
        }
    });

    m_window.setMouseButtonCallback([this](int button, int action, int /*mods*/) {
        if (action != GLFW_PRESS) return;
        if (m_mode != EngineMode::Play || m_hudUi.isInventoryOpen() || !m_camera.isCursorLocked()) return;

        if (button == GLFW_MOUSE_BUTTON_LEFT) {
            m_pendingBreakBlock = true;
            m_heldSwingTimer    = 0.001f;
        } else if (button == GLFW_MOUSE_BUTTON_RIGHT) {
            m_pendingPlaceBlock = true;
            m_heldSwingTimer    = 0.001f;
        } else if (button == GLFW_MOUSE_BUTTON_MIDDLE) {
            m_pendingPickBlock = true;
        }
    });

    m_window.setScrollCallback([this](double /*xoffset*/, double yoffset) {
        if (m_hudUi.isInventoryOpen()) {
            return;
        }
        if (!m_camera.isCursorLocked() && m_debugUi.wantsMouse()) {
            return;
        }
        if (m_mode == EngineMode::Edit) {
            GLFWwindow* win = m_window.handle();
            const bool altHeld = (glfwGetKey(win, GLFW_KEY_LEFT_ALT) == GLFW_PRESS) ||
                                 (glfwGetKey(win, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS);
            if (altHeld) {
                m_editorSession.adjustActiveToolSize(yoffset > 0.0 ? 1.0f : -1.0f);
                return;
            }
        }
        const int n = static_cast<int>(InteractionState::HOTBAR_SIZE);
        if (yoffset > 0.0) {
            m_interaction.activeSlot = (m_interaction.activeSlot + n - 1) % n;
        } else if (yoffset < 0.0) {
            m_interaction.activeSlot = (m_interaction.activeSlot + 1) % n;
        }
    });

    if (!m_renderer.init(m_window, m_config.shaderDir, m_config.enableValidation,
                         m_config.vsync, m_config.vramPoolMB)) {
        shutdown();
        return false;
    }

    m_packsRootDir = pathFromUtf8(m_config.packsRootDir);
    m_defaultFallbackPackPath.clear();
    m_activePackPath.clear();

    // Startup pack resolution:
    // 1. Explicit --pack path from CLI if specified
    // 2. Otherwise, preferred default pack (defaultResourcePackId = "amethyst_atelier_32") in packsRootDir
    // 3. Otherwise, first valid loadable pack discovered in packsRootDir (e.g. packs/)
    // 4. If none exists or none can load, fall back to missing magenta/black checkerboard for all textures
    refreshResourcePacksList();
    if (!m_config.defaultResourcePackId.empty()) {
        for (const ResourcePackInfo& candidate : m_availablePacks) {
            if (candidate.id == m_config.defaultResourcePackId) {
                m_defaultFallbackPackPath = candidate.path;
                break;
            }
        }
    }
    bool startupPackUploaded = false;

    if (!m_config.resourcePackPath.empty()) {
        const std::filesystem::path explicitPath = pathFromUtf8(m_config.resourcePackPath);
        if (!switchResourcePack(explicitPath, true)) {
            log::error("Failed to upload initial resource pack GPU resources");
            shutdown();
            return false;
        }
        startupPackUploaded = true;
    } else {
        if (!m_defaultFallbackPackPath.empty()) {
            if (!switchResourcePack(m_defaultFallbackPackPath, true)) {
                log::error("Failed to upload default resource pack GPU resources");
                shutdown();
                return false;
            }
            startupPackUploaded = true;
        }
        if (!m_resourcePackLoaded) {
            for (const ResourcePackInfo& candidate : m_availablePacks) {
                if (candidate.path == m_defaultFallbackPackPath) continue;
                if (!switchResourcePack(candidate.path, true)) {
                    log::error("Failed to upload initial resource pack GPU resources");
                    shutdown();
                    return false;
                }
                startupPackUploaded = true;
                if (m_resourcePackLoaded) {
                    break;
                }
            }
        }
        if (!startupPackUploaded) {
            if (!switchResourcePack({}, true)) {
                log::error("Failed to upload fallback missing-texture GPU resources");
                shutdown();
                return false;
            }
        }
    }
    refreshResourcePacksList();

    registerBuiltinWorldCodecs(m_codecRegistry);
    m_savesRootDir      = pathFromUtf8(m_config.savesRootDir);
    m_mcSavesRootDir    = pathFromUtf8(m_config.mcSavesRootDir);
    m_scSavesRootDir    = pathFromUtf8(m_config.scSavesRootDir);
    m_blueprintsRootDir = pathFromUtf8("blueprints");
    refreshMinecraftSavesList();
    refreshSurvivalcraftSavesList();
    refreshBlueprintsList();

    if (m_config.renderDistance > 0) {
        m_streamingSettings.renderDistance = std::clamp(m_config.renderDistance, 3, 24);
    }

    m_world.init(&m_blockRegistry, m_terrainParams);
    m_world.setStreamingCallbacks(
        [this](const ChunkCoord& coord, const ChunkMeshData& mesh) -> MeshUploadStatus {
            const ChunkUploadResult res = m_renderer.uploadChunkMesh(coord, mesh);
            if (res == ChunkUploadResult::Ok) return MeshUploadStatus::Ok;
            if (res == ChunkUploadResult::StagingFull) return MeshUploadStatus::StagingFull;
            return MeshUploadStatus::PoolFull;
        },
        [this](const ChunkCoord& coord) {
            m_renderer.removeChunkMesh(coord);
        },
        [this]() {
            m_renderer.clearChunkMeshes();
        });

    if (!m_config.disablePersistence) {
        m_world.setPersistenceCallbacks(
            [this](const ChunkCoord& coord, ChunkVoxelData& outChunk) -> bool {
                return m_persistence.tryLoadChunk(coord, outChunk);
            },
            [this](const ChunkCoord& coord, std::shared_ptr<const ChunkVoxelData> voxels) {
                m_persistence.enqueueChunkSave(coord, std::move(voxels));
            });
    }

    m_camera.moveSpeed() = 40.0f;

    if (!m_config.importMcSavePath.empty()) {
        const std::filesystem::path mcPath = pathFromUtf8(m_config.importMcSavePath);
        if (!importAndOpenMinecraftSave(mcPath)) {
            log::error("Startup --import-mc failed for %s", m_config.importMcSavePath.c_str());
            shutdown();
            return false;
        }
    } else if (!m_config.importScSavePath.empty()) {
        const std::filesystem::path scPath = pathFromUtf8(m_config.importScSavePath);
        if (!importAndOpenSurvivalcraftSave(scPath)) {
            log::error("Startup --import-sc failed for %s", m_config.importScSavePath.c_str());
            shutdown();
            return false;
        }
    } else if (!m_config.disablePersistence) {
        const std::string safeFolder = sanitizeWorldFolderName(m_config.worldName);
        const std::filesystem::path worldDir = m_savesRootDir / pathFromUtf8(safeFolder);
        if (!openOrCreateWorld(worldDir, m_config.worldName, true, &m_terrainParams)) {
            log::warn("Falling back to non-persistent world session");
            resetCameraToWorldSpawn();
            syncFogToRenderDistance();
        }
    } else {
        resetCameraToWorldSpawn();
        syncFogToRenderDistance();
        refreshSavedWorldsList();
    }

    if (!m_debugUi.init(m_window.handle(), m_renderer)) {
        shutdown();
        return false;
    }
    m_debugUi.setMcSavesRootInput(m_config.mcSavesRootDir);
    m_debugUi.setScSavesRootInput(m_config.scSavesRootDir);
    m_debugUi.setPacksRootInput(m_config.packsRootDir);

    m_initialized = true;
    log::info("Engine initialization complete (MC 1.20.1 + Survivalcraft 2.4/.scworld + Native .vxr + GPU Indirect)");
    return true;
}

int Application::run() {
    using Clock = std::chrono::steady_clock;
    const auto startTime = Clock::now();
    auto       lastTime  = startTime;

    uint32_t renderedFrames    = 0;
    bool     smokeEditedTested = false;
    bool     smokeLoadedOk     = false;
    bool     smokeExportedOk   = true;

    // Deterministic world-space block coordinate near spawn for round-trip verification
    const ColumnSample spawnCol = m_world.generator().sampleColumn(16, 16);
    glm::ivec3         smokeBreakPos(16, spawnCol.surfaceY, 16);
    glm::ivec3         smokePlacePos(16, spawnCol.surfaceY + 1, 16);
    const bool         hasStartupExternalImport = !m_config.importMcSavePath.empty() || !m_config.importScSavePath.empty();
    const bool         hasSmokeExportTarget     = !m_config.smokeExportMcDir.empty() ||
                                                  !m_config.smokeExportScPath.empty() ||
                                                  !m_config.smokePatchScPath.empty();
    if (hasStartupExternalImport) {
        const glm::vec3 p = m_camera.position();
        const int minY = !m_config.importScSavePath.empty() ? 2 : -60;
        const int maxY = !m_config.importScSavePath.empty() ? 248 : 300;
        smokeBreakPos = glm::ivec3(static_cast<int>(std::floor(p.x)),
                                   std::clamp(static_cast<int>(std::floor(p.y)) - 2, minY, maxY),
                                   static_cast<int>(std::floor(p.z)));
        smokePlacePos = smokeBreakPos + glm::ivec3(0, 1, 0);
    }

    const std::filesystem::path initialPackPath = m_activePackPath;
    bool smokeSwitchedToPack   = false;
    bool smokeSwitchedBackPack = false;
    bool smokeReloadedPack     = false;

    while (!m_window.shouldClose()) {
        m_window.pollEvents();

        // Execute queued runtime resource pack switch/reload safely between frames (before beginFrame & ImGui::NewFrame)
        if (m_pendingSwitchPack) {
            const std::filesystem::path target = std::move(m_pendingSwitchPackPath);
            m_pendingSwitchPack                = false;
            m_pendingReloadPack                = false;
            switchResourcePack(target, false);
            refreshResourcePacksList();
        } else if (m_pendingReloadPack) {
            m_pendingReloadPack = false;
            reloadCurrentResourcePack();
            refreshResourcePacksList();
        }

        const auto  now     = Clock::now();
        const float dt      = std::chrono::duration<float>(now - lastTime).count();
        const float elapsed = std::chrono::duration<float>(now - startTime).count();
        lastTime            = now;

        if (!m_renderer.beginFrame()) {
            break;
        }

        m_debugUi.beginFrame();
        const bool uiCapturesMouse    = m_hudUi.isInventoryOpen() || m_debugUi.wantsMouse();
        const bool uiCapturesKeyboard = m_hudUi.isInventoryOpen() || m_debugUi.wantsKeyboard();

        if (m_mode == EngineMode::Play) {
            m_camera.updateLookOnly(m_window.handle(), uiCapturesMouse);

            PlayerInput pInput{};
            const bool moveAllowed = !m_hudUi.isInventoryOpen() &&
                                     (m_camera.isCursorLocked() || m_camera.isRmbDragging() || !uiCapturesKeyboard);
            if (moveAllowed) {
                GLFWwindow* win = m_window.handle();
                if (glfwGetKey(win, GLFW_KEY_W) == GLFW_PRESS) pInput.forward += 1.0f;
                if (glfwGetKey(win, GLFW_KEY_S) == GLFW_PRESS) pInput.forward -= 1.0f;
                if (glfwGetKey(win, GLFW_KEY_D) == GLFW_PRESS) pInput.strafe  += 1.0f;
                if (glfwGetKey(win, GLFW_KEY_A) == GLFW_PRESS) pInput.strafe  -= 1.0f;
                pInput.jump                 = (glfwGetKey(win, GLFW_KEY_SPACE) == GLFW_PRESS);
                pInput.sneak                = (glfwGetKey(win, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS);
                pInput.sprint               = (glfwGetKey(win, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS);
                pInput.jumpPressedThisFrame = m_spacePressedThisFrame;
            }
            m_spacePressedThisFrame = false;

            if (m_config.smokeTestFrames > 0) {
                m_player.setFlying(true);
            }

            m_player.update(
                dt,
                m_camera.yawDeg(),
                pInput,
                m_blockRegistry,
                [this](const glm::ivec3& p) { return m_world.getBlock(p); },
                [this](const glm::ivec3& p) { return m_world.isPositionChunkLoaded(p); });
            m_camera.setPosition(m_player.eyePosition());
        } else {
            m_spacePressedThisFrame = false;
            m_camera.update(m_window.handle(), dt, uiCapturesMouse, uiCapturesKeyboard);
            m_player.setEyePosition(m_camera.position());
        }

        if (m_config.smokeTestFrames > 0 && !m_config.smokeVerifyLoaded) {
            const glm::vec3 nextEye = m_camera.position() + glm::vec3(0.4f, 0.0f, 0.3f);
            m_camera.setPosition(nextEye);
            m_player.setEyePosition(nextEye);
        }

        // Advance multithreaded streaming & budgeted uploads
        m_world.update(m_camera.position(), m_streamingSettings);

        const VkExtent2D extent = m_renderer.swapchain().extent();
        const float aspect = (extent.height > 0)
            ? (static_cast<float>(extent.width) / static_cast<float>(extent.height))
            : (16.0f / 9.0f);
        const glm::mat4 viewProj = m_camera.viewProjectionMatrix(aspect);

        if (m_mode == EngineMode::Play) {
            // Play mode: 3D DDA voxel raycast from camera center
            m_interaction.currentHit = raycastVoxelDDA(
                m_camera.position(),
                m_camera.forward(),
                m_interaction.reachDistance,
                [this](const glm::ivec3& p) { return m_world.getBlock(p); },
                m_blockRegistry,
                m_interaction.includeFluids);

            // Process queued Left/Right/Middle block edit clicks (0-frame latency remesh)
            processPendingBlockActions();
        } else {
            // Edit mode: Unreal-style cursor-unprojected raycast (or center ray if cursor is locked)
            glm::vec3 rayOrigin = m_camera.position();
            glm::vec3 rayDir    = m_camera.forward();
            GLFWwindow* win     = m_window.handle();

            if (!m_camera.isCursorLocked() && win) {
                int winW = 0, winH = 0;
                glfwGetWindowSize(win, &winW, &winH);
                double mx = 0.0, my = 0.0;
                glfwGetCursorPos(win, &mx, &my);
                if (winW > 0 && winH > 0) {
                    const float ndcX = (2.0f * static_cast<float>(mx) / static_cast<float>(winW)) - 1.0f;
                    const float ndcY = (2.0f * static_cast<float>(my) / static_cast<float>(winH)) - 1.0f;
                    const glm::mat4 invVP = glm::inverse(viewProj);
                    glm::vec4 nearW = invVP * glm::vec4(ndcX, ndcY, 0.0f, 1.0f);
                    glm::vec4 farW  = invVP * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
                    if (std::abs(nearW.w) > 1e-6f && std::abs(farW.w) > 1e-6f) {
                        nearW /= nearW.w;
                        farW  /= farW.w;
                        rayOrigin = glm::vec3(nearW);
                        rayDir    = glm::normalize(glm::vec3(farW - nearW));
                    }
                }
            }

            RaycastHit editHit{};
            const bool suppressHover = m_hudUi.isInventoryOpen() ||
                                       (!m_editorSession.isInteracting() && uiCapturesMouse);
            if (!suppressHover) {
                editHit = raycastVoxelDDA(
                    rayOrigin,
                    rayDir,
                    m_editorSession.activeReachDistance(),
                    [this](const glm::ivec3& p) { return m_world.getBlock(p); },
                    m_blockRegistry,
                    false);
            }
            m_interaction.currentHit = editHit;

            const bool lmbDown = win && !m_hudUi.isInventoryOpen() &&
                                 (glfwGetMouseButton(win, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS);
            const bool rmbDown = win && !m_hudUi.isInventoryOpen() &&
                                 (glfwGetMouseButton(win, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS);
            const bool shiftDown = win &&
                                   ((glfwGetKey(win, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS) ||
                                    (glfwGetKey(win, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS));
            const bool ctrlDown = win &&
                                  ((glfwGetKey(win, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS) ||
                                   (glfwGetKey(win, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS));
            const bool altDown = win &&
                                 ((glfwGetKey(win, GLFW_KEY_LEFT_ALT) == GLFW_PRESS) ||
                                  (glfwGetKey(win, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS));
            const bool allowStartAction = !m_hudUi.isInventoryOpen() && !uiCapturesMouse && !m_camera.isRmbDragging();

            const BlockId activeEditBlock = m_editorSession.resolveEditBlock(
                m_interaction.activeBlock(m_itemRegistry), m_blockRegistry);

            EditorFrameInput editInput{};
            editInput.dt                = dt;
            editInput.hoverHit          = editHit;
            editInput.cameraPos         = m_camera.position();
            editInput.rayOrigin         = rayOrigin;
            editInput.rayDir            = rayDir;
            editInput.lmbDown           = lmbDown;
            editInput.lmbPressed        = lmbDown && !m_editLmbWasDown;
            editInput.lmbReleased       = !lmbDown && m_editLmbWasDown;
            editInput.rmbDown           = rmbDown;
            editInput.shiftDown         = shiftDown;
            editInput.ctrlDown          = ctrlDown;
            editInput.altDown           = altDown;
            editInput.allowStartAction  = allowStartAction;
            editInput.activeHotbarBlock = activeEditBlock;
            m_editLmbWasDown            = lmbDown;

            m_editorSession.update(editInput, m_world, m_blockRegistry, m_editHistory);

            if (auto asyncDone = m_editorSession.pollAsyncRegionOp(m_world, m_editHistory)) {
                if (!asyncDone->message.empty()) {
                    log::info("Async RegionOp: %s", asyncDone->message.c_str());
                }
            }

            if (m_pendingDeleteSelection) {
                m_pendingDeleteSelection = false;
                const RegionOpResult delRes = m_editorSession.executeRegionOp(
                    RegionOpKind::Delete,
                    activeEditBlock,
                    m_world,
                    m_blockRegistry,
                    m_editHistory);
                if (!delRes.message.empty()) {
                    log::info("RegionOp: %s", delRes.message.c_str());
                }
            }
            if (m_pendingCopySelection) {
                m_pendingCopySelection = false;
                m_editorSession.copySelection(m_world, m_blockRegistry, false);
            }
            if (m_pendingCutSelection) {
                m_pendingCutSelection = false;
                m_editorSession.cutSelection(m_world, m_blockRegistry, m_editHistory, false, true);
            }
            if (m_pendingBeginPaste) {
                m_pendingBeginPaste = false;
                m_editorSession.beginPastePreview(suggestedPasteOrigin(), m_editHistory);
            }
            if (m_pendingRemoveSplineNode) {
                m_pendingRemoveSplineNode = false;
                m_editorSession.splineTool().removeSelectedOrLastNode();
            }
            if (m_pendingRotatePaste) {
                m_pendingRotatePaste = false;
                if (m_editorSession.activeToolId() == EditorToolId::Shape) {
                    m_editorSession.shapeTool().rotateYaw(15.0f);
                } else {
                    m_editorSession.rotateClipboardY90(1, &m_blockRegistry);
                }
            }
            if (m_pendingFlipPasteX) {
                m_pendingFlipPasteX = false;
                m_editorSession.flipClipboardAxis(0, &m_blockRegistry);
            }
            if (m_pendingConfirmPaste) {
                m_pendingConfirmPaste = false;
                const uint32_t stamped = m_editorSession.confirmActiveGhost(
                    activeEditBlock, m_world, m_blockRegistry, m_editHistory);
                if (stamped > 0) {
                    log::info("Ghost confirm stamped %u voxel(s)", stamped);
                }
            }
        }

        if (m_pendingUndo) {
            m_pendingUndo = false;
            const uint32_t restored = m_editHistory.undo(m_world);
            if (restored > 0) {
                log::info("Undo applied (%u voxel(s) restored)", restored);
            }
        }
        if (m_pendingRedo) {
            m_pendingRedo = false;
            const uint32_t reapplied = m_editHistory.redo(m_world);
            if (reapplied > 0) {
                log::info("Redo applied (%u voxel(s) re-applied)", reapplied);
            }
        }

        // Periodic auto-save for modified chunks + world.meta
        if (!m_config.disablePersistence && m_persistence.isOpen() &&
            m_saveSettings.autoSaveEnabled && !m_world.isDemoMode()) {
            m_autoSaveAccumSec += dt;
            if (m_autoSaveAccumSec >= m_saveSettings.autoSaveIntervalSec) {
                saveCurrentWorld(false);
            }
        }

        // Automated smoke tests (write edit in run 1; verify reloaded from .vxr in run 2; patch edit when exporting)
        if (m_config.smokeTestFrames > 0) {
            if (!m_config.smokeVerifyLoaded && !smokeEditedTested && renderedFrames >= 25 &&
                (!hasStartupExternalImport || hasSmokeExportTarget)) {
                if (!hasStartupExternalImport) {
                    if (m_world.setBlock(smokeBreakPos, Block::Air) &&
                        m_world.setBlock(smokePlacePos, Block::Glowstone)) {
                        smokeEditedTested = true;
                        log::info("Smoke test verified live CoW block break/place at (%d, %d, %d)",
                                  smokeBreakPos.x, smokeBreakPos.y, smokeBreakPos.z);
                    }
                } else {
                    if (m_world.setBlock(smokePlacePos, Block::Glowstone)) {
                        smokeEditedTested = true;
                        log::info("Smoke test placed Glowstone marker in imported world at (%d, %d, %d)",
                                  smokePlacePos.x, smokePlacePos.y, smokePlacePos.z);
                    }
                }
            } else if (m_config.smokeVerifyLoaded && !smokeLoadedOk && renderedFrames >= 15) {
                const BlockId bBreak = m_world.getBlock(smokeBreakPos);
                const BlockId bPlace = m_world.getBlock(smokePlacePos);
                const auto    pStats = m_persistence.stats();
                if (bBreak == Block::Air && bPlace == Block::Glowstone && pStats.totalChunksLoaded > 0) {
                    smokeLoadedOk = true;
                    log::info("Smoke test verified .vxr disk reload at (%d, %d, %d): break=Air, place=Glowstone (diskLoaded=%llu)",
                              smokeBreakPos.x, smokeBreakPos.y, smokeBreakPos.z,
                              static_cast<unsigned long long>(pStats.totalChunksLoaded));
                }
            }
        }

        // Automated P2 runtime GPU hot-swap & reload validation test (--smoke-switch-pack)
        if (m_config.smokeTestFrames > 0 && !m_config.smokeSwitchPackPath.empty()) {
            if (!smokeSwitchedToPack && renderedFrames >= 8) {
                smokeSwitchedToPack     = true;
                m_pendingSwitchPack     = true;
                m_pendingSwitchPackPath = pathFromUtf8(m_config.smokeSwitchPackPath);
                log::info("Smoke test queueing runtime switch to pack: %s", m_config.smokeSwitchPackPath.c_str());
            } else if (!smokeSwitchedBackPack && renderedFrames >= 16) {
                smokeSwitchedBackPack   = true;
                m_pendingSwitchPack     = true;
                m_pendingSwitchPackPath = initialPackPath;
                log::info("Smoke test queueing runtime switch back to pack: %s", pathToUtf8(initialPackPath).c_str());
            } else if (!smokeReloadedPack && renderedFrames >= 22) {
                smokeReloadedPack   = true;
                m_pendingReloadPack = true;
                log::info("Smoke test queueing live resource pack reload");
            }
        }

        const bool hasSrcArchive = !m_activeWorldMeta.sourceArchiveDir.empty();
        const bool canPatchMc    = hasSrcArchive && MinecraftAnvilCodec{}.probePath(m_activeWorldMeta.sourceArchiveDir);
        const bool canPatchSc    = hasSrcArchive && SurvivalcraftCodec{}.probePath(m_activeWorldMeta.sourceArchiveDir);

        DebugUiContext uiCtx{};
        uiCtx.deltaSeconds           = dt;
        uiCtx.resourcePackPath       = m_config.resourcePackPath;
        uiCtx.resourcePackLoaded     = m_resourcePackLoaded;
        uiCtx.activeResourcePack     = &m_activePackInfo;
        uiCtx.availableResourcePacks = &m_availablePacks;
        uiCtx.packsRootUtf8          = pathToUtf8(m_packsRootDir);
        uiCtx.lastPackExportStatus   = m_lastPackExportStatus;
        uiCtx.lastPackExportOk       = m_lastPackExportOk;
        uiCtx.textureLayerNames      = &m_texturePack.layerNames;
        uiCtx.blockRegistry         = &m_blockRegistry;
        uiCtx.itemRegistry          = &m_itemRegistry;
        uiCtx.world                 = &m_world;
        uiCtx.persistence           = &m_persistence;
        uiCtx.codecRegistry         = &m_codecRegistry;
        uiCtx.savedWorlds           = &m_savedWorlds;
        uiCtx.mcSaves               = &m_mcSaves;
        uiCtx.mcSavesRootUtf8       = pathToUtf8(m_mcSavesRootDir);
        uiCtx.hasMcImportReport     = m_hasMcImportReport;
        uiCtx.lastMcImportWorldName = m_lastMcImportWorldName;
        uiCtx.lastMcImportStats     = &m_lastMcImportStats;
        uiCtx.hasMcExportReport     = m_hasMcExportReport;
        uiCtx.lastMcExportWasPatch  = m_lastMcExportWasPatch;
        uiCtx.lastMcExportPathUtf8  = m_lastMcExportPathUtf8;
        uiCtx.lastMcExportStats     = &m_lastMcExportStats;
        uiCtx.canPatchMcExport      = canPatchMc;

        uiCtx.scSaves               = &m_scSaves;
        uiCtx.scSavesRootUtf8       = pathToUtf8(m_scSavesRootDir);
        uiCtx.hasScImportReport     = m_hasScImportReport;
        uiCtx.lastScImportWorldName = m_lastScImportWorldName;
        uiCtx.lastScImportStats     = &m_lastScImportStats;
        uiCtx.hasScExportReport     = m_hasScExportReport;
        uiCtx.lastScExportWasPatch  = m_lastScExportWasPatch;
        uiCtx.lastScExportPathUtf8  = m_lastScExportPathUtf8;
        uiCtx.lastScExportStats     = &m_lastScExportStats;
        uiCtx.canPatchScExport      = canPatchSc;

        uiCtx.editedChunksCount     = static_cast<uint32_t>(m_world.editedChunks().size());
        uiCtx.engineMode            = m_mode;
        uiCtx.undoCount             = static_cast<uint32_t>(m_editHistory.undoCount());
        uiCtx.redoCount             = static_cast<uint32_t>(m_editHistory.redoCount());
        uiCtx.nextUndoLabel         = m_editHistory.nextUndoLabel();
        uiCtx.nextRedoLabel         = m_editHistory.nextRedoLabel();

        const DebugUiActions actions = m_debugUi.buildWidgets(
            m_renderer, m_camera, m_player, m_sky, m_renderSettings,
            m_terrainParams, m_streamingSettings, m_saveSettings, m_interaction, uiCtx);

        if (actions.undoEdit) {
            const uint32_t restored = m_editHistory.undo(m_world);
            if (restored > 0) {
                log::info("Undo applied (%u voxel(s) restored)", restored);
            }
        }
        if (actions.redoEdit) {
            const uint32_t reapplied = m_editHistory.redo(m_world);
            if (reapplied > 0) {
                log::info("Redo applied (%u voxel(s) re-applied)", reapplied);
            }
        }

        if (actions.openCreativeInventory && !m_hudUi.isInventoryOpen()) {
            if (auto targetLock = m_hudUi.toggleInventory(m_camera.isCursorLocked())) {
                m_camera.setCursorLocked(m_window.handle(), *targetLock);
            }
        }
        if (actions.requestModeChange) {
            setEngineMode(actions.targetMode);
        }
        if (actions.teleportRequested) {
            m_camera.setPosition(actions.teleportPos);
            syncPlayerFromCamera(m_player.isFlying());
        }

        HudUiContext hudCtx{};
        hudCtx.camera             = &m_camera;
        hudCtx.itemRegistry       = &m_itemRegistry;
        hudCtx.blockRegistry      = &m_blockRegistry;
        hudCtx.iconAtlasTextureId = m_debugUi.iconAtlasTextureId();
        hudCtx.cursorLocked       = m_camera.isCursorLocked();
        hudCtx.mode               = m_mode;
        hudCtx.playerFlying       = m_player.isFlying();
        hudCtx.playerOnGround     = m_player.isOnGround();
        hudCtx.playerInWater      = m_player.isInWater();
        hudCtx.playerWaitingChunk = m_player.isWaitingForChunk();
        hudCtx.editToolName        = m_editorSession.activeToolName();
        hudCtx.editSpaceModeName   = (m_editorSession.activeToolId() == EditorToolId::AdvancedBrush)
                                         ? "FX"
                                         : LandscapeEditor::spaceModeName(m_editorSession.sculptEditor().settings().spaceMode);
        hudCtx.editToolHint        = m_editorSession.activeToolShortHint();
        hudCtx.editBrushRadius     = (m_editorSession.activeToolId() == EditorToolId::AdvancedBrush)
                                         ? m_editorSession.advancedBrushTool().settings().radius
                                         : m_editorSession.sculptEditor().settings().radius;
        hudCtx.editIsBrushTool     = (m_editorSession.activeToolId() == EditorToolId::SculptBrush ||
                                      m_editorSession.activeToolId() == EditorToolId::AdvancedBrush);
        hudCtx.editMaskActive      = m_editorSession.mask().isActive();
        hudCtx.editPaletteActive   = m_editorSession.palette().isMultiBlockActive();
        hudCtx.editSelectionVoxels = m_editorSession.selection().voxelCount();

        const HudUiActions hudActions = m_hudUi.buildWidgets(m_interaction, hudCtx);
        if (hudActions.requestCursorLockChange) {
            m_camera.setCursorLocked(m_window.handle(), hudActions.targetCursorLocked);
        }
        if (hudActions.requestModeChange) {
            setEngineMode(hudActions.targetMode);
        }

        if (m_mode == EngineMode::Edit) {
            const BlockId activeEditBlock = m_editorSession.resolveEditBlock(
                m_interaction.activeBlock(m_itemRegistry), m_blockRegistry);

            EditorUiContext editorCtx{};
            editorCtx.itemRegistry         = &m_itemRegistry;
            editorCtx.blockRegistry        = &m_blockRegistry;
            editorCtx.blueprints           = &m_availableBlueprints;
            editorCtx.iconAtlasTextureId   = m_debugUi.iconAtlasTextureId();
            editorCtx.activeHotbarItem     = m_interaction.activeItem();
            editorCtx.activeEditBlockState = activeEditBlock;
            editorCtx.undoCount            = static_cast<uint32_t>(m_editHistory.undoCount());
            editorCtx.redoCount            = static_cast<uint32_t>(m_editHistory.redoCount());
            editorCtx.historyMemoryBytes   = m_editHistory.estimatedMemoryBytes();
            editorCtx.nextUndoLabel        = m_editHistory.nextUndoLabel();
            editorCtx.nextRedoLabel        = m_editHistory.nextRedoLabel();
            editorCtx.lastBlueprintStatus  = m_lastBlueprintStatus;
            editorCtx.lastBlueprintOk      = m_lastBlueprintOk;

            const EditorUiActions editorActions = m_editorUi.buildWidgets(m_editorSession, editorCtx);
            const BlockId resolvedEditBlockNow = m_editorSession.resolveEditBlock(
                m_interaction.activeBlock(m_itemRegistry), m_blockRegistry);
            if (editorActions.switchTool) {
                m_editorSession.setActiveTool(editorActions.targetTool, m_editHistory);
            }
            if (editorActions.clearSelection) {
                m_editorSession.clearSelection();
            }
            if (editorActions.setCornerAtCamera) {
                const glm::ivec3 camVoxel(
                    static_cast<int>(std::floor(m_camera.position().x)),
                    static_cast<int>(std::floor(m_camera.position().y)),
                    static_cast<int>(std::floor(m_camera.position().z)));
                auto& sel = m_editorSession.selection();
                auto& box = m_editorSession.boxSelectTool();
                if (sel.empty()) {
                    sel.setBox(camVoxel, camVoxel);
                } else {
                    const glm::ivec3 p1 = (editorActions.cameraCornerIdx == 0) ? camVoxel : box.pos1();
                    const glm::ivec3 p2 = (editorActions.cameraCornerIdx == 1) ? camVoxel : box.pos2();
                    sel.setBox(p1, p2);
                }
                box.syncCornersFromSelection(sel);
            }
            if (editorActions.executeRegionOp) {
                const RegionOpResult opRes = m_editorSession.executeRegionOp(
                    editorActions.regionOpKind,
                    resolvedEditBlockNow,
                    m_world,
                    m_blockRegistry,
                    m_editHistory);
                if (!opRes.message.empty()) {
                    log::info("RegionOp: %s", opRes.message.c_str());
                }
            }
            if (editorActions.copySelection) {
                m_editorSession.copySelection(m_world, m_blockRegistry, false);
            }
            if (editorActions.cutSelection) {
                m_editorSession.cutSelection(m_world, m_blockRegistry, m_editHistory, false, true);
            }
            if (editorActions.beginPaste) {
                m_editorSession.beginPastePreview(suggestedPasteOrigin(), m_editHistory);
            }
            if (editorActions.confirmPaste) {
                const uint32_t stamped = m_editorSession.confirmPaste(m_world, m_blockRegistry, m_editHistory);
                if (stamped > 0) {
                    log::info("Paste stamped %u voxel(s)", stamped);
                }
            }
            if (editorActions.cancelPaste) {
                m_editorSession.cancelPastePreview(m_editHistory);
            }
            if (editorActions.rotatePasteCW) {
                m_editorSession.rotateClipboardY90(1, &m_blockRegistry);
            }
            if (editorActions.flipPaste) {
                m_editorSession.flipClipboardAxis(editorActions.flipPasteAxis, &m_blockRegistry);
            }
            if (editorActions.cropClipboard) {
                m_editorSession.clipboard().cropToNonAir();
            }
            if ((editorActions.saveBlueprintFromSelection || editorActions.saveBlueprintFromClipboard) &&
                !editorActions.blueprintName.empty()) {
                VoxelBuffer tempBuf;
                const VoxelBuffer* srcBuf = nullptr;
                if (editorActions.saveBlueprintFromSelection) {
                    if (tempBuf.captureFromWorld(m_world, m_editorSession.selection(), m_blockRegistry, true)) {
                        tempBuf.cropToNonAir();
                        srcBuf = &tempBuf;
                    }
                } else {
                    tempBuf = m_editorSession.clipboard();
                    tempBuf.cropToNonAir();
                    srcBuf = &tempBuf;
                }
                if (!srcBuf || srcBuf->empty()) {
                    m_lastBlueprintOk     = false;
                    m_lastBlueprintStatus = "Save failed: no non-air blocks to save";
                } else {
                    const std::string safeStem = sanitizeWorldFolderName(editorActions.blueprintName);
                    std::string       errMsg;
                    if (editorActions.saveBlueprintFormat == BlueprintFormat::SpongeSchem) {
                        const std::filesystem::path dstFile = m_blueprintsRootDir / pathFromUtf8(safeStem + ".schem");
                        m_lastBlueprintOk = SchematicCodec::saveSchem(
                            dstFile, *srcBuf, m_blockRegistry, editorActions.blueprintName, "Player", &errMsg);
                        m_lastBlueprintStatus = m_lastBlueprintOk ? ("Exported: " + safeStem + ".schem") : ("Export failed: " + errMsg);
                    } else if (editorActions.saveBlueprintFormat == BlueprintFormat::Litematic) {
                        const std::filesystem::path dstFile = m_blueprintsRootDir / pathFromUtf8(safeStem + ".litematic");
                        m_lastBlueprintOk = SchematicCodec::saveLitematic(
                            dstFile, *srcBuf, m_blockRegistry, editorActions.blueprintName, "Player", &errMsg);
                        m_lastBlueprintStatus = m_lastBlueprintOk ? ("Exported: " + safeStem + ".litematic") : ("Export failed: " + errMsg);
                    } else {
                        const std::filesystem::path dstFile = m_blueprintsRootDir / pathFromUtf8(safeStem + ".vxstruct");
                        m_lastBlueprintOk = BlueprintCodec::saveFile(
                            dstFile, *srcBuf, m_blockRegistry, editorActions.blueprintName, "Player", &errMsg);
                        m_lastBlueprintStatus = m_lastBlueprintOk ? ("Saved: " + safeStem + ".vxstruct") : ("Save failed: " + errMsg);
                    }
                    if (m_lastBlueprintOk) {
                        refreshBlueprintsList();
                    }
                }
            }
            if (editorActions.refreshBlueprints) {
                refreshBlueprintsList();
            }
            if (editorActions.loadBlueprint && !editorActions.targetBlueprintPath.empty()) {
                BlueprintInfo loadedInfo{};
                std::string   errMsg;
                if (BlueprintCodec::loadAnyFile(editorActions.targetBlueprintPath, m_blockRegistry,
                                                m_editorSession.clipboard(), &loadedInfo, &errMsg)) {
                    m_lastBlueprintOk     = true;
                    m_lastBlueprintStatus = std::string("Loaded [") +
                                            BlueprintCodec::formatBadge(loadedInfo.format) + "]: " + loadedInfo.name;
                    m_editorSession.beginPastePreview(suggestedPasteOrigin(), m_editHistory);
                } else {
                    m_lastBlueprintOk     = false;
                    m_lastBlueprintStatus = "Load failed: " + errMsg;
                }
            }
            if (editorActions.cancelAsyncRegionOp) {
                m_editorSession.cancelAsyncRegionOp();
            }
            if (editorActions.setSymmetryAtCamera) {
                m_editorSession.symmetry().origin = {
                    static_cast<int>(std::floor(m_camera.position().x)),
                    static_cast<int>(std::floor(m_camera.position().y)),
                    static_cast<int>(std::floor(m_camera.position().z))
                };
            }
            if (editorActions.setSymmetryAtSelection && !m_editorSession.selection().empty()) {
                const glm::ivec3 lo = m_editorSession.selection().minPos();
                const glm::ivec3 hi = m_editorSession.selection().maxPos();
                m_editorSession.symmetry().origin = (lo + hi) / 2;
            }
            if (editorActions.confirmShape) {
                const uint32_t stamped = m_editorSession.confirmActiveGhost(
                    resolvedEditBlockNow, m_world, m_blockRegistry, m_editHistory);
                if (stamped > 0) log::info("Shape stamped %u voxel(s)", stamped);
            }
            if (editorActions.clearShape) {
                m_editorSession.shapeTool().clearPlacement();
            }
            if (editorActions.confirmSpline) {
                const uint32_t stamped = m_editorSession.confirmActiveGhost(
                    resolvedEditBlockNow, m_world, m_blockRegistry, m_editHistory);
                if (stamped > 0) log::info("Spline stamped %u voxel(s)", stamped);
            }
            if (editorActions.clearSpline) {
                m_editorSession.splineTool().clearNodes();
            }
            if (editorActions.removeSplineNode) {
                m_editorSession.splineTool().removeSelectedOrLastNode();
            }
            if (editorActions.loadClutterBlueprint && !editorActions.targetClutterBlueprintPath.empty()) {
                VoxelBuffer   clutterBuf;
                BlueprintInfo bpInfo{};
                std::string   errMsg;
                if (BlueprintCodec::loadAnyFile(editorActions.targetClutterBlueprintPath, m_blockRegistry,
                                                clutterBuf, &bpInfo, &errMsg)) {
                    clutterBuf.cropToNonAir();
                    m_editorSession.advancedBrushTool().setClutterBlueprint(std::move(clutterBuf), bpInfo.name);
                    m_lastBlueprintOk     = true;
                    m_lastBlueprintStatus = "Clutter stamp bound: " + bpInfo.name;
                } else {
                    m_lastBlueprintOk     = false;
                    m_lastBlueprintStatus = "Clutter load failed: " + errMsg;
                }
            }
            if (editorActions.undoEdit) {
                const uint32_t restored = m_editHistory.undo(m_world);
                if (restored > 0) {
                    log::info("Undo applied (%u voxel(s) restored)", restored);
                }
            }
            if (editorActions.redoEdit) {
                const uint32_t reapplied = m_editHistory.redo(m_world);
                if (reapplied > 0) {
                    log::info("Redo applied (%u voxel(s) re-applied)", reapplied);
                }
            }
            if (editorActions.openCreativeInventory && !m_hudUi.isInventoryOpen()) {
                m_editorSession.finishActiveAction(m_editHistory);
                if (auto targetLock = m_hudUi.toggleInventory(m_camera.isCursorLocked())) {
                    m_camera.setCursorLocked(m_window.handle(), *targetLock);
                }
            }
        }

        if (m_streamingSettings.renderDistance != m_lastRenderDistance && !m_world.isDemoMode()) {
            syncFogToRenderDistance();
        }

        if (actions.saveWorldNow) {
            saveCurrentWorld(true);
            refreshSavedWorldsList();
        } else if (actions.refreshSavesList) {
            refreshSavedWorldsList();
        } else if (actions.scanMcSaves) {
            m_mcSavesRootDir = pathFromUtf8(actions.mcSavesRootUtf8);
            refreshMinecraftSavesList();
        } else if (actions.importMcSave && !actions.targetMcSaveDir.empty()) {
            importAndOpenMinecraftSave(actions.targetMcSaveDir);
        } else if (actions.openMcSaveDirect && !actions.targetMcSaveDir.empty()) {
            openMinecraftSaveReadOnly(actions.targetMcSaveDir);
        } else if ((actions.exportMcStandalone || actions.exportMcPatch) && !actions.exportMcName.empty()) {
            const std::string safeExportFolder = sanitizeWorldFolderName(actions.exportMcName);
            const std::filesystem::path dstDir = m_mcSavesRootDir / pathFromUtf8(safeExportFolder);
            exportCurrentWorldToMc(dstDir, actions.exportMcName, actions.exportMcPatch);
        } else if (actions.scanScSaves) {
            m_scSavesRootDir = pathFromUtf8(actions.scSavesRootUtf8);
            refreshSurvivalcraftSavesList();
        } else if (actions.importScSave && !actions.targetScSavePath.empty()) {
            importAndOpenSurvivalcraftSave(actions.targetScSavePath);
        } else if (actions.openScSaveDirect && !actions.targetScSavePath.empty()) {
            openSurvivalcraftSaveReadOnly(actions.targetScSavePath);
        } else if ((actions.exportScStandalone || actions.exportScPatch) &&
                   !actions.exportScOptions.exportWorldName.empty()) {
            ScExportOptions scOpts = actions.exportScOptions;
            const std::string safeName = sanitizeWorldFolderName(scOpts.exportWorldName);
            std::filesystem::path dstPath = m_scSavesRootDir / pathFromUtf8(safeName);
            if (scOpts.packAsScWorld) {
                dstPath += ".scworld";
            }
            if (actions.exportScPatch) {
                scOpts.yOffset = 0; // Patch mode always preserves exact SC Y coordinates
            }
            exportCurrentWorldToSc(dstPath, scOpts, actions.exportScPatch);
        } else if (actions.createNewWorld && !actions.newWorldName.empty()) {
            const std::string safeFolder = sanitizeWorldFolderName(actions.newWorldName);
            const std::filesystem::path newDir = m_savesRootDir / pathFromUtf8(safeFolder);
            TerrainParams freshParams = m_terrainParams;
            openOrCreateWorld(newDir, actions.newWorldName, true, &freshParams);
        } else if (actions.openSavedWorld && !actions.openWorldDir.empty()) {
            openOrCreateWorld(actions.openWorldDir, pathToUtf8(actions.openWorldDir.filename()), false, nullptr);
        } else if (actions.regenerateTerrain) {
            regenerateCurrentWorld();
        } else if (actions.rebuildAllMeshes) {
            m_world.rebuildAllMeshes();
        } else if (actions.loadDemoChunk) {
            if (!m_config.disablePersistence && m_persistence.isOpen() && !m_world.isDemoMode()) {
                saveCurrentWorld(true);
            }
            m_editorSession.reset();
            m_editHistory.clear();
            m_world.loadDemoChunk();
            m_renderSettings.enableFog = false;
            resetCameraToWorldSpawn();
        }
        if (actions.resetCameraSpawn) {
            resetCameraToWorldSpawn();
        }
        if (actions.scanResourcePacks) {
            m_packsRootDir        = pathFromUtf8(actions.packsRootUtf8);
            m_config.packsRootDir = actions.packsRootUtf8;
            refreshResourcePacksList();
        }
        if (actions.switchResourcePack && !actions.targetResourcePackPath.empty()) {
            m_pendingSwitchPack     = true;
            m_pendingSwitchPackPath = actions.targetResourcePackPath;
        } else if (actions.reloadResourcePack) {
            m_pendingReloadPack = true;
        }
        if (actions.exportTemplatePack && !actions.exportPackName.empty()) {
            const std::string safeFolder = sanitizeWorldFolderName(actions.exportPackName);
            const std::filesystem::path dstDir = m_packsRootDir / pathFromUtf8(safeFolder);
            TemplatePackExportOptions opts{};
            opts.packId      = safeFolder;
            opts.displayName = actions.exportPackName;
            opts.tileSize    = actions.exportPackTileSize;
            opts.filter      = actions.exportPackFilter;
            const TemplatePackExportResult res = ResourcePackManager::exportTemplatePack(
                dstDir, m_texturePack, m_blockRegistry, m_itemRegistry, opts);
            m_lastPackExportOk = res.success;
            if (res.success) {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "Exported %u blocks + %u items -> %s",
                              res.exportedBlockPngs, res.exportedItemPngs, pathToUtf8(dstDir).c_str());
                m_lastPackExportStatus = msg;
                refreshResourcePacksList();
            } else {
                m_lastPackExportStatus = "Export failed: " + res.errorMessage;
            }
        }

        m_debugLines.clear();
        if (m_mode == EngineMode::Play && m_interaction.currentHit.hit) {
            constexpr float  eps    = 0.003f;
            const glm::ivec3 hp     = m_interaction.currentHit.blockPos;
            const BlockDef&  hitDef = m_blockRegistry.get(m_interaction.currentHit.blockId);

            BlockModelContext        ctx{};
            const BlockModelContext* ctxPtr = nullptr;
            if (BlockModel::needsNeighborContext(hitDef.shape)) {
                BlockModelNeighbors nb{};
                nb.north = m_world.getBlock({ hp.x, hp.y, hp.z - 1 });
                nb.east  = m_world.getBlock({ hp.x + 1, hp.y, hp.z });
                nb.south = m_world.getBlock({ hp.x, hp.y, hp.z + 1 });
                nb.west  = m_world.getBlock({ hp.x - 1, hp.y, hp.z });
                nb.up    = m_world.getBlock({ hp.x, hp.y + 1, hp.z });
                nb.down  = m_world.getBlock({ hp.x, hp.y - 1, hp.z });
                ctx    = BlockModel::computeContext(hitDef, nb, m_blockRegistry);
                ctxPtr = &ctx;
            }

            std::vector<ModelBox> selBoxes;
            BlockModel::buildSelectionBoxes(hitDef, selBoxes, ctxPtr);
            const glm::vec3 vBase(hp);
            if (selBoxes.empty()) {
                m_debugLines.addBox(vBase - glm::vec3(eps), vBase + glm::vec3(1.0f + eps),
                                    { 0.04f, 0.04f, 0.04f, 0.92f });
            } else {
                for (const ModelBox& b : selBoxes) {
                    m_debugLines.addBox(vBase + b.min - glm::vec3(eps),
                                        vBase + b.max + glm::vec3(eps),
                                        { 0.04f, 0.04f, 0.04f, 0.92f });
                }
            }
        } else if (m_mode == EngineMode::Edit && !m_hudUi.isInventoryOpen()) {
            m_editorSession.appendPreviewLines(m_world, m_debugLines);
        }

        HeldItemRenderParams heldItemParams{};
        updateHeldItemViewmodel(dt, elapsed, heldItemParams);

        GhostVoxelRenderParams ghostParams{};
        if (m_mode == EngineMode::Edit && !m_hudUi.isInventoryOpen()) {
            const GhostPreviewInfo gp = m_editorSession.queryGhostPreview();
            if (gp.visible && gp.buffer && !gp.buffer->empty()) {
                if (gp.buffer != m_cachedGhostBuffer ||
                    gp.revision != m_cachedGhostRev ||
                    m_resourcePackEpoch != m_cachedGhostPackEpoch) {
                    const GhostVoxelMesh ghostMesh = gp.buffer->buildGhostMesh(
                        m_blockRegistry, Renderer::MAX_GHOST_VOXEL_VERTICES / 6u);
                    m_renderer.setGhostVoxelMesh(ghostMesh);
                    m_cachedGhostBuffer    = gp.buffer;
                    m_cachedGhostRev       = gp.revision;
                    m_cachedGhostPackEpoch = m_resourcePackEpoch;
                }
                ghostParams.visible    = true;
                ghostParams.origin     = gp.origin;
                ghostParams.stackCount = gp.stackCount;
                ghostParams.stackStep  = gp.stackStep;
                ghostParams.opacity    = gp.opacity;
                ghostParams.tintColor  = gp.tintColor;
            }
        }

        const bool ok = m_renderer.renderFrame(
            elapsed, viewProj, m_camera.position(), m_sky, m_renderSettings,
            m_debugLines.vertices(), m_debugLines.overlayVertices(),
            heldItemParams, ghostParams,
            [this](VkCommandBuffer cmd) {
                m_debugUi.endFrameAndRender(cmd);
            });
        if (!ok) {
            log::error("Render frame failed; exiting main loop");
            return 1;
        }

        renderedFrames++;
        if (m_config.smokeTestFrames > 0 && renderedFrames >= m_config.smokeTestFrames) {
            // M9 automated MC 1.20.1 export + round-trip verification when --smoke-export-mc is specified
            if (!m_config.smokeExportMcDir.empty()) {
                const std::filesystem::path exportDir = pathFromUtf8(m_config.smokeExportMcDir);
                const bool usePatch = !m_activeWorldMeta.sourceArchiveDir.empty();
                const std::string levelName = usePatch ? "VoxelEngine_Patched_MC" : "VoxelEngine_Standalone_MC";
                smokeExportedOk = exportCurrentWorldToMc(exportDir, levelName, usePatch);

                if (smokeExportedOk) {
                    MinecraftAnvilCodec verifyCodec;
                    WorldMetadata       verifyMeta{};
                    int32_t             verifyDV = 0;
                    const bool metaOk = MinecraftAnvilCodec::readLevelDatMetadata(exportDir, verifyMeta, &verifyDV);
                    const bool openOk = verifyCodec.open(exportDir, m_blockRegistry, verifyMeta, false);
                    ChunkVoxelData verifyChunk{};
                    const ChunkCoord placeCoord = worldToChunkCoord(smokePlacePos);
                    const glm::ivec3 placeLocal = worldToLocalCoord(smokePlacePos);
                    const bool readOk = openOk && verifyCodec.readChunk32(placeCoord, verifyChunk);
                    const BlockId readBack = readOk ? verifyChunk.get(placeLocal.x, placeLocal.y, placeLocal.z) : Block::Air;
                    verifyCodec.close();

                    smokeExportedOk = metaOk && openOk && readOk &&
                                      (verifyDV == MinecraftAnvilCodec::MC_1_20_1_DATA_VERSION) &&
                                      (readBack == Block::Glowstone);
                    log::info("M9 export round-trip verify (%s): DV=%d, LevelName='%s', markerAt(%d,%d,%d)=%s => %s",
                              usePatch ? "PATCH" : "STANDALONE",
                              verifyDV,
                              verifyMeta.worldName.c_str(),
                              smokePlacePos.x, smokePlacePos.y, smokePlacePos.z,
                              m_blockRegistry.get(readBack).namespacedId.c_str(),
                              smokeExportedOk ? "PASS" : "FAIL");
                }
            }

            // Automated Survivalcraft 2.4 export + round-trip verification (--export-sc / --patch-sc)
            if (!m_config.smokeExportScPath.empty() || !m_config.smokePatchScPath.empty()) {
                const bool usePatch = !m_config.smokePatchScPath.empty();
                const std::string& rawTarget = usePatch ? m_config.smokePatchScPath : m_config.smokeExportScPath;
                std::filesystem::path scTargetPath = pathFromUtf8(rawTarget);
                if (!scTargetPath.has_parent_path()) {
                    scTargetPath = m_scSavesRootDir / scTargetPath;
                }
                const bool targetIsZip = m_config.exportScAsZip ||
                                         (scTargetPath.extension() == ".scworld") ||
                                         (scTargetPath.extension() == ".SCWORLD");
                if (targetIsZip && scTargetPath.extension() != ".scworld") {
                    scTargetPath += ".scworld";
                }

                ScExportOptions scOpts{};
                scOpts.exportWorldName = pathToUtf8(scTargetPath.stem());
                scOpts.gameMode        = "Creative";
                scOpts.yOffset         = 0;
                scOpts.packAsScWorld   = targetIsZip;

                const bool scOk = exportCurrentWorldToSc(scTargetPath, scOpts, usePatch);
                bool scVerified = scOk;
                if (scOk) {
                    SurvivalcraftCodec verifyCodec;
                    WorldMetadata      verifyMeta{};
                    const bool openOk = verifyCodec.open(scTargetPath, m_blockRegistry, verifyMeta, false);
                    ChunkVoxelData verifyChunk{};
                    const ChunkCoord placeCoord = worldToChunkCoord(smokePlacePos);
                    const glm::ivec3 placeLocal = worldToLocalCoord(smokePlacePos);
                    const bool readOk = openOk && verifyCodec.readChunk32(placeCoord, verifyChunk);
                    const BlockId readBack = readOk ? verifyChunk.get(placeLocal.x, placeLocal.y, placeLocal.z) : Block::Air;
                    verifyCodec.close();

                    scVerified = openOk && readOk && (readBack == Block::Glowstone);
                    log::info("SC export round-trip verify (%s, zip=%s): WorldName='%s', markerAt(%d,%d,%d)=%s => %s",
                              usePatch ? "PATCH" : "STANDALONE",
                              targetIsZip ? "YES" : "NO",
                              verifyMeta.worldName.c_str(),
                              smokePlacePos.x, smokePlacePos.y, smokePlacePos.z,
                              m_blockRegistry.get(readBack).namespacedId.c_str(),
                              scVerified ? "PASS" : "FAIL");
                }
                smokeExportedOk = smokeExportedOk && scVerified;
            }

            const auto& ws = m_world.stats();
            const auto& rs = m_renderer.stats();
            const auto  ps = m_persistence.stats();
            log::info("Smoke test reached %u frames (gpuChunks=%u, visible=%u, culled=%u, drawCalls=%u, pool=%.1f/%.0fMB, evicted=%u, pendingUp=%u, dirty=%u, diskLoaded=%llu, diskSaved=%llu); shutting down cleanly",
                      renderedFrames, rs.gpuChunks, rs.visibleChunks, rs.culledChunks,
                      rs.drawCalls,
                      static_cast<double>(rs.poolUsedBytes) / (1024.0 * 1024.0),
                      static_cast<double>(rs.poolCapacityBytes) / (1024.0 * 1024.0),
                      ws.evictedTotal, ws.pendingUpload, ws.dirtyOnDiskCount,
                      static_cast<unsigned long long>(ps.totalChunksLoaded),
                      static_cast<unsigned long long>(ps.totalChunksSaved));
            break;
        }
    }

    m_renderer.context().waitIdle();

    const uint32_t valErrors   = m_renderer.context().validationErrorCount();
    const uint32_t valWarnings = m_renderer.context().validationWarningCount();
    log::info("Shutdown summary: frames=%u, validationErrors=%u, validationWarnings=%u",
              renderedFrames, valErrors, valWarnings);

    if (m_config.smokeTestFrames > 0 && valErrors > 0) {
        log::error("Smoke test failed due to %u Vulkan validation error(s)", valErrors);
        return 2;
    }
    if (m_config.smokeTestFrames > 0 && m_config.smokeVerifyLoaded && !smokeLoadedOk) {
        log::error("Smoke test failed: expected persisted edit at (%d, %d, %d) was not loaded from .vxr!",
                   smokeBreakPos.x, smokeBreakPos.y, smokeBreakPos.z);
        return 3;
    }
    if (m_config.smokeTestFrames > 0 && hasSmokeExportTarget && !smokeExportedOk) {
        log::error("Smoke test failed: external export round-trip verification failed!");
        return 4;
    }
    return 0;
}

void Application::shutdown() {
    if (!m_initialized && !m_window.handle()) {
        return;
    }

    // 1. Flush dirty chunks from World, stop workers so none access WorldPersistence, then close persistence
    if (!m_config.disablePersistence && m_persistence.isOpen() &&
        m_persistence.activeFormatId() == "voxel_native") {
        const uint32_t flushed = m_world.flushDirtyChunksToDisk();
        const WorldMetadata finalMeta = buildCurrentWorldMetadata();
        WorldPersistence::saveEditedChunkList(m_persistence.worldDir(), m_world.editedChunks());
        m_world.shutdown();
        m_persistence.closeWorld(&finalMeta);
        log::info("World persistence closed cleanly (finalDirtyFlushed=%u)", flushed);
    } else {
        m_world.shutdown();
        m_persistence.closeWorld(nullptr);
    }

    m_renderer.context().waitIdle();
    m_debugUi.shutdown();
    m_renderer.shutdown();
    m_window.shutdown();
    m_initialized = false;
}

} // namespace voxel
