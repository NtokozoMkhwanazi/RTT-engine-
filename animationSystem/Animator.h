#pragma once

#include "AnimationProfileAnalyzer.h"
#include <glad/glad.h>

#include <glm/glm.hpp>
#include <vector>
#include <string>
#include <map>
#include <functional>
#include <set>
#include <memory>
#include <cstdint>

#include "Animation.h"
#include "../shaderSystem/Shader.h"
#include "../boneSystem/Skeleton.h"
#include "BoneMatrixBuffer.h"

// (free) world-space rotation that orients a +Y-up foot to a ground normal (flat
// ground -> identity; slope -> hug-the-surface tilt). Declared here so the foot-IK
// terrain alignment (todo Part 3, Option A) and its unit tests can call it.
glm::quat ComputeFootTiltQuat(const glm::vec3& groundNormal,
                              const glm::vec3& footUp = glm::vec3(0.0f, 1.0f, 0.0f));

// Kalman filter state for adaptive ground-normal smoothing (Fix 1 from
// updated todo: eliminates sub-pixel terrain raycast flutter at idle).
struct NormalKalmanState {
    glm::vec3 x = glm::vec3(0.0f, 1.0f, 0.0f); // Filtered output normal
    glm::vec3 P = glm::vec3(0.1f);              // Error covariance
    float Q = 0.002f;                           // Process noise covariance
    float R = 0.08f;                            // Measurement noise covariance
};

class Animator
{
public:
    Animator(const Skeleton *skeleton);
    ~Animator();

    void Play(Animation *animation);
    void BlendTo(Animation *animation, float duration);
    void BlendToAt(Animation *animation, float time, float duration);
    void BlendToWithWeight(Animation *animation, float targetWeight, float duration);
    void BlendTwoAnimations(Animation *anim1, float weight1, Animation *anim2, float weight2, float dt);
    void AddAnimationLayer(Animation *animation, float weight = 1.0f, float blendDuration = 0.3f);
    
    // Time control
    void SetCurrentTime(float time);
    // Rewind: reset the current animation time to the start (0.0f)
    void Rewind() { SetCurrentTime(0.0f); }
    float GetCurrentTime() const { return animatorTime; }

    void Update(float dt);
    // Re-evaluate the skeleton hierarchy with the IK rotations just computed
    // by UpdateFootIK, so the visual pose matches the IK solve in the SAME
    // frame (no 1-frame lag). Called by AnimatedCharacter after UpdateFootIK.
    void RevalidateIK();

    // ---- PELVIS HEIGHT ADJUSTMENT (knee-bend fix) ----
    // When a planted foot target is below the animated ankle (e.g. walking
    // down a step), the analytical two-bone solver clamps the reach to max
    // leg length and shoves the residual into the ankle offset — this
    // visibly STRETCHES the leg and makes the knee bend look unnatural.
    // The pelvis adjuster measures how far each leg is from fully reaching
    // its target, then drops the Hips bone (propagates down the leg chain)
    // so the knee bend carries the foot down instead. Run AFTER bone eval,
    // BEFORE UpdateFootIK, using the previous frame's IK targets.
    void CalculatePelvisAdjustment(float dt, const glm::mat4& modelMatrix);
    // Set the model matrix used by the clean reference pass inside Update()
    // so CalculatePelvisAdjustment can transform bone positions to world space.
    void SetModelMatrix(const glm::mat4& mm) { latestModelMatrix = mm; }
    // NOTE: UpdateFootIK is the single owner of leg IK (plant detection, lock
    // state, pelvis drop, two-bone solve, foot tilt). Callers only set the
    // model matrix, terrain, floor, world scale and ground speed.
    // Clear the per-leg rest-damping history (call when a foot unlocks/swings)
    // so the next plant does not blend from a stale solved rotation.
    void ResetLegIKDamping(bool isLeftLeg);
    float getPelvisDropY() const { return currentPelvisDropY; }
    float getLeftLegReach()  const { return dynamicLeftLegLength;  }
    float getRightLegReach() const { return dynamicRightLegLength; }
    float getIKWorldScale()  const { return ikWorldScale; }
    const glm::mat4& getModelMatrix() const { return latestModelMatrix; }

    void UploadToTexture(GLuint texID);
    void Upload(Shader &shader);

    // -------- FOOT LOCKING / IK --------
    void AddIKOffset(int bone, const glm::vec3 &offset, float weight);
    bool IsFootPlanted(int bone) const;
    bool IsCharacterGrounded() const;  // Check if character has at least one foot planted
    glm::vec3 GetBoneWorldPosition(int bone, const glm::mat4 &modelMat) const;

    // -------- FOOT IK SYSTEM --------
    struct FootIKSettings {
        bool enabled = false;
        float floorHeight = 0.0f;
        float ikStrength = 1.0f;
        float footLockBlend = 15.0f;     // Foot-lock weight ramp rate (1/s). Must engage within a
                                          // single stance (~0.4s walk) so lockWeight saturates to 1.0
                                          // and the two-bone knee bend + ankle offset fire at full
                                          // strength — 0.8 (1.25s) never saturated mid-step, leaving
                                          // the knees ~30-50% bent and the legs sagging behind the body.
                                          // 15 locks in ~4 frames (knee bends in smoothly, no pop)
                                          // while staying well inside a stance.
        float footLockReleaseSpeed = 2.0f;
        // ---- Plant / release thresholds (world metres, metres per frame) ----
        // UpdateFootIK used to hard-code these inside the solver. They are
        // guesses for a 1.8 m character at scale 0.7. Tune them live in the
        // editor (Live Foot/Leg IK Tuning) per character height / scale.
        float nearFloorAbove = 0.15f;     // max foot height above ground to plant
        float nearFloorBelow = 0.10f;     // max foot depth below ground to plant
        float plantSpeedMoving = 0.08f;   // per-frame foot move allowed while moving
        float plantSpeedIdle = 0.05f;     // per-frame foot move allowed at standstill
        float liftReleaseMoving = 0.12f;  // per-frame rise that lifts a locked foot while moving
        float liftReleaseIdle = 0.08f;    // ... at standstill
        float liftSpeedRelease = 0.25f;   // per-frame foot move that lifts a locked foot while moving
        float pelvisReachFactor = 0.95f;  // pelvis starts sinking above this reach ratio
        float overStrideReachFactor = 0.96f; // locked foot released above this leg reach ratio
        float overStrideMargin = 0.02f;   // extra margin (m) before the over-stride release
        // Frames of SUSTAINED ground contact required before a foot is allowed
        // to lock. Kills the low-speed false-lock: a jog/crouch swing foot sits
        // within the nearFloor band and moves slowly (footSpeed < plant
        // threshold) just like a planting foot — without confirmation it locks
        // mid-swing, sticking the foot under a body that's already moving on
        // (legs "trail") and toggling on idle animation noise (jitter). 5
        // frames (~3 frames at 60fps) is far shorter than a real stance and
        // longer than a passing slow swing, so only a foot that is genuinely
        // settled on the ground locks.
        int footLockConfirmFrames = 8;
        int leftFootBone = -1;
        int rightFootBone = -1;
        int leftToeBone = -1;
        int rightToeBone = -1;
        // Two-bone knee bend: thigh (upLeg) + shin (leg) per leg, so the leg
        // bends at the knee toward the planted foot instead of stretching.
        int leftUpLegBone = -1;
        int rightUpLegBone = -1;
        int leftLegBone = -1;
        int rightLegBone = -1;
        float kneeBendWeight = 1.0f;  // 1 = full knee bend; 0 = ankle-translate only
        float ikKneeClampDeg = 175.0f; // don't hyperextend the knee past this (deg).
                                       // On flat ground an over-reach two-bone would
                                       // otherwise drive the knee to 180 (locked);
                                       // this keeps it in (0,pi) and ankleOffset finishes
                                       // the plant at floorY.
        // UE-style min knee angle (deg). The low floor (~20°) lets the leg bend
        // deeply to shorten and reach low / sloped targets via the knee instead
        // of stretching the ankleOffset. The iterative knee clamp in SolveLegIK
        // still honours the [ikMinKneeClampDeg, ikKneeClampDeg] band; on flat
        // ground the soft-extension damping keeps the knee near-straight, so
        // this floor is rarely hit while walking.
        float ikMinKneeClampDeg = 20.0f;
        // Unreal Engine-style leg profile (todo: "How UE Two-Bone IK eliminates
        // leg stretching"). bAllowStretching OFF by default -> non-elastic clamp
        // (bones never stretch past L1+L2; the foot->floor gap is absorbed by
        // the ankleOffset, capped at maxIKDistance). True scales bone lengths by
        // d/maxReach for a cartoony elastic stretch when the target is unreachable.
        bool bAllowStretching = false;
        // UE "Extension Damping" soft-limiting zone (5% of max leg length): as
        // the hip->target distance nears max reach it is eased toward maxReach
        // with an exponential curve, keeping a microscopic knee bend on flat
        // ground and killing the knee->180 snap/pop (worse at 70% scale).
        float softExtensionFactor = 0.05f;
        // Rest-state damping on the solver output rotations (10 Hz low-pass
        // envelope) to kill micro-vibration from ground-normal flutter when
        // the character is standing perfectly still. Bypassed during locomotion.
        bool restDampingEnabled = true;
    };

    // =========================================================================
    // FULL ANIMATION DEBUG / PROFILING (editor UI)
    // =========================================================================
    // Live telemetry for legs (hip -> knee -> ankle -> foot), hips/pelvis,
    // spine/cervical stabilisation and arms/hands, plus per-stage timings.
    struct LegDebugInfo {
        bool valid = false;
        bool locked = false;
        float lockWeight = 0.0f;
        int contactConfirm = 0;
        glm::vec3 hipWorld{0.0f};
        glm::vec3 kneeWorld{0.0f};
        glm::vec3 ankleWorld{0.0f};
        glm::vec3 targetWorld{0.0f};
        glm::vec3 legAxis{0.0f, -1.0f, 0.0f}; // normalized hip -> ankle axis (world)
        float thighLen = 0.0f;
        float shinLen = 0.0f;
        float totalLen = 0.0f;
        float hipToTarget = 0.0f;
        float reachRatio = 0.0f;        // hipToTarget / totalLen
        float reachDeficit = 0.0f;      // metres past max reach (stretch driver)
        float kneeDeg = 0.0f;           // rendered knee angle (180 = straight)
        float kneeMinDeg = 999.0f;
        float kneeMaxDeg = 0.0f;
        float kneeDeltaDeg = 0.0f;      // per-frame change (jitter / oscillation)
        float axisDeltaDeg = 0.0f;      // per-frame change of hue leg axis
        float ankleDeltaM = 0.0f;       // per-frame rendered ankle movement
        float thighIkDeg = 0.0f;        // solved thigh swing (IK)
        float shinIkDeg = 0.0f;         // solved shin swing (IK)
        float ankleOffsetModel = 0.0f;  // residual translate (model units)
        float ankleOffsetWorldM = 0.0f; // residual translate (world metres)
        float plantedErrorM = 0.0f;     // rendered ankle vs plant target
        float footSpeedMps = 0.0f;      // rendered foot speed
        float groundHeight = 0.0f;
        bool solveOk = false;
        bool reachClamped = false;
        bool softLimited = false;
        float solveD = 0.0f;
        float solveMaxReach = 0.0f;
        bool dampingActive = false;
        float dampingFactor = 0.0f;
        float dampingLagDeg = 0.0f;     // solved-vs-damped rotation lag
        bool hitIKLimit = false;        // reached max reach or ankle budget this frame
        // Accumulated counters (reset from UI).
        int stretchFrames = 0;
        int jitterFrames = 0;
        int limitHitFrames = 0;
        int solveCalls = 0;
        float worstStretchM = 0.0f;
        float worstKneeDeltaDeg = 0.0f;
    };

    struct ArmDebugInfo {
        bool valid = false;
        glm::vec3 shoulderWorld{0.0f};
        glm::vec3 elbowWorld{0.0f};
        glm::vec3 handWorld{0.0f};
        float elbowDeg = 0.0f;          // 180 = straight
        float elbowDeltaDeg = 0.0f;
        float armReachRatio = 0.0f;     // shoulder->hand / (L1 + L2)
        float handSpeedMps = 0.0f;
        float handDeltaM = 0.0f;
        float handAngularVelDeg = 0.0f;
        float handJitterDeg = 0.0f;
        int solveCalls = 0;
    };

    struct AnimationDebugProfile {
        static constexpr int kHistorySize = 180;

        // ---- stage timings (ms, last frame) ----
        float updateMs = 0.0f;
        float rawEvalMs = 0.0f;
        float finalEvalMs = 0.0f;
        float pelvisMs = 0.0f;
        float revalidateMs = 0.0f;
        float footIKMs = 0.0f;
        float solveLegIKMs = 0.0f;
        int   evalCalls = 0;
        int   evalCacheHits = 0;
        int   solveLegIKCalls = 0;
        int   revalidateCalls = 0;
        float dt = 0.0f;

        // ---- general animation state ----
        int boneCount = 0;
        int activeLayers = 0;
        float currentTime = 0.0f;
        float rootMotionSpeed = 0.0f;
        bool cacheValid = false;
        bool cachingEnabled = false;
        bool footIKEnabled = false;
        bool nanDetected = false;
        float characterHeightM = 0.0f;
        float pelvisDropCap = 0.0f;

        // ---- legs ----
        LegDebugInfo leftLeg;
        LegDebugInfo rightLeg;

        // ---- hips / pelvis / spine / cervical ----
        bool hipsValid = false;
        glm::vec3 hipsWorld{0.0f};
        float hipsHeightWorld = 0.0f;
        float pelvisDropY = 0.0f;
        float pelvisDropVel = 0.0f;
        float pelvisDampingRate = 0.0f;
        float pelvisDampingAlpha = 0.0f;
        float hipsAngularVelDeg = 0.0f;
        float hipsJitterM = 0.0f;
        bool spineValid = false;
        float spineBendDeg = 0.0f;
        float spineAngularVelDeg = 0.0f;
        float spineJitterDeg = 0.0f;
        bool cervicalValid = false;
        float cervicalBendDeg = 0.0f;
        float cervicalAngularVelDeg = 0.0f;
        float cervicalJitterDeg = 0.0f;
        float restDampingStandstill = 0.0f;

        // ---- arms / hands ----
        ArmDebugInfo leftArm;
        ArmDebugInfo rightArm;

        // ---- rolling history for oscilloscope charts ----
        float histKneeL[kHistorySize] = { 0.0f };
        float histKneeR[kHistorySize] = { 0.0f };
        float histReachL[kHistorySize] = { 0.0f };
        float histReachR[kHistorySize] = { 0.0f };
        float histAnkleOffsetL[kHistorySize] = { 0.0f };
        float histAnkleOffsetR[kHistorySize] = { 0.0f };
        float histPelvisDrop[kHistorySize] = { 0.0f };
        float histSpineVel[kHistorySize] = { 0.0f };
        float histCervicalVel[kHistorySize] = { 0.0f };
        float histElbowL[kHistorySize] = { 0.0f };
        float histElbowR[kHistorySize] = { 0.0f };
        int histHead = 0;   // next write index
        int histCount = 0;  // filled samples (<= kHistorySize)
    };

    struct AnimationBenchmarkResult {
        int iterations = 0;
        int boneCount = 0;
        float evalAvgMs = 0.0f, evalMinMs = 0.0f, evalMaxMs = 0.0f;
        float solveIKAvgMs = 0.0f, solveIKMinMs = 0.0f, solveIKMaxMs = 0.0f;
        float revalidateAvgMs = 0.0f, revalidateMinMs = 0.0f, revalidateMaxMs = 0.0f;
        float frameAvgMs = 0.0f, frameMinMs = 0.0f, frameMaxMs = 0.0f;
        float updateAvgMs = 0.0f;
        bool  valid = false;
    };

    const AnimationDebugProfile& GetDebugProfile() const { return debugProfile; }
    void ResetDebugProfile();

    // Height-scaled IK caps (character height in world metres). When unset (0),
    // the configured values are used as-is (headless/unit-test default).
    void SetCharacterHeight(float heightMeters);
    float GetCharacterHeight() const { return characterHeightM; }
    float GetHeightScale() const;
    float GetPelvisDropCap() const;   // effective pelvis drop cap (world m)

    // CSV profile recorder: keeps a rolling ring of the last ~60 s of samples.
    int SaveProfileCSV(const std::string& path, float lastSeconds = 5.0f) const;
    int GetProfileSampleCount() const;
    float GetProfileBufferedSeconds() const;
    // Copy samples in chronological order. lastSeconds <= 0 returns all.
    std::vector<AnimationProfileSample> GetProfileSamples(float lastSeconds = -1.0f) const;

    // Clear per-leg solver telemetry (reach clamp / ankle residual / damping)
    // for a leg that is NOT solved this frame. Without it the debug profile and
    // CSV keep reporting the last solve's reach_clamped/ankle residual while the
    // foot is swinging or the pose is pure animation.
    void ClearLegSolveTelemetry(bool isLeftLeg);
    // Measures animated pose evaluation, two-bone leg IK and revalidation in
    // isolation. Restores all live IK/cache state afterwards.
    AnimationBenchmarkResult RunBenchmark(int iterations = 200);
    // Refreshes the profile from the current final bone matrices.
    void CaptureDebugProfile() const;

    void SetFootIKEnabled(bool enabled);
    void SetFootIKSettings(const FootIKSettings& settings);
    void SetFloorHeight(float height);
    // Per-foot terrain heightmap (world x,z -> y). Drives the ground-normal foot
    // tilt so heels/toes hug slopes (todo Part 3, Option A). Nil = flat foot.
    void SetTerrainHeightFn(const std::function<float(float,float)>& fn);
    // Public terrain-normal sampler (moved from free-fn to expose for the
    // MotionMatcher foot-tilt pass). Returns world-space surface normal.
    static glm::vec3 SampleTerrainNormal(const std::function<float(float,float)>& fn,
                                         const glm::vec3& worldPos, float eps = 0.5f);
    // Adaptive 1-D Kalman filter for ground normals (Fix 1). Filters raw
    // terrain raycast normals to kill idle-state sub-pixel flutter while
    // automatically scaling back filtering during fast movement.
    glm::vec3 FilterGroundNormal(const glm::vec3& rawMeasurement,
                                 bool isLeftLeg, float dt);
    void SetIKWorldScale(float scale);
    void SetFootBones(int leftFoot, int rightFoot, int leftToe = -1, int rightToe = -1,
                      int leftUpLeg = -1, int rightUpLeg = -1,
                      int leftLeg = -1, int rightLeg = -1);
    void UpdateFootIK(float dt, const glm::mat4& modelMatrix, bool isMoving = false);  // isMoving disables foot lock
    // Character ground speed (m/s) published by whoever drives the solve
    // (MotionMatcher or UpdateFootIK). SolveLegIK's rest-state damping is only
    // meant for a true standstill; without this it also filtered walk/jog
    // solves, lagging the leg several frames behind a moving plant while the
    // ankle offset (unfiltered) stretched to cover the gap.
    void SetLegIKMotionSpeed(float metersPerSecond) { ikMotionSpeed = metersPerSecond; }
    // Dynamic leg reach metrics used by the MotionMatcher pelvis-damping pass
    // (Fix 2 from updated todo). Returns L1+L2 in model units for each leg.
    float GetLeftLegMaxReach() const;
    float GetRightLegMaxReach() const;
    // Analytical two-bone knee bend: swings the thigh (about the hip) and the
    // shin (about the knee) so the ankle reaches targetWorld without stretching
    // the leg. Out params are LOCAL-frame matrices to apply via the ikRotation
    // path (rotation then translate) and a residual ankle translate for exact
    // floor contact. Returns false if the solve is degenerate (bones missing).
    bool SolveLegIK(int thighBone, int shinBone, int ankleBone,
                    const glm::mat4& modelMatrix, const glm::vec3& targetWorld,
                    glm::mat4& outThighRot, glm::mat4& outShinRot,
                    glm::vec3& outAnkleOffsetModel,
                    glm::vec3& outAnkleWorldEnd,     // ankle world pos after the knee rotation (pre-translate)
                    glm::vec3& outKneeWorldEnd)     // knee world pos after the knee rotation
                    const;

    // Debug wrapper that logs when the knee angle drops below 170°
    bool DebugSolveLegIK(int thighBone, int shinBone, int ankleBone,
                         const glm::mat4& modelMatrix, const glm::vec3& targetWorld,
                         glm::mat4& outThighRot, glm::mat4& outShinRot,
                         glm::vec3& outAnkleOffsetModel,
                         glm::vec3& outAnkleWorldEnd, glm::vec3& outKneeWorldEnd) const;

    void DebugDrawFootIK();  // Call after rendering to debug

    glm::vec3 ConsumeRootMotion();

    // Root motion control - lock root bone position to prevent sliding
    void SetRootMotionEnabled(bool enabled) { rootMotionEnabled = enabled; }
    bool IsRootMotionEnabled() const { return rootMotionEnabled; }
    void SetLockRootPosition(bool lock) { lockRootPosition = lock; }
    bool IsRootPositionLocked() const { return lockRootPosition; }

    const std::vector<glm::mat4> &GetFinalBoneMatrices() const;
    // Non-owning skeleton this animator was built from (debug/profiling only).
    const Skeleton* GetSkeleton() const { return skeleton; }

    // =========================================================================
    // BONE MATRIX BUFFER (UBO/SSBO) - PREFERRED METHOD
    // =========================================================================
    
    /**
     * Initialize bone buffer for fast matrix uploads
     * Auto-selects UBO (<=120 bones) or SSBO (>120 bones)
     * 
     * @param maxBones Maximum bone capacity (default 120)
     * @param config Configuration options (preferSSBO for crowds)
     * @return true if successful
     */
    bool InitializeBoneBuffer(size_t maxBones = 120, const BoneBufferConfig& config = BoneBufferConfig());
    
    /**
     * Update bone buffer with current matrices
     * 
     * @return true if successful
     */
    bool UpdateBoneBuffer();
    
    /**
     * Bind bone buffer to shader
     * 
     * @param bindingPoint Binding point (default 0)
     */
    void BindBoneBuffer(GLuint bindingPoint = 0) const;
    
    /**
     * Check if bone buffer is available
     */
    bool HasBoneBuffer() const { return boneBuffer != nullptr && boneBuffer->IsInitialized(); }
    // forUI.txt Anim Block 3: exposes the live skinning vertex buffer handle
    // for VRAM-interface / bone-limit telemetry.
    BoneMatrixBuffer* GetBoneBuffer() { return boneBuffer.get(); }
    const BoneMatrixBuffer* GetBoneBuffer() const { return boneBuffer.get(); }
    
    /**
     * Get bone buffer statistics
     */
    void PrintBoneBufferStats() const;
    
    // =========================================================================
    // DEPRECATED: Old bone upload methods (use BoneBuffer instead)
    // =========================================================================
    
    [[deprecated("Use InitializeBoneBuffer() instead")]]
    bool InitializeBoneUBO(size_t maxBones = 120) { return InitializeBoneBuffer(maxBones); }
    
    [[deprecated("Use UpdateBoneBuffer() instead")]]
    bool UpdateBoneUBO() { return UpdateBoneBuffer(); }
    
    [[deprecated("Use BindBoneBuffer() instead")]]
    void BindBoneUBO(GLuint bindingPoint = 0) const { BindBoneBuffer(bindingPoint); }
    
    [[deprecated("Use HasBoneBuffer() instead")]]
    bool HasBoneUBO() const { return HasBoneBuffer(); }
    
    [[deprecated("Use PrintBoneBufferStats() instead")]]
    void PrintBoneUBOStats() const { PrintBoneBufferStats(); }

    // Animation blending utilities
    void SetAnimationWeight(int layerIndex, float weight);
    void RemoveAnimationLayer(int layerIndex);
    int GetActiveAnimationCount(void) const { return (int)activeAnimations.size(); }

    // Animation state queries (for testing and debugging)
    Animation* GetCurrentAnimation() const;
    int GetActiveAnimationLayerCount() const { return (int)activeAnimations.size(); }
    struct AnimationLayer;
    const AnimationLayer* GetActiveLayer(int index) const;
    float GetActiveAnimationTime(int layerIndex = 0) const;

    // Animation Events
    struct AnimationEventTrigger {
        Animation* animation;
        float time;
        std::string eventName;
        std::function<void()> callback;  // Custom callback function
        bool triggered = false;          // Whether this event has been triggered in current cycle
        bool repeatable = true;          // Whether this event can trigger multiple times
        
        bool operator<(const AnimationEventTrigger& other) const {
            if (animation != other.animation) return animation < other.animation;
            if (time != other.time) return time < other.time;
            return eventName < other.eventName;
        }
    };
    
    using AnimationEventCallback = std::function<void(const std::string&)>;
    void RegisterAnimationEvent(Animation* animation, float time, const std::string& eventName);
    void RegisterAnimationEventWithCallback(Animation* animation, float time, const std::string& eventName, std::function<void()> callback);
    void SetAnimationEventCallback(const AnimationEventCallback& callback);
    void UnregisterAnimationEvent(Animation* animation, float time, const std::string& eventName);
    void ClearAnimationEvents();
    void SetEventRepeatable(Animation* animation, const std::string& eventName, bool repeatable);
    
    // Enhanced layering system
    void SetLayerPriority(int layerIndex, int priority);
    void SetLayerAdditive(int layerIndex, bool additive);
    void SetLayerBoneMask(int layerIndex, const std::vector<bool>& mask);
    void FadeInLayer(int layerIndex, float duration);
    void FadeOutLayer(int layerIndex, float duration);
    void EnableLayer(int layerIndex, bool enable);
    int GetLayerByAnimation(Animation* animation) const;
    
    // Advanced blending features
    enum class BlendType {
        LINEAR,
        ADDITIVE,
        DIRECTIONAL,
        MASKED
    };
    
    void SetLayerBlendType(int layerIndex, BlendType blendType);
    void SetDirectionalBlendParams(int layerIndex, const glm::vec2& direction, float angleThreshold = 45.0f);
    void SetUpperLowerBodySeparation(int layerIndex, bool upperBodyOnly = false, bool lowerBodyOnly = false);
    void CrossFadeBetweenLayers(int fromLayer, int toLayer, float duration);
    void SetLayerSyncPoint(int layerIndex, Animation* animation, float syncTime);
    
    // Animation retargeting
    Animation RetargetAnimationToSkeleton(const Animation& sourceAnim, const Skeleton& targetSkel, float scale = 1.0f);
    
    // Mixamo-specific retargeting with pose correction
    Animation RetargetMixamoAnimationToSkeleton(const Animation& sourceAnim, const Skeleton& targetSkel, float scale = 1.0f);
    
    // Normalize animation to standard pose (fix T-pose/A-pose issues)
    Animation NormalizeAnimation(const Animation& sourceAnim, const Skeleton& skeleton);
    
    // Animation Quality of Service
    enum class AnimationQualityLevel {
        HIGH,     // Full detail, all bones, full keyframe interpolation
        MEDIUM,   // Reduced keyframes, some bones may be simplified
        LOW,      // Minimal bones, heavily compressed
        VERY_LOW  // Only essential bones, maximum compression
    };
    
    void SetAnimationQuality(AnimationQualityLevel level);
    AnimationQualityLevel GetAnimationQuality() const { return qualityLevel; }
    void SetDistanceBasedLOD(float nearDist, float farDist);
    void SetBoneLODThreshold(int highDetailBones, int lowDetailBones);
    void UpdateAnimationLOD(const glm::vec3& viewerPosition, const glm::vec3& modelPosition);

    // Animation layer structure (public for testing)
    struct AnimationLayer
    {
        Animation *animation;
        float weight;
        float targetWeight;
        float blendProgress;
        float blendDuration;
        float time;
        float normalizedWeight;

        // Advanced layering features
        int priority = 0;                    // Higher priority layers blend over lower ones
        bool additive = false;               // Whether this layer is additive
        std::vector<bool> boneMask;          // Which bones this layer affects
        float fadeInDuration = 0.0f;         // Time to fade this layer in
        float fadeOutDuration = 0.0f;        // Time to fade this layer out
        bool enabled = true;                 // Whether this layer is currently enabled

        // Advanced blending features
        BlendType blendType = BlendType::LINEAR;
        glm::vec2 direction = glm::vec2(0.0f, 1.0f);  // Movement direction for directional blending
        float angleThreshold = 45.0f;                  // Threshold for directional blending
        bool upperBodyOnly = false;                    // Only affect upper body bones
        bool lowerBodyOnly = false;                    // Only affect lower body bones
        float syncTime = 0.0f;                         // Sync point for animation synchronization

        AnimationLayer(Animation *anim, float w, float dur)
            : animation(anim), weight(w), targetWeight(w), blendProgress(0.0f), blendDuration(dur), time(0.0f), normalizedWeight(1.0f) {}
    };

    // TRS structure for fast multi-layer blending (avoids matrix decompose/recompose)
    struct BoneTRS {
        glm::vec3 translation{0.0f};
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 scale{1.0f};
    };

private:
    // Animation Quality of Service
    AnimationQualityLevel qualityLevel = AnimationQualityLevel::HIGH;
    float lodNearDistance = 10.0f;
    float lodFarDistance = 30.0f;
    int highDetailBoneThreshold = 50;
    int lowDetailBoneThreshold = 20;
    bool lodEnabled = true;

private:
    const Skeleton *skeleton = nullptr;
    Animation *current = nullptr;
    Animation *next = nullptr;
    std::vector<AnimationLayer> activeAnimations;
    std::vector<AnimationLayer> queuedAnimations; // For smooth transitions

    std::vector<glm::vec3> m_BoneWorldPositions;

    float animatorTime = 0.0f;
    float blendTime = 0.0f;
    float blendDuration = 0.0f;

    glm::vec3 prevRootPos{0.0f};
    glm::vec3 rootMotionDelta{0.0f};
    bool hasPrevRoot = false;

    std::vector<glm::mat4> finalBoneMatrices;

public: // temporarily for debug purposes
    std::vector<glm::mat4> globalBoneMatrices;
    // Raw (no-IK) global bone matrices captured during the clean reference
    // pass in Update(). SolveLegIK uses these for the local-frame rotation
    // conversion (Rb⁻¹ * Rswing * Rb), since it needs the bone's NO-IK world
    // rotation as the base — NOT the with-IK matrices, which would bake in
    // stale IK and reintroduce the matrix-bleed jitter.
    std::vector<glm::mat4> rawGlobalBoneMatrices;
    // -------- FOOT STATE --------
    std::vector<glm::vec3> prevBoneWorldPos;
    std::vector<glm::vec3> currBoneWorldPos;
    // Raw (pristine, no-IK) bone world positions from the clean reference pass
    // in Update(). Saved so SolveLegIK can read stable joint positions without
    // the inverse-matrix reconstruction that introduced floating-point bleed.
    std::vector<glm::vec3> rawModelPositions;
    std::vector<glm::vec3> ikOffsets;  // per-bone LOCAL-frame translate (applied under the
                                       // bone's own rotation). SolveLegIK / MotionMatcher
                                       // de-rotate their world deltas into this frame.
    std::vector<glm::mat4> ikRotations;  // per-bone LOCAL-frame knee-bend rotations (two-bone IK)
    // Per-bone ground-normal tilt quat (foot bones only; identity elsewhere).
    // Set in UpdateFootIK per planted foot; applied to the ankle ikXform so feet
    // hug slopes (todo Part 3, Option A).
    std::vector<glm::quat> ikFootTilt;

    // -------- FOOT IK STATE --------
    FootIKSettings footIKSettings;
    struct FootIKState {
        glm::vec3 lockedPosition{0.0f};
        glm::vec3 targetPosition{0.0f};
        // Natural ankle-bone height above the floor at lock time (keeps the
        // ankle from being snapped to ground height and stretching the leg).
        float plantHeightOffset = 0.0f;
        glm::vec3 ankleOffset{0.0f};
        float lockWeight = 0.0f;  // 0 = fully unlocked, 1 = fully locked
        bool isLocked = false;
        float timeSinceLock = 0.0f;
        // Contact-confirmation counter for lock hysteresis (see footLockConfirmFrames).
        int contactConfirm = 0;
        // Over-stride release arming flag: set on release, re-armed only when the
        // hip returns within the leg's reach. This makes the release fire ONCE
        // per genuine over-reach instead of re-firing every frame while the body
        // is still past the foot (which churned the lock/unlock on sharp turns ->
        // the jitter / "quick turn messes up feet" symptom).
        bool overStrideArmed = true;
    };
    FootIKState leftFootIK;
    FootIKState rightFootIK;
    // Previous frame's RAW (no-IK, no-drop) foot world positions. Plant speed /
    // lift detection must measure the animation pose, not the drawn IK pose.
    glm::vec3 rawPrevFootWorldL{0.0f};
    glm::vec3 rawPrevFootWorldR{0.0f};
    bool rawPrevFootValid = false;

    // Kalman filter states for adaptive ground-normal smoothing (Fix 1)
    NormalKalmanState leftAnkleKalman;
    NormalKalmanState rightAnkleKalman;

private:                                  // temporarily
    bool debugForceIdentityScale = false; // Test if scale animation is corrupting legs

    // Bone Matrix Buffer (UBO/SSBO)
    std::unique_ptr<BoneMatrixBuffer> boneBuffer;

    // Animation Events
    std::set<AnimationEventTrigger> animationEvents;
    AnimationEventCallback eventCallback;

    // Animation blending improvements — the perf / compression / cache controls
    // below are exposed publicly so the editor Details-panel (forUI.txt) can
    // drive them live; the data members they mutate stay private.
public:
    void UpdateAnimationBlending(float dt);
    
    // Performance optimizations
    void SetCachingEnabled(bool enabled) { useCaching = enabled; }
    // forUI.txt Anim Block 3: readback for the "Freeze Immutable Evaluation Cache"
    // checkbox (the setter already exists above).
    bool IsCachingEnabled() const { return useCaching; }
    void ClearCache();
    
    // Animation compression utilities
    void SetCompressionEnabled(bool enabled) { compressionEnabled = enabled; }
    bool IsCompressionEnabled() const { return compressionEnabled; }
    
private:
    // Animation compression
    bool compressionEnabled = false;
    // Performance optimizations
    bool useCaching = true;
    std::vector<float> cachedAnimationTimes;
    std::vector<std::vector<glm::mat4>> cachedBoneTransforms;
    bool cacheValid = false;

    // Root motion control
    bool rootMotionEnabled = true;
    bool lockRootPosition = false;
    float ikWorldScale = 1.0f;  // When true, root bone position is locked to bind pose
    // Terrain heightfield (world x,z -> y); sampled per foot for the slope normal.
    // Empty on the engine/headless path -> feet stay flat (no tilt).
    std::function<float(float,float)> m_terrainFn;

    // Latest model matrix (set by caller before Update()). Used inside Update's
    // clean reference pass to transform bone positions to world space for the
    // pelvis-reach comparison in CalculatePelvisAdjustment. Without this,
    // CalculatePelvisAdjustment is called with identity, causing a model-space
    // vs world-space mismatch against the IK target positions.
    glm::mat4 latestModelMatrix = glm::mat4(1.0f);

    // ---- PELVIS HEIGHT ADJUSTMENT (knee-bend fix) ----
    // Smoothed world-space pelvis drop (negative = down). Applied as a local-Y
    // translation on the "Hips" bone in EvaluateNode / EvaluateNodeTRS / the
    // TRS blend compose lambda, so it propagates down both leg chains.
    float currentPelvisDropY = 0.0f;
    // Pelvis drop sampled during the frame's FIRST skeleton pass (the value of
    // currentPelvisDropY when evaluateBoneMatrices ran inside Update). Paired
    // with currentPelvisDropY (the final revalidation pass) by SolveLegIK to
    // compute the mid-frame pelvis delta and stop 1-frame leg stretch/jitter.
    float prevPelvisDropY = 0.0f;
    // Cached per-leg max reach (thigh length + shin length). Lazily computed
    // from the animated bone positions so it adapts to scaling / rig changes.
    float dynamicLeftLegLength = -1.0f;
    float dynamicRightLegLength = -1.0f;
    // Tracked so we can invalidate the animation cache when the pelvis drop
    // changes (cached matrices would otherwise bake in a stale drop).
    float cachedPelvisDropY = -999.0f;
    // Last frame delta-time (sampled in Update). Exposed to SolveLegIK for
    // rest-state damping envelopes that are frame-rate independent.
    float lastDeltaTime = (1.0f / 120.0f);
    // Ground speed (m/s) last published via SetLegIKMotionSpeed; gates the
    // rest-state damping in SolveLegIK so it only runs at standstill.
    float ikMotionSpeed = 0.0f;
    // Rest-state damping history for SolveLegIK (per animator, not function
    // static - statics would be shared across every character).
    // mutable: SolveLegIK is const but has to advance this filter state.
    mutable glm::quat dampedThighQuatL{1.0f, 0.0f, 0.0f, 0.0f};
    mutable glm::quat dampedShinQuatL{1.0f, 0.0f, 0.0f, 0.0f};
    mutable glm::quat dampedThighQuatR{1.0f, 0.0f, 0.0f, 0.0f};
    mutable glm::quat dampedShinQuatR{1.0f, 0.0f, 0.0f, 0.0f};
    // Compute L1+L2 for each leg from the current animated bone positions.
    void CacheLegLengths();

    // Old leg ikRotations from the previous frame, saved in UpdateFootIK before
    // the reset so SolveLegIK can compute true no-IK bone matrices.
    glm::mat4 savedOldLeftThighIk  = glm::mat4(1.0f);
    glm::mat4 savedOldRightThighIk = glm::mat4(1.0f);
    glm::mat4 savedOldLeftShinIk   = glm::mat4(1.0f);
    glm::mat4 savedOldRightShinIk  = glm::mat4(1.0f);

    // ---- Live debug profile state (mutable: SolveLegIK/Capture are const) ----
    mutable AnimationDebugProfile debugProfile;
    mutable uint64_t dbgFrameId = 0;
    mutable uint64_t dbgPushedFrame = ~0ull;
    mutable bool dbgSuppressCapture = false;
    // Per-frame timing accumulators (reset in Update).
    mutable double dbgRawEvalAccumMs = 0.0;
    mutable double dbgFinalEvalAccumMs = 0.0;
    mutable double dbgPelvisAccumMs = 0.0;
    mutable double dbgRevalAccumMs = 0.0;
    mutable double dbgFootIKAccumMs = 0.0;
    mutable double dbgSolveLegAccumMs = 0.0;
    mutable double dbgUpdateAccumMs = 0.0;
    mutable int dbgEvalCalls = 0;
    mutable int dbgEvalCacheHits = 0;
    mutable int dbgSolveLegCalls = 0;
    mutable int dbgRevalCalls = 0;
    mutable float dbgLastPelvisRate = 0.0f;
    mutable float dbgLastPelvisAlpha = 0.0f;
    mutable float dbgLastStandstill = 0.0f;
    // Cached diagnostic bone indices (-2 = not resolved yet, -1 = missing).
    mutable int dbgIdxHips = -2, dbgIdxSpine = -2, dbgIdxChest = -2;
    mutable int dbgIdxNeck = -2, dbgIdxHead = -2;
    mutable int dbgIdxLArm = -2, dbgIdxLForearm = -2, dbgIdxLHand = -2;
    mutable int dbgIdxRArm = -2, dbgIdxRForearm = -2, dbgIdxRHand = -2;
    // Previous-frame state for jitter / velocity metrics.
    mutable bool dbgHasPrevPose = false;
    // Snapshot of the LAST captured pose of the previous frame. CaptureDebugProfile
    // runs twice per frame (Update before the foot-IK pass, RevalidateIK after it);
    // the delta/jitter metrics must compare final poses, so dbgPrev* is filled from
    // this snapshot at the start of a new frame, not overwritten by the pre-IK capture.
    mutable bool dbgLastPoseValid = false;
    mutable bool dbgLastQuatValid = false;
    mutable glm::vec3 dbgLastAnkleL{0.0f}, dbgLastAnkleR{0.0f};
    mutable glm::vec3 dbgLastAxisL{0.0f, -1.0f, 0.0f}, dbgLastAxisR{0.0f, -1.0f, 0.0f};
    mutable glm::vec3 dbgLastHips{0.0f};
    mutable glm::vec3 dbgLastHandWorldL{0.0f}, dbgLastHandWorldR{0.0f};
    mutable float dbgLastKneeL = 0.0f, dbgLastKneeR = 0.0f;
    mutable float dbgLastElbowL = 0.0f, dbgLastElbowR = 0.0f;
    mutable float dbgLastPelvisDrop = 0.0f;
    mutable glm::quat dbgLastHipsQ{1.0f, 0.0f, 0.0f, 0.0f};
    mutable glm::quat dbgLastSpineQ{1.0f, 0.0f, 0.0f, 0.0f};
    mutable glm::quat dbgLastNeckQ{1.0f, 0.0f, 0.0f, 0.0f};
    mutable glm::quat dbgLastHandQL{1.0f, 0.0f, 0.0f, 0.0f};
    mutable glm::quat dbgLastHandQR{1.0f, 0.0f, 0.0f, 0.0f};
    mutable glm::vec3 dbgPrevAnkleL{0.0f}, dbgPrevAnkleR{0.0f};
    mutable glm::vec3 dbgPrevHips{0.0f};
    mutable glm::vec3 dbgPrevAxisL{0.0f, -1.0f, 0.0f}, dbgPrevAxisR{0.0f, -1.0f, 0.0f};
    mutable float dbgPrevKneeL = 0.0f, dbgPrevKneeR = 0.0f;
    mutable float dbgPrevElbowL = 0.0f, dbgPrevElbowR = 0.0f;
    mutable glm::quat dbgPrevHipsQ{1.0f, 0.0f, 0.0f, 0.0f};
    mutable glm::quat dbgPrevSpineQ{1.0f, 0.0f, 0.0f, 0.0f};
    mutable glm::quat dbgPrevNeckQ{1.0f, 0.0f, 0.0f, 0.0f};
    mutable glm::quat dbgPrevHandQL{1.0f, 0.0f, 0.0f, 0.0f};
    mutable glm::quat dbgPrevHandQR{1.0f, 0.0f, 0.0f, 0.0f};
    mutable bool dbgHasPrevQ = false;
    mutable float dbgPrevPelvisDrop = 0.0f;
    void ResolveDebugBoneIndices() const;

    // ---- Profile recorder (rolling ring of per-frame samples) ----
    struct ProfileSample {
        float time = 0.0f;
        float updateMs = 0.0f, rawEvalMs = 0.0f, pelvisMs = 0.0f, finalEvalMs = 0.0f;
        float footIKMs = 0.0f, solveLegIKMs = 0.0f, revalidateMs = 0.0f;
        int activeLayers = 0;
        // Legs
        bool lLocked = false, rLocked = false;
        float lLockWeight = 0.0f, rLockWeight = 0.0f;
        float lReachRatio = 0.0f, rReachRatio = 0.0f;
        float lHipToTarget = 0.0f, rHipToTarget = 0.0f;
        float lKneeDeg = 0.0f, rKneeDeg = 0.0f;
        float lKneeDeltaDeg = 0.0f, rKneeDeltaDeg = 0.0f;
        float lAxisDeltaDeg = 0.0f, rAxisDeltaDeg = 0.0f;
        float lAnkleOffsetM = 0.0f, rAnkleOffsetM = 0.0f;
        float lPlantedErrorM = 0.0f, rPlantedErrorM = 0.0f;
        float lFootSpeedMps = 0.0f, rFootSpeedMps = 0.0f;
        bool lReachClamped = false, rReachClamped = false;
        bool lDampingActive = false, rDampingActive = false;
        float lDampingFactor = 0.0f, rDampingFactor = 0.0f;
        float lDampingLagDeg = 0.0f, rDampingLagDeg = 0.0f;
        // Hips / spine / cervical
        float pelvisDropY = 0.0f, pelvisDropVel = 0.0f;
        float pelvisDampingRate = 0.0f, pelvisDampingAlpha = 0.0f;
        float hipsAngularVelDeg = 0.0f, hipsJitterM = 0.0f;
        float spineBendDeg = 0.0f, spineAngularVelDeg = 0.0f, spineJitterDeg = 0.0f;
        float cervicalBendDeg = 0.0f, cervicalAngularVelDeg = 0.0f, cervicalJitterDeg = 0.0f;
        // Arms / hands
        float lElbowDeg = 0.0f, rElbowDeg = 0.0f;
        float lArmReachRatio = 0.0f, rArmReachRatio = 0.0f;
        float lHandSpeedMps = 0.0f, rHandSpeedMps = 0.0f;
        float lHandJitterDeg = 0.0f, rHandJitterDeg = 0.0f;
        bool nanDetected = false;
    };
    static constexpr int kProfileRingSize = 4096;
    mutable std::vector<ProfileSample> profileRing;
    mutable int profileRingHead = 0;
    mutable int profileRingCount = 0;
    mutable float profileClock = 0.0f;
    // Character height (world metres) for height-scaled IK caps.
    float characterHeightM = 0.0f;
    // Rate-limited IK-limit warnings (per leg).
    mutable double ikLimitWarnLastMsL = -1e9, ikLimitWarnLastMsR = -1e9;
    mutable int ikLimitWarnCountL = 0, ikLimitWarnCountR = 0;

    void EvaluateNode(
        const AssimpNodeData &node,
        const glm::mat4 &parent,
        Animation *blendAnim,
        float blendFactor);

    // Evaluate the bone hierarchy from the current animation state, applying
    // ikRotations / ikOffsets / currentPelvisDropY.  Shared by Update() and
    // RevalidateIK() to eliminate the 1-frame IK lag.
    void evaluateBoneMatrices();

    // TRS-based evaluation for fast multi-layer blending
    void EvaluateNodeTRS(
        const AssimpNodeData &node,
        const glm::mat4& parentGlobal,
        Animation* anim,
        float time,
        std::vector<BoneTRS>& outTRS);

    // static std::string NormalizeName(const std::string& name);
};
