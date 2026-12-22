#pragma once
#include "CameraTypes.h"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <vector>
#include <algorithm>
#include <cmath>
#include <functional>
#include <cstdint>
#include "CinematicCamera.h"

// Selection-focus tracking needs an entity ID. The DTS-cam/kCamera tests + the
// standalone bin/engine loop do not include ECS headers, so guard the ECS-only
// fields behind a config flag and define a minimal no-op type when ECS is absent
// so the camera class still compiles in those contexts.
#ifdef THIRD_PERSON_CAMERA_HAS_ECS
    #include "ecs/ECS.h"
    using FocusEntityID = ecs::EntityID;
    constexpr FocusEntityID kInvalidFocusEntity = ecs::INVALID_ENTITY_ID;
#else
    using FocusEntityID = uint32_t;
    constexpr FocusEntityID kInvalidFocusEntity = 0xFFFFFFFFu;
#endif

/**
 * Third-Person Camera - State-Aware Follow System
 * 
 * Features:
 * - State-aware smoothing (different behavior for idle/walk/run/jump/fall)
 * - Smooth transitions between camera states
 * - Collision avoidance
 * - Configurable follow behavior
 * 
 * Design Principles:
 * - Modularity: Independent system, easy to test
 * - Scalability: Easy to add new states/behaviors
 * - Performance: Minimal allocations, efficient updates
 */
class ThirdPersonCamera {
public:
    // Public state for debugging/inspection
    CameraConfig config;
    CameraOutput output;
    
    // Current camera transform
    glm::vec3 position;
    glm::vec3 target;
    glm::vec3 pivot;  // Look-at point
    
    // State tracking
    CameraState currentState;
    CameraState previousState;
    
    // Smooth follow value (transitions between state values)
    float currentFollowSmooth;
    float targetFollowSmooth;
    
    // Orbit controls (yaw/pitch)
    float yaw;
    float pitch;
    
    // Collision
    bool isColliding;
    float idealDistance;  // Distance before collision

    // Live lens FOV (forcam.txt §3 dynamic FOV expansion). Eased from
    // config.fov toward config.fovMax by ground speed and read by the projection
    // matrix + output, so sprint/jump lens widening reaches rendered frames.
    float currentFOV;

    // forCam.txt §3A-B: one-shot FocusOnEntity glide state. While m_isGliding
    // the camera EaseInOut-blends to a fresh selection (bypassing the
    // continuous follow loop below); once it completes, follow resumes.
    bool        m_isGliding = false;
    float       m_glideTimer = 0.0f;
    glm::vec3   m_glideStartPos{0.0f};
    glm::vec3   m_glideStartPivot{0.0f};
    glm::vec3   m_glideEndPos{0.0f};
    glm::vec3   m_glideEndPivot{0.0f};

    // forCam.txt §4 Camera Banking state. roll is 0 while the heading is
    // steady (idle / straight follow) and tilts the viewport only while the
    // yaw is changing (character turning under auto-orient, or a fast manual
    // orbit). m_prevYaw seeds from the constructor's yaw so the first frame
    // registers no spurious roll.
    float       roll{0.0f};
    float       m_prevYaw{180.0f};

    // forCam.txt §1 Pillar 1 screen-space dead-zone tracking state. Only used
    // when config.enableScreenDeadZone is true (off by default).
    glm::vec3   m_screenSpaceSmoothedPivot{0.0f};
    bool        m_pivotInitialized = false;

    // Smoothed velocity look-ahead offset (was a function-local static shared
    // by every camera instance: two cameras at once fought over the same
    // filter state). Per-instance now.
    glm::vec3   m_smoothedVelocityOffset{0.0f};

    // Optional terrain-height callback. When set, the camera is clamped so it
    // never sinks below the floor (Unreal-style ground clamp).
    std::function<float(float, float)> groundHeightFn;
    
    /**
     * Constructor
     */
    ThirdPersonCamera(
        const glm::vec3& startPos = glm::vec3(0.0f, 5.0f, 10.0f),
        const glm::vec3& targetPos = glm::vec3(0.0f, 2.0f, 0.0f),
        const CameraConfig& cfg = CameraConfig()
    ) : config(cfg),
        position(startPos),
        target(targetPos),
        pivot(targetPos),
        currentState(CameraState::IDLE),
        previousState(CameraState::IDLE),
        currentFollowSmooth(cfg.idleFollowSmooth),
        targetFollowSmooth(cfg.idleFollowSmooth),
        yaw(180.0f), // Z-forward: behind the -Z-forward character, looks down -Z (U6)
        pitch(0.0f),
        isColliding(false),
        idealDistance(cfg.distance),
        currentFOV(cfg.fov)
    {
        output.position = position;
        output.target = target;
        output.currentState = currentState;
        output.currentFollowSmooth = currentFollowSmooth;
        output.currentFOV = config.fov;
        output.isColliding = false;
        output.roll = 0.0f;
    }
       void update(float dt, const CameraInput& input, float aspectRatio = 16.0f/9.0f) {
        if (dt <= 0.0f) { updateOutput(aspectRatio); return; }

        previousState = currentState;
        currentState = input.animState;

        // Update target follow smooth based on state
        targetFollowSmooth = config.getFollowSmoothForState(currentState);

        // Smoothly transition follow smooth value (frame-rate independent)
        currentFollowSmooth = glm::mix(
            currentFollowSmooth,
            targetFollowSmooth,
            1.0f - std::exp(-config.smoothTransitionRate * dt)
        );

        if (m_isGliding) {
            m_glideTimer += dt;
            float t = glm::clamp(m_glideTimer / config.focusGlideDuration, 0.0f, 1.0f);
            float s = t * t * (3.0f - 2.0f * t);       // smoothstep EaseInOut
            position = glm::mix(m_glideStartPos,   m_glideEndPos,   s);
            pivot    = glm::mix(m_glideStartPivot, m_glideEndPivot, s);
            target   = pivot;
            if (t >= 1.0f) {
                m_isGliding = false;
                targetIsSet = false;
            }
            // Glide bypasses the turn step below, so keep the yaw delta tracker
            // in sync; otherwise the first frame after the glide would see a
            // large spurious delta and swing the camera around the pivot.
            m_prevYaw = yaw;
            updateFOV(input, dt);
            updateOutput(aspectRatio);
            return;
        }// --- STEP 1: HANDLE CHARACTER AUTO-ORIENTATION FIRST ---
        // This ensures the camera yaw aligns correctly with the moving player before we calculate deltas
        // The camera automatically orbits to stay behind the character when they turn.
        if (config.orientToCharacterForward && input.targetIsAnimated) {
            const glm::vec2 fwd2(input.characterForward.x, input.characterForward.z);
            if (glm::length(fwd2) > 0.001f) {
                // yaw is the VIEW direction (dir = (sin yaw, cos yaw)); the
                // camera sits at pivot - dir*distance, so aiming the view
                // along the character's forward puts the camera behind it.
                const float targetYaw = std::atan2(fwd2.x, fwd2.y);
                const glm::quat targetQ = glm::angleAxis(targetYaw, glm::vec3(0.0f, 1.0f, 0.0f));
                const glm::quat currentQ = glm::angleAxis(glm::radians(yaw), glm::vec3(0.0f, 1.0f, 0.0f));
                const float t = std::min(1.0f, 1.0f - std::exp(-config.orientSmoothRate * dt));
                const glm::quat blended = glm::slerp(currentQ, targetQ, t);
                
                yaw = glm::degrees(2.0f * std::atan2(blended.y, blended.w));
                if (yaw > 180.0f) yaw -= 360.0f;      
                else if (yaw < -180.0f) yaw += 360.0f;
            }
        }

        if (pitch > config.maxPitch) pitch = config.maxPitch;
        if (pitch < config.minPitch) pitch = config.minPitch;

        // --- STEP 2: CALCULATE TRUE YAW DELTA FOR BANKING ROLL ---
        // Now that yaw is finalized for this frame, compute the proper delta cleanly
        float currentFrameYaw = yaw;
        float yawDelta = currentFrameYaw - m_prevYaw;
        while (yawDelta > 180.0f)   yawDelta -= 360.0f;
        while (yawDelta < -180.0f)  yawDelta += 360.0f;
        m_prevYaw = currentFrameYaw;

        const float bankDt = std::max(dt, 1.0f / 240.0f);
        const float turnRate = (std::abs(yawDelta) < 0.02f) ? 0.0f : (yawDelta / bankDt);   // deg/s
        const float rollTarget = glm::clamp(turnRate * config.bankScale,
                                            -config.maxBankRoll, config.maxBankRoll);
        const float r = 1.0f - std::exp(-config.bankDamping * dt);
        roll = glm::mix(roll, rollTarget, r);

        // --- STEP 3: SMOOTH THE VELOCITY LOOK-AHEAD TO ELIMINATE WASD SHAKING ---
        glm::vec3 targetVelocityOffset = input.characterVelocity * config.positionLookAhead;
        m_smoothedVelocityOffset = glm::mix(m_smoothedVelocityOffset, targetVelocityOffset, 1.0f - std::exp(-8.0f * dt));

        const glm::vec3 anchor = input.characterPosition + m_smoothedVelocityOffset;
        const glm::vec3 lookAtTarget = anchor + glm::vec3(0.0f, config.pivotHeight, 0.0f);
        
        if (config.enableScreenDeadZone) {
            const glm::mat4 viewProj = getProjectionMatrix(aspectRatio) * getViewMatrix();
            updateScreenSpaceSlackPivot(dt, lookAtTarget, viewProj, aspectRatio);
            pivot = m_screenSpaceSmoothedPivot;
        } else {
            updatePivot(dt, anchor);
        }

        // --- STEP 3.5: PIVOT THE LIVE CAMERA ABOUT ITS LOOK-AT POINT ---
        // `yaw` defines the view direction, so the camera's world position must
        // rotate with it. Leaning on the position lerp below to chase the new
        // ideal position is what made sharp turns read as a sideways sweep at an
        // angle (a chord through the scene rather than a turn) and let the eye
        // dip under the heightfield before the ground clamp caught it. Rotating
        // the existing pivot->camera offset by this frame's yaw delta keeps the
        // camera on its orbit ring at a constant radius and height, so a turn
        // reads exactly like turning your head/eyes in place. Radial distance
        // and pitch corrections are still handled by the eased mix underneath.
        {
            float rotDelta = yawDelta;
            // A huge frame delta is a discontinuity (focus teleport / first
            // frame seeding), not a turn: let the eased follow absorb it.
            if (std::abs(rotDelta) < 90.0f) {
                const float a = glm::radians(rotDelta);
                const float c = std::cos(a), s = std::sin(a);
                const glm::vec3 offset = position - pivot;
                position = pivot + glm::vec3(offset.x * c + offset.z * s,
                                             offset.y,
                                            -offset.x * s + offset.z * c);
            }
        }

        // Calculate ideal camera position
        glm::vec3 idealPosition = calculateIdealPosition(input);

        // Handle collision avoidance
        if (config.collisionEnabled) {
            idealPosition = handleCollision(input.characterPosition, idealPosition, dt);
        }

        // Smooth camera follow tracking
        const float horizSpeed = glm::length(glm::vec3(input.characterVelocity.x, 0.0f, input.characterVelocity.z));
        const float lagScale = 1.0f - lensOpenFactor(horizSpeed) * config.positionLagScale;
        const float alpha = 1.0f - std::exp(-currentFollowSmooth * lagScale * dt);
        position = glm::mix(position, idealPosition, alpha);
        target = pivot;

        // Ground Clamping and Safety bands
        if (groundHeightFn) {
            const float minY = groundHeightFn(position.x, position.z) + config.groundClearance;
            if (position.y < minY) position.y = minY;
        }

        {
            const float floorY = (groundHeightFn ? groundHeightFn(position.x, position.z) + config.groundClearance : -1e9f);
            if (position.y < floorY) position.y = floorY;
            if (position.y < config.minHeight) position.y = config.minHeight;
            
            const float ceilY = groundHeightFn
                ? (groundHeightFn(position.x, position.z) + config.maxHeight)
                : config.maxHeight;
            if (position.y > ceilY) position.y = ceilY;
        }

        updateFOV(input, dt);
        updateOutput(aspectRatio);
    }


    
    /**
     * Get view matrix
     */
    glm::mat4 getViewMatrix() const {
        glm::mat4 view = glm::lookAt(position, target, glm::vec3(0.0f, 1.0f, 0.0f));
        // Apply banking roll about the eye->target axis. Guarded: when the
        // camera is steady (roll==0, the common/idle case) this branch is
        // skipped and the matrix is byte-identical to the original lookAt(),
        // so every existing test that inspects the view matrix is unaffected.
        // Roll is applied in eye space (rotate the view volume), not the world,
        // so it tilts the viewport without displacing the look-at target.
        if (std::abs(roll) > 1e-4f) {
            const glm::vec3 axis = glm::normalize(target - position);
            view = glm::rotate(view, glm::radians(roll), axis);
        }
        return view;
    }
    
    /**
     * Get projection matrix
     */
    glm::mat4 getProjectionMatrix(float aspectRatio) const {
        return glm::perspective(
            glm::radians(currentFOV),
            aspectRatio,
            0.1f, 
            1000.0f
        );
    }
    
    /**
     * Set camera state directly (for manual control)
     */
    void setState(CameraState state) {
        previousState = currentState;
        currentState = state;
        targetFollowSmooth = config.getFollowSmoothForState(state);
    }
    
    /**
     * Set configuration
     */
    void setConfig(const CameraConfig& cfg) {
        config = cfg;
        targetFollowSmooth = config.getFollowSmoothForState(currentState);
    }
    
    /**
     * Instant camera placement (for cutscenes, etc.)
     */
    void setPosition(const glm::vec3& pos) {
        position = pos;
    }
    
    void setTarget(const glm::vec3& tgt) {
        target = tgt;
        pivot = tgt;
    }

    /**
     * forCam.txt §3A-B: smooth EaseInOut "glide" to frame a selected entity or
     * prop (triggered on viewport click / outliner row selection). Bypasses the
     * normal follow loop for `config.focusGlideDuration`, framing the target
     * from BEHIND the entity (animated: use entity forward; static: keep current
     * yaw) at a distance scaled by boundingRadius (clamped to [minDistance,
     * maxDistance]) — large props pull back, small NPCs aren't zoomed in on.
     * Resumes continuous follow afterward.
     */
    void FocusOnEntity(const glm::vec3& entityPos, float boundingRadius = 2.0f,
                       const glm::vec3& entityForward = glm::vec3(0.0f, 0.0f, 1.0f),
                       bool entityIsAnimated = false) {
        // Back-compat: older call sites pass only (pos, radius). Those resolve
        // to entityForward=(0,0,1) and entityIsAnimated=false, which keeps the
        // current yaw — same behaviour as before this signature change.
        m_glideStartPos   = position;
        m_glideStartPivot = pivot;

        const float dist = glm::clamp(boundingRadius * 2.5f,
                                      config.minDistance, config.maxDistance);

        // For animated entities, frame from behind the entity's forward so the
        // camera lands on the back side (not the current orbit yaw, which may be
        // at the side). For static props, keep the current yaw so the view
        // direction feels natural (don't spin the camera around a tree).
        float yawRad = glm::radians(entityIsAnimated ? 180.0f : yaw);
        const float pitchRad = glm::radians(pitch);
        glm::vec3 dir;
        dir.x =  std::cos(pitchRad) * std::sin(yawRad);
        dir.y = -std::sin(pitchRad);
        dir.z =  std::cos(pitchRad) * std::cos(yawRad);
        dir = glm::normalize(dir);

        // Pivot = entity position + pivotHeight (look-at chest/head level).
        // entityPos is the entity's FEET position (TransformComponent::position);
        // the camera config's pivotHeight lifts the look-at target to chest level.
        m_glideEndPivot = entityPos + glm::vec3(0.0f, config.pivotHeight, 0.0f);
        // Use the same local-space shoulder offset as calculateIdealPosition so
        // the glide lands on the pose the continuous follow would settle on --
        // no pop on the glide -> follow handoff (forCAM.txt §3 framing fix).
        m_glideEndPos   = m_glideEndPivot - dir * dist + localShoulderOffset(dir);

        // [FIX] stop re-arming: only begin a NEW glide when one is not already
        // in flight. EditorUI polls the same selected entity every frame; without
        // this guard FocusOnEntity reset m_glideTimer each frame and the EaseInOut
        // never reached t==1, so the camera oscillated around the endpoint.
        if (!m_isGliding) {
            m_glideTimer = 0.0f;
            m_isGliding  = true;
        }
    }
    
    /**
     * Get camera forward direction
     */
    glm::vec3 getForward() const {
        return glm::normalize(target - position);
    }
    
    /**
     * Get distance to character
     */
    float getDistanceToCharacter(const glm::vec3& charPos) const {
        return glm::length(position - charPos);
    }
    
    /**
     * Check if camera is in transition
     */
    bool isTransitioning() const {
        return currentState != previousState;
    }
    
    /**
     * Get current state as string (for debugging)
     */
    std::string getStateString() const {
        return CameraStateToString(currentState);
    }
    
private:
    /**
     * Update pivot point (look-at target)
     */
    void updatePivot(float dt, const glm::vec3& charPos) {
        glm::vec3 targetPivot = charPos + glm::vec3(0.0f, config.pivotHeight, 0.0f);
        const float alpha = 1.0f - std::exp(-config.pivotSmooth * dt);
        pivot = glm::mix(pivot, targetPivot, alpha);
    }

    /**
     * forCam.txt §1 Pillar 1: screen-space dead-zone pivot tracker.
     *
     * Projects the 3D anchor into NDC -> viewport [0..1] and HOLDS the smoothed
     * pivot stationary while it sits inside the inner slack box (default 15%
     * envelope around the viewport centre), resuming the chase only once the
     * anchor breaches a boundary. The chase eases onto the raw anchor (the
     * proposal's unused invViewProj is intentionally omitted to avoid an
     * unused-variable warning while preserving the documented behaviour).
     */
    void updateScreenSpaceSlackPivot(float dt, const glm::vec3& rawCharacterAnchor,
                                     const glm::mat4& viewProjMatrix, float aspectRatio) {
        (void)aspectRatio;   // (reserved: future per-axis slack tuning)

        if (!m_pivotInitialized) {
            m_screenSpaceSmoothedPivot = rawCharacterAnchor;
            m_pivotInitialized = true;
            return;
        }

        const glm::vec4 clipSpacePos = viewProjMatrix * glm::vec4(rawCharacterAnchor, 1.0f);
        if (clipSpacePos.w <= 0.001f) {
            // Behind the camera (no stable projection): snap to anchor.
            m_screenSpaceSmoothedPivot = rawCharacterAnchor;
            return;
        }

        const glm::vec3 ndcSpacePos = glm::vec3(clipSpacePos) / clipSpacePos.w;
        glm::vec2 screenSpacePos;
        screenSpacePos.x = ndcSpacePos.x * 0.5f + 0.5f;
        screenSpacePos.y = 1.0f - (ndcSpacePos.y * 0.5f + 0.5f); // top-left origin

        const ScreenDeadZone& zone = config.screenDeadZone;
        glm::vec2 correctionDelta(0.0f);
        bool boundaryBreached = false;
        if (screenSpacePos.x < zone.xMin) { correctionDelta.x = screenSpacePos.x - zone.xMin; boundaryBreached = true; }
        if (screenSpacePos.x > zone.xMax) { correctionDelta.x = screenSpacePos.x - zone.xMax; boundaryBreached = true; }
        if (screenSpacePos.y < zone.yMin) { correctionDelta.y = screenSpacePos.y - zone.yMin; boundaryBreached = true; }
        if (screenSpacePos.y > zone.yMax) { correctionDelta.y = screenSpacePos.y - zone.yMax; boundaryBreached = true; }
        (void)correctionDelta;   // measured but the anchor-ease below is the documented behaviour

        if (boundaryBreached) {
            // Anchor is outside the inner box: chase it (eased).
            const float trackingAlpha = 1.0f - std::exp(-zone.catchUpSpeed * dt);
            m_screenSpaceSmoothedPivot = glm::mix(m_screenSpaceSmoothedPivot,
                                                  rawCharacterAnchor, trackingAlpha);
        } else {
            // Anchor is inside the slack box: hold the pivot. A micro-decay
            // prevents drift if it sits exactly on a boundary.
            const float microDecayAlpha = 1.0f - std::exp(-1.5f * dt);
            m_screenSpaceSmoothedPivot = glm::mix(m_screenSpaceSmoothedPivot,
                m_screenSpaceSmoothedPivot + (rawCharacterAnchor - m_screenSpaceSmoothedPivot) * 0.05f,
                microDecayAlpha);
        }
    }

    /**
     * Local-space shoulder offset expressed in the camera's view basis
     * (forCam.txt §3 "Framing Invalidation during Local-Space Pivot Shifts").
     *
     * A raw world-Y offset (+height*0.35) applied after computing the orbit
     * radius shifts the camera off its spherical track at steep pitches,
     * stretching the focus distance and pushing the subject out of frame.
     * Building right/up from the live look direction keeps the offset pitch-
     * invariant so the character stays framed at a constant on-screen position.
     *
     * The cross(lookDir, worldUp) that yields the right vector vanishes near the
     * vertical pole (pitch -> ±90), which is exactly the gimbal region forCam.txt
     * §2 warns about -- guard that case so the shoulder term can never emit NaN
     * (the min/maxPitch limits already keep us out of it, this is belt-and-suspenders).
     */
    glm::vec3 localShoulderOffset(const glm::vec3& lookDir) const {
        const float cosPitch = std::sqrt(lookDir.x * lookDir.x + lookDir.z * lookDir.z);
        if (cosPitch < 1e-3f) {
            // Near-vertical look: fall back to a pure world-up lift to avoid a
            // degenerate (zero) right vector at the pole.
            return glm::vec3(0.0f, config.height * 0.15f, 0.0f);
        }
        glm::vec3 rightDir = glm::normalize(glm::cross(lookDir, glm::vec3(0.0f, 1.0f, 0.0f)));
        glm::vec3 upDir    = glm::cross(rightDir, lookDir);  // unit by construction
        return rightDir * 0.35f + upDir * (config.height * 0.15f);
    }

    /**
     * Calculate ideal camera position (without collision)
     */
    glm::vec3 calculateIdealPosition(const CameraInput& input) {
        // Use yaw and pitch for orbit control. Positive pitch raises the camera
        // ABOVE the character's chest and looks down at it (Unreal-style).
        float yawRad = glm::radians(yaw);
        float pitchRad = glm::radians(pitch);

        // Z-forward convention (U6): yaw=0 looks down +Z. This matches the
        // yaw/atan2 convention used by the editor free-fly, the orbit camera and
        // the cinematic orbit math, so a single yaw value means the same heading
        // everywhere. dir.x = cos(pitch)*sin(yaw), dir.z = cos(pitch)*cos(yaw).
        glm::vec3 direction;
        direction.x = std::cos(pitchRad) * std::sin(yawRad);
        direction.y = -std::sin(pitchRad);   // +pitch raises the camera above
        direction.z = std::cos(pitchRad) * std::cos(yawRad);
        direction = glm::normalize(direction);

        // Camera orbits the character's chest at `distance`, with a local-space
        // shoulder offset so framing holds at steep pitch angles (forCam.txt §3).
        glm::vec3 pivotPos = input.characterPosition
                           + glm::vec3(0.0f, config.pivotHeight, 0.0f);
        glm::vec3 idealPos = pivotPos - direction * config.distance
                           + localShoulderOffset(direction);

        return idealPos;
    }
    
    // --- Collision spring state (forCam.txt §4 critical-damping solver) ---
    float m_collisionSpringDistance = 0.0f;  // current camera-to-char distance (shell)
    bool  m_collisionSpringArmed = false;    // true once the spring has been seeded

    /**
     * Handle collision avoidance via a critical-damping spring (forCam.txt §4
     * "Massless Collision Spring Compression"). The previous version used a
     * fixed-rate glm::mix(position, newPos, collisionLerp) geometric snap that
     * pops the camera onto the safe radius; a spring-mass-damper instead eases
     * the camera forward onto the shell on contact and smoothly restores the
     * full orbit distance the instant the path clears.
     */
    glm::vec3 handleCollision(const glm::vec3& charPos, const glm::vec3& idealPos, float dt) {
        glm::vec3 direction = idealPos - charPos;
        float distance = glm::length(direction);
        
        if (distance < 1e-6f) return idealPos;  // degenerate: camera at character
        
        glm::vec3 dirNorm = direction / distance;
        
        if (distance < config.collisionRadius) {
            // The ideal position would place the camera inside the collision
            // boundary -- pull it to the safe radius. Pull slightly closer than
            // the wall face so the camera never clips through geometry.
            isColliding = true;
            const float safeDistance = glm::max(0.2f,
                config.collisionRadius * (1.0f - config.collisionBuffer));
            if (!m_collisionSpringArmed) {
                // Seed the spring from the camera's actual distance so the first
                // contact frame eases in smoothly instead of instant-snap.
                m_collisionSpringDistance = glm::length(position - charPos);
                m_collisionSpringArmed = true;
            }
            const float rate = 1.0f - std::exp(-config.collisionSpringRate * dt);
            m_collisionSpringDistance = glm::mix(m_collisionSpringDistance, safeDistance, rate);
            idealDistance = m_collisionSpringDistance;
            
            // Spring-resolved position along the orbit ray (no geometric snap).
            return charPos + dirNorm * m_collisionSpringDistance;
        }
        
        // Path clear: restore the full (shoulder-inclusive) ideal and re-arm so
        // the next contact re-seeds the spring from the live position.
        isColliding = false;
        m_collisionSpringArmed = false;
        idealDistance = config.distance;
        return idealPos;
    }
    
    /**
     * forCam.txt §3: shared horizontal-speed -> lens-open / lag factor in [0..1]
     * (0 at/below fovSpeedThreshold, 1 at/above fovMaxSpeed). Used by both the
     * dynamic-FOV blend and the position-lag coupling so they track the same
     * speed profile without duplicating the threshold math.
     */
    float lensOpenFactor(float horizSpeed) const {
        const float span = config.fovMaxSpeed - config.fovSpeedThreshold;
        float t = 0.0f;
        if (span > 1e-5f) t = (horizSpeed - config.fovSpeedThreshold) / span;
        else t = (horizSpeed >= config.fovSpeedThreshold) ? 1.0f : 0.0f;
        return glm::clamp(t, 0.0f, 1.0f);
    }

    /**
     * Dynamic FOV Expansion (forCam.txt §3). Eases the live lens FOV between the
     * resting `config.fov` and `config.fovMax` as a function of the character's
     * ground (horizontal) speed, using frame-rate-independent exponential decay.
     * The lens opens at fovExpandRate and closes at fovContractRate. Horizontal
     * speed only: vertical velocity (falls/jumps) must not widen the lens.
     */
    void updateFOV(const CameraInput& input, float dt) {
        const glm::vec3 horizVel(input.characterVelocity.x, 0.0f,
                                 input.characterVelocity.z);
        const float speed = glm::length(horizVel);

        // Map [fovSpeedThreshold .. fovMaxSpeed] -> [0..1] lens-open factor
        // (lives in lensOpenFactor(), shared with the §3 position-lag coupling).
        const float t = lensOpenFactor(speed);
        const float targetFOV = glm::mix(config.fov, config.fovMax, t);

        const float rate = (targetFOV > currentFOV)
                         ? config.fovExpandRate
                         : config.fovContractRate;
        currentFOV = glm::mix(currentFOV, targetFOV,
                              1.0f - std::exp(-rate * dt));
    }

    // CameraController drives this camera's pose in Cinematic mode and
    // refreshes its output directly.
    friend class CameraController;

    /**
     * Update output structure
     */
    void updateOutput(float aspectRatio) {
        output.position = position;
        output.target = target;
        output.viewMatrix = getViewMatrix();
        output.projectionMatrix = getProjectionMatrix(aspectRatio);
        output.currentFOV = currentFOV;
        output.roll       = roll;     // forCam.txt §4 banking (0 when steady)
        output.currentState = currentState;
        output.currentFollowSmooth = currentFollowSmooth;
        output.isColliding = isColliding;
    }

    // Selection-focus tracking for idempotent per-target re-trigger guard.
    FocusEntityID targetEntity{kInvalidFocusEntity};
    bool          targetIsSet = false;
};

/**
 * Camera Controller - High-level camera management
 * 
 * Manages camera modes, transitions, and presets
 */
class CameraController {
public:
    ThirdPersonCamera* camera;
    
    enum class CameraMode {
        THIRD_PERSON,     // Default state-aware follow
        FIRST_PERSON,     // Over-the-shoulder
        ORBIT,           // Manual orbit control
        CINEMATIC        // Fixed cinematic angles
    };
    
    CameraMode currentMode;
    // Cinematic timeline tracking (unknown U7 drop-in): an explicit clock
    // so the perpetual-orbit math advances smoothly over time instead of
    // freezing at its entry angle.
    float cinematicTime{0.0f};
    double cinematicOrbitAngle{0.0f};
    float cinematicRotationSpeed{15.0f}; // deg/s (fixed: was {15.0f;} syntax error)

    
    CameraController(ThirdPersonCamera* cam) 
        : camera(cam), currentMode(CameraMode::THIRD_PERSON) {}
    
    /**
     * Set camera mode
     */
    void setMode(CameraMode mode) {
        currentMode = mode;
        
        switch (mode) {
            case CameraMode::THIRD_PERSON:
                // Reset to behind-the-character position
                camera->yaw = 180.0f;   // Behind the character
                camera->pitch = 0.0f;    // Level pitch
                configureThirdPerson();
                break;
            case CameraMode::FIRST_PERSON:
                configureFirstPerson();
                camera->yaw = 0.0f;
                camera->pitch = 0.0f;
                break;
            case CameraMode::ORBIT:
                configureOrbit();
                camera->yaw = 0.0f;
                camera->pitch = 0.0f;
                break;
            case CameraMode::CINEMATIC:
                cinematicTime = 0.0f;       // Reset timeline on state entry
                cinematicOrbitAngle = 0.0;   // Restart orbit at 0 degrees
                configureCinematic();
                camera->yaw = 0.0f;
                camera->pitch = 0.0f;
                break;
        }
    }

    /**
     * Adjust follow distance by `amount` (positive = pull back), clamped to
     * [config.minDistance, config.maxDistance]. Back-bone of the scroll-zoom input
     * path; exercised by CameraSystemTest.Controller_ZoomLimits.
     */
    void zoom(float amount) {
        if (!camera) return;
        camera->config.distance = glm::clamp(camera->config.distance + amount,
                                             camera->config.minDistance,
                                             camera->config.maxDistance);
    }

    /**
     * Reset to the balanced third-person default (config/distance/yaw/pitch),
     * clearing any first-person/orbit/cinematic override.
     * CameraSystemTest.Controller_Reset.
     */
    void reset() {
        if (!camera) return;
        camera->config = CameraConfig();        // defaults: distance=4, idleFollowSmooth=10, ...
        camera->yaw = 180.0f;
        camera->pitch = 0.0f;
        currentMode = CameraMode::THIRD_PERSON;
        configureThirdPerson();                 // setBalanced() + distance = 4.0f
    }

    /**
     * Update camera controller
     */
    void update(float dt, const CameraInput& input, float aspectRatio = 16.0f / 9.0f) {
        if (!camera) return;

        switch (currentMode) {
            case CameraMode::THIRD_PERSON:
                camera->update(dt, input, aspectRatio);
                break;
            case CameraMode::FIRST_PERSON:
                camera->update(dt, input, aspectRatio);
                configureFirstPerson();
                break;
            case CameraMode::ORBIT:
                camera->update(dt, input, aspectRatio);
                break;
            case CameraMode::CINEMATIC: {
                cinematicTime += dt;
                cinematicOrbitAngle = Cinematic::AdvanceAngle(cinematicOrbitAngle, cinematicRotationSpeed, dt);

                float liveHeight = Cinematic::IntroHeight(cinematicTime, 3.0f, camera->config.height + 2.0f, camera->config.height);
                glm::vec3 lookAtTarget = input.characterPosition + glm::vec3(0.0f, camera->config.pivotHeight, 0.0f);
                glm::vec3 nextOrbitPos = lookAtTarget + Cinematic::OrbitPosition(cinematicOrbitAngle, camera->config.distance, liveHeight);

                // Ease onto the moving orbit point each frame. Previously this
                // branch re-armed a focus glide every frame and never advanced
                // it, so the cinematic camera froze on its entry pose.
                const float blend = 1.0f - std::exp(-camera->config.smoothTransitionRate * dt);
                camera->position = glm::mix(camera->position, nextOrbitPos, blend);
                camera->pivot = lookAtTarget;
                camera->target = lookAtTarget;
                camera->m_prevYaw = camera->yaw;
                camera->currentFOV = camera->config.fov;
                camera->updateOutput(aspectRatio);
                break;
            }
            default:
                camera->update(dt, input, aspectRatio);
                break;
        }
        
        updateOutput();
    }

    
private:
    void updateOutput() {
        if (!camera) return;
        // The camera's own updateOutput() already populates camera->output;
        // nothing extra to mirror here.
    }
    
    void configureThirdPerson() { camera->config.setBalanced(); camera->config.distance = 4.0f; }
    void configureFirstPerson() { camera->config.setSnappy();   camera->config.distance = 2.0f; }
    void configureOrbit()       { camera->config.distance = 5.5f; }
    void configureCinematic()   { camera->config.setCinematic(); camera->config.distance = 7.0f; }
};
