#include "voxel/player_controller.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace voxel {

namespace {

constexpr float kMaxFrameDt  = 0.05f;
constexpr float kMaxSubstep  = 1.0f / 120.0f;
constexpr float kCollideEps  = 1e-4f;

inline int floorInt(float v) noexcept {
    return static_cast<int>(std::floor(v));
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

    const glm::vec3 eye = eyePosition();
    const BlockId eyeBlock = getBlock({ floorInt(eye.x), floorInt(eye.y), floorInt(eye.z) });
    outHeadSubmerged = (eyeBlock == Block::Water || eyeBlock == Block::Lava);
    return inFluid;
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
    const int minY = floorInt(sweepMin.y);
    const int maxY = floorInt(sweepMax.y);
    const int minZ = floorInt(sweepMin.z);
    const int maxZ = floorInt(sweepMax.z);

    float resolvedDelta = delta;
    bool  collided      = false;

    const int a1 = (axis + 1) % 3;
    const int a2 = (axis + 2) % 3;

    struct SubBox {
        glm::vec3 bMin;
        glm::vec3 bMax;
    };

    for (int y = minY; y <= maxY; ++y) {
        for (int z = minZ; z <= maxZ; ++z) {
            for (int x = minX; x <= maxX; ++x) {
                const BlockId id = getBlock({ x, y, z });
                if (id == Block::Air) continue;
                const BlockDef& def = registry.get(id);

                const float fx = static_cast<float>(x);
                const float fy = static_cast<float>(y);
                const float fz = static_cast<float>(z);

                SubBox boxes[2];
                int    boxCount = 0;

                if (def.isSolid) {
                    boxes[boxCount++] = { { fx, fy, fz }, { fx + 1.0f, fy + 1.0f, fz + 1.0f } };
                } else if (def.shape == BlockShape::Slab) {
                    if (def.state.slabType == SlabType::Top) {
                        boxes[boxCount++] = { { fx, fy + 0.5f, fz }, { fx + 1.0f, fy + 1.0f, fz + 1.0f } };
                    } else if (def.state.slabType == SlabType::Double) {
                        boxes[boxCount++] = { { fx, fy, fz }, { fx + 1.0f, fy + 1.0f, fz + 1.0f } };
                    } else {
                        boxes[boxCount++] = { { fx, fy, fz }, { fx + 1.0f, fy + 0.5f, fz + 1.0f } };
                    }
                } else if (def.shape == BlockShape::Stairs) {
                    const bool isTop = (def.state.half == BlockHalf::Top);
                    if (isTop) {
                        boxes[boxCount++] = { { fx, fy + 0.5f, fz }, { fx + 1.0f, fy + 1.0f, fz + 1.0f } };
                    } else {
                        boxes[boxCount++] = { { fx, fy, fz }, { fx + 1.0f, fy + 0.5f, fz + 1.0f } };
                    }
                    const float sy0 = isTop ? fy : (fy + 0.5f);
                    const float sy1 = isTop ? (fy + 0.5f) : (fy + 1.0f);
                    switch (def.state.facing) {
                        case HorizontalFacing::North:
                            boxes[boxCount++] = { { fx, sy0, fz }, { fx + 1.0f, sy1, fz + 0.5f } };
                            break;
                        case HorizontalFacing::South:
                            boxes[boxCount++] = { { fx, sy0, fz + 0.5f }, { fx + 1.0f, sy1, fz + 1.0f } };
                            break;
                        case HorizontalFacing::East:
                            boxes[boxCount++] = { { fx + 0.5f, sy0, fz }, { fx + 1.0f, sy1, fz + 1.0f } };
                            break;
                        case HorizontalFacing::West:
                            boxes[boxCount++] = { { fx, sy0, fz }, { fx + 0.5f, sy1, fz + 1.0f } };
                            break;
                    }
                } else {
                    continue;
                }

                for (int bi = 0; bi < boxCount; ++bi) {
                    const SubBox& b = boxes[bi];
                    if (sweepMax[a1] <= b.bMin[a1] || sweepMin[a1] >= b.bMax[a1]) continue;
                    if (sweepMax[a2] <= b.bMin[a2] || sweepMin[a2] >= b.bMax[a2]) continue;

                    if (delta > 0.0f) {
                        if (curMax[axis] <= b.bMin[axis] + 0.01f && curMax[axis] + delta > b.bMin[axis]) {
                            const float maxAllowed = b.bMin[axis] - curMax[axis] - kCollideEps;
                            if (maxAllowed < resolvedDelta) {
                                resolvedDelta = std::max(0.0f, maxAllowed);
                                collided      = true;
                                hitPositive   = true;
                            }
                        }
                    } else {
                        if (curMin[axis] >= b.bMax[axis] - 0.01f && curMin[axis] + delta < b.bMax[axis]) {
                            const float minAllowed = b.bMax[axis] - curMin[axis] + kCollideEps;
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
                m_velocity.y = 0.0f;
                m_onGround   = false;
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

    // 4. Substepped physics + swept Y -> X -> Z collision
    const int   steps  = std::max(1, static_cast<int>(std::ceil(clampedDt / kMaxSubstep)));
    const float stepDt = clampedDt / static_cast<float>(steps);

    for (int s = 0; s < steps; ++s) {
        bool headSubmerged = false;
        m_inWater = queryFluidOverlap(getBlock, headSubmerged);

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

        // Axis-separated swept resolution: Y -> X -> Z
        bool hitPosY = false, hitNegY = false;
        const float dy = m_velocity.y * stepDt;
        const bool hitY = moveAxis(1, dy, registry, getBlock, hitPosY, hitNegY);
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

        bool hitPosX = false, hitNegX = false;
        if (moveAxis(0, m_velocity.x * stepDt, registry, getBlock, hitPosX, hitNegX)) {
            m_velocity.x = 0.0f;
        }

        bool hitPosZ = false, hitNegZ = false;
        if (moveAxis(2, m_velocity.z * stepDt, registry, getBlock, hitPosZ, hitNegZ)) {
            m_velocity.z = 0.0f;
        }

        // Shoreline hop assist: if swimming at water surface and pressing into a wall with Space held,
        // give a gentle boost to step cleanly onto the 1-block bank.
        if (!m_flying && m_inWater && !headSubmerged && input.jump &&
            (hitPosX || hitNegX || hitPosZ || hitNegZ)) {
            m_velocity.y = std::max(m_velocity.y, 6.4f);
        }
    }
}

} // namespace voxel
