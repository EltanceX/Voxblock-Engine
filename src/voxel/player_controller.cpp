#include "voxel/player_controller.h"
#include "voxel/block_model.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace voxel {

namespace {

constexpr float kMaxFrameDt = 0.05f;
constexpr float kMaxSubstep = 1.0f / 120.0f;
constexpr float kCollideEps = 1e-4f;

inline int floorInt(float v) noexcept {
    return static_cast<int>(std::floor(v));
}

BlockModelNeighbors queryNeighbors(const glm::ivec3& p, const PlayerController::BlockQueryFn& getBlock) {
    BlockModelNeighbors nb{};
    nb.north = getBlock({ p.x, p.y, p.z - 1 });
    nb.east  = getBlock({ p.x + 1, p.y, p.z });
    nb.south = getBlock({ p.x, p.y, p.z + 1 });
    nb.west  = getBlock({ p.x - 1, p.y, p.z });
    nb.up    = getBlock({ p.x, p.y + 1, p.z });
    nb.down  = getBlock({ p.x, p.y - 1, p.z });
    return nb;
}

} // namespace

bool PlayerController::intersectsBlock(const glm::ivec3& blockPos) const noexcept {
    constexpr float kTouchMargin = 1e-3f;
    const glm::vec3 pMin = aabbMin() + glm::vec3(kTouchMargin);
    const glm::vec3 pMax = aabbMax() - glm::vec3(kTouchMargin);
    const glm::vec3 bMin = glm::vec3(blockPos);
    const glm::vec3 bMax = bMin + glm::vec3(1.0f);

    return (pMin.x < bMax.x && pMax.x > bMin.x) &&
           (pMin.y < bMax.y && pMax.y > bMin.y) &&
           (pMin.z < bMax.z && pMax.z > bMin.z);
}

bool PlayerController::intersectsBlockDef(const glm::ivec3&    blockPos,
                                          const BlockDef&      def,
                                          const BlockRegistry& registry,
                                          const BlockQueryFn&  getBlock) const {
    BlockModelContext        ctx{};
    const BlockModelContext* ctxPtr = nullptr;
    if (getBlock && BlockModel::needsNeighborContext(def.shape)) {
        const BlockModelNeighbors nb = queryNeighbors(blockPos, getBlock);
        ctx    = BlockModel::computeContext(def, nb, registry);
        ctxPtr = &ctx;
    }

    std::vector<ModelBox> boxes;
    BlockModel::buildCollisionBoxes(def, boxes, ctxPtr);
    if (boxes.empty()) {
        return false;
    }

    constexpr float kTouchMargin = 1e-3f;
    const glm::vec3 pMin  = aabbMin() + glm::vec3(kTouchMargin);
    const glm::vec3 pMax  = aabbMax() - glm::vec3(kTouchMargin);
    const glm::vec3 vBase = glm::vec3(blockPos);

    for (const ModelBox& b : boxes) {
        const glm::vec3 bMin = vBase + b.min;
        const glm::vec3 bMax = vBase + b.max;
        if ((pMin.x < bMax.x && pMax.x > bMin.x) &&
            (pMin.y < bMax.y && pMax.y > bMin.y) &&
            (pMin.z < bMax.z && pMax.z > bMin.z)) {
            return true;
        }
    }
    return false;
}

bool PlayerController::queryFluidOverlap(const BlockQueryFn& getBlock, bool& outHeadSubmerged) const {
    outHeadSubmerged = false;
    if (!getBlock) return false;

    const glm::vec3 pMin = aabbMin() + glm::vec3(0.02f, 0.05f, 0.02f);
    const glm::vec3 pMax = aabbMax() - glm::vec3(0.02f, 0.05f, 0.02f);

    const int minX = floorInt(pMin.x);
    const int maxX = floorInt(pMax.x);
    const int minY = floorInt(pMin.y);
    const int maxY = floorInt(pMax.y);
    const int minZ = floorInt(pMin.z);
    const int maxZ = floorInt(pMax.z);

    bool inFluid = false;
    for (int y = minY; y <= maxY; ++y) {
        for (int z = minZ; z <= maxZ; ++z) {
            for (int x = minX; x <= maxX; ++x) {
                const BlockId id = getBlock({ x, y, z });
                if (id == Block::Water || id == Block::Lava) {
                    inFluid = true;
                }
            }
        }
    }

    const glm::vec3 eye      = eyePosition();
    const BlockId   eyeBlock = getBlock({ floorInt(eye.x), floorInt(eye.y), floorInt(eye.z) });
    outHeadSubmerged = (eyeBlock == Block::Water || eyeBlock == Block::Lava);
    return inFluid;
}

bool PlayerController::queryLadderOverlap(const BlockRegistry& registry, const BlockQueryFn& getBlock) const {
    if (!getBlock) return false;
    const glm::ivec3 feetCell(floorInt(m_feetPos.x), floorInt(m_feetPos.y + 0.1f), floorInt(m_feetPos.z));
    const glm::ivec3 bodyCell(floorInt(m_feetPos.x), floorInt(m_feetPos.y + 0.9f), floorInt(m_feetPos.z));
    return registry.get(getBlock(feetCell)).shape == BlockShape::Ladder ||
           registry.get(getBlock(bodyCell)).shape == BlockShape::Ladder;
}

bool PlayerController::moveAxis(int                  axis,
                                float                delta,
                                const BlockRegistry& registry,
                                const BlockQueryFn&  getBlock,
                                bool&                hitPositive,
                                bool&                hitNegative) {
    hitPositive = false;
    hitNegative = false;
    if (std::abs(delta) < 1e-8f) {
        return false;
    }

    const glm::vec3 curMin = aabbMin();
    const glm::vec3 curMax = aabbMax();

    // Inset the two perpendicular axes slightly so flush contact with floor/walls never snags.
    glm::vec3 sweepMin = curMin + glm::vec3(kCollideEps);
    glm::vec3 sweepMax = curMax - glm::vec3(kCollideEps);

    if (delta > 0.0f) {
        sweepMin[axis] = curMax[axis];
        sweepMax[axis] = curMax[axis] + delta;
    } else {
        sweepMin[axis] = curMin[axis] + delta;
        sweepMax[axis] = curMin[axis];
    }

    const int minX = floorInt(sweepMin.x);
    const int maxX = floorInt(sweepMax.x);
    // Include y = minY - 1 so 1.5-block-tall Fences, Walls, and closed FenceGates block/support cleanly!
    const int minY = floorInt(sweepMin.y) - 1;
    const int maxY = floorInt(sweepMax.y);
    const int minZ = floorInt(sweepMin.z);
    const int maxZ = floorInt(sweepMax.z);

    float resolvedDelta = delta;
    bool  collided      = false;

    const int a1 = (axis + 1) % 3;
    const int a2 = (axis + 2) % 3;

    std::vector<ModelBox> boxes;
    boxes.reserve(6);

    for (int y = minY; y <= maxY; ++y) {
        for (int z = minZ; z <= maxZ; ++z) {
            for (int x = minX; x <= maxX; ++x) {
                const glm::ivec3 cell{ x, y, z };
                const BlockId    id = getBlock(cell);
                if (id == Block::Air) continue;
                const BlockDef& def = registry.get(id);

                BlockModelContext        ctx{};
                const BlockModelContext* ctxPtr = nullptr;
                if (BlockModel::needsNeighborContext(def.shape)) {
                    const BlockModelNeighbors nb = queryNeighbors(cell, getBlock);
                    ctx    = BlockModel::computeContext(def, nb, registry);
                    ctxPtr = &ctx;
                }

                BlockModel::buildCollisionBoxes(def, boxes, ctxPtr);
                if (boxes.empty()) continue;

                const glm::vec3 vBase(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
                for (const ModelBox& lb : boxes) {
                    const glm::vec3 bMin = vBase + lb.min;
                    const glm::vec3 bMax = vBase + lb.max;

                    if (sweepMax[a1] <= bMin[a1] || sweepMin[a1] >= bMax[a1]) continue;
                    if (sweepMax[a2] <= bMin[a2] || sweepMin[a2] >= bMax[a2]) continue;

                    if (delta > 0.0f) {
                        if (curMax[axis] <= bMin[axis] + 0.01f && curMax[axis] + delta > bMin[axis]) {
                            const float maxAllowed = bMin[axis] - curMax[axis] - kCollideEps;
                            if (maxAllowed < resolvedDelta) {
                                resolvedDelta = std::max(0.0f, maxAllowed);
                                collided      = true;
                                hitPositive   = true;
                            }
                        }
                    } else {
                        if (curMin[axis] >= bMax[axis] - 0.01f && curMin[axis] + delta < bMax[axis]) {
                            const float minAllowed = bMax[axis] - curMin[axis] + kCollideEps;
                            if (minAllowed > resolvedDelta) {
                                resolvedDelta = std::min(0.0f, minAllowed);
                                collided      = true;
                                hitNegative   = true;
                            }
                        }
                    }
                }
            }
        }
    }

    m_feetPos[axis] += resolvedDelta;
    return collided;
}

void PlayerController::update(float                dt,
                              float                yawDeg,
                              const PlayerInput&   input,
                              const BlockRegistry& registry,
                              const BlockQueryFn&  getBlock,
                              const ChunkLoadedFn& isChunkLoaded) {
    if (!getBlock) {
        return;
    }

    const float clampedDt = std::clamp(dt, 0.0f, kMaxFrameDt);

    // Smooth camera eye glide after auto step-up over 0.5m slabs/stairs
    if (std::abs(m_stepVisualOffsetY) > 1e-4f && clampedDt > 0.0f) {
        m_stepVisualOffsetY *= std::exp(-18.0f * clampedDt);
        if (std::abs(m_stepVisualOffsetY) < 1e-3f) {
            m_stepVisualOffsetY = 0.0f;
        }
    }

    // 1. Track double-tap Space for Minecraft Creative flight toggle
    if (m_hasPendingSpaceTap) {
        m_spaceTapTimer += clampedDt;
        if (m_spaceTapTimer > m_config.doubleTapWindowSec) {
            m_hasPendingSpaceTap = false;
        }
    }
    bool toggledFlightThisFrame = false;
    if (input.jumpPressedThisFrame) {
        if (m_hasPendingSpaceTap) {
            m_flying               = !m_flying;
            m_hasPendingSpaceTap   = false;
            toggledFlightThisFrame = true;
            if (m_flying) {
                m_velocity.y        = 0.0f;
                m_onGround          = false;
                m_stepVisualOffsetY = 0.0f;
            }
        } else {
            m_hasPendingSpaceTap = true;
            m_spaceTapTimer      = 0.0f;
        }
    }

    // 2. Unloaded-chunk freeze guard: never drop into unloaded void before terrain beneath feet is ready
    if (isChunkLoaded) {
        const glm::ivec3 feetCell(floorInt(m_feetPos.x), floorInt(m_feetPos.y), floorInt(m_feetPos.z));
        const glm::ivec3 belowCell(feetCell.x, feetCell.y - 1, feetCell.z);
        const bool chunksReady = isChunkLoaded(feetCell) && isChunkLoaded(belowCell);
        m_waitingForChunk = !chunksReady;
        if (!chunksReady && !m_flying) {
            m_velocity = glm::vec3(0.0f);
            return;
        }
    } else {
        m_waitingForChunk = false;
    }

    if (clampedDt <= 0.0f) {
        return;
    }

    // 3. Horizontal movement basis (XZ plane only)
    const float yawRad = yawDeg * (glm::pi<float>() / 180.0f);
    const glm::vec3 flatForward(std::cos(yawRad), 0.0f, std::sin(yawRad));
    const glm::vec3 flatRight(-flatForward.z, 0.0f, flatForward.x);

    glm::vec3 wishDir = flatForward * input.forward + flatRight * input.strafe;
    const float wishLenSq = wishDir.x * wishDir.x + wishDir.z * wishDir.z;
    if (wishLenSq > 1e-6f) {
        const float invLen = 1.0f / std::sqrt(wishLenSq);
        wishDir.x *= invLen;
        wishDir.z *= invLen;
    } else {
        wishDir = glm::vec3(0.0f);
    }

    // 4. Substepped physics + swept Y -> X -> Z collision + smooth 0.6m auto step-up
    const int   steps  = std::max(1, static_cast<int>(std::ceil(clampedDt / kMaxSubstep)));
    const float stepDt = clampedDt / static_cast<float>(steps);

    for (int s = 0; s < steps; ++s) {
        bool headSubmerged = false;
        m_inWater  = queryFluidOverlap(getBlock, headSubmerged);
        m_onLadder = !m_flying && queryLadderOverlap(registry, getBlock);

        if (m_flying) {
            const float targetHoriz = input.sprint ? m_config.flySprintSpeed : m_config.flySpeed;
            const float targetVert  = input.sprint ? m_config.flyVerticalSprintSpeed : m_config.flyVerticalSpeed;

            const float hBlend = 1.0f - std::exp(-12.0f * stepDt);
            m_velocity.x += (wishDir.x * targetHoriz - m_velocity.x) * hBlend;
            m_velocity.z += (wishDir.z * targetHoriz - m_velocity.z) * hBlend;

            float wishVy = 0.0f;
            if (input.jump)  wishVy += targetVert;
            if (input.sneak) wishVy -= targetVert;
            const float vBlend = 1.0f - std::exp(-14.0f * stepDt);
            m_velocity.y += (wishVy - m_velocity.y) * vBlend;
            if (std::abs(wishVy) < 1e-4f && std::abs(m_velocity.y) < 0.02f) {
                m_velocity.y = 0.0f;
            }
        } else if (m_onLadder) {
            const float targetHoriz = m_config.sneakSpeed;
            const float hBlend      = 1.0f - std::exp(-14.0f * stepDt);
            m_velocity.x += (wishDir.x * targetHoriz - m_velocity.x) * hBlend;
            m_velocity.z += (wishDir.z * targetHoriz - m_velocity.z) * hBlend;

            if (input.jump || input.forward > 0.1f) {
                m_velocity.y = m_config.ladderClimbSpeed;
            } else if (input.sneak) {
                m_velocity.y = 0.0f;
            } else {
                m_velocity.y = std::max(m_velocity.y + m_config.gravity * 0.35f * stepDt, -3.0f);
            }
        } else if (m_inWater) {
            const float targetHoriz = m_config.waterMoveSpeed * (input.sprint ? 1.3f : 1.0f);
            const float hBlend      = 1.0f - std::exp(-7.5f * stepDt);
            m_velocity.x += (wishDir.x * targetHoriz - m_velocity.x) * hBlend;
            m_velocity.z += (wishDir.z * targetHoriz - m_velocity.z) * hBlend;

            if (input.jump) {
                const float swimTarget = headSubmerged ? m_config.waterSwimUpSpeed : (m_config.waterSwimUpSpeed * 1.25f);
                const float vBlend     = 1.0f - std::exp(-10.0f * stepDt);
                m_velocity.y += (swimTarget - m_velocity.y) * vBlend;
            } else if (input.sneak) {
                const float vBlend = 1.0f - std::exp(-10.0f * stepDt);
                m_velocity.y += (-4.2f - m_velocity.y) * vBlend;
            } else {
                m_velocity.y += (m_config.gravity * m_config.waterGravityScale) * stepDt;
                m_velocity.y = std::max(m_velocity.y, -4.2f);
            }
            m_onGround = false;
        } else {
            float targetHoriz = m_config.walkSpeed;
            if (input.sneak) {
                targetHoriz = m_config.sneakSpeed;
            } else if (input.sprint) {
                targetHoriz = m_config.sprintSpeed;
            }

            const float hAccel = m_onGround ? 22.0f : 8.5f;
            const float hBlend = 1.0f - std::exp(-hAccel * stepDt);
            m_velocity.x += (wishDir.x * targetHoriz - m_velocity.x) * hBlend;
            m_velocity.z += (wishDir.z * targetHoriz - m_velocity.z) * hBlend;
            if (wishLenSq < 1e-6f && m_onGround &&
                (m_velocity.x * m_velocity.x + m_velocity.z * m_velocity.z) < 0.002f) {
                m_velocity.x = 0.0f;
                m_velocity.z = 0.0f;
            }

            if (m_onGround && input.jump && !toggledFlightThisFrame) {
                m_velocity.y = m_config.jumpSpeed;
                m_onGround   = false;
            }

            m_velocity.y = std::max(m_config.terminalFallSpeed, m_velocity.y + m_config.gravity * stepDt);
        }

        // 4a. Vertical resolution first
        bool        hitPosY = false, hitNegY = false;
        const float dy      = m_velocity.y * stepDt;
        const bool  hitY    = moveAxis(1, dy, registry, getBlock, hitPosY, hitNegY);
        if (hitY) {
            if (hitNegY) {
                m_onGround   = true;
                m_velocity.y = 0.0f;
                if (m_flying && m_config.exitFlightOnLanding) {
                    m_flying = false;
                }
            } else if (hitPosY) {
                m_velocity.y = 0.0f;
            }
        } else if (dy > 0.0f || dy < -1e-6f) {
            m_onGround = false;
        }

        // 4b. Horizontal resolution with Minecraft-style smooth 0.6m Auto Step-Up over slabs & stairs
        const bool      wasOnGround = m_onGround;
        const glm::vec3 preHorizPos = m_feetPos;
        const float     reqDx       = m_velocity.x * stepDt;
        const float     reqDz       = m_velocity.z * stepDt;

        bool hitPosX = false, hitNegX = false;
        const bool hitX = moveAxis(0, reqDx, registry, getBlock, hitPosX, hitNegX);

        bool hitPosZ = false, hitNegZ = false;
        const bool hitZ = moveAxis(2, reqDz, registry, getBlock, hitPosZ, hitNegZ);

        if (!m_flying && wasOnGround && !m_inWater && (hitX || hitZ) &&
            (reqDx * reqDx + reqDz * reqDz > 1e-10f)) {
            const glm::vec3 unsteppedPos = m_feetPos;
            const float     unsteppedDistSq =
                (unsteppedPos.x - preHorizPos.x) * (unsteppedPos.x - preHorizPos.x) +
                (unsteppedPos.z - preHorizPos.z) * (unsteppedPos.z - preHorizPos.z);

            // Try lifting by up to stepHeight (0.60m), advancing full XZ, and settling onto supporting step
            m_feetPos = preHorizPos;
            bool upHitPos = false, upHitNeg = false;
            moveAxis(1, m_config.stepHeight, registry, getBlock, upHitPos, upHitNeg);
            const float liftedY = m_feetPos.y - preHorizPos.y;

            bool stepped = false;
            if (liftedY > 0.05f) {
                bool sxPos = false, sxNeg = false;
                bool szPos = false, szNeg = false;
                moveAxis(0, reqDx, registry, getBlock, sxPos, sxNeg);
                moveAxis(2, reqDz, registry, getBlock, szPos, szNeg);

                bool dnPos = false, dnNeg = false;
                moveAxis(1, -liftedY - 0.02f, registry, getBlock, dnPos, dnNeg);

                const float steppedDistSq =
                    (m_feetPos.x - preHorizPos.x) * (m_feetPos.x - preHorizPos.x) +
                    (m_feetPos.z - preHorizPos.z) * (m_feetPos.z - preHorizPos.z);
                const float netRise = m_feetPos.y - preHorizPos.y;

                if (dnNeg && netRise > 0.01f && netRise <= m_config.stepHeight + 0.02f &&
                    steppedDistSq > unsteppedDistSq + 1e-8f) {
                    stepped             = true;
                    m_onGround          = true;
                    m_stepVisualOffsetY = std::clamp(m_stepVisualOffsetY - netRise, -0.55f, 0.0f);
                    if (sxPos || sxNeg) m_velocity.x = 0.0f;
                    if (szPos || szNeg) m_velocity.z = 0.0f;
                }
            }

            if (!stepped) {
                m_feetPos = unsteppedPos;
                if (hitX) m_velocity.x = 0.0f;
                if (hitZ) m_velocity.z = 0.0f;
            }
        } else {
            if (hitX) m_velocity.x = 0.0f;
            if (hitZ) m_velocity.z = 0.0f;
        }

        // 4c. Shoreline hop assist
        if (!m_flying && m_inWater && !headSubmerged && input.jump &&
            (hitPosX || hitNegX || hitPosZ || hitNegZ)) {
            m_velocity.y = std::max(m_velocity.y, 6.4f);
        }
    }
}

} // namespace voxel
