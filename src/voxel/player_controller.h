#pragma once

#include "assets/block_registry.h"
#include "core/types.h"

#include <glm/vec3.hpp>

#include <functional>

namespace voxel {

struct PlayerInput {
    float forward              = 0.0f; // +1 W, -1 S
    float strafe               = 0.0f; // +1 D, -1 A
    bool  jump                 = false; // Space held
    bool  sneak                = false; // Shift held
    bool  sprint               = false; // Ctrl held
    bool  jumpPressedThisFrame = false; // Space press edge (double-tap flight & jump)
};

struct PlayerPhysicsConfig {
    float halfWidth              = 0.30f; // 0.60 block width
    float height                 = 1.80f; // 1.80 block height
    float eyeHeight              = 1.62f; // Minecraft eye height
    float gravity                = -28.0f;
    float terminalFallSpeed      = -52.0f;
    float jumpSpeed              = 8.9f;  // ~1.41 block peak height
    float walkSpeed              = 5.6f;
    float sprintSpeed            = 8.4f;
    float sneakSpeed             = 2.6f;
    float flySpeed               = 12.0f;
    float flySprintSpeed         = 28.0f;
    float flyVerticalSpeed       = 9.5f;
    float flyVerticalSprintSpeed = 18.0f;
    float waterGravityScale      = 0.25f;
    float waterSwimUpSpeed       = 4.6f;
    float waterMoveSpeed         = 3.4f;
    float stepHeight             = 0.60f; // Smooth auto step-up over 0.5m slabs & stairs (matches Minecraft)
    float ladderClimbSpeed       = 3.6f;
    float doubleTapWindowSec     = 0.28f;
    bool  exitFlightOnLanding    = true;
};

// Minecraft Creative-style Play-mode physics controller (strictly Vulkan & GLFW agnostic).
// Features:
// - 0.6 x 1.8 AABB (eyeHeight 1.62) with Y -> X -> Z axis-separated swept collision
// - <= 1/120s substep integration
// - Gravity, jump, ground/air/water damping, water buoyancy & shoreline hop
// - Double-tap Space creative flight toggle + optional exit-on-landing
// - Unloaded-chunk freeze guard (never falls into unloaded void)
class PlayerController {
public:
    using BlockQueryFn  = std::function<BlockId(const glm::ivec3&)>;
    using ChunkLoadedFn = std::function<bool(const glm::ivec3&)>;

    PlayerController() = default;

    void setFeetPosition(const glm::vec3& feetPos) noexcept {
        m_feetPos           = feetPos;
        m_stepVisualOffsetY = 0.0f;
    }
    void setEyePosition(const glm::vec3& eyePos) noexcept {
        m_feetPos           = eyePos - glm::vec3(0.0f, m_config.eyeHeight, 0.0f);
        m_stepVisualOffsetY = 0.0f;
    }
    void setVelocity(const glm::vec3& vel) noexcept { m_velocity = vel; }
    void setFlying(bool flying) noexcept {
        m_flying = flying;
        if (m_flying) {
            m_velocity.y        = 0.0f;
            m_onGround          = false;
            m_stepVisualOffsetY = 0.0f;
        }
    }
    void resetMotion() noexcept {
        m_velocity           = glm::vec3(0.0f);
        m_onGround           = false;
        m_inWater            = false;
        m_onLadder           = false;
        m_waitingForChunk    = false;
        m_hasPendingSpaceTap = false;
        m_spaceTapTimer      = 0.0f;
        m_stepVisualOffsetY  = 0.0f;
    }

    void update(float                dt,
                float                yawDeg,
                const PlayerInput&   input,
                const BlockRegistry& registry,
                const BlockQueryFn&  getBlock,
                const ChunkLoadedFn& isChunkLoaded);

    glm::vec3 feetPosition() const noexcept { return m_feetPos; }
    glm::vec3 eyePosition() const noexcept {
        return m_feetPos + glm::vec3(0.0f, m_config.eyeHeight + m_stepVisualOffsetY, 0.0f);
    }
    glm::vec3 velocity() const noexcept { return m_velocity; }

    glm::vec3 aabbMin() const noexcept {
        return { m_feetPos.x - m_config.halfWidth, m_feetPos.y, m_feetPos.z - m_config.halfWidth };
    }
    glm::vec3 aabbMax() const noexcept {
        return { m_feetPos.x + m_config.halfWidth, m_feetPos.y + m_config.height, m_feetPos.z + m_config.halfWidth };
    }

    // Exact AABB overlap test against full voxel [blockPos, blockPos + 1] or exact sub-voxel collision boxes.
    bool intersectsBlock(const glm::ivec3& blockPos) const noexcept;
    bool intersectsBlockDef(const glm::ivec3&    blockPos,
                            const BlockDef&      def,
                            const BlockRegistry& registry,
                            const BlockQueryFn&  getBlock) const;

    bool isOnGround() const noexcept { return m_onGround; }
    bool isFlying() const noexcept { return m_flying; }
    bool isInWater() const noexcept { return m_inWater; }
    bool isOnLadder() const noexcept { return m_onLadder; }
    bool isWaitingForChunk() const noexcept { return m_waitingForChunk; }

    PlayerPhysicsConfig&       config() noexcept { return m_config; }
    const PlayerPhysicsConfig& config() const noexcept { return m_config; }

private:
    bool moveAxis(int                  axis,
                  float                delta,
                  const BlockRegistry& registry,
                  const BlockQueryFn&  getBlock,
                  bool&                hitPositive,
                  bool&                hitNegative);

    bool queryFluidOverlap(const BlockQueryFn& getBlock, bool& outHeadSubmerged) const;
    bool queryLadderOverlap(const BlockRegistry& registry, const BlockQueryFn& getBlock) const;

    PlayerPhysicsConfig m_config{};
    glm::vec3           m_feetPos            = { 16.0f, 96.0f, 16.0f };
    glm::vec3           m_velocity           = { 0.0f, 0.0f, 0.0f };
    bool                m_onGround           = false;
    bool                m_flying             = false;
    bool                m_inWater            = false;
    bool                m_onLadder           = false;
    bool                m_waitingForChunk    = false;
    bool                m_hasPendingSpaceTap = false;
    float               m_spaceTapTimer      = 0.0f;
    float               m_stepVisualOffsetY  = 0.0f;
};

} // namespace voxel
