#include "Animator.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/quaternion.hpp>
#include <glm/gtx/matrix_decompose.hpp>
#include <glm/gtx/string_cast.hpp>
#include "boneSystem/BoneName.h"
#include "AnimationRetargeting.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <iostream>
#include <map>
#include <chrono>
#include <fstream>
#include <iomanip>

static inline double AnimDbgNowMs() {
    return std::chrono::duration<double, std::milli>(
               std::chrono::high_resolution_clock::now().time_since_epoch())
        .count();
}

// Adds elapsed time to an accumulator when the scope exits (works with early
// returns). Optional call counter.
struct AnimDbgScope {
    double* accum;
    int* count;
    double t0;
    AnimDbgScope(double* a, int* c = nullptr)
        : accum(a), count(c), t0(AnimDbgNowMs()) {}
    ~AnimDbgScope() {
        if (accum) *accum += AnimDbgNowMs() - t0;
        if (count) (*count)++;
    }
};

// No local normalization - use canonical NormalizeBoneName from BoneName.h

// ============================================================
// ============================================================
// Animator Implementation
// ============================================================

// No local normalization - use canonical NormalizeBoneName from BoneName.h

// ------------------------------------------------------------
// Animator
// ------------------------------------------------------------
Animator::~Animator() {
    // Clear all owned resources
    boneBuffer.reset();
    
    // Clear vectors to free memory
    finalBoneMatrices.clear();
    globalBoneMatrices.clear();
    prevBoneWorldPos.clear();
    currBoneWorldPos.clear();
    ikOffsets.clear();
    ikRotations.clear();
    activeAnimations.clear();
    queuedAnimations.clear();
    cachedAnimationTimes.clear();
    cachedBoneTransforms.clear();
    animationEvents.clear();
    
    // Reset pointers (these are NOT owned, just references)
    skeleton = nullptr;
    current = nullptr;
    next = nullptr;
}

Animator::Animator(const Skeleton *skel)
    : skeleton(skel),
      current(nullptr),
      next(nullptr),
      animatorTime(0.0f),
      blendTime(0.0f),
      blendDuration(0.0f),
      prevRootPos(0.0f),
      rootMotionDelta(0.0f)
{
    size_t boneCount = (skeleton && !skeleton->bones.empty()) ? skeleton->bones.size() : MAX_BONES;
    finalBoneMatrices.resize(boneCount, glm::mat4(1.0f));
    globalBoneMatrices.resize(boneCount, glm::mat4(1.0f));
    prevBoneWorldPos.resize(boneCount, glm::vec3(0.0f));
    currBoneWorldPos.resize(boneCount, glm::vec3(0.0f));
    ikOffsets.resize(boneCount, glm::vec3(0.0f));
    ikRotations.resize(boneCount, glm::mat4(1.0f));
    ikFootTilt.resize(boneCount, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));

    // Initialize caching system
    cachedAnimationTimes.reserve(10);
    cachedBoneTransforms.reserve(10);
    profileRing.resize(kProfileRingSize);
}

void Animator::Play(Animation *anim)
{
    // For backward compatibility, set the old-style animation
    current = anim;
    next = nullptr;
    animatorTime = 0.0f;

    // Also clear any active animations and start fresh with the new one for the new system
    activeAnimations.clear();
    if (anim) {
        activeAnimations.emplace_back(anim, 1.0f, 0.0f);  // Single animation with full weight
    }

    // IMPORTANT: reset root motion state when a new animation starts
    prevRootPos = glm::vec3(0.0f);
    rootMotionDelta = glm::vec3(0.0f);
    hasPrevRoot = false;
    // Reset pelvis drop so the character doesn't snap/jump when a new
    // animation starts (the old drop would be baked into the new pose).
    currentPelvisDropY = 0.0f;
    cachedPelvisDropY = 0.0f;
}

void Animator::SetCurrentTime(float time)
{
    if (!current) return;

    // Clamp to animation duration
    animatorTime = fmod(time, current->GetDuration());
    if (animatorTime < 0.0f) {
        animatorTime += current->GetDuration();
    }
    
    // ALSO update activeAnimations time (for new system)
    if (!activeAnimations.empty()) {
        activeAnimations[0].time = animatorTime;
    }
}

void Animator::BlendTo(Animation *anim, float duration)
{
    if (!anim) {
        std::cout << "[BlendTo] NULL animation!\n";
        return;
    }

    std::cout << "[BlendTo] ptr=" << anim << " dur=" << anim->duration 
              << " bones=" << anim->boneAnimations.size()
              << " activeLayers=" << activeAnimations.size() << "\n";

    // Check if this animation is already the main active one at full weight
    if (!activeAnimations.empty() && activeAnimations[0].animation == anim && activeAnimations[0].targetWeight >= 0.99f) {
        std::cout << "[BlendTo] Already playing THIS animation (ptr match)\n";
        return;
    }

    // Check if this animation is already in the active list (by pointer)
    for (size_t i = 0; i < activeAnimations.size(); i++) {
        if (activeAnimations[i].animation == anim) {
            std::cout << "[BlendTo] Found in layer " << i << ", boosting weight\n";
            // Already active - boost it to full weight
            activeAnimations[i].targetWeight = 1.0f;
            activeAnimations[i].blendDuration = duration;
            activeAnimations[i].blendProgress = 0.0f;
            // Reduce other animations. Reset blendProgress too: these layers
            // have usually finished their fade-IN (progress == 1.0), and the
            // weight loop snaps to targetWeight when progress >= 1 - so
            // without this reset the outgoing clip vanished in a single frame
            // (hard cut) instead of fading over `duration`.
            for (auto& other : activeAnimations) {
                if (other.animation != anim) {
                    other.targetWeight = 0.0f;
                    other.blendDuration = duration;
                    other.blendProgress = 0.0f;
                }
            }
            return;
        }
    }

    // Animation not in list - add it with target weight 1.0
    std::cout << "[BlendTo] Adding NEW animation layer\n";
    next = anim;
    blendTime = 0.0f;
    blendDuration = glm::max(duration, 0.001f);

    if (activeAnimations.empty()) {
        activeAnimations.emplace_back(anim, 1.0f, 0.0f);
    } else {
        activeAnimations.emplace_back(anim, 0.0f, duration);
        activeAnimations.back().targetWeight = 1.0f;

        // Reduce weight of existing animations. Reset blendProgress so a
        // layer that already completed its fade-IN actually ramps OUT over
        // `duration` instead of snapping to zero on the next update.
        for (auto& layer : activeAnimations) {
            if (layer.animation != anim) {
                layer.targetWeight = 0.0f;
                layer.blendDuration = duration;
                layer.blendProgress = 0.0f;
            }
        }
    }
    
    // CRITICAL FIX: Reset root motion state when transitioning to new animation
    // This prevents old root motion from affecting the new animation
    prevRootPos = glm::vec3(0.0f);
    rootMotionDelta = glm::vec3(0.0f);
    hasPrevRoot = false;
    // Reset pelvis drop to avoid a visual pop when switching animations.
    currentPelvisDropY = 0.0f;
    cachedPelvisDropY = 0.0f;
    std::cout << "[BlendTo] Reset root motion state for transition\n";
}

void Animator::BlendToAt(Animation *anim, float time, float duration)
{
    if (!anim) {
        std::cout << "[BlendToAt] NULL animation!\n";
        return;
    }

    // First do the blend
    BlendTo(anim, duration);
    
    // Then set the time to start at the specified position
    SetCurrentTime(time);
    
    // Set the time on the layer(s) that actually play this animation.
    // BlendTo appends the incoming animation at the end of the layer list,
    // so indexing [0] would hit the OLD animation instead.  Match by pointer.
    for (auto& layer : activeAnimations) {
        if (layer.animation == anim) {
            layer.time = time;
        }
    }
}

void Animator::Update(float dt)
{
    if (!skeleton)
    {
        std::cerr << "[Animator::Update] ERROR: No skeleton!\n";
        return;
    }

    static bool DEBUG_PAUSE_ANIM = false;
    debugForceIdentityScale = false;
    lastDeltaTime = dt;

    // ---- Debug profiler: start a new measured frame ----
    ++dbgFrameId;
    dbgRawEvalAccumMs = 0.0;
    dbgFinalEvalAccumMs = 0.0;
    dbgPelvisAccumMs = 0.0;
    dbgRevalAccumMs = 0.0;
    dbgFootIKAccumMs = 0.0;
    dbgSolveLegAccumMs = 0.0;
    dbgEvalCalls = 0;
    dbgEvalCacheHits = 0;
    dbgSolveLegCalls = 0;
    dbgRevalCalls = 0;
    const double dbgUpdateStart = AnimDbgNowMs();

    // Save historical frame tracking positions
    prevBoneWorldPos = currBoneWorldPos;

    // --------------------------------------------------------------------
    // CLEAN PIPELINE (forAnime.txt Step A): raw reference pass first,
    // planting logic second, final evaluation pass third. Eliminates
    // frame-lag, matrix bleeding, and coordinate errors.
    // --------------------------------------------------------------------

    // 1. ADVANCE TIMELINES
    if (!DEBUG_PAUSE_ANIM)
    {
        // Reset triggered status for repeatable events at the start of each frame
        for (auto& event : animationEvents) {
            if (event.repeatable) {
                const_cast<AnimationEventTrigger&>(event).triggered = false;
            }
        }

        UpdateAnimationBlending(dt);

        if (!activeAnimations.empty())
            animatorTime = activeAnimations[0].time;
    }

    // 2. RAW ANIMATION REFERENCE PASS (Bypass all old IK matrices entirely)
    // Temporarily clear the internal IK state vectors so we can evaluate
    // the pristine animation pose data directly from our FBX/Mixamo tracks.
    std::vector<glm::mat4> savedRotations = ikRotations;
    std::vector<glm::vec3> savedOffsets = ikOffsets;
    float savedPelvisDrop = currentPelvisDropY;

    ikRotations.assign(ikRotations.size(), glm::mat4(1.0f));
    ikOffsets.assign(ikOffsets.size(), glm::vec3(0.0f));
    currentPelvisDropY = 0.0f;

    // Execute a clean, unpolluted evaluation pass across the node tree.
    // This populates globalBoneMatrices with the pristine animated pose
    // (no IK, no ankle offsets, no pelvis drop).
    {
        AnimDbgScope sc(&dbgRawEvalAccumMs);
        evaluateBoneMatrices();
    }

    // Capture the complete raw bone matrices (positions AND rotations)
    // for SolveLegIK's local-frame conversion. SolveLegIK needs the bone's
    // NO-IK world rotation as the base for Rb⁻¹ * Rswing * Rb — using the
    // with-IK matrices from the final pass would bake in stale IK and
    // reintroduce matrix-bleed jitter.
    rawGlobalBoneMatrices = globalBoneMatrices;

    // Copy raw model-space positions into currBoneWorldPos so that
    // CacheLegLengths() and CalculatePelvisAdjustment() — which read
    // currBoneWorldPos — see the raw, unpolluted data instead of the
    // previous frame's final IK-baked positions.
    currBoneWorldPos.resize(globalBoneMatrices.size());
    for (size_t i = 0; i < globalBoneMatrices.size(); ++i) {
        currBoneWorldPos[i] =
            glm::vec3(globalBoneMatrices[i] * glm::vec4(0, 0, 0, 1.0f));
    }

    // Store the pristine joint world positions (used as the stable base for solvers)
    rawModelPositions = currBoneWorldPos;

    // 3. RESTORE SOLVER STATES & COMPUTE PELVIS DROP
    ikRotations = savedRotations;
    ikOffsets = savedOffsets;
    currentPelvisDropY = savedPelvisDrop;
    prevPelvisDropY = currentPelvisDropY;

    // Compute leg lengths using the raw, unpolluted animation pass data
    CacheLegLengths();

    // Execute pelvis adjustment calculations using the caller's model matrix
    // (set via SetModelMatrix before Update). With the correct model matrix,
    // hipWorld positions are in the same world-space coordinate frame as the
    // IK target positions, preventing the coordinate-space mismatch that
    // caused the 1-frame pelvis/IK race condition.
    {
        AnimDbgScope sc(&dbgPelvisAccumMs);
        CalculatePelvisAdjustment(dt, latestModelMatrix);
    }

    // 4. EXECUTE FINAL SYSTEM REVALIDATION
    // Force a cache reset and evaluate final bone matrix outputs
    // using the updated pelvis crouch and active IK targets.
    cacheValid = false;
    {
        AnimDbgScope sc(&dbgFinalEvalAccumMs);
        evaluateBoneMatrices();
    }

    // Populate actual final mesh positions for the renderer
    currBoneWorldPos.resize(globalBoneMatrices.size());
    for (size_t i = 0; i < globalBoneMatrices.size(); ++i) {
        currBoneWorldPos[i] = glm::vec3(globalBoneMatrices[i] * glm::vec4(0, 0, 0, 1));
    }

    // 5. EXTRACT GROUND ROOT VELOCITY MOTION
    rootMotionDelta = glm::vec3(0.0f);
    int hipsIdx = skeleton->GetBoneIndex("Hips");
    if (hipsIdx >= 0 && hipsIdx < (int)currBoneWorldPos.size()) {
        glm::vec3 hipsPos = currBoneWorldPos[hipsIdx];
        if (!hasPrevRoot) {
            prevRootPos = hipsPos;
            hasPrevRoot = true;
        } else {
            rootMotionDelta = (hipsPos - prevRootPos) * ikWorldScale;
            prevRootPos = hipsPos;
        }
        rootMotionDelta.y = 0.0f; // Constrain motion strictly to the horizontal floor plane
    }

    // Cleanup: Remove animations with 0 weight to prevent buildup
    activeAnimations.erase(
        std::remove_if(activeAnimations.begin(), activeAnimations.end(),
            [](const AnimationLayer& layer) {
                return layer.weight < 0.001f && layer.targetWeight < 0.001f;
            }),
        activeAnimations.end());

    dbgUpdateAccumMs = AnimDbgNowMs() - dbgUpdateStart;
    CaptureDebugProfile();
}

// ------------------------------------------------------------------
// evaluateBoneMatrices — skeleton evaluation (cache-checked) with IK
// applied.  Extracted from Update() so RevalidateIK() can re-run it
// after UpdateFootIK sets fresh ikRotations, eliminating the 1-frame
// IK lag that caused knee stretch+jitter during motion-matching
// transitions.
// ------------------------------------------------------------------
void Animator::evaluateBoneMatrices()
{
    if (!skeleton || skeleton->bones.empty()) return;
    dbgEvalCalls++;

    // Initialize matrices
    finalBoneMatrices.assign(skeleton->bones.size(), glm::mat4(1.0f));
    globalBoneMatrices.assign(skeleton->bones.size(), glm::mat4(1.0f));

    // Process active animations with proper blending
    if (!activeAnimations.empty())
    {
        // Check if we can use cached transforms
        // CRITICAL FIX (forAnime.txt Bug 1): If a animation is actively playing
        // (or the motion-matching system drives the state loops), force a live
        // evaluation pass so stale cached bone matrices never reach the IK solver
        // — this kills the foot-lock/release/snap jitter loop.
        bool isCharacterMoving = !activeAnimations.empty()
            && activeAnimations[0].animation
            && activeAnimations[0].animation->speed > 0.01f;
        bool canUseCache = useCaching && cacheValid && !isCharacterMoving;
        // Invalidate the cache when the pelvis drop changes — cached
        // finalBoneMatrices would otherwise bake in a stale Hips offset.
        if (canUseCache &&
            std::abs(cachedPelvisDropY - currentPelvisDropY) > 0.001f) {
            canUseCache = false;
        }
        if (canUseCache && cachedAnimationTimes.size() == activeAnimations.size())
        {
            for (size_t i = 0; i < activeAnimations.size(); ++i)
            {
                if (std::abs(cachedAnimationTimes[i] - activeAnimations[i].time) > 0.001f)
                {
                    canUseCache = false;
                    break;
                }
            }
        }
        else
        {
            canUseCache = false;
        }

        if (canUseCache)
        {
            dbgEvalCacheHits++;
            // Use cached transforms
            for (size_t boneIdx = 0; boneIdx < skeleton->bones.size(); ++boneIdx)
            {
                if (boneIdx < finalBoneMatrices.size() && boneIdx < cachedBoneTransforms[0].size())
                {
                    finalBoneMatrices[boneIdx] = cachedBoneTransforms[0][boneIdx];
                }
            }
        }
        else
        {
            // Calculate total weight for normalization
            float totalWeight = 0.0f;

            for (const auto& layer : activeAnimations)
            {
                if (layer.animation && layer.weight > 0.0f && layer.enabled)
                {
                    totalWeight += std::abs(layer.weight);
                }
            }

            // If total weight is too small, just compute bind pose
            if (totalWeight < 0.0001f)
            {
                EvaluateNode(skeleton->rootNode, glm::mat4(1.0f), nullptr, 0.0f);
            }
            else
            {
                // Full weighted blending implementation
                if (activeAnimations.size() == 1 && activeAnimations[0].animation && activeAnimations[0].enabled)
                {
                    // Single animation case - straightforward
                    EvaluateNode(skeleton->rootNode, glm::mat4(1.0f), activeAnimations[0].animation, activeAnimations[0].time);
                }
                else if (activeAnimations.size() > 1)
                {
                    // Multiple animations - TRS-based weighted blending
                    float totalWeight2 = 0.0f;
                    for (const auto& layer : activeAnimations) {
                        if (layer.animation && layer.enabled) {
                            totalWeight2 += layer.weight;
                        }
                    }

                    if (totalWeight2 > 0.0f)
                    {
                        size_t numBones = finalBoneMatrices.size();

                        std::vector<BoneTRS> blendedTRS(numBones);
                        {
                            std::vector<glm::vec3> accTrans(numBones, glm::vec3(0.0f));
                            std::vector<glm::vec3> accScale(numBones, glm::vec3(0.0f));
                            std::vector<glm::quat> accRot(numBones, glm::quat(0.0f, 0.0f, 0.0f, 0.0f));
                            std::vector<float> accW(numBones, 0.0f);

                            for (const auto& layer : activeAnimations) {
                                if (!layer.animation || !layer.enabled || layer.weight <= 0.0f) continue;

                                std::vector<BoneTRS> animTRS(numBones);
                                for (size_t b = 0; b < numBones; ++b) {
                                    animTRS[b] = { glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f) };
                                }
                                EvaluateNodeTRS(skeleton->rootNode, glm::mat4(1.0f), layer.animation, layer.time, animTRS);

                                size_t blendCount = std::min(numBones, animTRS.size());
                                for (size_t j = 0; j < blendCount; j++) {
                                    if (accW[j] > 0.0f && glm::dot(accRot[j], animTRS[j].rotation) < 0.0f) {
                                        animTRS[j].rotation = -animTRS[j].rotation;
                                    }
                                    accTrans[j] += layer.weight * animTRS[j].translation;
                                    accScale[j] += layer.weight * animTRS[j].scale;
                                    accRot[j] += layer.weight * animTRS[j].rotation;
                                    accW[j] += layer.weight;
                                }
                            }

                            for (size_t j = 0; j < numBones; j++) {
                                if (accW[j] > 0.0f) {
                                    blendedTRS[j].translation = accTrans[j] / accW[j];
                                    blendedTRS[j].scale = accScale[j] / accW[j];
                                    blendedTRS[j].rotation = glm::normalize(accRot[j]);
                                    if (!std::isfinite(blendedTRS[j].rotation.w) ||
                                        !std::isfinite(blendedTRS[j].rotation.x)) {
                                        blendedTRS[j].rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                                    }
                                }
                            }
                        }

                        std::function<void(const AssimpNodeData&, const glm::mat4&)> composeHierarchy;
                        composeHierarchy = [&](const AssimpNodeData& node, const glm::mat4& parentGlobal) {
                            int bIdx = node.boneIndex;
                            if (bIdx >= 0 && bIdx < static_cast<int>(numBones)) {
                                BoneTRS trs = blendedTRS[bIdx];

                                if (ikWorldScale > 0.0f) {
                                    static int hipsBoneIdx = -2;
                                    if (hipsBoneIdx == -2) hipsBoneIdx = skeleton->GetBoneIndex("Hips");
                                    if (bIdx == hipsBoneIdx && hipsBoneIdx != -1) {
                                        trs.translation.y -= (currentPelvisDropY / ikWorldScale);
                                    }
                                }

                                glm::mat4 local =
                                    glm::translate(glm::mat4(1.0f), trs.translation) *
                                    glm::mat4_cast(trs.rotation) *
                                    glm::scale(glm::mat4(1.0f), trs.scale);

                                glm::mat4 global = parentGlobal * local;

                                glm::mat4 ikXform(1.0f);
                                if (static_cast<size_t>(bIdx) < ikRotations.size())
                                    ikXform = ikRotations[bIdx];
                                if ((size_t)bIdx < ikFootTilt.size() &&
                                    glm::length(ikFootTilt[bIdx] - glm::quat(1.0f,0.0f,0.0f,0.0f)) > 1e-6f)
                                    ikXform = ikXform * glm::mat4_cast(ikFootTilt[bIdx]);
                                if (static_cast<size_t>(bIdx) < ikOffsets.size() &&
                                    ikOffsets[bIdx] != glm::vec3(0.0f))
                                    ikXform = ikXform *
                                        glm::translate(glm::mat4(1.0f), ikOffsets[bIdx]);

                                glm::mat4 finalGlobal = global * ikXform;

                                globalBoneMatrices[bIdx] = finalGlobal;
                                finalBoneMatrices[bIdx] =
                                    skeleton->globalInverseTransform *
                                    finalGlobal *
                                    skeleton->bones[bIdx].offset;

                                for (const auto& child : node.children) {
                                    composeHierarchy(child, finalGlobal);
                                }
                            } else {
                                for (const auto& child : node.children) {
                                    composeHierarchy(child, parentGlobal);
                                }
                            }
                        };
                        composeHierarchy(skeleton->rootNode, glm::mat4(1.0f));
                    }
                    else
                    {
                        EvaluateNode(skeleton->rootNode, glm::mat4(1.0f), nullptr, 0.0f);
                    }
                }
                else
                {
                    EvaluateNode(skeleton->rootNode, glm::mat4(1.0f), nullptr, 0.0f);
                }
            }

            // Update cache if caching is enabled
            if (useCaching)
            {
                cachedAnimationTimes.resize(activeAnimations.size());
                for (size_t i = 0; i < activeAnimations.size(); ++i)
                {
                    cachedAnimationTimes[i] = activeAnimations[i].time;
                }

                cachedBoneTransforms.resize(1);
                cachedBoneTransforms[0] = finalBoneMatrices;
                cachedPelvisDropY = currentPelvisDropY;
                cacheValid = true;
            }
        }

        // Sync animatorTime with activeAnimations[0].time for backward compatibility
        if (!activeAnimations.empty()) {
            animatorTime = activeAnimations[0].time;
        }
    }
    else
    {
        // Legacy system
        EvaluateNode(skeleton->rootNode, glm::mat4(1.0f), current, animatorTime);
    }
}

// ------------------------------------------------------------------
// RevalidateIK — re-evaluate the skeleton with the freshly computed
// ikRotations from UpdateFootIK, so the visual pose matches the IK solve
// in the SAME frame. Called by AnimatedCharacter after UpdateFootIK().
// ------------------------------------------------------------------
void Animator::RevalidateIK()
{
    AnimDbgScope dbgScope(&dbgRevalAccumMs, &dbgRevalCalls);
    // Force cache invalidation — ikRotations changed but the cache
    // key (animation time + pelvis drop) may not reflect that.
    cacheValid = false;

    // Re-run the bone hierarchy evaluation with the updated ikRotations.
    // The animation time / pose is unchanged (dt=0 semantics), so this
    // just re-applies the new IK transforms on top of the same animated
    // pose.  prevBoneWorldPos / currBoneWorldPos are NOT touched — they
    // retain the values UpdateFootIK just consumed.
    //
    // Reset only globalBoneMatrices (finalBoneMatrices is not used by
    // the IK path); EvaluateNode / composeHierarchy will repopulate both.
    finalBoneMatrices.assign(skeleton->bones.size(), glm::mat4(1.0f));
    globalBoneMatrices.assign(skeleton->bones.size(), glm::mat4(1.0f));

    if (!activeAnimations.empty())
    {
        float totalWeight = 0.0f;
        for (const auto& layer : activeAnimations)
            if (layer.animation && layer.weight > 0.0f && layer.enabled)
                totalWeight += std::abs(layer.weight);

        if (totalWeight < 0.0001f)
        {
            EvaluateNode(skeleton->rootNode, glm::mat4(1.0f), nullptr, 0.0f);
        }
        else if (activeAnimations.size() == 1 && activeAnimations[0].animation && activeAnimations[0].enabled)
        {
            EvaluateNode(skeleton->rootNode, glm::mat4(1.0f),
                         activeAnimations[0].animation, activeAnimations[0].time);
        }
        else if (activeAnimations.size() > 1)
        {
            // Multi-layer blend: re-evaluate each layer to TRS and blend,
            // then compose through the hierarchy (same as evaluateBoneMatrices).
            size_t numBones = finalBoneMatrices.size();
            float tw = 0.0f;
            for (const auto& layer : activeAnimations)
                if (layer.animation && layer.enabled) tw += layer.weight;

            if (tw > 0.0f)
            {
                std::vector<BoneTRS> blendedTRS(numBones);
                {
                    std::vector<glm::vec3> accTrans(numBones, glm::vec3(0.0f));
                    std::vector<glm::vec3> accScale(numBones, glm::vec3(0.0f));
                    std::vector<glm::quat> accRot(numBones, glm::quat(0.0f, 0.0f, 0.0f, 0.0f));
                    std::vector<float> accW(numBones, 0.0f);

                    for (const auto& layer : activeAnimations) {
                        if (!layer.animation || !layer.enabled || layer.weight <= 0.0f) continue;
                        std::vector<BoneTRS> animTRS(numBones);
                        for (size_t b = 0; b < numBones; ++b) {
                            animTRS[b] = { glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f) };
                        }
                        EvaluateNodeTRS(skeleton->rootNode, glm::mat4(1.0f),
                                        layer.animation, layer.time, animTRS);
                        size_t bc = std::min(numBones, animTRS.size());
                        for (size_t j = 0; j < bc; j++) {
                            if (accW[j] > 0.0f && glm::dot(accRot[j], animTRS[j].rotation) < 0.0f)
                                animTRS[j].rotation = -animTRS[j].rotation;
                            accTrans[j] += layer.weight * animTRS[j].translation;
                            accScale[j] += layer.weight * animTRS[j].scale;
                            accRot[j]  += layer.weight * animTRS[j].rotation;
                            accW[j]    += layer.weight;
                        }
                    }
                    for (size_t j = 0; j < numBones; j++) {
                        if (accW[j] > 0.0f) {
                            blendedTRS[j].translation = accTrans[j] / accW[j];
                            blendedTRS[j].scale = accScale[j] / accW[j];
                            blendedTRS[j].rotation = glm::normalize(accRot[j]);
                            if (!std::isfinite(blendedTRS[j].rotation.w) ||
                                !std::isfinite(blendedTRS[j].rotation.x))
                                blendedTRS[j].rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                        }
                    }
                }

                std::function<void(const AssimpNodeData&, const glm::mat4&)> compose;
                compose = [&](const AssimpNodeData& node, const glm::mat4& parentGlobal) {
                    int bIdx = node.boneIndex;
                    if (bIdx >= 0 && bIdx < static_cast<int>(numBones)) {
                        BoneTRS trs = blendedTRS[bIdx];
                        if (ikWorldScale > 0.0f) {
                            static int hipsBoneIdx = -2;
                            if (hipsBoneIdx == -2) hipsBoneIdx = skeleton->GetBoneIndex("Hips");
                            if (bIdx == hipsBoneIdx && hipsBoneIdx != -1)
                                trs.translation.y -= (currentPelvisDropY / ikWorldScale);
                        }
                        glm::mat4 local = glm::translate(glm::mat4(1.0f), trs.translation) *
                                          glm::mat4_cast(trs.rotation) *
                                          glm::scale(glm::mat4(1.0f), trs.scale);
                        glm::mat4 global = parentGlobal * local;
                        glm::mat4 ikXform(1.0f);
                        if ((size_t)bIdx < ikRotations.size()) ikXform = ikRotations[bIdx];
                        if ((size_t)bIdx < ikFootTilt.size() &&
                            glm::length(ikFootTilt[bIdx] - glm::quat(1.0f,0.0f,0.0f,0.0f)) > 1e-6f)
                            ikXform = ikXform * glm::mat4_cast(ikFootTilt[bIdx]);
                        if ((size_t)bIdx < ikOffsets.size() && ikOffsets[bIdx] != glm::vec3(0.0f))
                            ikXform = ikXform * glm::translate(glm::mat4(1.0f), ikOffsets[bIdx]);
                        glm::mat4 finalGlobal = global * ikXform;
                        globalBoneMatrices[bIdx] = finalGlobal;
                        finalBoneMatrices[bIdx] = skeleton->globalInverseTransform *
                                                   finalGlobal *
                                                   skeleton->bones[bIdx].offset;
                        for (const auto& child : node.children)
                            compose(child, finalGlobal);
                    } else {
                        for (const auto& child : node.children)
                            compose(child, parentGlobal);
                    }
                };
                compose(skeleton->rootNode, glm::mat4(1.0f));
            }
            else
            {
                EvaluateNode(skeleton->rootNode, glm::mat4(1.0f), nullptr, 0.0f);
            }
        }
        else
        {
            EvaluateNode(skeleton->rootNode, glm::mat4(1.0f), nullptr, 0.0f);
        }
    }
    else
    {
        EvaluateNode(skeleton->rootNode, glm::mat4(1.0f), current, animatorTime);
    }

    // Refresh live telemetry from the freshly evaluated pose (this is the
    // final rendered skeleton for the frame when called by the character).
    CaptureDebugProfile();
}

void Animator::EvaluateNode(
    const AssimpNodeData &node,
    const glm::mat4 &parent,
    Animation *blendAnim,
    float blendFactor)
{
    std::string name = NormalizeBoneName(node.name);

    glm::mat4 bindLocal = node.transform;

    // ---- Decompose bind pose ----
    glm::vec3 bindScale, bindPos, skew;
    glm::quat bindRot;
    glm::vec4 perspective;

    glm::decompose(bindLocal, bindScale, bindRot, bindPos, skew, perspective);
    bindRot = glm::normalize(bindRot);

    // ---- Start from bind pose ----
    // Note: We'll override these with animation data if available
    glm::vec3 pos = bindPos;
    glm::quat rot = bindRot;
    glm::vec3 scale = bindScale;

    // ---- Apply animation (override bind channels) ----
    Animation *animationToUse = blendAnim ? blendAnim : current;
    float timeToUse = blendAnim ? blendFactor : animatorTime;

    if (animationToUse)
    {
        if (const BoneAnimation *boneAnim = animationToUse->GetBoneAnimation(name))
        {
            // Animation completely replaces bind pose
            if (boneAnim->HasPositionAnimation())
            {
                pos = boneAnim->InterpolatePosition(timeToUse);
                
                // Lock root position if enabled (prevents sliding)
                if (lockRootPosition && node.boneIndex == skeleton->rootBoneIndex) {
                    pos = bindPos;  // Use bind pose position, ignore animation
                }
            }

            if (boneAnim->HasRotationAnimation())
            {
                rot = boneAnim->InterpolateRotation(timeToUse);
            }

            if (boneAnim->HasScaleAnimation())
            {
                scale = boneAnim->InterpolateScale(timeToUse);
            }

            // FIX (todo: "Terminate Micro-Scale Drift"): Flatten sub-0.5% scale
            // keys to identity before they accumulate down the Hips->Leg chain.
            // FBX/Mixamo clips bake tiny ~0.999x scale drift into bone keys;
            // compounded over the leg hierarchy this distorts L1/L2 limb lengths
            // and surfaces as leg stretching (more visible at larger visualScale).
            if (debugForceIdentityScale ||
                (std::abs(scale.x - 1.0f) < 0.005f &&
                 std::abs(scale.y - 1.0f) < 0.005f &&
                 std::abs(scale.z - 1.0f) < 0.005f))
                scale = glm::vec3(1.0f);
        }
    }

    // ---- PELVIS HEIGHT ADJUSTMENT: inject the smoothed pelvis drop as a
    // local-Y translation on the Hips bone so it propagates down both leg
    // chains (thigh → shin → ankle). CalculatePelvisAdjustment runs BEFORE
    // this (final) evaluation pass inside Update(), so the drop is in the
    // pose the legs are solved against in the SAME frame — no 1-frame lag.
    if (node.boneIndex != -1 && ikWorldScale > 0.0f) {
        static int hipsBoneIdx = -2;
        if (hipsBoneIdx == -2) hipsBoneIdx = skeleton->GetBoneIndex("Hips");
        if (node.boneIndex == hipsBoneIdx && hipsBoneIdx != -1) {
            pos.y -= (currentPelvisDropY / ikWorldScale);
        }
    }

    // ---- Rebuild local transform ----
    glm::mat4 localTransform =
        glm::translate(glm::mat4(1.0f), pos) *
        glm::mat4_cast(rot) *
        glm::scale(glm::mat4(1.0f), scale);

    // ---- Global ----
    glm::mat4 globalTransform = parent * localTransform;

    int boneIndex = node.boneIndex;

    if (boneIndex != -1)
    {
        // Apply IK: a LOCAL-frame rotation (knee-bend, identity by default)
        // followed by the ankle TRANSLATE, then propagate to children via the
        // recursion (parentGlobal = finalGlobal) - so a thigh rotation swings
        // the shin+foot, a shin rotation swings the foot, exactly like ikOffsets.
        glm::mat4 ikXform = ikRotations[boneIndex];
        if ((size_t)boneIndex < ikFootTilt.size() &&
            glm::length(ikFootTilt[boneIndex] - glm::quat(1.0f,0.0f,0.0f,0.0f)) > 1e-6f)
            ikXform = ikXform * glm::mat4_cast(ikFootTilt[boneIndex]);
        if (ikOffsets[boneIndex] != glm::vec3(0.0f))
            ikXform = ikXform * glm::translate(glm::mat4(1.0f), ikOffsets[boneIndex]);

        glm::mat4 finalGlobal = globalTransform * ikXform;

        globalBoneMatrices[boneIndex] = finalGlobal;

        // SKINNING FORMULA (standard Assimp):
        // finalBoneMatrix = globalInverseTransform * globalTransform * boneOffset
        // Without globalInverseTransform, FBX assets whose root node has a
        // non-identity transform (e.g. Mixamo's "mixamo.com" root with a
        // baked rotation/scale) place vertices in root-local space instead of
        // model space → T-pose / deformed vertices. The globalInverseTransform
        // cancels the root node transform so offset matrices (which map from
        // model space) line up with the animated global transforms.
        finalBoneMatrices[boneIndex] =
            skeleton->globalInverseTransform *
            finalGlobal *
            skeleton->bones[boneIndex].offset;

        // Pass the finalGlobal (with IK offset) as parent to children to maintain proper hierarchy
        for (const auto &child : node.children)
        {
            EvaluateNode(child, finalGlobal, blendAnim, blendFactor);
        }
    }
    else
    {
        // Still pass the global transform to children for proper hierarchy
        for (const auto &child : node.children)
        {
            EvaluateNode(child, globalTransform, blendAnim, blendFactor);
        }
    }
}

// ============================================================
// TRS-based Evaluation (for fast multi-layer blending)
// ============================================================
void Animator::EvaluateNodeTRS(
    const AssimpNodeData &node,
    const glm::mat4& parentGlobal,
    Animation* anim,
    float time,
    std::vector<Animator::BoneTRS>& outTRS)
{
    std::string name = NormalizeBoneName(node.name);

    glm::mat4 bindLocal = node.transform;

    // ---- Decompose bind pose ----
    glm::vec3 bindScale, bindPos, skew;
    glm::quat bindRot;
    glm::vec4 perspective;

    glm::decompose(bindLocal, bindScale, bindRot, bindPos, skew, perspective);
    bindRot = glm::normalize(bindRot);

    // ---- Start from bind pose ----
    glm::vec3 pos = bindPos;
    glm::quat rot = bindRot;
    glm::vec3 scale = bindScale;

    // ---- Apply animation (override bind channels) ----
    if (anim)
    {
        if (const BoneAnimation *boneAnim = anim->GetBoneAnimation(name))
        {
            if (boneAnim->HasPositionAnimation())
            {
                pos = boneAnim->InterpolatePosition(time);
                
                if (lockRootPosition && node.boneIndex == skeleton->rootBoneIndex) {
                    pos = bindPos;
                }
            }

            if (boneAnim->HasRotationAnimation())
            {
                rot = boneAnim->InterpolateRotation(time);
            }

            if (boneAnim->HasScaleAnimation())
            {
                scale = boneAnim->InterpolateScale(time);
            }

            // FIX (todo: "Terminate Micro-Scale Drift"): Flatten sub-0.5% scale
            // keys to identity before they accumulate down the Hips->Leg chain.
            // FBX/Mixamo clips bake tiny ~0.999x scale drift into bone keys;
            // compounded over the leg hierarchy this distorts L1/L2 limb lengths
            // and surfaces as leg stretching (more visible at larger visualScale).
            if (debugForceIdentityScale ||
                (std::abs(scale.x - 1.0f) < 0.005f &&
                 std::abs(scale.y - 1.0f) < 0.005f &&
                 std::abs(scale.z - 1.0f) < 0.005f))
                scale = glm::vec3(1.0f);
        }
    }

    int boneIndex = node.boneIndex;

    if (boneIndex != -1)
    {
        // Pre-sized by caller to numBones; no sparse resize needed.
        outTRS[boneIndex] = {pos, rot, scale};
    }

    // ---- Compute global for children ----
    glm::mat4 localTransform =
        glm::translate(glm::mat4(1.0f), pos) *
        glm::mat4_cast(rot) *
        glm::scale(glm::mat4(1.0f), scale);

    glm::mat4 globalTransform = parentGlobal * localTransform;

    for (const auto &child : node.children)
    {
        EvaluateNodeTRS(child, globalTransform, anim, time, outTRS);
    }
}

glm::vec3 Animator::GetBoneWorldPosition(int bone, const glm::mat4 &modelMat) const
{
    if (bone < 0 || bone >= (int)globalBoneMatrices.size())
        return glm::vec3(0.0f);

    glm::mat4 world = modelMat * globalBoneMatrices[bone];
    return glm::vec3(world * glm::vec4(0, 0, 0, 1));
}

bool Animator::IsFootPlanted(int bone) const
{
    if (bone < 0 || bone >= (int)currBoneWorldPos.size() || bone >= (int)prevBoneWorldPos.size())
        return false;

    // Check if the bone's Y position hasn't changed significantly (indicating it's planted on the ground)
    float verticalVelocity = std::abs(currBoneWorldPos[bone].y - prevBoneWorldPos[bone].y);
    
    // Also check if foot is near ground level
    float footHeight = currBoneWorldPos[bone].y;
    bool nearGround = footHeight < (footIKSettings.floorHeight + 0.2f);
    
    return (verticalVelocity < 0.01f) && nearGround;
}

// Helper function to get foot planting status for debugging
bool Animator::IsCharacterGrounded() const
{
    if (!footIKSettings.enabled) return false;
    
    int leftFoot = footIKSettings.leftFootBone;
    int rightFoot = footIKSettings.rightFootBone;
    
    bool leftPlanted = (leftFoot >= 0) ? IsFootPlanted(leftFoot) : false;
    bool rightPlanted = (rightFoot >= 0) ? IsFootPlanted(rightFoot) : false;
    
    // Character is grounded if at least one foot is planted
    return leftPlanted || rightPlanted;
}

void Animator::AddIKOffset(int bone, const glm::vec3 &offset, float weight)
{
    if (bone < 0 || bone >= (int)ikOffsets.size())
        return;
    ikOffsets[bone] = offset * weight;
}

glm::vec3 Animator::ConsumeRootMotion()
{
    glm::vec3 d = rootMotionDelta;
    rootMotionDelta = glm::vec3(0.0f);
    return d;
}

const std::vector<glm::mat4> &Animator::GetFinalBoneMatrices() const
{
    return finalBoneMatrices;
}

// ============================================================================
// BONE MATRIX BUFFER IMPLEMENTATION (UBO/SSBO)
// ============================================================================

bool Animator::InitializeBoneBuffer(size_t maxBones, const BoneBufferConfig& config)
{
    if (!boneBuffer) {
        boneBuffer = std::make_unique<BoneMatrixBuffer>();
    }
    
    bool success = boneBuffer->Initialize(maxBones, config);
    
    if (success) {
        std::cout << "[Animator] Bone buffer initialized: " << maxBones << " bones (" 
                  << boneBuffer->GetBufferTypeString() << ")\n";
    }
    
    return success;
}

bool Animator::UpdateBoneBuffer()
{
    if (!boneBuffer || !boneBuffer->IsInitialized()) {
        return false;
    }
    
    return boneBuffer->Update(finalBoneMatrices);
}

void Animator::BindBoneBuffer(GLuint bindingPoint) const
{
    if (boneBuffer && boneBuffer->IsInitialized()) {
        boneBuffer->Bind(bindingPoint);
    }
}

void Animator::PrintBoneBufferStats() const
{
    if (boneBuffer) {
        boneBuffer->PrintStats();
    }
}

Animation* Animator::GetCurrentAnimation() const
{
    // Return the primary active animation (highest weight)
    if (activeAnimations.empty()) return nullptr;
    
    // Find animation with highest weight
    const AnimationLayer* bestLayer = nullptr;
    float maxWeight = -1.0f;
    
    for (const auto& layer : activeAnimations) {
        if (layer.animation && layer.weight > maxWeight && layer.enabled) {
            maxWeight = layer.weight;
            bestLayer = &layer;
        }
    }
    
    return bestLayer ? bestLayer->animation : current;
}

float Animator::GetActiveAnimationTime(int layerIndex) const
{
    if (layerIndex < 0 || layerIndex >= static_cast<int>(activeAnimations.size())) {
        return 0.0f;
    }
    return activeAnimations[layerIndex].time;
}

const Animator::AnimationLayer* Animator::GetActiveLayer(int index) const {
    if (index < 0 || index >= static_cast<int>(activeAnimations.size())) return nullptr;
    return &activeAnimations[index];
}

void Animator::BlendToWithWeight(Animation *anim, float targetWeight, float duration)
{
    if (!anim)
        return;

    // Find if the animation is already in the active animations
    auto it = std::find_if(activeAnimations.begin(), activeAnimations.end(),
                           [anim](const AnimationLayer& layer) { return layer.animation == anim; });

    if (it != activeAnimations.end()) {
        // If the animation exists, update its target weight and blend duration
        it->targetWeight = targetWeight;
        it->blendDuration = duration;
        it->blendProgress = 0.0f;
    } else {
        // If the animation doesn't exist, add it as a new layer
        activeAnimations.emplace_back(anim, 0.0f, duration);
        activeAnimations.back().targetWeight = targetWeight;
    }
}

// GRADIENT BAND INTERPOLATION: Blend two animations with explicit weights
void Animator::BlendTwoAnimations(Animation *anim1, float weight1, Animation *anim2, float weight2, float dt)
{
    if (!anim1 && !anim2) return;

    // Normalize weights
    float totalWeight = weight1 + weight2;
    if (totalWeight < 0.001f) return;

    weight1 /= totalWeight;
    weight2 /= totalWeight;

    // CRITICAL FIX: Don't clear layers - preserve animation time!
    // Find or create layer for anim1
    bool foundAnim1 = false;
    for (auto& layer : activeAnimations) {
        if (layer.animation == anim1) {
            // Smoothly interpolate weight to prevent popping
            layer.targetWeight = weight1;
            if (std::abs(layer.weight - weight1) > 0.01f) {
                layer.weight = glm::mix(layer.weight, weight1, 10.0f * dt);
            } else {
                layer.weight = weight1;
            }
            layer.enabled = true;
            foundAnim1 = true;
            break;
        }
    }
    if (!foundAnim1 && anim1) {
        activeAnimations.emplace_back(anim1, weight1, 0.0f);
        activeAnimations.back().targetWeight = weight1;
        activeAnimations.back().blendProgress = 1.0f;
    }
    
    // Find or create layer for anim2
    bool foundAnim2 = false;
    for (auto& layer : activeAnimations) {
        if (layer.animation == anim2) {
            // Smoothly interpolate weight to prevent popping
            layer.targetWeight = weight2;
            if (std::abs(layer.weight - weight2) > 0.01f) {
                layer.weight = glm::mix(layer.weight, weight2, 10.0f * dt);
            } else {
                layer.weight = weight2;
            }
            layer.enabled = true;
            foundAnim2 = true;
            break;
        }
    }
    if (!foundAnim2 && anim2) {
        activeAnimations.emplace_back(anim2, weight2, 0.0f);
        activeAnimations.back().targetWeight = weight2;
        activeAnimations.back().blendProgress = 1.0f;
    }
    
    // Disable any other layers that shouldn't be active (but don't remove them)
    for (auto& layer : activeAnimations) {
        if (layer.animation != anim1 && layer.animation != anim2) {
            layer.targetWeight = 0.0f;
            layer.enabled = false;
        }
    }
}

void Animator::AddAnimationLayer(Animation *animation, float weight, float blendDuration)
{
    if (!animation)
        return;

    // Add the animation as a new layer with the specified weight
    activeAnimations.emplace_back(animation, weight, blendDuration);
}

void Animator::UploadToTexture(GLuint texID)
{
    if (finalBoneMatrices.empty())
        return;

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texID);

    // Upload the final bone matrices to the texture
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 4, finalBoneMatrices.size(), 0,
                 GL_RGBA, GL_FLOAT, finalBoneMatrices.data());

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

void Animator::Upload(Shader &shader)
{
    if (finalBoneMatrices.empty())
        return;

    // Upload the final bone matrices to the shader
    shader.use();
    
    // Assuming the shader has a uniform array for bone matrices
    for (unsigned int i = 0; i < finalBoneMatrices.size(); i++)
    {
        std::string uniformName = "finalBonesMatrices[" + std::to_string(i) + "]";
        shader.setMat4(uniformName.c_str(), finalBoneMatrices[i]);
    }
}

void Animator::SetAnimationWeight(int layerIndex, float weight)
{
    if (layerIndex < 0 || layerIndex >= (int)activeAnimations.size())
        return;

    activeAnimations[layerIndex].targetWeight = weight;
    activeAnimations[layerIndex].weight = weight; // Set current weight to target immediately
}

void Animator::RemoveAnimationLayer(int layerIndex)
{
    if (layerIndex < 0 || layerIndex >= (int)activeAnimations.size())
        return;

    activeAnimations.erase(activeAnimations.begin() + layerIndex);
}

void Animator::RegisterAnimationEvent(Animation* animation, float time, const std::string& eventName)
{
    AnimationEventTrigger event;
    event.animation = animation;
    event.time = time;
    event.eventName = eventName;
    event.callback = nullptr;
    event.triggered = false;
    event.repeatable = true;
    
    animationEvents.insert(event);
}

void Animator::RegisterAnimationEventWithCallback(Animation* animation, float time, const std::string& eventName, std::function<void()> callback)
{
    AnimationEventTrigger event;
    event.animation = animation;
    event.time = time;
    event.eventName = eventName;
    event.callback = callback;
    event.triggered = false;
    event.repeatable = true;
    
    animationEvents.insert(event);
}

void Animator::UnregisterAnimationEvent(Animation* animation, float time, const std::string& eventName)
{
    AnimationEventTrigger event;
    event.animation = animation;
    event.time = time;
    event.eventName = eventName;
    
    animationEvents.erase(event);
}

void Animator::ClearAnimationEvents()
{
    animationEvents.clear();
}

void Animator::SetEventRepeatable(Animation* animation, const std::string& eventName, bool repeatable)
{
    for (auto& event : animationEvents) {
        if (event.animation == animation && event.eventName == eventName) {
            const_cast<AnimationEventTrigger&>(event).repeatable = repeatable;
            if (!repeatable) {
                const_cast<AnimationEventTrigger&>(event).triggered = false;
            }
        }
    }
}

void Animator::SetAnimationEventCallback(const AnimationEventCallback& callback)
{
    eventCallback = callback;
}

void Animator::UpdateAnimationBlending(float dt)
{
    // First pass: update times and detect loops
    std::vector<int> layersNeedingCrossFade;

    for (size_t i = 0; i < activeAnimations.size(); i++)
    {
        auto& layer = activeAnimations[i];
        if (!layer.animation || !layer.enabled) continue;

        float animDuration = layer.animation->GetDuration();
        float speed = layer.animation->speed;  // Speed multiplier

        if (animDuration <= 0.01f) continue;  // Skip very short animations

        // layer.time is in seconds, dt is in seconds
        layer.time += dt * speed;

        // If we crossed the loop point this frame, mark for cross-fade
        // DISABLED for motion matching - it handles looping manually
        // float prevTime = layer.time;
        // if (prevTime < animDuration && layer.time >= animDuration) {
        //     layersNeedingCrossFade.push_back(i);
        //     layer.time = fmod(layer.time, animDuration);
        // }

        // Simple looping without cross-fade
        if (layer.time >= animDuration) {
            layer.time = fmod(layer.time, animDuration);
        }
    }

    // DISABLED: Create cross-fade layers for animations that looped
    // Motion matching handles smooth transitions, we don't need cross-fade on loop
    /*
    for (int layerIdx : layersNeedingCrossFade) {
        if (activeAnimations.size() >= 6) break;  // Limit layers

        auto& sourceLayer = activeAnimations[layerIdx];
        float crossFadeDuration = 0.15f;  // 150ms cross-fade

        // Create new layer starting from beginning
        AnimationLayer crossFadeLayer(sourceLayer.animation, 1.0f, crossFadeDuration);
        crossFadeLayer.time = 0.0f;
        crossFadeLayer.targetWeight = 1.0f;
        crossFadeLayer.blendProgress = 0.0f;

        // Mark source layer to fade out
        sourceLayer.targetWeight = 0.0f;
        sourceLayer.blendDuration = crossFadeDuration;
        sourceLayer.blendProgress = 0.0f;

        activeAnimations.push_back(crossFadeLayer);
    }
    */

    // Second pass: update blend weights
    for (auto& layer : activeAnimations)
    {
        if (!layer.animation || !layer.enabled) continue;

        // Update blend progress and interpolate weight.
        // The ramp must also run for layers that already finished their fade-IN
        // (blendProgress == 1.0) but now have a new targetWeight to fade OUT to
        // (a newer clip was blended over them) - otherwise old clips wedge at
        // full weight forever.
        if (layer.blendDuration > 0.0f)
        {
            if (layer.blendProgress < 1.0f)
            {
                layer.blendProgress = glm::min(1.0f, layer.blendProgress + (dt / layer.blendDuration));
            }

            float blendSpeed = 1.0f / layer.blendDuration;
            float rampT = glm::clamp(blendSpeed * dt, 0.0f, 1.0f);
            layer.weight = glm::mix(layer.weight, layer.targetWeight, rampT);

            if (layer.blendProgress >= 1.0f) {
                layer.weight = layer.targetWeight;
            }
        }

        // Trigger animation events
        for (auto& event : animationEvents)
        {
            if (event.animation == layer.animation)
            {
                float lastFrameTime = layer.time - (dt * layer.animation->GetTicksPerSecond());
                bool shouldTrigger = false;

                if ((lastFrameTime <= event.time && layer.time >= event.time) ||
                    (lastFrameTime > layer.time && (lastFrameTime >= event.time || layer.time <= event.time)))
                {
                    shouldTrigger = true;
                }

                if (shouldTrigger && (event.repeatable || !event.triggered))
                {
                    if (!event.repeatable) {
                        const_cast<AnimationEventTrigger&>(event).triggered = true;
                    }

                    if (event.callback) {
                        event.callback();
                    }
                    else if (eventCallback) {
                        eventCallback(event.eventName);
                    }
                }
            }
        }
    }

    // Cleanup: Remove layers that have faded out
    // CRITICAL FIX: Be VERY conservative - only remove layers that have been 
    // fully faded for multiple frames to prevent animation popping
    static std::map<Animation*, int> s_fadeOutCounter;  // Track frames at zero weight
    
    if (activeAnimations.size() > 1) {
        size_t before = activeAnimations.size();
        
        // First pass: mark layers for removal
        std::vector<size_t> layersToRemove;
        for (size_t i = 0; i < activeAnimations.size(); i++) {
            auto& layer = activeAnimations[i];
            
            // Only consider removal if:
            // 1. Weight is essentially zero
            // 2. Target weight is zero
            // 3. Blend is complete
            // 4. Has been at zero for multiple frames (prevents popping)
            if (layer.weight < 0.001f 
                && layer.targetWeight < 0.001f
                && layer.blendProgress >= 1.0f)
            {
                // Track how long this layer has been faded
                s_fadeOutCounter[layer.animation]++;
                
                // Only remove after 10 frames (~0.16s) at zero weight
                if (s_fadeOutCounter[layer.animation] > 10) {
                    layersToRemove.push_back(i);
                    s_fadeOutCounter.erase(layer.animation);
                }
            } else {
                // Reset counter if layer becomes active again
                s_fadeOutCounter.erase(layer.animation);
            }
        }
        
        // Remove marked layers (in reverse order to preserve indices)
        for (auto it = layersToRemove.rbegin(); it != layersToRemove.rend(); ++it) {
            activeAnimations.erase(activeAnimations.begin() + *it);
        }

        if (activeAnimations.size() != before && activeAnimations.size() > 0) {
            std::cout << "[Cleanup] Removed " << (before - activeAnimations.size()) << " faded layers\n";
        }
    }

    // CRITICAL FIX: Disable automatic layer reordering
    // Reordering causes animation time resets and popping
    // The blend weights should determine which animation is dominant, not layer order
    /*
    if (activeAnimations.size() > 1) {
        size_t bestIdx = 0;
        float bestTarget = activeAnimations[0].targetWeight;
        for (size_t i = 1; i < activeAnimations.size(); i++) {
            if (activeAnimations[i].targetWeight > bestTarget) {
                bestTarget = activeAnimations[i].targetWeight;
                bestIdx = i;
            }
        }
        if (bestIdx != 0) {
            std::iter_swap(activeAnimations.begin(), activeAnimations.begin() + bestIdx);
            std::cout << "[Reorder] Swapped layers, now first has target=" << bestTarget << "\n";
        }
    }
    */

    // Update queued animations
    for (auto& queued : queuedAnimations)
    {
        queued.blendProgress = glm::min(1.0f, queued.blendProgress + (dt / queued.blendDuration));
        queued.weight = glm::mix(0.0f, queued.targetWeight, queued.blendProgress);

        if (queued.blendProgress >= 1.0f)
        {
            activeAnimations.push_back(queued);
        }
    }

    queuedAnimations.erase(
        std::remove_if(queuedAnimations.begin(), queuedAnimations.end(),
                      [](const AnimationLayer& layer) { return layer.blendProgress >= 1.0f; }),
        queuedAnimations.end());
}

void Animator::SetLayerPriority(int layerIndex, int priority)
{
    if (layerIndex < 0 || layerIndex >= (int)activeAnimations.size())
        return;
        
    activeAnimations[layerIndex].priority = priority;
}

void Animator::SetLayerAdditive(int layerIndex, bool additive)
{
    if (layerIndex < 0 || layerIndex >= (int)activeAnimations.size())
        return;
        
    activeAnimations[layerIndex].additive = additive;
}

void Animator::SetLayerBoneMask(int layerIndex, const std::vector<bool>& mask)
{
    if (layerIndex < 0 || layerIndex >= (int)activeAnimations.size())
        return;
        
    activeAnimations[layerIndex].boneMask = mask;
}

void Animator::FadeInLayer(int layerIndex, float duration)
{
    if (layerIndex < 0 || layerIndex >= (int)activeAnimations.size())
        return;
        
    activeAnimations[layerIndex].fadeInDuration = duration;
    activeAnimations[layerIndex].enabled = true;
}

void Animator::FadeOutLayer(int layerIndex, float duration)
{
    if (layerIndex < 0 || layerIndex >= (int)activeAnimations.size())
        return;
        
    activeAnimations[layerIndex].fadeOutDuration = duration;
}

void Animator::EnableLayer(int layerIndex, bool enable)
{
    if (layerIndex < 0 || layerIndex >= (int)activeAnimations.size())
        return;
        
    activeAnimations[layerIndex].enabled = enable;
}

int Animator::GetLayerByAnimation(Animation* animation) const
{
    for (size_t i = 0; i < activeAnimations.size(); ++i)
    {
        if (activeAnimations[i].animation == animation)
        {
            return static_cast<int>(i);
        }
    }
    return -1; // Not found
}

void Animator::ClearCache()
{
    cachedAnimationTimes.clear();
    cachedBoneTransforms.clear();
    cacheValid = false;
}

void Animator::SetLayerBlendType(int layerIndex, BlendType blendType)
{
    if (layerIndex < 0 || layerIndex >= (int)activeAnimations.size())
        return;
        
    activeAnimations[layerIndex].blendType = blendType;
}

void Animator::SetDirectionalBlendParams(int layerIndex, const glm::vec2& direction, float angleThreshold)
{
    if (layerIndex < 0 || layerIndex >= (int)activeAnimations.size())
        return;
        
    activeAnimations[layerIndex].direction = direction;
    activeAnimations[layerIndex].angleThreshold = angleThreshold;
}

void Animator::SetUpperLowerBodySeparation(int layerIndex, bool upperBodyOnly, bool lowerBodyOnly)
{
    if (layerIndex < 0 || layerIndex >= (int)activeAnimations.size())
        return;
        
    activeAnimations[layerIndex].upperBodyOnly = upperBodyOnly;
    activeAnimations[layerIndex].lowerBodyOnly = lowerBodyOnly;
}

void Animator::CrossFadeBetweenLayers(int fromLayer, int toLayer, float duration)
{
    if (fromLayer < 0 || fromLayer >= (int)activeAnimations.size() ||
        toLayer < 0 || toLayer >= (int)activeAnimations.size())
        return;
        
    // Fade out the 'from' layer
    activeAnimations[fromLayer].targetWeight = 0.0f;
    activeAnimations[fromLayer].blendDuration = duration;
    activeAnimations[fromLayer].blendProgress = 0.0f;
    
    // Fade in the 'to' layer
    activeAnimations[toLayer].targetWeight = 1.0f;
    activeAnimations[toLayer].blendDuration = duration;
    activeAnimations[toLayer].blendProgress = 0.0f;
}

void Animator::SetLayerSyncPoint(int layerIndex, Animation* animation, float syncTime)
{
    if (layerIndex < 0 || layerIndex >= (int)activeAnimations.size())
        return;
        
    if (activeAnimations[layerIndex].animation == animation) {
        activeAnimations[layerIndex].syncTime = syncTime;
    }
}

Animation Animator::RetargetAnimationToSkeleton(const Animation& sourceAnim, const Skeleton& targetSkel, float scale)
{
    if (!skeleton) {
        // If no source skeleton is available, return the original animation
        return sourceAnim;
    }
    
    // Use the AnimationRetargeting utility class
    return AnimationRetargeting::RetargetAnimation(sourceAnim, *skeleton, targetSkel, scale);
}

Animation Animator::RetargetMixamoAnimationToSkeleton(const Animation& sourceAnim, const Skeleton& targetSkel, float scale)
{
    if (!skeleton) {
        // If no source skeleton is available, return the original animation
        return sourceAnim;
    }
    
    // First normalize the Mixamo animation to fix pose issues
    Animation normalizedAnim = AnimationRetargeting::NormalizeToStandardPose(sourceAnim, *skeleton);
    
    // Then retarget to the target skeleton
    return AnimationRetargeting::RetargetAnimation(normalizedAnim, *skeleton, targetSkel, scale);
}

Animation Animator::NormalizeAnimation(const Animation& sourceAnim, const Skeleton& skeleton)
{
    // Normalize the animation to fix common pose issues
    return AnimationRetargeting::NormalizeToStandardPose(sourceAnim, skeleton);
}

void Animator::SetAnimationQuality(AnimationQualityLevel level)
{
    qualityLevel = level;
    
    // Apply quality settings to all active animations
    switch (level) {
        case AnimationQualityLevel::HIGH:
            // No compression, full detail
            for (auto& layer : activeAnimations) {
                if (layer.animation) {
                    layer.animation->ReduceKeyframes(0.001f); // Minimal reduction
                }
            }
            break;
        case AnimationQualityLevel::MEDIUM:
            for (auto& layer : activeAnimations) {
                if (layer.animation) {
                    layer.animation->ReduceKeyframes(0.01f);
                }
            }
            break;
        case AnimationQualityLevel::LOW:
            for (auto& layer : activeAnimations) {
                if (layer.animation) {
                    layer.animation->ReduceKeyframes(0.05f);
                }
            }
            break;
        case AnimationQualityLevel::VERY_LOW:
            for (auto& layer : activeAnimations) {
                if (layer.animation) {
                    layer.animation->ReduceKeyframes(0.1f);
                }
            }
            break;
    }
}

void Animator::SetDistanceBasedLOD(float nearDist, float farDist)
{
    lodNearDistance = nearDist;
    lodFarDistance = farDist;
}

void Animator::SetBoneLODThreshold(int highDetailBones, int lowDetailBones)
{
    highDetailBoneThreshold = highDetailBones;
    lowDetailBoneThreshold = lowDetailBones;
}

void Animator::UpdateAnimationLOD(const glm::vec3& viewerPosition, const glm::vec3& modelPosition)
{
    if (!lodEnabled) return;
    
    float distance = glm::distance(viewerPosition, modelPosition);
    
    if (distance < lodNearDistance) {
        // Close - high detail
        SetAnimationQuality(AnimationQualityLevel::HIGH);
    } else if (distance < lodFarDistance) {
        // Medium distance - medium detail
        SetAnimationQuality(AnimationQualityLevel::MEDIUM);
    } else {
        // Far away - low detail
        SetAnimationQuality(AnimationQualityLevel::LOW);
    }

    // Also adjust based on number of bones if needed
    if (skeleton && static_cast<int>(skeleton->bones.size()) > highDetailBoneThreshold) {
        // Too many bones for high quality, reduce quality
        if (qualityLevel == AnimationQualityLevel::HIGH) {
            SetAnimationQuality(AnimationQualityLevel::MEDIUM);
        }
    }
}

// ============================================================
// FOOT IK IMPLEMENTATION
// ============================================================

void Animator::SetFootIKEnabled(bool enabled)
{
    footIKSettings.enabled = enabled;
}

void Animator::SetFootIKSettings(const FootIKSettings& settings)
{
    footIKSettings = settings;
}

void Animator::SetFloorHeight(float height)
{
    footIKSettings.floorHeight = height;
}

void Animator::SetTerrainHeightFn(const std::function<float(float,float)>& fn)
{
    m_terrainFn = fn;
}

void Animator::SetFootBones(int leftFoot, int rightFoot, int leftToe, int rightToe,
                          int leftUpLeg, int rightUpLeg, int leftLeg, int rightLeg)
{
    footIKSettings.leftFootBone = leftFoot;
    footIKSettings.rightFootBone = rightFoot;
    footIKSettings.leftToeBone = leftToe;
    footIKSettings.rightToeBone = rightToe;
    footIKSettings.leftUpLegBone = leftUpLeg;
    footIKSettings.rightUpLegBone = rightUpLeg;
    footIKSettings.leftLegBone = leftLeg;
    footIKSettings.rightLegBone = rightLeg;
}

void Animator::SetIKWorldScale(float scale)
{
    ikWorldScale = scale;
}

void Animator::ClearLegSolveTelemetry(bool isLeftLeg)
{
    LegDebugInfo& dl = isLeftLeg ? debugProfile.leftLeg : debugProfile.rightLeg;
    dl.solveOk = false;
    dl.reachClamped = false;
    dl.softLimited = false;
    dl.hitIKLimit = false;
    dl.dampingActive = false;
    dl.dampingFactor = 0.0f;
    dl.dampingLagDeg = 0.0f;
    dl.thighIkDeg = 0.0f;
    dl.shinIkDeg = 0.0f;
    dl.ankleOffsetModel = 0.0f;
    dl.ankleOffsetWorldM = 0.0f;
    dl.reachDeficit = 0.0f;
}

// ============================================================
// HEIGHT-SCALED IK CAPS
// ============================================================
void Animator::SetCharacterHeight(float heightMeters)
{
    characterHeightM = (std::isfinite(heightMeters) && heightMeters > 0.05f)
                           ? heightMeters : 0.0f;
    debugProfile.characterHeightM = characterHeightM;
    debugProfile.pelvisDropCap = GetPelvisDropCap();
}

float Animator::GetHeightScale() const
{
    if (characterHeightM <= 0.0f) return 1.0f;
    return glm::clamp(characterHeightM / 1.8f, 0.25f, 2.0f);
}

float Animator::GetPelvisDropCap() const
{
    float legCap = glm::min(dynamicLeftLegLength, dynamicRightLegLength) * 0.4f;
    if (!(legCap > 0.0f)) legCap = 0.12f;
    // 0.12 m at the 1.8 m reference height. Scales linearly with the actor so a
    // short/big character never sinks its pelvis proportionally too far.
    const float heightCap = (characterHeightM > 0.0f)
                                ? characterHeightM * (0.12f / 1.8f)
                                : 0.12f;
    return glm::min(legCap, heightCap);
}

// ============================================================
// PELVIS HEIGHT ADJUSTMENT (knee-bend stretch fix)
// ============================================================
// Problem: when a planted foot target sits below the animated ankle
// (walking down a step, squatting, etc.), the two-bone IK solver
// clamps the reach to L1+L2 and shoves the residual into ankleOffset.
// This visibly STRETCHES the leg (ankle dragged past the knee) and
// the knee-bend looks unnatural / lagged.
//
// Solution: measure how far each leg is from fully reaching its target,
// then drop the Hips bone (propagates down both leg chains) by the
// deficit so the knee bend carries the foot down instead of the ankle
// offset stretching the leg.

void Animator::CacheLegLengths()
{
    // Lazily computed — only once (guarded by > 0.0f check).
    // Re-evaluates if the cache is invalidated (e.g. bone reindexing).
    if (dynamicLeftLegLength > 0.0f && dynamicRightLegLength > 0.0f) return;

    const auto& bp = currBoneWorldPos;
    // currBoneWorldPos is in MODEL space (pre-model-matrix). The model
    // matrix carries an import scale (ikWorldScale ≈ 0.003) that converts
    // model units to world metres. Multiply by ikWorldScale so the cached
    // reach radii match the world-space distances computed in
    // CalculatePelvisAdjustment (which transforms through modelMatrix).
    // The model matrix already carries the full editor/import scale via
    // ikWorldScale, so no extra hand-tuned multiplier belongs here. The old
    // hardcoded * 0.7f corrupted the reach math for any other character scale
    // (the pelvis solver then miscalculated on over-extended legs).
    const float scaleFactor = (ikWorldScale > 0.0f) ? ikWorldScale : 1.0f;
    int lt = footIKSettings.leftUpLegBone;
    int ls = footIKSettings.leftLegBone;
    int lf = footIKSettings.leftFootBone;
    if (lt >= 0 && ls >= 0 && lf >= 0 &&
        (size_t)lt < bp.size() && (size_t)ls < bp.size() && (size_t)lf < bp.size()) {
        float L1 = glm::length(bp[ls] - bp[lt]) * scaleFactor;
        float L2 = glm::length(bp[lf] - bp[ls]) * scaleFactor;
        dynamicLeftLegLength = (L1 > 1e-4f && L2 > 1e-4f) ? (L1 + L2) : 0.85f;
    } else {
        dynamicLeftLegLength = 0.85f;
    }

    int rt = footIKSettings.rightUpLegBone;
    int rs = footIKSettings.rightLegBone;
    int rf = footIKSettings.rightFootBone;
    if (rt >= 0 && rs >= 0 && rf >= 0 &&
        (size_t)rt < bp.size() && (size_t)rs < bp.size() && (size_t)rf < bp.size()) {
        float L1 = glm::length(bp[rs] - bp[rt]) * scaleFactor;
        float L2 = glm::length(bp[rf] - bp[rs]) * scaleFactor;
        dynamicRightLegLength = (L1 > 1e-4f && L2 > 1e-4f) ? (L1 + L2) : 0.85f;
    } else {
        dynamicRightLegLength = 0.85f;
    }

    if (dynamicLeftLegLength > 0.0f) {
        std::cout << "[PelvisIK] Left leg reach  (L1+L2) = " << dynamicLeftLegLength << "m\n";
    }
    if (dynamicRightLegLength > 0.0f) {
        std::cout << "[PelvisIK] Right leg reach (L1+L2) = " << dynamicRightLegLength << "m\n";
    }
}

// Exposed leg-reach metrics for the MotionMatcher pelvis-damping pass (Fix 2
// from updated todo).
float Animator::GetLeftLegMaxReach() const {
    if (dynamicLeftLegLength <= 0.0f)
        const_cast<Animator*>(this)->CacheLegLengths();
    return dynamicLeftLegLength > 0.0f ? dynamicLeftLegLength : 0.85f;
}
float Animator::GetRightLegMaxReach() const {
    if (dynamicRightLegLength <= 0.0f)
        const_cast<Animator*>(this)->CacheLegLengths();
    return dynamicRightLegLength > 0.0f ? dynamicRightLegLength : 0.85f;
}

void Animator::CalculatePelvisAdjustment(float dt, const glm::mat4& modelMatrix)
{
    // Snapshot the pelvis drop that was active during THIS frame's first
    // skeleton pass (evaluateBoneMatrices in Update). SolveLegIK runs against
    // the first-pass bone positions, so it needs the delta between that pass
    // and the final revalidation pass to stay in sync — preventing the 1-frame
    // leg stretch/jitter when the pelvis drops mid-frame. Must happen before
    // the early-out below mutates currentPelvisDropY.
    prevPelvisDropY = currentPelvisDropY;

    if (!footIKSettings.enabled || !skeleton || dt <= 0.0f) {
        // No IK active — smoothly release any residual pelvis drop back to 0.
        currentPelvisDropY = glm::mix(currentPelvisDropY, 0.0f,
                                      1.0f - std::exp(-10.0f * dt));
        return;
    }

    CacheLegLengths();

    // Leave a 5 % safety cushion so the analytical solver never approaches its
    // 175-degree hyper-extension limit — that keeps knees permanently
    // micro-bent (anatomically correct) and eliminates the "locked-straight"
    // look on flat ground.
    float leftMaxReach  = dynamicLeftLegLength  * glm::clamp(footIKSettings.pelvisReachFactor, 0.5f, 1.0f);
    float rightMaxReach = dynamicRightLegLength * glm::clamp(footIKSettings.pelvisReachFactor, 0.5f, 1.0f);

    float leftDeficit  = 0.0f;
    float rightDeficit = 0.0f;

    // --- Left leg ---
    int lt = footIKSettings.leftUpLegBone;
    if (lt >= 0 && leftFootIK.isLocked &&
        (size_t)lt < currBoneWorldPos.size()) {
        glm::vec3 hipWorld = glm::vec3(modelMatrix * glm::vec4(currBoneWorldPos[lt], 1.0f));
        float currentDist = glm::distance(hipWorld, leftFootIK.targetPosition);
        if (currentDist > leftMaxReach) {
            leftDeficit = currentDist - leftMaxReach;
        }
    }

    // --- Right leg ---
    int rt = footIKSettings.rightUpLegBone;
    if (rt >= 0 && rightFootIK.isLocked &&
        (size_t)rt < currBoneWorldPos.size()) {
        glm::vec3 hipWorld = glm::vec3(modelMatrix * glm::vec4(currBoneWorldPos[rt], 1.0f));
        float currentDist = glm::distance(hipWorld, rightFootIK.targetPosition);
        if (currentDist > rightMaxReach) {
            rightDeficit = currentDist - rightMaxReach;
        }
    }

    // Drop the pelvis by whichever leg is straining the most — the Hips bone
    // translates downward in model space and propagates to both thighs/shins.
    float targetDrop = glm::max(leftDeficit, rightDeficit);

    // Asymmetric smoothing: drop fast (keep feet planted on sudden drops),
    // rise slowly (avoids the stomp/jerk when recovering). This kills the
    // lag-and-stretch look.
    float blendSpeed = (targetDrop > currentPelvisDropY) ? 25.0f : 10.0f;
    // Exponential (not blendSpeed*dt) so a long frame cannot extrapolate the
    // mix past the target and make the hips overshoot/pump.
    dbgLastPelvisRate = blendSpeed;
    dbgLastPelvisAlpha = 1.0f - std::exp(-blendSpeed * dt);
    currentPelvisDropY = glm::mix(currentPelvisDropY, targetDrop, dbgLastPelvisAlpha);

    // Cap the crouch so the pelvis never sinks into the floor (height-scaled).
    currentPelvisDropY = glm::clamp(currentPelvisDropY, 0.0f,
                                    GetPelvisDropCap());
}

// Extract a pure rotation quaternion from a (possibly scaled) matrix. Defined
// further down with the other IK solvers; declared here so the ankle-offset
// frame conversion in UpdateFootIK can use it.
static glm::quat QuatFromMat(const glm::mat4& m);

void Animator::UpdateFootIK(float dt, const glm::mat4& modelMatrix, bool isMoving)
{
    AnimDbgScope dbgScope(&dbgFootIKAccumMs);
    // SINGLE LEG-IK OWNER. This function is the only place that detects plants,
    // locks feet, owns the pelvis drop and writes the leg IK rotations. The
    // motion matcher no longer solves legs or keeps a second lock state; the
    // caller only publishes the model matrix, terrain, floor and ground speed.

    // Save the previous frame's leg ikRotations BEFORE resetting, so SolveLegIK
    // can compute true "no-IK" bone matrices by undoing them. If we reset first,
    // gT_noIK = globalBoneMatrices * inverse(identity) = the OLD-IK matrix,
    // which bakes stale leg twist into the base the two-bone solver rotates.
    glm::mat4 oldLeftThighIk(1.0f), oldRightThighIk(1.0f);
    glm::mat4 oldLeftShinIk(1.0f), oldRightShinIk(1.0f);
    {
        const int lt = footIKSettings.leftUpLegBone;
        const int rt = footIKSettings.rightUpLegBone;
        const int ls = footIKSettings.leftLegBone;
        const int rs = footIKSettings.rightLegBone;
        if (lt >= 0 && lt < (int)ikRotations.size()) oldLeftThighIk  = ikRotations[lt];
        if (rt >= 0 && rt < (int)ikRotations.size()) oldRightThighIk = ikRotations[rt];
        if (ls >= 0 && ls < (int)ikRotations.size()) oldLeftShinIk   = ikRotations[ls];
        if (rs >= 0 && rs < (int)ikRotations.size()) oldRightShinIk  = ikRotations[rs];
    }

    // Reset two-bone knee-bend rotations every frame (SET semantics, like
    // ikOffsets) so a disabled/stale frame never leaves a stale leg twist.
    {
        const int legBones[] = {
            footIKSettings.leftUpLegBone, footIKSettings.rightUpLegBone,
            footIKSettings.leftLegBone,  footIKSettings.rightLegBone
        };
        for (int b : legBones) {
            if (b >= 0 && b < (int)ikRotations.size())
                ikRotations[b] = glm::mat4(1.0f);
        }
        // Clear per-foot ground tilt (recomputed below from this frame's pose so
        // a foot that's no longer planted goes flat instead of holding last slope).
        const int footBones[] = { footIKSettings.leftFootBone, footIKSettings.rightFootBone };
        for (int b : footBones) {
            if (b >= 0 && b < (int)ikFootTilt.size())
                ikFootTilt[b] = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        }
    }

    // Make the saved old IK transforms available to SolveLegIK.
    savedOldLeftThighIk  = oldLeftThighIk;
    savedOldRightThighIk = oldRightThighIk;
    savedOldLeftShinIk   = oldLeftShinIk;
    savedOldRightShinIk  = oldRightShinIk;

    if (!footIKSettings.enabled || !skeleton) return;

    int leftFoot = footIKSettings.leftFootBone;
    int rightFoot = footIKSettings.rightFootBone;

    if (leftFoot < 0 || rightFoot < 0) return;  // Foot bones not set

    // NaN protection: Check if bone positions are valid
    if (leftFoot >= (int)currBoneWorldPos.size() || rightFoot >= (int)currBoneWorldPos.size()) {
        static int warnCount = 0;
        if (++warnCount < 5) {
            std::cout << "[FootIK] WARNING: Bone index out of range! L=" << leftFoot 
                      << " R=" << rightFoot << " size=" << currBoneWorldPos.size() << "\n";
        }
        return;
    }

    // Check for NaN in bone positions
    glm::vec3& leftFootPos = currBoneWorldPos[leftFoot];
    glm::vec3& rightFootPos = currBoneWorldPos[rightFoot];
    
    bool leftValid = std::isfinite(leftFootPos.x) && std::isfinite(leftFootPos.y) && std::isfinite(leftFootPos.z);
    bool rightValid = std::isfinite(rightFootPos.x) && std::isfinite(rightFootPos.y) && std::isfinite(rightFootPos.z);
    
    if (!leftValid || !rightValid) {
        static int warnCount = 0;
        if (++warnCount < 5) {
            std::cout << "[FootIK] WARNING: NaN in bone positions! L=(" 
                      << leftFootPos.x << "," << leftFootPos.y << "," << leftFootPos.z << ") R=("
                      << rightFootPos.x << "," << rightFootPos.y << "," << rightFootPos.z << ")\n";
            // Debug: Check a few more bones to see pattern
            if (currBoneWorldPos.size() > 0) {
                glm::vec3& rootPos = currBoneWorldPos[0];
                std::cout << "[FootIK]   Root bone[0]: (" << rootPos.x << "," << rootPos.y << "," << rootPos.z << ")\n";
            }
            if (currBoneWorldPos.size() > 55) {
                glm::vec3& hipPos = currBoneWorldPos[55];
                std::cout << "[FootIK]   Bone[55] (rightupleg): (" << hipPos.x << "," << hipPos.y << "," << hipPos.z << ")\n";
            }
        }
        // Clear IK offsets to prevent NaN propagation
        if (leftFoot < (int)ikOffsets.size()) ikOffsets[leftFoot] = glm::vec3(0.0f);
        if (rightFoot < (int)ikOffsets.size()) ikOffsets[rightFoot] = glm::vec3(0.0f);
        return;
    }

    // This pass owns the leg solve; clear last frame's solver telemetry so a
    // leg that is not solved this frame never reports a stale reach clamp or
    // ankle residual.
    ClearLegSolveTelemetry(true);
    ClearLegSolveTelemetry(false);

    // RAW POSE ONLY. Plant detection, anchors, reach and speed are measured on
    // the no-IK, no-drop reference pose captured in Update(). Using the drawn
    // (previous-frame IK) pose made the IK feed its own input: a stretched
    // frame looked planted and kept the bad target alive.
    const bool hasRawPose = !rawModelPositions.empty() &&
                            rawModelPositions.size() == currBoneWorldPos.size();
    auto animFootPos = [&](int bone) -> glm::vec3 {
        if (hasRawPose) return rawModelPositions[bone];
        return currBoneWorldPos[bone];
    };

    float floorY = footIKSettings.floorHeight;

    // Console logging is off by default; the editor UI reads the live
    // AnimationDebugProfile telemetry instead of spamming stdout every frame.
    const bool printDebug = false;

    if (printDebug) {
        std::cout << "[FootIK] floorY=" << floorY << " charPos.y≈" << (currBoneWorldPos.size() > 0 ? currBoneWorldPos[0].y : -1) << "\n";
        std::cout << "[FootIK] modelMatrix translation: (" << modelMatrix[3].x << "," << modelMatrix[3].y << "," << modelMatrix[3].z << ")\n";
        std::cout << "[FootIK] foot bone[" << leftFoot << "] local: (" 
                  << (currBoneWorldPos.size() > (size_t)leftFoot ? currBoneWorldPos[leftFoot].x : -999) << ","
                  << (currBoneWorldPos.size() > (size_t)leftFoot ? currBoneWorldPos[leftFoot].y : -999) << ","
                  << (currBoneWorldPos.size() > (size_t)leftFoot ? currBoneWorldPos[leftFoot].z : -999) << ")\n";
    }

    // CRITICAL FIX: Foot IK must work DURING movement!
    // isMoving only affects how quickly we release locked feet
    float releaseSpeedMult = isMoving ? 2.0f : 1.0f;  // Faster release when moving

    // Update left foot IK
    if (leftFoot >= 0 && leftFoot < (int)currBoneWorldPos.size()) {
        glm::vec3 footLocalPos = animFootPos(leftFoot);
        
        // Debug: Check for NaN before transform
        bool footValid = std::isfinite(footLocalPos.x) && std::isfinite(footLocalPos.y) && std::isfinite(footLocalPos.z);
        
        if (!footValid) {
            static int warnCount = 0;
            if (++warnCount < 3) {
                std::cout << "[FootIK] ERROR: footLocalPos is NaN! bone=" << leftFoot 
                          << " pos=(" << footLocalPos.x << "," << footLocalPos.y << "," << footLocalPos.z << ")\n";
            }
            footLocalPos = glm::vec3(0.0f);  // Prevent NaN propagation
        }
        
        glm::vec3 footWorldPos = modelMatrix * glm::vec4(footLocalPos, 1.0f);
        glm::vec3 prevFootPos = rawPrevFootValid ? rawPrevFootWorldL : footWorldPos;
        rawPrevFootWorldL = footWorldPos;

        // Terrain height under THIS foot (world x,z). The flat floorHeight left
        // feet floating/sunk on heightmapped ground - only the tilt used the
        // heightmap.
        const float groundY = m_terrainFn ? m_terrainFn(footWorldPos.x, footWorldPos.z) : floorY;

        // Check if foot is near floor
        // How close the foot must be to the floor to even be *considered* for a
        // lock. Was 0.8 ("catch the plant phase"), but a jog/crouch SWING foot
        // also sits 0.3-0.8m above the ground and is slow (footSpeed < 0.08) —
        // so the wide band + low speed test false-locked swing feet mid-swing,
        // sticking them under a body that was already moving on (legs "trail")
        // and toggling on idle noise (jitter). 0.15 means only a foot that is
        // actually contacting/almost-contacting the ground is eligible.
        float distToFloor = footWorldPos.y - groundY;
        bool nearFloor = distToFloor < footIKSettings.nearFloorAbove && distToFloor > -footIKSettings.nearFloorBelow;

        // Check if foot is moving slowly (planted)
        float footSpeed = glm::length(footWorldPos - prevFootPos);
        float plantThreshold = isMoving ? footIKSettings.plantSpeedMoving : footIKSettings.plantSpeedIdle;  // Higher threshold when moving
        bool isStationary = footSpeed < plantThreshold;

        // Only plant when the foot is NOT rising into its swing arc. A foot at
        // the apex of a mid-leg-swing sits low + stationary momentarily, which
        // the old nearFloor/isStationary test mistook for a contact - the IK
        // then yanked the ankle down to floorY, stretching the leg and
        // twitching the foot (plant → stretch → release → relatch each step).
        // Requiring the foot to be descending or settled (not rising) cuts the
        // false mid-swing lock that produced the stretching/twitch.
        float footVy = footWorldPos.y - prevFootPos.y;
        bool notRising = footVy <= 0.05f;

        // CRITICAL FIX: Check for animation loop discontinuity
        if (leftFootIK.isLocked) {
            float distFromLock = glm::length(footWorldPos - leftFootIK.lockedPosition);
            if (distFromLock > 0.3f) {  // Foot moved too far - likely animation loop
                leftFootIK.isLocked = false;
                leftFootIK.lockWeight = 0.0f;
                leftFootIK.ankleOffset = glm::vec3(0.0f);
                leftFootIK.contactConfirm = 0;
                if (printDebug) std::cout << "[FootIK] LEFT: Force release (discontinuity " << distFromLock << "m)\n";
            }
        }

        // Lock hysteresis: a foot must be SUSTAINED grounded for
        // footLockConfirmFrames before locking, so a slow swing that merely
        // grazes the floor (or idle animation noise) can't false-lock / toggle.
        if (!leftFootIK.isLocked) {
            if (nearFloor && isStationary && notRising) {
                leftFootIK.contactConfirm++;
            } else {
                leftFootIK.contactConfirm = 0;
            }
        }

        // Lock foot when it's near floor, stationary and not rising into a
        // swing (works during walking!). The ankleOffset clamp in SolveLegIK
        // bounds any residual reach so a contact that can't quite be met by
        // the knee bend no longer stretches the leg.
        if (nearFloor && isStationary && notRising && !leftFootIK.isLocked &&
            leftFootIK.contactConfirm >= footIKSettings.footLockConfirmFrames) {
            leftFootIK.isLocked = true;
            leftFootIK.contactConfirm = 0;
            leftFootIK.lockedPosition = footWorldPos;  // anim foot pos - for release / loop detection
            leftFootIK.overStrideArmed = true;
            leftFootIK.plantHeightOffset = (characterHeightM > 0.0f)
                ? glm::clamp(footWorldPos.y - groundY, -0.2f, 0.4f) : 0.0f;
            leftFootIK.targetPosition = footWorldPos;
            leftFootIK.targetPosition.y = groundY + leftFootIK.plantHeightOffset;
            if (printDebug) std::cout << "[FootIK] LEFT: LOCKED @ y=" << footWorldPos.y << " (speed=" << footSpeed << ")\n";
        }

        // On a force-release (loop discontinuity) also reset the confirmation
        // counter so the foot re-locks cleanly only after re-settling.

        // Update lock weight
        if (leftFootIK.isLocked) {
            leftFootIK.lockWeight = glm::min(1.0f, leftFootIK.lockWeight + dt * footIKSettings.footLockBlend);
            leftFootIK.timeSinceLock += dt;

            // Keep the planted anchor on the terrain (same as the motion-matching
            // path): re-sample under the stationary foot each frame so a height
            // change/seam can't leave the foot floating above or sunk into it.
            if (m_terrainFn) {
                leftFootIK.targetPosition.y = glm::mix(
                    leftFootIK.targetPosition.y,
                    groundY + leftFootIK.plantHeightOffset, 1.0f - std::exp(-25.0f * dt));
            }

            // Auto-release after a max lock duration only as a true safety net
            // for a stuck foot. The old 1.0s cap still fired mid-stance on slow
            // crouch/idle walks (a full stance can exceed 1s), forcing a
            // release -> 5-frame re-lock cycle -> jitter. 3.0s covers even a
            // very slow crouched stance while still clearing a genuinely stuck
            // foot; normal release is handled by the lift / discontinuity paths.
            if (leftFootIK.timeSinceLock > 3.0f && isMoving) {
                leftFootIK.isLocked = false;
                leftFootIK.timeSinceLock = 0.0f;
                if (printDebug) std::cout << "[FootIK] LEFT: Timeout release\n";
            }

            // Release lock when foot moves up significantly from LOCKED position
            float releaseThreshold = isMoving ? footIKSettings.liftReleaseMoving : footIKSettings.liftReleaseIdle;
            float distFromLock = footWorldPos.y - leftFootIK.lockedPosition.y;
            if (distFromLock > releaseThreshold || (isMoving && footSpeed > footIKSettings.liftSpeedRelease)) {
                leftFootIK.isLocked = false;
                if (printDebug) std::cout << "[FootIK] LEFT: Lift release (dy=" << distFromLock << " speed=" << footSpeed << ")\n";
            }

            // Over-stride / body-commit release: at SLOW motion the lazy lift/
            // drift releases (0.08m rise / 0.3m drift, speed>0.25) rarely fire,
            // so a planted foot holds while the body strides past the leg's max
            // reach -> "body slides off the feet". Release on a TRUE over-reach
            // instead: the hip has moved past the planted foot farther than
            // knee-straight + half the ankle-offset budget can bridge, measured on
            // the final hip (this frame's pelvis crouch applied) so a body merely
            // leaning over the foot (dist ~0.95..L) never trips it. Gated on
            // isMoving so an idle pose (hip ~at leg length) stays locked — without
            // the gate the threshold unlocked standing feet onto the raw animation.
            {
                const int ltOs = footIKSettings.leftUpLegBone;
                if (ltOs >= 0 && ltOs < (int)currBoneWorldPos.size() && dynamicLeftLegLength > 0.0f) {
                    // RAW hip (no IK, no drop): the pelvis drop can lower the hip by
                    // at most GetPelvisDropCap(). An anchor farther than the leg +
                    // that cap can never be reached, so the lock is dropped instead
                    // of holding the leg at its extension limit forever. No isMoving
                    // gate: a stale anchor can stick while standing still too.
                    glm::vec3 hipW = glm::vec3(modelMatrix * glm::vec4(animFootPos(ltOs), 1.0f));
                    float hipToFoot = glm::length(hipW - leftFootIK.targetPosition);
                    float maxBridge = dynamicLeftLegLength * footIKSettings.overStrideReachFactor + GetPelvisDropCap() + footIKSettings.overStrideMargin;
                    // the foot doesn't churn lock->release->relock.
                    if (hipToFoot > maxBridge && leftFootIK.overStrideArmed) {
                        leftFootIK.isLocked = false;
                        leftFootIK.lockWeight = 0.0f;
                        leftFootIK.ankleOffset = glm::vec3(0.0f);
                        leftFootIK.contactConfirm = 0;
                        leftFootIK.overStrideArmed = false;  // re-armed when hip returns within reach
                        if (printDebug) std::cout << "[FootIK] LEFT: Over-stride release (hip->foot=" << hipToFoot << " > reach=" << maxBridge << ")\n";
                    } else if (hipToFoot < dynamicLeftLegLength) {
                        leftFootIK.overStrideArmed = true;
                    }
                }
            }
        } else {
            leftFootIK.lockWeight = glm::max(0.0f, leftFootIK.lockWeight - dt * footIKSettings.footLockReleaseSpeed * releaseSpeedMult);
            leftFootIK.timeSinceLock = 0.0f;
        }

        // Calculate IK offset + two-bone knee bend.
        float ikWeight = leftFootIK.lockWeight * footIKSettings.ikStrength;
        const int lt = footIKSettings.leftUpLegBone;  // thigh
        const int ls = footIKSettings.leftLegBone;    // shin
        glm::vec3 leftAnkleWE(0.0f), leftKneeWE(0.0f);
        if (ikWeight > 0.001f) {
            bool bent = false;
            if (lt >= 0 && ls >= 0 && footIKSettings.kneeBendWeight > 0.0f) {
                glm::mat4 thighRot, shinRot;
                glm::vec3 ankleOff;
                if (DebugSolveLegIK(lt, ls, leftFoot, modelMatrix,
                               leftFootIK.targetPosition, thighRot, shinRot, ankleOff,
                               leftAnkleWE, leftKneeWE)) {
                    float bendW = ikWeight * footIKSettings.kneeBendWeight;
                    glm::quat qt = glm::slerp(glm::quat(1.0f,0,0,0), glm::quat_cast(thighRot), bendW);
                    glm::quat qs = glm::slerp(glm::quat(1.0f,0,0,0), glm::quat_cast(shinRot), bendW);
                    if (lt < (int)ikRotations.size()) ikRotations[lt] = glm::mat4_cast(qt);
                    if (ls < (int)ikRotations.size()) ikRotations[ls] = glm::mat4_cast(qs);
                    // residual: exact floor contact after the knee bend (~0 when reachable)
                    leftFootIK.ankleOffset = ankleOff * ikWeight;
                    bent = true;
                }
            }
            if (!bent) {
                // No thigh/shin bones (or a degenerate solve): the leg cannot be
                // bent, and the ankle is NEVER translated. Stay on the animation
                // pose instead of stretching the foot off the shin.
                leftFootIK.ankleOffset = glm::vec3(0.0f);
            }
        } else {
            leftFootIK.ankleOffset = glm::vec3(0.0f);
        }
        // Rigid chain: the ankle residual is always zero. The target is clamped
        // to the leg's reach inside SolveLegIK, so the foot can never stretch
        // away from the shin.
        leftFootIK.ankleOffset = glm::vec3(0.0f);

        // Ground-normal foot tilt (todo Part 3, Option A): sample the terrain
        // heightfield around the planted foot, derive the slope normal, and
        // blend the align-quat in with the plant weight so planting / lifting /
        // slope changes stay smooth. Flat terrain -> identity -> no-op at eval.
        if (m_terrainFn && leftFoot >= 0 && leftFoot < (int)ikFootTilt.size()) {
            // STABILIZE Ground-Normal Flutter (Fix 1): pass the raw terrain raycast
            // normal through an adaptive Kalman filter before building the foot
            // tilt quat. At idle the central-difference sampler flicker 0.2° frame
            // to frame on triangle edges; the filter's covariance envelope rejects
            // this while still tracking genuine slope changes under locomotion.
            glm::vec3 rawNormal = SampleTerrainNormal(m_terrainFn, footWorldPos);
            glm::vec3 filteredNormal = FilterGroundNormal(rawNormal, /*isLeft=*/true, dt);
            glm::quat targetTilt = ComputeFootTiltQuat(filteredNormal);
            glm::quat wanted = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), targetTilt, ikWeight);
            float t = glm::clamp(dt * 20.0f, 0.05f, 1.0f);
            ikFootTilt[leftFoot] = glm::slerp(ikFootTilt[leftFoot], wanted, t);
        }

        if (printDebug) {
            // Actual final ankle world Y = (ankle after knee rotation) + ankle
            // translate. This equals floorY by construction when the two-bone
            // solve runs; the old "ankle translate only" formula hid the knee
            // rotation contribution and read high while the leg was still
            // straightening on the over-reach (leg shorter than hip->floor).
            glm::vec3 ankleOffWorld = glm::mat3(modelMatrix) * leftFootIK.ankleOffset;
            float plantedY = leftAnkleWE.y + ankleOffWorld.y;
            float kneeDeg = -1.0f;
            if (lt >= 0 && lt < (int)currBoneWorldPos.size()) {
                glm::vec3 hipW = glm::vec3(modelMatrix * glm::vec4(currBoneWorldPos[lt], 1.0f));
                glm::vec3 thighD = hipW - leftKneeWE;
                glm::vec3 shinD  = leftAnkleWE - leftKneeWE;
                float Lth = glm::length(thighD), Lsh = glm::length(shinD);
                if (Lth > 1e-4f && Lsh > 1e-4f)
                    kneeDeg = glm::degrees(acosf(glm::clamp(glm::dot(thighD, shinD) / (Lth * Lsh), -1.0f, 1.0f)));
            }
            // Over-stride metric (for diagnostics): hip->planted-target distance
            // vs the leg's max bridge. Fires the velocity-robust release only
            // while isMoving and past maxBridge.
            float hipToFootL = -1.0f;
            if (lt >= 0 && lt < (int)currBoneWorldPos.size() && dynamicLeftLegLength > 0.0f) {
                glm::vec3 hW = glm::vec3(modelMatrix * glm::vec4(currBoneWorldPos[lt], 1.0f));
                hipToFootL = glm::length(hW - leftFootIK.targetPosition);
            }
            std::cout << "[FootIK Debug] LEFT: pos=(" << footWorldPos.x << "," << footWorldPos.y << "," << footWorldPos.z
                      << ") speed=" << footSpeed << " locked=" << (leftFootIK.isLocked ? "YES" : "NO")
                      << " weight=" << leftFootIK.lockWeight << " isMoving=" << isMoving
                      << " floorY=" << floorY << " plantedY=" << plantedY
                      << " ankleOffY_m=" << (leftFootIK.ankleOffset.y * ikWorldScale)
                      << " knee=" << kneeDeg
                      << " cc=" << leftFootIK.contactConfirm
                      << " hip2foot=" << hipToFootL
                      << " target=(" << leftFootIK.targetPosition.x << "," << leftFootIK.targetPosition.y << "," << leftFootIK.targetPosition.z
                      << ")\n";
        }
    }

    // Update right foot IK (same logic)
    if (rightFoot >= 0 && rightFoot < (int)currBoneWorldPos.size()) {
        glm::vec3 footWorldPos = modelMatrix * glm::vec4(animFootPos(rightFoot), 1.0f);
        glm::vec3 prevFootPos = rawPrevFootValid ? rawPrevFootWorldR : footWorldPos;
        rawPrevFootWorldR = footWorldPos;

        // Terrain height under this foot (see left foot).
        const float groundY = m_terrainFn ? m_terrainFn(footWorldPos.x, footWorldPos.z) : floorY;

        float distToFloor = footWorldPos.y - groundY;
        bool nearFloor = distToFloor < footIKSettings.nearFloorAbove && distToFloor > -footIKSettings.nearFloorBelow;  // close-to-ground contact only (see left foot)

        float footSpeed = glm::length(footWorldPos - prevFootPos);
        float plantThreshold = isMoving ? footIKSettings.plantSpeedMoving : footIKSettings.plantSpeedIdle;
        bool isStationary = footSpeed < plantThreshold;

        // Don't lock a foot that is rising into its swing arc - the apex of a
        // mid-leg-swing sits low + stationary and was mistaken for a contact,
        // yanking the ankle to the floor (leg stretch + foot twitch).
        float footVy = footWorldPos.y - prevFootPos.y;
        bool notRising = footVy <= 0.05f;

        // CRITICAL FIX: Check for animation loop discontinuity
        if (rightFootIK.isLocked) {
            float distFromLock = glm::length(footWorldPos - rightFootIK.lockedPosition);
            if (distFromLock > 0.3f) {
                rightFootIK.isLocked = false;
                rightFootIK.lockWeight = 0.0f;
                rightFootIK.ankleOffset = glm::vec3(0.0f);
                rightFootIK.contactConfirm = 0;
                if (printDebug) std::cout << "[FootIK] RIGHT: Force release (discontinuity " << distFromLock << "m)\n";
            }
        }

        // Lock hysteresis (see left foot) — require sustained ground contact
        // before locking so slow swings don't false-lock and idle noise can't
        // toggle the lock.
        if (!rightFootIK.isLocked) {
            if (nearFloor && isStationary && notRising) {
                rightFootIK.contactConfirm++;
            } else {
                rightFootIK.contactConfirm = 0;
            }
        }

        if (nearFloor && isStationary && notRising && !rightFootIK.isLocked &&
            rightFootIK.contactConfirm >= footIKSettings.footLockConfirmFrames) {
            rightFootIK.isLocked = true;
            rightFootIK.contactConfirm = 0;
            rightFootIK.lockedPosition = footWorldPos;  // anim foot pos - for release / loop detection
            rightFootIK.overStrideArmed = true;
            rightFootIK.plantHeightOffset = (characterHeightM > 0.0f)
                ? glm::clamp(footWorldPos.y - groundY, -0.2f, 0.4f) : 0.0f;
            rightFootIK.targetPosition = footWorldPos;
            rightFootIK.targetPosition.y = groundY + rightFootIK.plantHeightOffset;
            if (printDebug) std::cout << "[FootIK] RIGHT: LOCKED @ y=" << footWorldPos.y << " (speed=" << footSpeed << ")\n";
        }

        if (rightFootIK.isLocked) {
            rightFootIK.lockWeight = glm::min(1.0f, rightFootIK.lockWeight + dt * footIKSettings.footLockBlend);
            rightFootIK.timeSinceLock += dt;

            // Keep the planted anchor on the terrain (see left foot).
            if (m_terrainFn) {
                rightFootIK.targetPosition.y = glm::mix(
                    rightFootIK.targetPosition.y,
                    groundY + rightFootIK.plantHeightOffset, 1.0f - std::exp(-25.0f * dt));
            }

            if (rightFootIK.timeSinceLock > 3.0f && isMoving) {
                rightFootIK.isLocked = false;
                rightFootIK.timeSinceLock = 0.0f;
                if (printDebug) std::cout << "[FootIK] RIGHT: Timeout release\n";
            }

            // Release lock when foot moves up significantly from LOCKED position
            float releaseThreshold = isMoving ? footIKSettings.liftReleaseMoving : footIKSettings.liftReleaseIdle;
            float distFromLock = footWorldPos.y - rightFootIK.lockedPosition.y;
            if (distFromLock > releaseThreshold || (isMoving && footSpeed > footIKSettings.liftSpeedRelease)) {
                rightFootIK.isLocked = false;
                if (printDebug) std::cout << "[FootIK] RIGHT: Lift release (dy=" << distFromLock << " speed=" << footSpeed << ")\n";
            }

            // Over-stride / body-commit release — see left foot.
            {
                const int rtOs = footIKSettings.rightUpLegBone;
                if (rtOs >= 0 && rtOs < (int)currBoneWorldPos.size() && dynamicRightLegLength > 0.0f) {
                    glm::vec3 hipW = glm::vec3(modelMatrix * glm::vec4(animFootPos(rtOs), 1.0f));  // raw hip (see left foot)
                    float hipToFoot = glm::length(hipW - rightFootIK.targetPosition);
                    float maxBridge = dynamicRightLegLength * footIKSettings.overStrideReachFactor + GetPelvisDropCap() + footIKSettings.overStrideMargin;
                    if (hipToFoot > maxBridge && rightFootIK.overStrideArmed) {
                        rightFootIK.isLocked = false;
                        rightFootIK.lockWeight = 0.0f;
                        rightFootIK.ankleOffset = glm::vec3(0.0f);
                        rightFootIK.contactConfirm = 0;
                        rightFootIK.overStrideArmed = false;
                        if (printDebug) std::cout << "[FootIK] RIGHT: Over-stride release (hip->foot=" << hipToFoot << " > reach=" << maxBridge << ")\n";
                    } else if (hipToFoot < dynamicRightLegLength) {
                        rightFootIK.overStrideArmed = true;
                    }
                }
            }
        } else {
            rightFootIK.lockWeight = glm::max(0.0f, rightFootIK.lockWeight - dt * footIKSettings.footLockReleaseSpeed * releaseSpeedMult);
            rightFootIK.timeSinceLock = 0.0f;
        }

        float ikWeight = rightFootIK.lockWeight * footIKSettings.ikStrength;
        const int rt = footIKSettings.rightUpLegBone; // thigh
        const int rs = footIKSettings.rightLegBone;   // shin
        glm::vec3 rightAnkleWE(0.0f), rightKneeWE(0.0f);
        if (ikWeight > 0.001f) {
            bool bent = false;
            if (rt >= 0 && rs >= 0 && footIKSettings.kneeBendWeight > 0.0f) {
                glm::mat4 thighRot, shinRot;
                glm::vec3 ankleOff;
                if (DebugSolveLegIK(rt, rs, rightFoot, modelMatrix,
                               rightFootIK.targetPosition, thighRot, shinRot, ankleOff,
                               rightAnkleWE, rightKneeWE)) {
                    float bendW = ikWeight * footIKSettings.kneeBendWeight;
                    glm::quat qt = glm::slerp(glm::quat(1.0f,0,0,0), glm::quat_cast(thighRot), bendW);
                    glm::quat qs = glm::slerp(glm::quat(1.0f,0,0,0), glm::quat_cast(shinRot), bendW);
                    if (rt < (int)ikRotations.size()) ikRotations[rt] = glm::mat4_cast(qt);
                    if (rs < (int)ikRotations.size()) ikRotations[rs] = glm::mat4_cast(qs);
                    rightFootIK.ankleOffset = ankleOff * ikWeight;   // residual: exact floor contact
                    bent = true;
                }
            }
            if (!bent) {
                // No thigh/shin bones (or a degenerate solve): stay on the
                // animation pose; the ankle is never translated (see left foot).
                rightFootIK.ankleOffset = glm::vec3(0.0f);
            }
        } else {
            rightFootIK.ankleOffset = glm::vec3(0.0f);
        }
        // Rigid chain: ankle residual is always zero (see left foot).
        rightFootIK.ankleOffset = glm::vec3(0.0f);

        // Ground-normal foot tilt (todo Part 3, Option A) — see left foot.
        if (m_terrainFn && rightFoot >= 0 && rightFoot < (int)ikFootTilt.size()) {
            glm::vec3 rawNormal = SampleTerrainNormal(m_terrainFn, footWorldPos);
            glm::vec3 filteredNormal = FilterGroundNormal(rawNormal, /*isLeft=*/false, dt);
            glm::quat targetTilt = ComputeFootTiltQuat(filteredNormal);
            glm::quat wanted = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), targetTilt, ikWeight);
            float t = glm::clamp(dt * 20.0f, 0.05f, 1.0f);
            ikFootTilt[rightFoot] = glm::slerp(ikFootTilt[rightFoot], wanted, t);
        }

        if (printDebug) {
            glm::vec3 ankleOffWorld = glm::mat3(modelMatrix) * rightFootIK.ankleOffset;
            float plantedY = rightAnkleWE.y + ankleOffWorld.y;
            float kneeDeg = -1.0f;
            if (rt >= 0 && rt < (int)currBoneWorldPos.size()) {
                glm::vec3 hipW = glm::vec3(modelMatrix * glm::vec4(currBoneWorldPos[rt], 1.0f));
                glm::vec3 thighD = hipW - rightKneeWE;
                glm::vec3 shinD  = rightAnkleWE - rightKneeWE;
                float Lth = glm::length(thighD), Lsh = glm::length(shinD);
                if (Lth > 1e-4f && Lsh > 1e-4f)
                    kneeDeg = glm::degrees(acosf(glm::clamp(glm::dot(thighD, shinD) / (Lth * Lsh), -1.0f, 1.0f)));
            }
            float hipToFootR = -1.0f;
            if (rt >= 0 && rt < (int)currBoneWorldPos.size() && dynamicRightLegLength > 0.0f) {
                glm::vec3 hW = glm::vec3(modelMatrix * glm::vec4(currBoneWorldPos[rt], 1.0f));
                hipToFootR = glm::length(hW - rightFootIK.targetPosition);
            }
            std::cout << "[FootIK Debug] RIGHT: pos=(" << footWorldPos.x << "," << footWorldPos.y << "," << footWorldPos.z
                      << ") speed=" << footSpeed << " locked=" << (rightFootIK.isLocked ? "YES" : "NO")
                      << " weight=" << rightFootIK.lockWeight << " isMoving=" << isMoving
                      << " floorY=" << floorY << " plantedY=" << plantedY
                      << " ankleOffY_m=" << (rightFootIK.ankleOffset.y * ikWorldScale)
                      << " knee=" << kneeDeg
                      << " cc=" << rightFootIK.contactConfirm
                      << " hip2foot=" << hipToFootR
                      << " target=(" << rightFootIK.targetPosition.x << "," << rightFootIK.targetPosition.y << "," << rightFootIK.targetPosition.z
                      << ")\n";
        }
    }

    // Apply IK offsets - SET not ADD (we cleared them at frame start). Rigid
    // chain: the offsets are always zero.
    if (leftFoot >= 0 && leftFoot < (int)ikOffsets.size()) {
        ikOffsets[leftFoot] = glm::vec3(0.0f);
    }
    if (rightFoot >= 0 && rightFoot < (int)ikOffsets.size()) {
        ikOffsets[rightFoot] = glm::vec3(0.0f);
    }
    rawPrevFootValid = true;
}

// ---------------------------------------------------------------------------
// Two-bone leg IK helpers (knee bend).
//
// The leg chain is hip -> knee -> ankle (thigh / shin / foot bones). We solve
// for the knee position that puts the ankle at targetWorld while keeping the
// thigh (L1) and shin (L2) lengths, swinging the thigh about the hip and the
// shin about the knee. The knee is kept on the animated side (no 180deg flip)
// and the target is clamped to the leg's reach sphere so an unreachable foot
// fully extends the leg instead of popping.
// ---------------------------------------------------------------------------

// Rotation (in WORLD space) that maps unit vector `from` onto unit `to`.
static glm::quat SafeQuatFromTo(const glm::vec3& from, const glm::vec3& to)
{
    glm::vec3 a = glm::normalize(from);
    glm::vec3 b = glm::normalize(to);
    float d = glm::dot(a, b);
    if (d >= 0.9995f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);       // parallel
    if (d <= -0.9995f) {                                              // antiparallel: 180 flip
        glm::vec3 axis = (std::fabs(a.x) < 0.9f) ? glm::vec3(1, 0, 0)
                                                 : glm::vec3(0, 1, 0);
        return glm::angleAxis(glm::pi<float>(), axis);
    }
    return glm::rotation(a, b);
}

// Public static terrain-normal sampler (moved from file-static free fn; see
// Animator.h). Central difference on the caller-supplied heightmap fn:
// world (x,z) -> y in metres. Returns world-up (0,1,0) when the fn is null or
// degenerate. The engine's PhysicsWorld raycast only sees axis-aligned box
// bodies + a flat floor plane, so it cannot return a terrain SLOPE normal —
// the terrain callable is the only source of ground slope here.
glm::vec3 Animator::SampleTerrainNormal(const std::function<float(float,float)>& fn,
                                        const glm::vec3& worldPos, float eps)
{
    if (!fn) return glm::vec3(0.0f, 1.0f, 0.0f);
    glm::vec2 xz(worldPos.x, worldPos.z);
    const float h   = fn(xz.x,      xz.y);
    const float hx1 = fn(xz.x + eps, xz.y);
    const float hx2 = fn(xz.x - eps, xz.y);
    const float hz1 = fn(xz.x,      xz.y + eps);
    const float hz2 = fn(xz.x,      xz.y - eps);
    if (!std::isfinite(h) || !std::isfinite(hx1) || !std::isfinite(hx2) ||
        !std::isfinite(hz1) || !std::isfinite(hz2))
        return glm::vec3(0.0f, 1.0f, 0.0f);
    // heightmap z=f(x,y) with y up: grad=(dh/dx,dh/dz); up-normal ~ (-dh/dx,1,-dh/dz)
    glm::vec3 grad(-(hx1 - hx2), 2.0f * eps, -(hz1 - hz2));
    float l = glm::length(grad);
    if (l < 1e-6f) return glm::vec3(0.0f, 1.0f, 0.0f);
    glm::vec3 n = grad / l;           // y is always +2*eps > 0 -> points up
    if (!std::isfinite(n.x)) return glm::vec3(0.0f, 1.0f, 0.0f);
    return n;
}

// Adaptive 1-D Kalman filter for ground-normal smoothing (Fix 1 from updated
// todo: eliminates sub-pixel terrain raycast flutter at idle). The filter's
// measurement noise R is dynamically scaled by ankle speed: when the foot is
// stationary, R is high relative to the tiny measurement noise, so the filter
// trusts its prediction (flat) and rejects the 0.2° edge-flicker. When the leg
// sweeps quickly, ankleSpeed raises the denominator, R drops, and the filter
// tracks the genuine slope change without lag.
glm::vec3 Animator::FilterGroundNormal(const glm::vec3& rawMeasurement,
                                       bool isLeftLeg, float dt)
{
    (void)dt;  // reserved for future gain-scheduling
    auto& k = isLeftLeg ? leftAnkleKalman : rightAnkleKalman;

    // Normalize incoming input to protect vector-space integrity
    glm::vec3 z = glm::length(rawMeasurement) > 1e-4f
                      ? glm::normalize(rawMeasurement)
                      : glm::vec3(0.0f, 1.0f, 0.0f);

    // 1. Predict Phase — ground slope doesn't mutate unless the character
    //    steps onto a new face, so grow the covariance by process noise.
    glm::vec3 p_pred = k.P + glm::vec3(k.Q);

    // 2. Dynamic Adaptive Gain Pass — scale R by ankle speed so stationary
    //    filtering is heavy and locomotion tracks are light.
    float ankleSpeed = glm::length(isLeftLeg ? leftFootIK.ankleOffset
                                             : rightFootIK.ankleOffset);
    float dynamicR = k.R * (1.0f / (1.0f + ankleSpeed * 25.0f));

    // 3. Update Phase
    glm::vec3 K_gain = p_pred / (p_pred + glm::vec3(dynamicR));
    k.x = k.x + K_gain * (z - k.x);
    k.P = (glm::vec3(1.0f) - K_gain) * p_pred;

    // Re-verify mathematical unit-sphere constraint
    float len = glm::length(k.x);
    if (len < 1e-6f) return glm::vec3(0.0f, 1.0f, 0.0f);
    return k.x / len;
}

// Free fn (declared in Animator.h) — world rotation that maps `footUp` onto the
// ground normal. Delegates to SafeQuatFromTo so parallel/antiparallel cases are
// guarded (no NaN, no 180 pop). Foot IK terrain alignment (todo Part 3, Option A).
glm::quat ComputeFootTiltQuat(const glm::vec3& groundNormal, const glm::vec3& footUp)
{
    glm::vec3 n = groundNormal;
    float l = glm::length(n);
    if (l < 1e-6f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);   // degenerate -> flat foot
    n /= l;
    // SafeQuatFromTo maps `footUp` onto the (now unit) ground normal; for flat
    // ground (n==up) it returns identity, so the no-tilt common case is a no-op.
    return SafeQuatFromTo(footUp, n);
}

// Extract a pure rotation quaternion from a (possibly scaled) matrix. The
// bone matrices carry the 0.01 world scale from the model matrix, which would
// make glm::quat_cast return a non-unit (wrong) quaternion; normalising the
// column axes strips uniform+non-uniform scale first.
static glm::quat QuatFromMat(const glm::mat4& m)
{
    glm::vec3 c0(m[0].x, m[0].y, m[0].z);
    glm::vec3 c1(m[1].x, m[1].y, m[1].z);
    glm::vec3 c2(m[2].x, m[2].y, m[2].z);
    if (glm::length(c0) < 1e-6f) c0 = glm::vec3(1, 0, 0);
    if (glm::length(c1) < 1e-6f) c1 = glm::vec3(0, 1, 0);
    if (glm::length(c2) < 1e-6f) c2 = glm::vec3(0, 0, 1);
    c0 = glm::normalize(c0);
    c1 = glm::normalize(c1);
    c2 = glm::normalize(c2);
    return glm::quat_cast(glm::mat3(c0, c1, c2));
}

bool Animator::SolveLegIK(int thighBone, int shinBone, int ankleBone,
                          const glm::mat4& modelMatrix, const glm::vec3& targetWorld,
                          glm::mat4& outThighRot, glm::mat4& outShinRot,
                          glm::vec3& outAnkleOffsetModel,
                          glm::vec3& outAnkleWorldEnd, glm::vec3& outKneeWorldEnd) const
{
    AnimDbgScope dbgSolveScope(&dbgSolveLegAccumMs, &dbgSolveLegCalls);
    outThighRot = glm::mat4(1.0f);
    outShinRot = glm::mat4(1.0f);
    outAnkleOffsetModel = glm::vec3(0.0f);
    outAnkleWorldEnd = glm::vec3(0.0f);
    outKneeWorldEnd = glm::vec3(0.0f);

    if (thighBone < 0 || shinBone < 0 || ankleBone < 0) return false;
    if ((size_t)thighBone >= globalBoneMatrices.size() ||
        (size_t)shinBone  >= globalBoneMatrices.size() ||
        (size_t)ankleBone >= globalBoneMatrices.size()) return false;
    if (ikWorldScale <= 0.0f) return false;

    // Determine left/right leg for rest-state damping selection downstream.
    const bool isRightBone = (shinBone == footIKSettings.rightLegBone) ||
                             (ankleBone == footIKSettings.rightFootBone);
    const bool isLeftBone  = (shinBone == footIKSettings.leftLegBone) ||
                             (ankleBone == footIKSettings.leftFootBone);
    const bool isLeftLeg = isLeftBone || !isRightBone;

    // FIX (leg oscillation): take the joint POSITIONS from the pristine no-IK
    // reference pass (rawGlobalBoneMatrices) too, not from globalBoneMatrices.
    // The final pass already has the previous frame's IK rotations baked in,
    // so mixing those positions with the raw rotation base made every solve
    // depend on the previous solve (feedback loop -> oscillation/jitter).
    // If the raw reference is missing or degenerate (e.g. direct unit-test
    // seeding), fall back to the current global matrices.
    const bool rawOk = rawGlobalBoneMatrices.size() == globalBoneMatrices.size() &&
                       (size_t)thighBone < rawGlobalBoneMatrices.size() &&
                       (size_t)shinBone  < rawGlobalBoneMatrices.size() &&
                       (size_t)ankleBone < rawGlobalBoneMatrices.size();
    auto jointPos = [&](int bone) -> glm::vec3 {
        if (rawOk)
            return glm::vec3(modelMatrix * rawGlobalBoneMatrices[bone] * glm::vec4(0, 0, 0, 1.0f));
        return glm::vec3(modelMatrix * globalBoneMatrices[bone] * glm::vec4(0, 0, 0, 1.0f));
    };
    glm::vec3 H = jointPos(thighBone);
    glm::vec3 K = jointPos(shinBone);
    glm::vec3 A = jointPos(ankleBone);
    float L1 = glm::length(K - H); // thigh length
    float L2 = glm::length(A - K); // shin length
    if (rawOk && (L1 < 1e-4f || L2 < 1e-4f)) {
        // Degenerate raw reference -> use the current globals instead.
        H = glm::vec3(modelMatrix * globalBoneMatrices[thighBone] * glm::vec4(0, 0, 0, 1.0f));
        K = glm::vec3(modelMatrix * globalBoneMatrices[shinBone]  * glm::vec4(0, 0, 0, 1.0f));
        A = glm::vec3(modelMatrix * globalBoneMatrices[ankleBone] * glm::vec4(0, 0, 0, 1.0f));
        L1 = glm::length(K - H);
        L2 = glm::length(A - K);
    }
    if (L1 < 1e-4f || L2 < 1e-4f) return false;

    // The raw pass is evaluated with pelvis drop = 0; the final pass (and the
    // rendered skeleton) applies currentPelvisDropY to the Hips. Shift the
    // solved joints by the SAME world drop so the hip the solver assumes and
    // the hip that is drawn are identical (otherwise the leg bends/stretches
    // to bridge the drop gap and oscillates on every sink change).
    if (currentPelvisDropY != 0.0f) {
        H.y -= currentPelvisDropY;
        K.y -= currentPelvisDropY;
        A.y -= currentPelvisDropY;
    }

    // Single soft-extension clamp on the hip->target distance. The old code ran
    // two stacked exponential clamps (92% zone then 95% zone) which compressed
    // the reach twice and left a permanent residual for the ankle offset to
    // stretch over. One smooth zone + hard maxReach clamp is enough.
    glm::vec3 toTarget = targetWorld - H;
    float d = glm::length(toTarget);
    const float requestedDist = d;
    float totalLegLength = L1 + L2;
    float maxReach = totalLegLength - 1e-4f;
    bool softLimited = false;
    bool reachClamped = false;
    if (d > maxReach) reachClamped = true;
    if (d > (maxReach * (1.0f - footIKSettings.softExtensionFactor)) &&
        !footIKSettings.bAllowStretching) {
        float softLimitStart = maxReach * (1.0f - footIKSettings.softExtensionFactor);
        float scaleZone = maxReach - softLimitStart;
        if (scaleZone > 1e-5f) {
            d = softLimitStart + scaleZone *
                    (1.0f - std::exp(-(d - softLimitStart) / scaleZone));
            softLimited = true;
        }
    }
    if (d > maxReach) {
        if (footIKSettings.bAllowStretching) {
            float stretchRatio = d / maxReach;
            L1 *= stretchRatio;
            L2 *= stretchRatio;
        } else {
            d = maxReach;
        }
    }
    if (d < 1e-4f) return false;
    glm::vec3 dir = glm::normalize(toTarget);
    glm::vec3 Tgt = H + dir * d;                       // reachable foot target

    // Knee position on the reachable arc (analytical two-bone).
    float cosA = (L1 * L1 + d * d - L2 * L2) / (2.0f * L1 * d);
    cosA = glm::clamp(cosA, -1.0f, 1.0f);
    // Never hyperextend the knee past ikKneeClampDeg (default 175deg): on flat
    // ground the over-reach two-bone wants to fully straighten the leg (knee
    // -> 180 = pi, which is both anatomically locked and the (0,pi) failure
    // bound). Clamp the hip angle A so knee = pi - 2*A >= ikKneeClampDeg.
    {
        float Amin = (glm::pi<float>() - glm::radians(footIKSettings.ikKneeClampDeg)) * 0.5f;
        cosA = glm::min(cosA, cosf(Amin));
    }
    // Never fold the knee past ikMinKneeClampDeg (default 20deg): the drawn
    // knee is clamped to [ikMinKneeClampDeg, ikKneeClampDeg] below. The chain
    // is rigid, so the ankle offset is always zero.
    {
        float Amax = (glm::pi<float>() - glm::radians(footIKSettings.ikMinKneeClampDeg)) * 0.5f;
        cosA = glm::max(cosA, cosf(Amax));
    }
    float sinA = sqrtf(glm::max(0.0f, 1.0f - cosA * cosA));

    // Keep the knee on the animated side: leg-plane normal -> perpendicular
    // toward the animated knee. Falls back to +Z if the leg is nearly straight.
    glm::vec3 planeN = glm::normalize(glm::cross(K - H, A - H));
    if (!std::isfinite(planeN.x) || glm::length(planeN) < 1e-4f) planeN = glm::vec3(0, 0, 1);
    glm::vec3 perp = glm::normalize(glm::cross(planeN, dir));
    if (!std::isfinite(perp.x) || glm::length(perp) < 1e-4f) perp = glm::vec3(0, 0, 1);
    if (glm::dot(perp, K - H) < 0.0f) perp = -perp;
    glm::vec3 Ktarget = H + dir * (L1 * cosA) + perp * (L1 * sinA);

    // WORLD rotations: swing thigh about the hip, then shin about the knee.
    glm::quat Rthigh = SafeQuatFromTo(K - H, Ktarget - H);
    glm::vec3 A_thigh = H + glm::rotate(Rthigh, A - H);          // whole leg swung about the hip

    // RENDERED KNEE BAND. Clamping the hip angle A above does NOT bound the
    // angle that is actually drawn: the shin below is aimed straight at Tgt,
    // so when Tgt is out of reach (or the thigh/shin lengths differ) the
    // rendered knee keeps straightening to 180 deg even though A is clamped,
    // and it can bend the wrong way when Ktarget lands on the far side of the
    // target line. Clamp the ACTUAL knee angle (angle between H-Ktarget and
    // A-Ktarget) to [ikMinKneeClampDeg, ikKneeClampDeg] by rotating the shin
    // direction inside the knee plane. Inside the band this is a no-op (the
    // shin still points at Tgt). Outside the band the ankle stops short of
    // the target by up to |Tgt - A_final|, which the clamped ankle offset
    // covers, and the knee can never go past ikKneeClampDeg (no 180 lock, no
    // backward flip).
    float minKneeDeg = glm::clamp(footIKSettings.ikMinKneeClampDeg, 1.0f, 179.0f);
    float maxKneeDeg = glm::clamp(footIKSettings.ikKneeClampDeg, 1.0f, 179.5f);
    if (minKneeDeg > maxKneeDeg) std::swap(minKneeDeg, maxKneeDeg);
    glm::vec3 shinDir = Tgt - Ktarget;
    float shinDirLen = glm::length(shinDir);
    if (shinDirLen < 1e-5f) {
        shinDir = A - K;
        shinDirLen = glm::length(shinDir);
    }
    if (shinDirLen < 1e-5f) shinDir = glm::vec3(0.0f, -1.0f, 0.0f);
    else shinDir /= shinDirLen;
    // Direction from the knee back to the hip (thigh reversed).
    glm::vec3 thighOut = H - Ktarget;
    float thighOutLen = glm::length(thighOut);
    if (thighOutLen < 1e-5f) thighOut = -dir;
    else thighOut /= thighOutLen;
    // Component of the shin direction inside the knee plane, toward the target.
    glm::vec3 shinPerp = shinDir - thighOut * glm::dot(shinDir, thighOut);
    float shinPerpLen = glm::length(shinPerp);
    if (shinPerpLen > 1e-5f) {
        shinPerp /= shinPerpLen;
        float kneeDeg = glm::degrees(std::acos(glm::clamp(glm::dot(thighOut, shinDir), -1.0f, 1.0f)));
        float clampedDeg = glm::clamp(kneeDeg, minKneeDeg, maxKneeDeg);
        if (std::abs(clampedDeg - kneeDeg) > 1e-4f) {
            const float clampedRad = glm::radians(clampedDeg);
            shinDir = thighOut * std::cos(clampedRad) + shinPerp * std::sin(clampedRad);
            shinDir = glm::normalize(shinDir);
        }
    }
    glm::quat Rshin  = SafeQuatFromTo(A_thigh - Ktarget, shinDir);
    glm::vec3 A_final = Ktarget + glm::rotate(Rshin, A_thigh - Ktarget);

    // Convert the world swings into each bone's LOCAL frame. The eval applies
    // ikRotation as  globalBoneMatrices[b] * ikRotation  (model space), so the
    // local rotation is  Rb⁻¹ * Rswing * Rb  where Rb is the bone's world rot.
    // FIX (forAnime.txt Step B): Use rawGlobalBoneMatrices (captured during the
    // clean reference pass with IK cleared) instead of the old inverse-matrix
    // reconstruction. This gives the correct NO-IK bone rotation as the base
    // for the local->world conversion, without the floating-point factorization
    // errors (Un-Un-Do Matrix Bleed) that caused ankle oscillation.
    glm::quat qT_world = QuatFromMat(modelMatrix * rawGlobalBoneMatrices[thighBone]);
    glm::quat qS_world = QuatFromMat(modelMatrix * rawGlobalBoneMatrices[shinBone]);
    glm::quat qS_after = Rthigh * qS_world;                      // shin world rot after thigh swing
    outThighRot = glm::mat4_cast(glm::inverse(qT_world) * Rthigh * qT_world);
    outShinRot  = glm::mat4_cast(glm::inverse(qS_after) * Rshin * qS_after);


    // RIGID CHAIN. The foot is NEVER translated off the shin. The target was
    // clamped to the reachable sphere above and the knee angle is bounded to
    // [minKnee, maxKnee], so the ankle lands on the target whenever the target
    // is reachable and stops at the knee limit otherwise. No ankle residual is
    // emitted: a translation here is the leg stretch the old code produced.
    outAnkleOffsetModel = glm::vec3(0.0f);
    outAnkleWorldEnd = A_final;
    outKneeWorldEnd = Ktarget;

    // REST-STATE GROUND-ALIGNMENT DAMPING (Fix 3 from updated todo): at an
    // absolute standstill the two-bone solver and the micro-velocity noise in
    // the ground normal drive sub-degree per-frame chatter in the thigh/shin
    // rotation matrices. When the leg is at full extension (knee ~174-176°)
    // this chatter is amplified by the trig compression near 180° and vibrates
    // the entire foot mesh. Apply a 10 Hz low-pass envelope on the output
    // rotations to kill the high-frequency torque noise so the standing pose is
    // glass-smooth. During locomotion the filter is bypassed (no lag /
    // foot-dragging).
    // Per-instance (member) state, not function-static: statics are shared by
    // every character in the scene and never reset when a foot unlocks.
    bool dampingActive = false;
    float dampingFactor = 0.0f;
    float dampingLagDeg = 0.0f;
    if (footIKSettings.restDampingEnabled) {
        // Frame-rate independent: 10*dt exceeds 1.0 on a slow frame and makes
        // slerp extrapolate past the target rotation.
        glm::quat solvedThigh = glm::quat_cast(outThighRot);
        glm::quat solvedShin  = glm::quat_cast(outShinRot);
        glm::quat& dampedThigh = isLeftLeg ? dampedThighQuatL : dampedThighQuatR;
        glm::quat& dampedShin  = isLeftLeg ? dampedShinQuatL  : dampedShinQuatR;

        // STANDSTILL GATE: this envelope exists only to hide sub-degree chatter
        // when the character is not moving. Applied during locomotion it lagged
        // the solve by ~6 frames at walk/jog pace, and because the residual
        // ankle offset is applied unfiltered, that lag rendered as a stretched /
        // late leg below the pelvis that only showed up at slow speeds (a run's
        // correction is near identity, so its lag was invisible).
        float standstill = glm::clamp(1.0f - ikMotionSpeed / 0.05f, 0.0f, 1.0f);
        dbgLastStandstill = standstill;
        dampingFactor =
            (1.0f - std::exp(-10.0f * lastDeltaTime)) * standstill;

        if (dampingFactor > 0.0f) {
            dampedThigh = glm::slerp(dampedThigh, solvedThigh, dampingFactor);
            dampedShin  = glm::slerp(dampedShin,  solvedShin,  dampingFactor);
            outThighRot = glm::mat4_cast(dampedThigh);
            outShinRot  = glm::mat4_cast(dampedShin);
            dampingLagDeg = glm::degrees(glm::angle(dampedThigh * glm::inverse(solvedThigh)));
            dampingActive = true;
        } else {
            // Moving: pass the solve through untouched and keep the damping
            // history on the current pose so a later standstill starts fresh.
            dampedThigh = solvedThigh;
            dampedShin  = solvedShin;
        }
    }

    // Publish per-leg solve telemetry for the editor UI.
    {
        LegDebugInfo& dl = isLeftLeg ? debugProfile.leftLeg : debugProfile.rightLeg;
        dl.solveOk = true;
        dl.solveCalls++;
        dl.targetWorld = targetWorld;
        dl.solveD = d;
        dl.solveMaxReach = L1 + L2;
        dl.reachClamped = reachClamped;
        dl.softLimited = softLimited;
        dl.thighIkDeg = glm::degrees(glm::angle(glm::quat_cast(outThighRot)));
        dl.shinIkDeg = glm::degrees(glm::angle(glm::quat_cast(outShinRot)));
        dl.ankleOffsetModel = 0.0f;
        dl.ankleOffsetWorldM = 0.0f;
        dl.reachDeficit = glm::max(0.0f, requestedDist - (L1 + L2));
        dl.dampingActive = dampingActive;
        dl.dampingFactor = dampingFactor;
        dl.dampingLagDeg = dampingLagDeg;
        const bool hitLimit = reachClamped;
        dl.hitIKLimit = hitLimit;
        if (hitLimit) {
            dl.limitHitFrames++;
            // Rate-limited warning (once per second per leg) so the console is
            // not flooded while the leg is pinned at its limit.
            const double now = AnimDbgNowMs();
            double& lastWarn = isLeftLeg ? ikLimitWarnLastMsL : ikLimitWarnLastMsR;
            int& warnCount = isLeftLeg ? ikLimitWarnCountL : ikLimitWarnCountR;
            if (now - lastWarn > 1000.0) {
                lastWarn = now;
                warnCount++;
                std::cout << "[FootIK WARNING] " << (isLeftLeg ? "Left" : "Right")
                          << " leg reached the IK limit (" << warnCount << "x): "
                          << "reach clamped: requested=" << requestedDist
                          << " maxReach=" << (L1 + L2)
                          << " deficit=" << glm::max(0.0f, requestedDist - (L1 + L2))
                          << " height=" << characterHeightM << "m)\n";
            }
        }
    }

    return true;
}

void Animator::ResetLegIKDamping(bool isLeftLeg)
{
    // Called when a foot releases into the swing phase so the next plant starts
    // from the freshly solved rotation instead of stale damping history.
    if (isLeftLeg) {
        dampedThighQuatL = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        dampedShinQuatL  = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    } else {
        dampedThighQuatR = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        dampedShinQuatR  = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }
}

// ---- Debug: check for extreme knee bends ----
bool Animator::DebugSolveLegIK(int thighBone, int shinBone, int ankleBone,
                               const glm::mat4& modelMatrix, const glm::vec3& targetWorld,
                               glm::mat4& outThighRot, glm::mat4& outShinRot,
                               glm::vec3& outAnkleOffsetModel,
                               glm::vec3& outAnkleWorldEnd, glm::vec3& outKneeWorldEnd) const
{
    // Telemetry now lives in AnimationDebugProfile; keep this wrapper quiet so
    // it does not spam stdout every frame from the foot-IK loop.
    return SolveLegIK(thighBone, shinBone, ankleBone, modelMatrix, targetWorld,
                      outThighRot, outShinRot, outAnkleOffsetModel,
                      outAnkleWorldEnd, outKneeWorldEnd);
}

void Animator::DebugDrawFootIK()
{
    // This would be implemented with debug rendering
    // For now, just print status
    if (footIKSettings.enabled) {
        std::cout << "[FootIK] Left: locked=" << (leftFootIK.isLocked ? "YES" : "NO") 
                  << " weight=" << leftFootIK.lockWeight
                  << " | Right: locked=" << (rightFootIK.isLocked ? "YES" : "NO")
                  << " weight=" << rightFootIK.lockWeight << "\n";
    }
}

// ============================================================================
// FULL ANIMATION DEBUG PROFILE / BENCHMARK
// ============================================================================

static int AnimDbgFindBone(const Skeleton* sk, std::initializer_list<const char*> names) {
    if (!sk) return -1;
    for (const char* n : names) {
        int idx = sk->GetBoneIndex(n);
        if (idx >= 0) return idx;
    }
    return -1;
}

void Animator::ResolveDebugBoneIndices() const
{
    if (dbgIdxHips != -2) return;
    if (!skeleton) {
        dbgIdxHips = -1;
        return;
    }
    dbgIdxHips   = AnimDbgFindBone(skeleton, { "hips", "pelvis", "root" });
    dbgIdxSpine  = AnimDbgFindBone(skeleton, { "spine2", "spine1", "spine3", "spine", "chest" });
    dbgIdxChest  = AnimDbgFindBone(skeleton, { "chest", "spine2", "spine1", "spine" });
    dbgIdxNeck   = AnimDbgFindBone(skeleton, { "neck", "neck1", "head" });
    dbgIdxHead   = AnimDbgFindBone(skeleton, { "head", "neck" });

    dbgIdxLArm     = AnimDbgFindBone(skeleton, { "leftarm", "leftupperarm", "upperarml", "lupperarm", "leftshoulder" });
    dbgIdxLForearm = AnimDbgFindBone(skeleton, { "leftforearm", "leftlowerarm", "lowerarml", "lforearm" });
    dbgIdxLHand    = AnimDbgFindBone(skeleton, { "lefthand", "handl", "lhand" });
    dbgIdxRArm     = AnimDbgFindBone(skeleton, { "rightarm", "rightupperarm", "upperarmr", "rupperarm", "rightshoulder" });
    dbgIdxRForearm = AnimDbgFindBone(skeleton, { "rightforearm", "rightlowerarm", "lowerarmr", "rforearm" });
    dbgIdxRHand    = AnimDbgFindBone(skeleton, { "righthand", "handr", "rhand" });
}

static inline float AnimDbgQuatDeltaDeg(const glm::quat& prev, const glm::quat& cur)
{
    float dotv = glm::clamp(glm::abs(glm::dot(prev, cur)), 0.0f, 1.0f);
    return glm::degrees(2.0f * std::acos(dotv));
}

void Animator::ResetDebugProfile()
{
    debugProfile = AnimationDebugProfile{};
    dbgPushedFrame = ~0ull;
    dbgHasPrevPose = false;
    dbgHasPrevQ = false;
    dbgLastPoseValid = false;
    dbgLastQuatValid = false;
    dbgIdxHips = -2;
    dbgIdxSpine = -2; dbgIdxChest = -2; dbgIdxNeck = -2; dbgIdxHead = -2;
    dbgIdxLArm = -2; dbgIdxLForearm = -2; dbgIdxLHand = -2;
    dbgIdxRArm = -2; dbgIdxRForearm = -2; dbgIdxRHand = -2;
    dbgRawEvalAccumMs = dbgFinalEvalAccumMs = dbgPelvisAccumMs = 0.0;
    dbgRevalAccumMs = dbgFootIKAccumMs = dbgSolveLegAccumMs = dbgUpdateAccumMs = 0.0;
    dbgEvalCalls = dbgEvalCacheHits = dbgSolveLegCalls = dbgRevalCalls = 0;
    profileRingHead = 0;
    profileRingCount = 0;
    profileClock = 0.0f;
    ikLimitWarnLastMsL = ikLimitWarnLastMsR = -1e9;
    ikLimitWarnCountL = ikLimitWarnCountR = 0;
}

void Animator::CaptureDebugProfile() const
{
    if (dbgSuppressCapture) return;
    if (!skeleton || skeleton->bones.empty() || globalBoneMatrices.empty()) return;
    ResolveDebugBoneIndices();

    AnimationDebugProfile& p = debugProfile;
    const glm::mat4& model = latestModelMatrix;
    const float dt = (lastDeltaTime > 1e-5f) ? lastDeltaTime : (1.0f / 60.0f);
    const size_t nBones = globalBoneMatrices.size();

    // ---- timings / general state ----
    p.updateMs = static_cast<float>(dbgUpdateAccumMs);
    p.rawEvalMs = static_cast<float>(dbgRawEvalAccumMs);
    p.finalEvalMs = static_cast<float>(dbgFinalEvalAccumMs);
    p.pelvisMs = static_cast<float>(dbgPelvisAccumMs);
    p.revalidateMs = static_cast<float>(dbgRevalAccumMs);
    p.footIKMs = static_cast<float>(dbgFootIKAccumMs);
    p.solveLegIKMs = static_cast<float>(dbgSolveLegAccumMs);
    p.evalCalls = dbgEvalCalls;
    p.evalCacheHits = dbgEvalCacheHits;
    p.solveLegIKCalls = dbgSolveLegCalls;
    p.revalidateCalls = dbgRevalCalls;
    p.dt = lastDeltaTime;
    p.boneCount = static_cast<int>(skeleton->bones.size());
    p.activeLayers = static_cast<int>(activeAnimations.size());
    p.currentTime = animatorTime;
    p.rootMotionSpeed = (dt > 1e-5f) ? glm::length(rootMotionDelta) / dt : 0.0f;
    p.cacheValid = cacheValid;
    p.cachingEnabled = useCaching;
    p.footIKEnabled = footIKSettings.enabled;
    p.restDampingStandstill = dbgLastStandstill;
    p.pelvisDampingRate = dbgLastPelvisRate;
    p.pelvisDampingAlpha = dbgLastPelvisAlpha;
    p.characterHeightM = characterHeightM;
    p.pelvisDropCap = GetPelvisDropCap();
    p.nanDetected = false;

    auto bonePos = [&](int idx) -> glm::vec3 {
        if (idx < 0 || (size_t)idx >= nBones) return glm::vec3(0.0f);
        return glm::vec3(model * globalBoneMatrices[idx] * glm::vec4(0, 0, 0, 1.0f));
    };
    auto boneRotQ = [&](int idx) -> glm::quat {
        if (idx < 0 || (size_t)idx >= nBones) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        return QuatFromMat(model * globalBoneMatrices[idx]);
    };
    auto checkFinite = [&](const glm::vec3& v) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) p.nanDetected = true;
    };
    auto kneeAngleDeg = [](const glm::vec3& H, const glm::vec3& K, const glm::vec3& A) -> float {
        glm::vec3 a = H - K, b = A - K;
        float la = glm::length(a), lb = glm::length(b);
        if (la < 1e-5f || lb < 1e-5f) return 0.0f;
        return glm::degrees(std::acos(glm::clamp(glm::dot(a, b) / (la * lb), -1.0f, 1.0f)));
    };

    // ---- legs (hip -> knee -> ankle -> foot) ----
    auto fillLeg = [&](LegDebugInfo& d, int hipIdx, int kneeIdx, int ankleIdx,
                       const FootIKState& st, const glm::vec3& prevAnkle,
                       glm::vec3& outAnkle, float& prevKnee, glm::vec3& prevAxis) {
        d.valid = (hipIdx >= 0 && kneeIdx >= 0 && ankleIdx >= 0 &&
                   (size_t)hipIdx < nBones && (size_t)kneeIdx < nBones && (size_t)ankleIdx < nBones);
        if (!d.valid) {
            d.locked = st.isLocked;
            d.lockWeight = st.lockWeight;
            d.contactConfirm = st.contactConfirm;
            return;
        }
        glm::vec3 H = bonePos(hipIdx);
        glm::vec3 K = bonePos(kneeIdx);
        glm::vec3 A = bonePos(ankleIdx);
        checkFinite(H); checkFinite(K); checkFinite(A);

        d.hipWorld = H;
        d.kneeWorld = K;
        d.ankleWorld = A;
        d.thighLen = glm::length(K - H);
        d.shinLen = glm::length(A - K);
        d.totalLen = d.thighLen + d.shinLen;
        glm::vec3 axis = A - H;
        float axisLen = glm::length(axis);
        d.legAxis = (axisLen > 1e-5f) ? axis / axisLen : glm::vec3(0.0f, -1.0f, 0.0f);

        const bool dbgLocked = st.isLocked;
        const float dbgWeight = st.lockWeight;
        const glm::vec3 dbgTarget = st.targetPosition;
        const bool hasTarget = dbgLocked || dbgWeight > 0.001f;
        d.targetWorld = hasTarget ? dbgTarget : A;
        d.hipToTarget = glm::length(d.targetWorld - H);
        d.reachRatio = (d.totalLen > 1e-5f) ? (d.hipToTarget / d.totalLen) : 0.0f;
        d.reachDeficit = glm::max(0.0f, d.hipToTarget - d.totalLen);
        d.locked = dbgLocked;
        d.lockWeight = dbgWeight;
        d.contactConfirm = st.contactConfirm;
        d.kneeDeg = kneeAngleDeg(H, K, A);
        d.plantedErrorM = hasTarget ? glm::length(A - dbgTarget) : 0.0f;

        // Rendered ankle residual (local translate -> world metres).
        if (ankleIdx >= 0 && (size_t)ankleIdx < ikOffsets.size()) {
            d.ankleOffsetModel = glm::length(ikOffsets[ankleIdx]);
            d.ankleOffsetWorldM = d.ankleOffsetModel * ikWorldScale;
        }

        if (dbgHasPrevPose) {
            d.kneeDeltaDeg = d.kneeDeg - prevKnee;
            d.ankleDeltaM = glm::length(A - prevAnkle);
            d.footSpeedMps = d.ankleDeltaM / dt;
            float ad = glm::degrees(std::acos(glm::clamp(glm::dot(prevAxis, d.legAxis), -1.0f, 1.0f)));
            d.axisDeltaDeg = ad;
        }
        d.kneeMinDeg = glm::min(d.kneeMinDeg, d.kneeDeg);
        d.kneeMaxDeg = glm::max(d.kneeMaxDeg, d.kneeDeg);
        if (d.solveCalls > 0 && d.kneeMinDeg > 900.0f) d.kneeMinDeg = d.kneeDeg;

        // Anomaly counters (stretch / oscillation).
        const float stretchNow = d.reachDeficit;
        d.hitIKLimit = d.reachRatio > 1.001f;
        if (d.reachRatio > 1.001f) {
            d.stretchFrames++;
            d.worstStretchM = glm::max(d.worstStretchM, stretchNow);
        }
        if (std::abs(d.kneeDeltaDeg) > 8.0f || d.axisDeltaDeg > 8.0f) {
            d.jitterFrames++;
            d.worstKneeDeltaDeg = glm::max(d.worstKneeDeltaDeg, std::abs(d.kneeDeltaDeg));
        }

        outAnkle = A;
        prevKnee = d.kneeDeg;
        prevAxis = d.legAxis;
    };

    // Delta reference: the FINAL pose of the previous frame. Capture runs twice
    // per frame (Update before the IK pass, RevalidateIK after it), so the
    // previous state is loaded from the last-capture snapshot of the previous
    // frame here, instead of being overwritten by this frame's pre-IK capture.
    if (dbgPushedFrame != dbgFrameId && dbgLastPoseValid) {
        dbgPrevAnkleL = dbgLastAnkleL;
        dbgPrevAnkleR = dbgLastAnkleR;
        dbgPrevAxisL  = dbgLastAxisL;
        dbgPrevAxisR  = dbgLastAxisR;
        dbgPrevHips   = dbgLastHips;
        dbgPrevKneeL  = dbgLastKneeL;
        dbgPrevKneeR  = dbgLastKneeR;
        dbgPrevElbowL = dbgLastElbowL;
        dbgPrevElbowR = dbgLastElbowR;
        dbgPrevPelvisDrop = dbgLastPelvisDrop;
        dbgHasPrevPose = true;
    }
    if (dbgPushedFrame != dbgFrameId && dbgLastQuatValid) {
        dbgPrevHipsQ  = dbgLastHipsQ;
        dbgPrevSpineQ = dbgLastSpineQ;
        dbgPrevNeckQ  = dbgLastNeckQ;
        dbgPrevHandQL = dbgLastHandQL;
        dbgPrevHandQR = dbgLastHandQR;
        dbgHasPrevQ = true;
    }

    glm::vec3 nextAnkleL = dbgPrevAnkleL, nextAnkleR = dbgPrevAnkleR;
    glm::vec3 prevAxisL = dbgPrevAxisL, prevAxisR = dbgPrevAxisR;
    // fillLeg writes back the current knee into prevKnee: use locals so the
    // previous-frame reference is not clobbered between the two captures.
    float prevKneeL = dbgPrevKneeL, prevKneeR = dbgPrevKneeR;
    fillLeg(p.leftLeg, footIKSettings.leftUpLegBone, footIKSettings.leftLegBone,
            footIKSettings.leftFootBone, leftFootIK, dbgPrevAnkleL,
            nextAnkleL, prevKneeL, prevAxisL);
    fillLeg(p.rightLeg, footIKSettings.rightUpLegBone, footIKSettings.rightLegBone,
            footIKSettings.rightFootBone, rightFootIK, dbgPrevAnkleR,
            nextAnkleR, prevKneeR, prevAxisR);

    // ---- hips / pelvis / spine / cervical ----
    p.pelvisDropY = currentPelvisDropY;
    p.pelvisDropVel = (currentPelvisDropY - dbgPrevPelvisDrop) / dt;
    if (dbgIdxHips >= 0 && (size_t)dbgIdxHips < nBones) {
        p.hipsValid = true;
        glm::vec3 hipW = bonePos(dbgIdxHips);
        checkFinite(hipW);
        p.hipsWorld = hipW;
        p.hipsHeightWorld = hipW.y;
        if (dbgHasPrevPose) {
            p.hipsJitterM = glm::length(hipW - dbgPrevHips);
        }
        if (dbgHasPrevQ) {
            glm::quat qh = boneRotQ(dbgIdxHips);
            p.hipsAngularVelDeg = AnimDbgQuatDeltaDeg(dbgPrevHipsQ, qh) / dt;
        }
    }
    auto measureSpine = [&](int idx, bool& valid, float& bendDeg,
                            float& angVelDeg, float& jitterDeg, const glm::quat& prevQ,
                            float baseY) {
        valid = (idx >= 0 && (size_t)idx < nBones);
        if (!valid) return;
        glm::vec3 pos = bonePos(idx);
        checkFinite(pos);
        glm::vec3 v = pos - p.hipsWorld;
        float len = glm::length(v);
        glm::vec3 up(0.0f, 1.0f, 0.0f);
        if (len > 1e-5f) {
            bendDeg = glm::degrees(std::acos(glm::clamp(glm::dot(v / len, up), -1.0f, 1.0f)));
        }
        if (dbgHasPrevQ) {
            glm::quat q = boneRotQ(idx);
            float deltaDeg = AnimDbgQuatDeltaDeg(prevQ, q);
            jitterDeg = deltaDeg;
            angVelDeg = deltaDeg / dt;
        }
        (void)baseY;
    };
    if (p.hipsValid) {
        measureSpine(dbgIdxSpine, p.spineValid, p.spineBendDeg,
                     p.spineAngularVelDeg, p.spineJitterDeg, dbgPrevSpineQ, p.hipsHeightWorld);
        measureSpine(dbgIdxNeck, p.cervicalValid, p.cervicalBendDeg,
                     p.cervicalAngularVelDeg, p.cervicalJitterDeg, dbgPrevNeckQ, p.hipsHeightWorld);
    }

    // ---- arms / hands ----
    auto fillArm = [&](ArmDebugInfo& a, int armIdx, int foreIdx, int handIdx,
                       const glm::vec3& prevHand, glm::quat& prevHandQ,
                       float& prevElbow) {
        a.valid = (armIdx >= 0 && foreIdx >= 0 && handIdx >= 0 &&
                   (size_t)armIdx < nBones && (size_t)foreIdx < nBones &&
                   (size_t)handIdx < nBones);
        if (!a.valid) return;
        glm::vec3 S = bonePos(armIdx);
        glm::vec3 E = bonePos(foreIdx);
        glm::vec3 Hd = bonePos(handIdx);
        checkFinite(S); checkFinite(E); checkFinite(Hd);
        a.shoulderWorld = S;
        a.elbowWorld = E;
        a.handWorld = Hd;
        a.elbowDeg = kneeAngleDeg(S, E, Hd);
        float L1 = glm::length(E - S), L2 = glm::length(Hd - E);
        float total = L1 + L2;
        a.armReachRatio = (total > 1e-5f) ? (glm::length(Hd - S) / total) : 0.0f;
        if (dbgHasPrevPose) {
            a.handDeltaM = glm::length(Hd - prevHand);
            a.handSpeedMps = a.handDeltaM / dt;
            a.elbowDeltaDeg = a.elbowDeg - prevElbow;
        }
        if (dbgHasPrevQ) {
            glm::quat q = boneRotQ(handIdx);
            float jd = AnimDbgQuatDeltaDeg(prevHandQ, q);
            a.handJitterDeg = jd;
            a.handAngularVelDeg = jd / dt;
        }
        prevElbow = a.elbowDeg;
        prevHandQ = boneRotQ(handIdx);
    };
    glm::vec3 nextHandL = glm::vec3(0.0f), nextHandR = glm::vec3(0.0f);
    (void)nextHandL; (void)nextHandR;
    // Previous hand positions are tracked via p.leftArm.handWorld (captured below).
    {
        glm::vec3 prevHandL = dbgHasPrevPose ? dbgLastHandWorldL : glm::vec3(0.0f);
        glm::vec3 prevHandR = dbgHasPrevPose ? dbgLastHandWorldR : glm::vec3(0.0f);
        // Capture current positions first (fillArm needs prev, so compute into temp).
        ArmDebugInfo newL, newR;
        glm::quat prevQL = dbgPrevHandQL, prevQR = dbgPrevHandQR;
        float prevElbowL = dbgPrevElbowL, prevElbowR = dbgPrevElbowR;
        fillArm(newL, dbgIdxLArm, dbgIdxLForearm, dbgIdxLHand,
                prevHandL, prevQL, prevElbowL);
        fillArm(newR, dbgIdxRArm, dbgIdxRForearm, dbgIdxRHand,
                prevHandR, prevQR, prevElbowR);
        newL.solveCalls = p.leftArm.solveCalls;
        newR.solveCalls = p.rightArm.solveCalls;
        p.leftArm = newL;
        p.rightArm = newR;
        dbgLastHandQL = prevQL;
        dbgLastHandQR = prevQR;
        dbgLastElbowL = prevElbowL;
        dbgLastElbowR = prevElbowR;
        dbgLastHandWorldL = p.leftArm.handWorld;
        dbgLastHandWorldR = p.rightArm.handWorld;
    }

    // ---- history ring buffer (one sample per frame) ----
    auto fillProfileSample = [&](ProfileSample& s) {
            s = ProfileSample{};
            s.time = profileClock;
            s.updateMs = p.updateMs; s.rawEvalMs = p.rawEvalMs; s.pelvisMs = p.pelvisMs;
            s.finalEvalMs = p.finalEvalMs; s.footIKMs = p.footIKMs;
            s.solveLegIKMs = p.solveLegIKMs; s.revalidateMs = p.revalidateMs;
            s.activeLayers = p.activeLayers;
            s.lLocked = p.leftLeg.locked; s.rLocked = p.rightLeg.locked;
            s.lLockWeight = p.leftLeg.lockWeight; s.rLockWeight = p.rightLeg.lockWeight;
            s.lReachRatio = p.leftLeg.reachRatio; s.rReachRatio = p.rightLeg.reachRatio;
            s.lHipToTarget = p.leftLeg.hipToTarget; s.rHipToTarget = p.rightLeg.hipToTarget;
            s.lKneeDeg = p.leftLeg.kneeDeg; s.rKneeDeg = p.rightLeg.kneeDeg;
            s.lKneeDeltaDeg = p.leftLeg.kneeDeltaDeg; s.rKneeDeltaDeg = p.rightLeg.kneeDeltaDeg;
            s.lAxisDeltaDeg = p.leftLeg.axisDeltaDeg; s.rAxisDeltaDeg = p.rightLeg.axisDeltaDeg;
            s.lAnkleOffsetM = p.leftLeg.ankleOffsetWorldM; s.rAnkleOffsetM = p.rightLeg.ankleOffsetWorldM;
            s.lPlantedErrorM = p.leftLeg.plantedErrorM; s.rPlantedErrorM = p.rightLeg.plantedErrorM;
            s.lFootSpeedMps = p.leftLeg.footSpeedMps; s.rFootSpeedMps = p.rightLeg.footSpeedMps;
            s.lReachClamped = p.leftLeg.reachClamped; s.rReachClamped = p.rightLeg.reachClamped;
            s.lDampingActive = p.leftLeg.dampingActive; s.rDampingActive = p.rightLeg.dampingActive;
            s.lDampingFactor = p.leftLeg.dampingFactor; s.rDampingFactor = p.rightLeg.dampingFactor;
            s.lDampingLagDeg = p.leftLeg.dampingLagDeg; s.rDampingLagDeg = p.rightLeg.dampingLagDeg;
            s.pelvisDropY = p.pelvisDropY; s.pelvisDropVel = p.pelvisDropVel;
            s.pelvisDampingRate = p.pelvisDampingRate; s.pelvisDampingAlpha = p.pelvisDampingAlpha;
            s.hipsAngularVelDeg = p.hipsAngularVelDeg; s.hipsJitterM = p.hipsJitterM;
            s.spineBendDeg = p.spineBendDeg; s.spineAngularVelDeg = p.spineAngularVelDeg;
            s.spineJitterDeg = p.spineJitterDeg;
            s.cervicalBendDeg = p.cervicalBendDeg; s.cervicalAngularVelDeg = p.cervicalAngularVelDeg;
            s.cervicalJitterDeg = p.cervicalJitterDeg;
            s.lElbowDeg = p.leftArm.elbowDeg; s.rElbowDeg = p.rightArm.elbowDeg;
            s.lArmReachRatio = p.leftArm.armReachRatio; s.rArmReachRatio = p.rightArm.armReachRatio;
            s.lHandSpeedMps = p.leftArm.handSpeedMps; s.rHandSpeedMps = p.rightArm.handSpeedMps;
            s.lHandJitterDeg = p.leftArm.handJitterDeg; s.rHandJitterDeg = p.rightArm.handJitterDeg;
            s.nanDetected = p.nanDetected;
    };

    const bool newFrameSample = (dbgPushedFrame != dbgFrameId);
    if (newFrameSample) {
        dbgPushedFrame = dbgFrameId;
        const int h = p.histHead;
        p.histKneeL[h] = p.leftLeg.valid ? p.leftLeg.kneeDeg : 0.0f;
        p.histKneeR[h] = p.rightLeg.valid ? p.rightLeg.kneeDeg : 0.0f;
        p.histReachL[h] = p.leftLeg.valid ? p.leftLeg.reachRatio : 0.0f;
        p.histReachR[h] = p.rightLeg.valid ? p.rightLeg.reachRatio : 0.0f;
        p.histAnkleOffsetL[h] = p.leftLeg.valid ? p.leftLeg.ankleOffsetWorldM : 0.0f;
        p.histAnkleOffsetR[h] = p.rightLeg.valid ? p.rightLeg.ankleOffsetWorldM : 0.0f;
        p.histPelvisDrop[h] = p.pelvisDropY;
        p.histSpineVel[h] = p.spineAngularVelDeg;
        p.histCervicalVel[h] = p.cervicalAngularVelDeg;
        p.histElbowL[h] = p.leftArm.valid ? p.leftArm.elbowDeg : 0.0f;
        p.histElbowR[h] = p.rightArm.valid ? p.rightArm.elbowDeg : 0.0f;
        p.histHead = (h + 1) % AnimationDebugProfile::kHistorySize;
        p.histCount = glm::min(p.histCount + 1, (int)AnimationDebugProfile::kHistorySize);
        profileClock += dt;
    }

    // ---- Rolling CSV profile recorder sample ----
    // One slot per frame. Update() captures BEFORE the IK pass, so the sample is
    // written as a placeholder there; RevalidateIK() (after UpdateFootIK) calls
    // CaptureDebugProfile again in the SAME frame and REPLACES the slot, so the
    // recorder always stores the final solved pose with its matching telemetry.
    if (!profileRing.empty()) {
        if (newFrameSample) {
            ProfileSample s;
            fillProfileSample(s);
            profileRing[profileRingHead] = s;
            profileRingHead = (profileRingHead + 1) % (int)profileRing.size();
            profileRingCount = glm::min(profileRingCount + 1, (int)profileRing.size());
        } else if (profileRingCount > 0) {
            const int idx = (profileRingHead - 1 + (int)profileRing.size()) %
                            (int)profileRing.size();
            ProfileSample s;
            fillProfileSample(s);
            profileRing[idx] = s;
        }
    }

    // ---- record THIS capture's pose as the last-seen pose ----
    // dbgPrev* is NOT touched: it stays the previous frame's final pose for the
    // rest of this frame. The next frame copies this snapshot into dbgPrev*.
    dbgLastAnkleL = nextAnkleL;
    dbgLastAnkleR = nextAnkleR;
    dbgLastKneeL = p.leftLeg.valid ? p.leftLeg.kneeDeg : dbgLastKneeL;
    dbgLastKneeR = p.rightLeg.valid ? p.rightLeg.kneeDeg : dbgLastKneeR;
    dbgLastAxisL = prevAxisL;
    dbgLastAxisR = prevAxisR;
    if (dbgIdxHips >= 0 && (size_t)dbgIdxHips < nBones) {
        dbgLastHips = p.hipsWorld;
        dbgLastHipsQ = boneRotQ(dbgIdxHips);
    }
    if (dbgIdxSpine >= 0 && (size_t)dbgIdxSpine < nBones) dbgLastSpineQ = boneRotQ(dbgIdxSpine);
    if (dbgIdxNeck >= 0 && (size_t)dbgIdxNeck < nBones) dbgLastNeckQ = boneRotQ(dbgIdxNeck);
    dbgLastPelvisDrop = currentPelvisDropY;
    dbgLastPoseValid = true;
    dbgLastQuatValid = true;
}

Animator::AnimationBenchmarkResult Animator::RunBenchmark(int iterations)
{
    AnimationBenchmarkResult res;
    if (!skeleton || skeleton->bones.empty()) return res;
    iterations = glm::clamp(iterations, 1, 20000);
    res.iterations = iterations;
    res.boneCount = static_cast<int>(skeleton->bones.size());

    // Determine leg bones even if foot IK is not configured yet.
    ResolveDebugBoneIndices();
    int lUp = footIKSettings.leftUpLegBone, lLeg = footIKSettings.leftLegBone, lFoot = footIKSettings.leftFootBone;
    int rUp = footIKSettings.rightUpLegBone, rLeg = footIKSettings.rightLegBone, rFoot = footIKSettings.rightFootBone;
    if (lUp < 0) lUp = AnimDbgFindBone(skeleton, { "leftupleg", "leftupperleg", "leftthigh" });
    if (rUp < 0) rUp = AnimDbgFindBone(skeleton, { "rightupleg", "rightupperleg", "rightthigh" });
    if (lLeg < 0) lLeg = AnimDbgFindBone(skeleton, { "leftleg", "leftshin", "leftcalf" });
    if (rLeg < 0) rLeg = AnimDbgFindBone(skeleton, { "rightleg", "rightshin", "rightcalf" });
    if (lFoot < 0) lFoot = AnimDbgFindBone(skeleton, { "leftfoot", "footl" });
    if (rFoot < 0) rFoot = AnimDbgFindBone(skeleton, { "rightfoot", "footr" });

    // Save live state so benchmarking never changes the rendered pose.
    const std::vector<glm::mat4> savedIkRot = ikRotations;
    const std::vector<glm::vec3> savedIkOff = ikOffsets;
    const std::vector<glm::quat> savedTilt = ikFootTilt;
    const std::vector<glm::mat4> savedFinal = finalBoneMatrices;
    const std::vector<glm::mat4> savedGlobal = globalBoneMatrices;
    const std::vector<glm::mat4> savedRaw = rawGlobalBoneMatrices;
    const std::vector<glm::vec3> savedCurr = currBoneWorldPos;
    const std::vector<glm::vec3> savedPrev = prevBoneWorldPos;
    const float savedDrop = currentPelvisDropY;
    const bool savedUseCaching = useCaching;
    const auto savedTimes = cachedAnimationTimes;
    const auto savedCached = cachedBoneTransforms;
    const float savedCachedDrop = cachedPelvisDropY;
    const glm::quat sTL = dampedThighQuatL, sSL = dampedShinQuatL;
    const glm::quat sTR = dampedThighQuatR, sSR = dampedShinQuatR;
    const bool suppressSaved = dbgSuppressCapture;
    const double sRawA = dbgRawEvalAccumMs, sFinA = dbgFinalEvalAccumMs, sPelA = dbgPelvisAccumMs;
    const double sRevA = dbgRevalAccumMs, sFootA = dbgFootIKAccumMs, sSolA = dbgSolveLegAccumMs;
    const double sUpdA = dbgUpdateAccumMs;
    const int sEvalC = dbgEvalCalls, sCacheH = dbgEvalCacheHits, sSolC = dbgSolveLegCalls, sRevC = dbgRevalCalls;
    const AnimationDebugProfile savedProfile = debugProfile;

    dbgSuppressCapture = true;
    useCaching = false;

    auto nowMs = []() { return AnimDbgNowMs(); };

    // 1. Full skeleton pose evaluation (uncached layers).
    {
        double total = 0.0, mn = 1e30, mx = 0.0;
        for (int i = 0; i < iterations; ++i) {
            cacheValid = false;
            double t0 = nowMs();
            evaluateBoneMatrices();
            double ms = nowMs() - t0;
            total += ms; mn = std::min(mn, ms); mx = std::max(mx, ms);
        }
        res.evalAvgMs = (float)(total / iterations);
        res.evalMinMs = (float)mn;
        res.evalMaxMs = (float)mx;
    }

    // Make sure we have valid raw joints for the IK solve benchmark.
    if (rawGlobalBoneMatrices.size() != globalBoneMatrices.size()) {
        rawGlobalBoneMatrices = globalBoneMatrices;
    }
    cacheValid = false;
    evaluateBoneMatrices();
    if (rawGlobalBoneMatrices.size() != globalBoneMatrices.size())
        rawGlobalBoneMatrices = globalBoneMatrices;

    // 2. Two-bone leg IK (both legs per iteration).
    {
        auto makeTarget = [&](int hip, int knee, int foot, int legIdx, bool isLeft) -> glm::vec3 {
            if (hip < 0 || knee < 0 || foot < 0) return glm::vec3(0.0f);
            const FootIKState& st = isLeft ? leftFootIK : rightFootIK;
            if (st.isLocked || st.lockWeight > 0.001f) return st.targetPosition;
            const glm::mat4* src = (rawGlobalBoneMatrices.size() == globalBoneMatrices.size())
                                       ? rawGlobalBoneMatrices.data() : globalBoneMatrices.data();
            glm::vec3 H = glm::vec3(latestModelMatrix * src[hip] * glm::vec4(0, 0, 0, 1.0f));
            glm::vec3 A = glm::vec3(latestModelMatrix * src[foot] * glm::vec4(0, 0, 0, 1.0f));
            // A reachable point 5 cm below the animated ankle.
            return A + glm::vec3(0.0f, -0.05f, 0.0f) + (A - H) * 0.05f;
        };
        const glm::vec3 tgtL = makeTarget(lUp, lLeg, lFoot, lLeg, true);
        const glm::vec3 tgtR = makeTarget(rUp, rLeg, rFoot, rLeg, false);
        glm::mat4 tR, sR; glm::vec3 off, aE, kE;
        double total = 0.0, mn = 1e30, mx = 0.0;
        for (int i = 0; i < iterations; ++i) {
            double t0 = nowMs();
            if (lUp >= 0 && lLeg >= 0 && lFoot >= 0)
                SolveLegIK(lUp, lLeg, lFoot, latestModelMatrix, tgtL, tR, sR, off, aE, kE);
            if (rUp >= 0 && rLeg >= 0 && rFoot >= 0)
                SolveLegIK(rUp, rLeg, rFoot, latestModelMatrix, tgtR, tR, sR, off, aE, kE);
            double ms = nowMs() - t0;
            total += ms; mn = std::min(mn, ms); mx = std::max(mx, ms);
        }
        res.solveIKAvgMs = (float)(total / iterations);
        res.solveIKMinMs = (float)mn;
        res.solveIKMaxMs = (float)mx;
        dampedThighQuatL = sTL; dampedShinQuatL = sSL;
        dampedThighQuatR = sTR; dampedShinQuatR = sSR;
    }

    // 3. IK revalidation pass (full skeleton compose with fresh IK).
    ikRotations = savedIkRot;
    ikOffsets = savedIkOff;
    ikFootTilt = savedTilt;
    {
        double total = 0.0, mn = 1e30, mx = 0.0;
        for (int i = 0; i < iterations; ++i) {
            cacheValid = false;
            double t0 = nowMs();
            RevalidateIK();
            double ms = nowMs() - t0;
            total += ms; mn = std::min(mn, ms); mx = std::max(mx, ms);
        }
        res.revalidateAvgMs = (float)(total / iterations);
        res.revalidateMinMs = (float)mn;
        res.revalidateMaxMs = (float)mx;
    }

    // Derived full frame cost (eval + solve both legs + revalidate).
    res.frameAvgMs = res.evalAvgMs + res.solveIKAvgMs + res.revalidateAvgMs;
    res.frameMinMs = res.evalMinMs + res.solveIKMinMs + res.revalidateMinMs;
    res.frameMaxMs = res.evalMaxMs + res.solveIKMaxMs + res.revalidateMaxMs;
    res.updateAvgMs = (float)dbgUpdateAccumMs;
    res.valid = true;

    // Restore live state & recompose the real pose.
    dbgSuppressCapture = suppressSaved;
    ikRotations = savedIkRot;
    ikOffsets = savedIkOff;
    ikFootTilt = savedTilt;
    currentPelvisDropY = savedDrop;
    cacheValid = false;
    useCaching = savedUseCaching;
    cachedAnimationTimes = savedTimes;
    cachedBoneTransforms = savedCached;
    cachedPelvisDropY = savedCachedDrop;
    dampedThighQuatL = sTL; dampedShinQuatL = sSL;
    dampedThighQuatR = sTR; dampedShinQuatR = sSR;
    rawGlobalBoneMatrices = savedRaw;
    currBoneWorldPos = savedCurr;
    prevBoneWorldPos = savedPrev;
    finalBoneMatrices = savedFinal;
    globalBoneMatrices = savedGlobal;
    dbgRawEvalAccumMs = sRawA; dbgFinalEvalAccumMs = sFinA; dbgPelvisAccumMs = sPelA;
    dbgRevalAccumMs = sRevA; dbgFootIKAccumMs = sFootA; dbgSolveLegAccumMs = sSolA;
    dbgUpdateAccumMs = sUpdA;
    dbgEvalCalls = sEvalC; dbgEvalCacheHits = sCacheH; dbgSolveLegCalls = sSolC; dbgRevalCalls = sRevC;
    debugProfile = savedProfile;
    if (!activeAnimations.empty()) {
        cacheValid = false;
        RevalidateIK();  // restore the on-screen pose + fresh telemetry
    }
    return res;
}

// ============================================================================
// CSV PROFILE RECORDER
// ============================================================================
int Animator::GetProfileSampleCount() const
{
    return profileRingCount;
}

float Animator::GetProfileBufferedSeconds() const
{
    const int n = (int)profileRing.size();
    if (profileRingCount <= 1 || n <= 0) return 0.0f;
    int oldest = (profileRingHead - profileRingCount + n) % n;
    int newest = (profileRingHead - 1 + n) % n;
    return glm::max(0.0f, profileRing[newest].time - profileRing[oldest].time);
}

int Animator::SaveProfileCSV(const std::string& path, float lastSeconds) const
{
    const int n = (int)profileRing.size();
    if (profileRingCount <= 0 || n <= 0) return 0;

    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) return -1;

    out << "time_s,update_ms,raw_eval_ms,pelvis_ms,final_eval_ms,footIK_ms,"
           "solveLegIK_ms,revalidate_ms,active_layers,"
           "left_locked,left_lock_weight,left_reach_ratio,left_hip_to_target_m,"
           "left_knee_deg,left_knee_delta_deg,left_axis_delta_deg,"
           "left_ankle_offset_m,left_planted_error_m,left_foot_speed_mps,"
           "left_reach_clamped,left_damping_active,left_damping_factor,left_damping_lag_deg,"
           "right_locked,right_lock_weight,right_reach_ratio,right_hip_to_target_m,"
           "right_knee_deg,right_knee_delta_deg,right_axis_delta_deg,"
           "right_ankle_offset_m,right_planted_error_m,right_foot_speed_mps,"
           "right_reach_clamped,right_damping_active,right_damping_factor,right_damping_lag_deg,"
           "pelvis_drop_m,pelvis_drop_vel_mps,pelvis_damping_rate,pelvis_damping_alpha,"
           "hips_angular_vel_dps,hips_jitter_m,spine_bend_deg,spine_angular_vel_dps,"
           "spine_jitter_deg,cervical_bend_deg,cervical_angular_vel_dps,cervical_jitter_deg,"
           "left_elbow_deg,left_arm_reach_ratio,left_hand_speed_mps,left_hand_jitter_deg,"
           "right_elbow_deg,right_arm_reach_ratio,right_hand_speed_mps,right_hand_jitter_deg,"
           "nan_detected\n";

    const int newest = (profileRingHead - 1 + n) % n;
    const float newestTime = profileRing[newest].time;
    const float minTime = (lastSeconds > 0.0f) ? (newestTime - lastSeconds) : -1e30f;
    const int oldest = (profileRingHead - profileRingCount + n) % n;

    out << std::fixed << std::setprecision(4);
    int rows = 0;
    for (int k = 0; k < profileRingCount; ++k) {
        const ProfileSample& s = profileRing[(oldest + k) % n];
        if (s.time < minTime) continue;
        out << s.time << ',' << s.updateMs << ',' << s.rawEvalMs << ','
            << s.pelvisMs << ',' << s.finalEvalMs << ',' << s.footIKMs << ','
            << s.solveLegIKMs << ',' << s.revalidateMs << ','
            << s.activeLayers << ','
            << (s.lLocked ? 1 : 0) << ',' << s.lLockWeight << ',' << s.lReachRatio << ','
            << s.lHipToTarget << ',' << s.lKneeDeg << ',' << s.lKneeDeltaDeg << ','
            << s.lAxisDeltaDeg << ',' << s.lAnkleOffsetM << ',' << s.lPlantedErrorM << ','
            << s.lFootSpeedMps << ',' << (s.lReachClamped ? 1 : 0) << ','
            << (s.lDampingActive ? 1 : 0) << ',' << s.lDampingFactor << ','
            << s.lDampingLagDeg << ','
            << (s.rLocked ? 1 : 0) << ',' << s.rLockWeight << ',' << s.rReachRatio << ','
            << s.rHipToTarget << ',' << s.rKneeDeg << ',' << s.rKneeDeltaDeg << ','
            << s.rAxisDeltaDeg << ',' << s.rAnkleOffsetM << ',' << s.rPlantedErrorM << ','
            << s.rFootSpeedMps << ',' << (s.rReachClamped ? 1 : 0) << ','
            << (s.rDampingActive ? 1 : 0) << ',' << s.rDampingFactor << ','
            << s.rDampingLagDeg << ','
            << s.pelvisDropY << ',' << s.pelvisDropVel << ','
            << s.pelvisDampingRate << ',' << s.pelvisDampingAlpha << ','
            << s.hipsAngularVelDeg << ',' << s.hipsJitterM << ','
            << s.spineBendDeg << ',' << s.spineAngularVelDeg << ',' << s.spineJitterDeg << ','
            << s.cervicalBendDeg << ',' << s.cervicalAngularVelDeg << ',' << s.cervicalJitterDeg << ','
            << s.lElbowDeg << ',' << s.lArmReachRatio << ',' << s.lHandSpeedMps << ','
            << s.lHandJitterDeg << ',' << s.rElbowDeg << ',' << s.rArmReachRatio << ','
            << s.rHandSpeedMps << ',' << s.rHandJitterDeg << ','
            << (s.nanDetected ? 1 : 0) << '\n';
        ++rows;
    }
    return rows;
}

std::vector<AnimationProfileSample> Animator::GetProfileSamples(float lastSeconds) const
{
    std::vector<AnimationProfileSample> out;
    const int n = (int)profileRing.size();
    if (profileRingCount <= 0 || n <= 0) return out;
    const int newest = (profileRingHead - 1 + n) % n;
    const float newestTime = profileRing[newest].time;
    const float minTime = (lastSeconds > 0.0f) ? (newestTime - lastSeconds) : -1e30f;
    const int oldest = (profileRingHead - profileRingCount + n) % n;
    out.reserve(profileRingCount);
    for (int k = 0; k < profileRingCount; ++k) {
        const ProfileSample& s = profileRing[(oldest + k) % n];
        if (s.time < minTime) continue;
        AnimationProfileSample a;
        a.time = s.time;
        a.updateMs = s.updateMs; a.rawEvalMs = s.rawEvalMs; a.pelvisMs = s.pelvisMs;
        a.finalEvalMs = s.finalEvalMs; a.footIKMs = s.footIKMs;
        a.solveLegIKMs = s.solveLegIKMs; a.revalidateMs = s.revalidateMs;
        a.activeLayers = s.activeLayers;
        a.lLocked = s.lLocked; a.rLocked = s.rLocked;
        a.lLockWeight = s.lLockWeight; a.rLockWeight = s.rLockWeight;
        a.lReachRatio = s.lReachRatio; a.rReachRatio = s.rReachRatio;
        a.lHipToTargetM = s.lHipToTarget; a.rHipToTargetM = s.rHipToTarget;
        a.lKneeDeg = s.lKneeDeg; a.rKneeDeg = s.rKneeDeg;
        a.lKneeDeltaDeg = s.lKneeDeltaDeg; a.rKneeDeltaDeg = s.rKneeDeltaDeg;
        a.lAxisDeltaDeg = s.lAxisDeltaDeg; a.rAxisDeltaDeg = s.rAxisDeltaDeg;
        a.lAnkleOffsetM = s.lAnkleOffsetM; a.rAnkleOffsetM = s.rAnkleOffsetM;
        a.lPlantedErrorM = s.lPlantedErrorM; a.rPlantedErrorM = s.rPlantedErrorM;
        a.lFootSpeedMps = s.lFootSpeedMps; a.rFootSpeedMps = s.rFootSpeedMps;
        a.lReachClamped = s.lReachClamped; a.rReachClamped = s.rReachClamped;
        a.lDampingActive = s.lDampingActive; a.rDampingActive = s.rDampingActive;
        a.lDampingFactor = s.lDampingFactor; a.rDampingFactor = s.rDampingFactor;
        a.lDampingLagDeg = s.lDampingLagDeg; a.rDampingLagDeg = s.rDampingLagDeg;
        a.pelvisDropM = s.pelvisDropY; a.pelvisDropVelMps = s.pelvisDropVel;
        a.pelvisDampingRate = s.pelvisDampingRate;
        a.pelvisDampingAlpha = s.pelvisDampingAlpha;
        a.hipsAngularVelDps = s.hipsAngularVelDeg; a.hipsJitterM = s.hipsJitterM;
        a.spineBendDeg = s.spineBendDeg; a.spineAngularVelDps = s.spineAngularVelDeg;
        a.spineJitterDeg = s.spineJitterDeg;
        a.cervicalBendDeg = s.cervicalBendDeg;
        a.cervicalAngularVelDps = s.cervicalAngularVelDeg;
        a.cervicalJitterDeg = s.cervicalJitterDeg;
        a.lElbowDeg = s.lElbowDeg; a.rElbowDeg = s.rElbowDeg;
        a.lArmReachRatio = s.lArmReachRatio; a.rArmReachRatio = s.rArmReachRatio;
        a.lHandSpeedMps = s.lHandSpeedMps; a.rHandSpeedMps = s.rHandSpeedMps;
        a.lHandJitterDeg = s.lHandJitterDeg; a.rHandJitterDeg = s.rHandJitterDeg;
        a.nanDetected = s.nanDetected;
        out.push_back(a);
    }
    return out;
}

std::vector<AnimationProfileSample> GetAnimatorProfileSamples(const Animator& animator,
                                                              float lastSeconds)
{
    return animator.GetProfileSamples(lastSeconds);
}
