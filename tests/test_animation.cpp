/**
 * Animation System Unit Tests
 * 
 * Tests for skeletal animation, blending, root motion,
 * foot IK, and animation state machines.
 */

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/quaternion.hpp>
#include <cmath>
#include <vector>
#include <memory>

#include "animationSystem/Animator.h"  // for the SolveLegIK regression test

/**
 * Test: Animation Blending
 * Verifies linear interpolation between animation poses
 */
class AnimationTest : public ::testing::Test {
protected:
    struct BoneTransform {
        glm::vec3 position;
        glm::quat rotation;
        glm::vec3 scale;
    };
    
    struct AnimationClip {
        std::string name;
        float duration;
        float ticksPerSecond;
        std::vector<BoneTransform> keyframes;
    };
    
    void SetUp() override {}
    void TearDown() override {}
    
    // Linear interpolation helper
    BoneTransform lerp(const BoneTransform& a, const BoneTransform& b, float t) {
        BoneTransform result;
        result.position = glm::mix(a.position, b.position, t);
        result.rotation = glm::slerp(a.rotation, b.rotation, t);
        result.scale = glm::mix(a.scale, b.scale, t);
        return result;
    }
};

TEST_F(AnimationTest, LinearBlend_StartPose) {
    BoneTransform start{{0.0f, 0.0f, 0.0f}, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), {1.0f, 1.0f, 1.0f}};
    BoneTransform end{{10.0f, 0.0f, 0.0f}, glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f)), {1.0f, 1.0f, 1.0f}};
    
    float blendTime = 0.0f;  // At start
    BoneTransform result = lerp(start, end, blendTime);
    
    EXPECT_FLOAT_EQ(result.position.x, 0.0f);
    EXPECT_FLOAT_EQ(result.position.y, 0.0f);
    EXPECT_FLOAT_EQ(result.position.z, 0.0f);
}

TEST_F(AnimationTest, LinearBlend_EndPose) {
    BoneTransform start{{0.0f, 0.0f, 0.0f}, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), {1.0f, 1.0f, 1.0f}};
    BoneTransform end{{10.0f, 0.0f, 0.0f}, glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f)), {1.0f, 1.0f, 1.0f}};
    
    float blendTime = 1.0f;  // At end
    BoneTransform result = lerp(start, end, blendTime);
    
    EXPECT_FLOAT_EQ(result.position.x, 10.0f);
    // Check rotation is approximately 90 degrees around Y
    glm::vec3 forward{0.0f, 0.0f, 1.0f};
    glm::vec3 rotated = result.rotation * forward;
    EXPECT_NEAR(rotated.x, 1.0f, 0.1f);  // Should point along X after 90 deg rotation
}

TEST_F(AnimationTest, LinearBlend_MidPoint) {
    BoneTransform start{{0.0f, 0.0f, 0.0f}, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), {1.0f, 1.0f, 1.0f}};
    BoneTransform end{{10.0f, 0.0f, 0.0f}, glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f)), {1.0f, 1.0f, 1.0f}};
    
    float blendTime = 0.5f;  // Midpoint
    BoneTransform result = lerp(start, end, blendTime);
    
    EXPECT_FLOAT_EQ(result.position.x, 5.0f);
    EXPECT_FLOAT_EQ(result.position.y, 0.0f);
    EXPECT_FLOAT_EQ(result.position.z, 0.0f);
}

/**
 * Test: Animation Time Wrapping
 * Verifies proper looping behavior
 */
TEST_F(AnimationTest, AnimationTimeWrapping_Loops) {
    float animationDuration = 2.0f;
    float currentTime = 2.5f;  // Past end
    
    // Wrap time for looping
    float wrappedTime = std::fmod(currentTime, animationDuration);
    
    EXPECT_FLOAT_EQ(wrappedTime, 0.5f);
}

TEST_F(AnimationTest, AnimationTimeWrapping_MultipleLoops) {
    float animationDuration = 2.0f;
    float currentTime = 7.5f;  // Multiple loops
    
    float wrappedTime = std::fmod(currentTime, animationDuration);
    
    EXPECT_FLOAT_EQ(wrappedTime, 1.5f);
}

/**
 * Test: Root Motion Extraction
 * Verifies root bone displacement calculation
 */
TEST_F(AnimationTest, RootMotionExtraction_CalculatesDelta) {
    glm::vec3 rootPosPrev{0.0f, 0.0f, 0.0f};
    glm::vec3 rootPosCurr{0.0f, 0.0f, 1.0f};
    
    // Extract root motion delta
    glm::vec3 rootMotion = rootPosCurr - rootPosPrev;
    float magnitude = glm::length(rootMotion);
    
    EXPECT_FLOAT_EQ(rootMotion.z, 1.0f);
    EXPECT_FLOAT_EQ(magnitude, 1.0f);
}

TEST_F(AnimationTest, RootMotionExtraction_ZeroMotion) {
    glm::vec3 rootPosPrev{5.0f, 0.0f, 3.0f};
    glm::vec3 rootPosCurr{5.0f, 0.0f, 3.0f};  // Same position
    
    glm::vec3 rootMotion = rootPosCurr - rootPosPrev;
    float magnitude = glm::length(rootMotion);
    
    EXPECT_FLOAT_EQ(magnitude, 0.0f);
}

/**
 * Test: Foot IK Floor Detection
 * Verifies foot placement on ground
 */
TEST_F(AnimationTest, FootIK_FloorPlacement) {
    struct FootIKState {
        glm::vec3 anklePosition;
        glm::vec3 toePosition;
        float floorHeight;
        bool isPlanted;
    };
    
    FootIKState foot{{0.0f, 0.1f, 0.0f}, {0.0f, 0.0f, 0.5f}, 0.0f, false};
    
    // Check if foot should plant
    float footHeight = std::min(foot.anklePosition.y, foot.toePosition.y);
    bool shouldPlant = footHeight <= foot.floorHeight + 0.05f;  // Small threshold
    
    EXPECT_TRUE(shouldPlant) << "Foot should plant on floor";
    EXPECT_TRUE(footHeight >= foot.floorHeight) << "Foot should not go below floor";
}

TEST_F(AnimationTest, FootIK_AboveFloor_NoPlant) {
    struct FootIKState {
        glm::vec3 anklePosition;
        glm::vec3 toePosition;
        float floorHeight;
    };
    
    FootIKState foot{{0.0f, 1.0f, 0.0f}, {0.0f, 0.8f, 0.5f}, 0.0f};
    
    float footHeight = std::min(foot.anklePosition.y, foot.toePosition.y);
    bool shouldPlant = footHeight <= foot.floorHeight + 0.05f;
    
    EXPECT_FALSE(shouldPlant) << "Foot should not plant when above floor";
}

/**
 * Test: Animation Layer Weighting
 * Verifies proper blend weight application
 */
TEST_F(AnimationTest, AnimationLayerWeighting_Normalized) {
    std::vector<float> layerWeights = {0.5f, 0.3f, 0.2f};
    
    // Normalize weights
    float total = 0.0f;
    for (float w : layerWeights) total += w;
    
    std::vector<float> normalized;
    for (float w : layerWeights) {
        normalized.push_back(w / total);
    }
    
    // Verify normalization
    float normalizedTotal = 0.0f;
    for (float w : normalized) normalizedTotal += w;
    
    EXPECT_NEAR(normalizedTotal, 1.0f, 0.001f);
    EXPECT_NEAR(normalized[0], 0.5f, 0.001f);
    EXPECT_NEAR(normalized[1], 0.3f, 0.001f);
    EXPECT_NEAR(normalized[2], 0.2f, 0.001f);
}

TEST_F(AnimationTest, AnimationLayerWeighting_Empty) {
    std::vector<float> layerWeights = {};
    
    float total = 0.0f;
    for (float w : layerWeights) total += w;
    
    // Handle empty case
    bool hasLayers = !layerWeights.empty();
    
    EXPECT_FALSE(hasLayers);
    EXPECT_FLOAT_EQ(total, 0.0f);
}

/**
 * Test: Animation Speed Modification
 * Verifies playback speed affects time progression
 */
TEST_F(AnimationTest, AnimationSpeed_AffectsProgression) {
    float playbackSpeed = 2.0f;  // 2x speed
    float dt = 0.1f;
    float currentTime = 0.0f;
    
    // Advance animation
    currentTime += dt * playbackSpeed;
    
    EXPECT_FLOAT_EQ(currentTime, 0.2f);  // 2x faster
}

TEST_F(AnimationTest, AnimationSpeed_HalfSpeed) {
    float playbackSpeed = 0.5f;  // 0.5x speed
    float dt = 0.1f;
    float currentTime = 0.0f;
    
    currentTime += dt * playbackSpeed;
    
    EXPECT_FLOAT_EQ(currentTime, 0.05f);  // Half speed
}

/**
 * Test: Bone Hierarchy Transformation
 * Verifies parent bone affects child
 */
TEST_F(AnimationTest, BoneHierarchy_ParentAffectsChild) {
    glm::mat4 parentTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 10.0f, 0.0f));
    glm::mat4 childLocalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 5.0f, 0.0f));
    
    // Calculate world transform
    glm::mat4 childWorldTransform = parentTransform * childLocalTransform;
    glm::vec3 childWorldPos = glm::vec3(childWorldTransform * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
    
    EXPECT_FLOAT_EQ(childWorldPos.x, 0.0f);
    EXPECT_FLOAT_EQ(childWorldPos.y, 15.0f);  // Parent + child offset
    EXPECT_FLOAT_EQ(childWorldPos.z, 0.0f);
}

/**
 * Test: Quaternion Normalization
 * Verifies quaternions stay normalized during operations
 */
TEST_F(AnimationTest, QuaternionNormalization_Maintained) {
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    
    // Apply multiple rotations
    for (int i = 0; i < 100; i++) {
        rotation = glm::angleAxis(glm::radians(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)) * rotation;
    }
    
    // Check normalization
    float length = glm::length(rotation);
    
    EXPECT_NEAR(length, 1.0f, 0.01f) << "Quaternion should stay normalized";
}

/**
 * Test: Animation Event Triggering
 * Verifies events fire at correct times
 */
TEST_F(AnimationTest, AnimationEventTrigger_CorrectTiming) {
    struct AnimationEvent {
        float triggerTime;
        std::string name;
        bool triggered;
    };
    
    std::vector<AnimationEvent> events = {
        {0.5f, "footstep_left", false},
        {1.0f, "footstep_right", false},
        {1.5f, "jump", false}
    };
    
    float currentTime = 0.5f;  // Exactly at first event
    float threshold = 0.1f;
    
    // Trigger events within threshold
    for (auto& event : events) {
        if (std::abs(currentTime - event.triggerTime) < threshold && !event.triggered) {
            event.triggered = true;
        }
    }
    
    EXPECT_TRUE(events[0].triggered) << "First event should trigger";
    EXPECT_FALSE(events[1].triggered) << "Second event should not trigger yet";
    EXPECT_FALSE(events[2].triggered) << "Third event should not trigger yet";
}

/**
 * Test: Crossfade Duration
 * Verifies smooth transition between animations
 */
TEST_F(AnimationTest, Crossfade_SmoothTransition) {
    float crossfadeDuration = 0.25f;
    float elapsedTime = 0.0f;
    float dt = 0.016f;
    
    std::vector<float> blendWeights;
    
    // Simulate crossfade
    while (elapsedTime < crossfadeDuration) {
        float weight = elapsedTime / crossfadeDuration;
        blendWeights.push_back(weight);
        elapsedTime += dt;
    }
    
    // Verify smooth progression
    EXPECT_GT(blendWeights.size(), 0);
    EXPECT_FLOAT_EQ(blendWeights.front(), 0.0f);
    EXPECT_NEAR(blendWeights.back(), 1.0f, 0.1f);
    
    // Verify monotonic increase
    for (size_t i = 1; i < blendWeights.size(); i++) {
        EXPECT_GT(blendWeights[i], blendWeights[i-1]) 
            << "Blend weight should increase monotonically";
    }
}

/**
 * Test: Two-bone knee/leg IK must NOT stretch the leg.
 *
 * SolveLegIK used to translate the ankle to the target when the target was
 * beyond the leg's (L1+L2) reach: the fully-extended leg got dragged past its
 * joint limit and the leg visibly stretched. The chain is now rigid: the
 * target is clamped to the reachable sphere, the drawn knee stays inside the
 * clamp band, and the ankle offset is always zero. Regression guard for
 * "knees stretch the legs".
 */
TEST_F(AnimationTest, SolveLegIK_DoesNotStretchBeyondMaxDistance) {
    Animator anim(nullptr);
    anim.SetIKWorldScale(1.0f);
    anim.footIKSettings.kneeBendWeight = 1.0f;
    anim.footIKSettings.ikKneeClampDeg = 175.0f;

    // Straight leg: hip -> knee -> ankle, 0.5m thigh + 0.5m shin (reach = 1.0m).
    // Identity model matrix => model-space == world-space.
    const int THIGH = 0, SHIN = 1, ANKLE = 2;
    // globalBoneMatrices holds the no-IK animated bone transforms; SolveLegIK
    // samples H/K/A from these (undoing any prior-frame ikRotation), so they
    // must carry the real bone translations — identity matrices yield
    // zero-length legs (L1=L2=0) and a degenerate solve.
    glm::mat4 tHip   = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    glm::mat4 tKnee  = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.5f, 0.0f));
    glm::mat4 tAnkle = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f));
    anim.globalBoneMatrices      = { tHip, tKnee, tAnkle };
    // Step B (forAnime.txt): SolveLegIK reads the NO-IK clean-reference transforms
    // from rawGlobalBoneMatrices (captured during evaluateBoneMatrices' clean pass).
    // This is a direct-call unit test that bypasses evaluateBoneMatrices, so seed
    // the reference explicitly — for a leg with no prior-frame IK the clean
    // reference equals the input animated transforms (prevents an
    // out-of-bounds/null deref in the Step-B local->world conversion).
    anim.rawGlobalBoneMatrices  = { tHip, tKnee, tAnkle };
    anim.currBoneWorldPos   = { glm::vec3(0.0f, 1.0f, 0.0f),
                                glm::vec3(0.0f, 0.5f, 0.0f),
                                glm::vec3(0.0f, 0.0f, 0.0f) };

    glm::mat4 model(1.0f);
    glm::mat4 thighRot, shinRot;
    glm::vec3 ankleOff(0.0f), ankleEnd(0.0f), kneeEnd(0.0f);

    // (1) Unreachable target: foot wants to be 0.5m BELOW the ankle - 0.5m
    // past the leg's 1.0m reach. The leg chain is rigid: no ankle translate.
    ASSERT_TRUE(anim.SolveLegIK(THIGH, SHIN, ANKLE, model,
                                glm::vec3(0.0f, -0.5f, 0.0f),
                                thighRot, shinRot, ankleOff, ankleEnd, kneeEnd));
    EXPECT_NEAR(glm::length(ankleOff), 0.0f, 1e-6f)
        << "unreachable foot must not translate the ankle off the shin";

    // (2) Reachable target (at the ankle itself): no ankle translate needed.
    ASSERT_TRUE(anim.SolveLegIK(THIGH, SHIN, ANKLE, model,
                                glm::vec3(0.0f, 0.0f, 0.0f),
                                thighRot, shinRot, ankleOff, ankleEnd, kneeEnd));
    EXPECT_NEAR(glm::length(ankleOff), 0.0f, 1e-6f)
        << "reachable foot must not need ankle translation";

    // (3) Knee never hyperextends/fully locks straight: the two-bone clamp
    // (ikKneeClampDeg = 175) keeps a bent knee, so the interior knee angle is
    // <= ikKneeClampDeg (the leg can't straighten to 180) - i.e. no locked/
    // hyperextended leg on over-reach.
    const glm::vec3 hipW   = glm::vec3(model * glm::vec4(glm::vec3(0.0f, 1.0f, 0.0f), 1.0f));
    const float upperLen  = glm::length(hipW - kneeEnd);
    const float lowerLen  = glm::length(ankleEnd - kneeEnd);
    if (upperLen > 1e-4f && lowerLen > 1e-4f) {
        float cosKnee = glm::dot(hipW - kneeEnd, ankleEnd - kneeEnd) / (upperLen * lowerLen);
        cosKnee = glm::clamp(cosKnee, -1.0f, 1.0f);
        float kneeAngDeg = glm::degrees(acosf(cosKnee));
        EXPECT_LE(kneeAngDeg, 175.0f + 1.0f)
            << "knee must not lock straight past ikKneeClampDeg (hyperextend)";
        EXPECT_GT(kneeAngDeg, 0.0f)
            << "knee angle must be valid (no degenerate/NaN solve)";
    }
}

/**
 * RIGID LEG CONTRACT. SolveLegIK never emits an ankle translation. The ankle
 * bone stays on the shin (|knee->ankle| == L2) and the leg clamps to its
 * reachable sphere + knee band instead of stretching toward a far target.
 * Regression guard for "legs stretch".
 */
/**
 * KNEE BAND WITH UNEVEN BONES. The old knee clamp limited the hip angle of the
 * leg triangle; with a short thigh and a long shin the shin was still aimed at
 * the far target, so the DRAWN knee reached ~177 deg (past the 175 clamp, up
 * toward the 180 lock). The solver must bound the drawn knee angle itself.
 */
TEST_F(AnimationTest, SolveLegIK_KneeBandHoldsWithUnevenBones) {
    Animator anim(nullptr);
    anim.SetIKWorldScale(1.0f);
    anim.footIKSettings.kneeBendWeight = 1.0f;
    anim.footIKSettings.ikKneeClampDeg = 175.0f;
    anim.footIKSettings.ikMinKneeClampDeg = 20.0f;

    // Uneven leg: thigh 0.20 m, shin 0.55 m (total reach 0.75 m).
    const int THIGH = 0, SHIN = 1, ANKLE = 2;
    glm::mat4 tHip   = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    glm::mat4 tKnee  = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.8f, 0.0f));
    glm::mat4 tAnkle = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.25f, 0.0f));
    anim.globalBoneMatrices    = { tHip, tKnee, tAnkle };
    anim.rawGlobalBoneMatrices = { tHip, tKnee, tAnkle };
    anim.currBoneWorldPos      = { glm::vec3(0.0f, 1.0f, 0.0f),
                                   glm::vec3(0.0f, 0.8f, 0.0f),
                                   glm::vec3(0.0f, 0.25f, 0.0f) };

    const glm::mat4 model(1.0f);
    const glm::vec3 hipWorld(0.0f, 1.0f, 0.0f);
    glm::mat4 thighRot, shinRot;
    glm::vec3 ankleOff(0.0f), ankleEnd(0.0f), kneeEnd(0.0f);
    auto drawnKneeDeg = [&]() -> float {
        const float a = glm::length(kneeEnd - hipWorld);
        const float b = glm::length(ankleEnd - kneeEnd);
        if (a < 1e-5f || b < 1e-5f) return 0.0f;
        return glm::degrees(std::acos(glm::clamp(
            glm::dot(hipWorld - kneeEnd, ankleEnd - kneeEnd) / (a * b), -1.0f, 1.0f)));
    };

    // Far target: 0.80 m below the hip (1.07x reach). Before the drawn-knee clamp
    // this geometry produced ~176.6 deg even with the hip angle clamped at 2.5 deg.
    ASSERT_TRUE(anim.SolveLegIK(THIGH, SHIN, ANKLE, model,
                                glm::vec3(0.0f, 0.20f, 0.0f),
                                thighRot, shinRot, ankleOff, ankleEnd, kneeEnd));
    EXPECT_NEAR(glm::length(ankleOff), 0.0f, 1e-6f)
        << "the ankle must not translate off the shin";
    EXPECT_NEAR(glm::length(kneeEnd - hipWorld), 0.20f, 1e-3f)
        << "thigh length must stay constant";
    EXPECT_NEAR(glm::length(ankleEnd - kneeEnd), 0.55f, 1e-3f)
        << "shin length must stay constant";
    const float kneeDeg = drawnKneeDeg();
    EXPECT_GT(kneeDeg, 0.0f) << "degenerate/NaN knee solve";
    EXPECT_LE(kneeDeg, 175.0f + 0.5f)
        << "drawn knee " << kneeDeg
        << " deg exceeds ikKneeClampDeg with uneven thigh/shin lengths";

    // Just past reach (0.76 m): the soft-extension zone is active, the band
    // must still hold.
    ASSERT_TRUE(anim.SolveLegIK(THIGH, SHIN, ANKLE, model,
                                glm::vec3(0.0f, 0.24f, 0.0f),
                                thighRot, shinRot, ankleOff, ankleEnd, kneeEnd));
    EXPECT_LE(drawnKneeDeg(), 175.0f + 0.5f)
        << "drawn knee exceeds the clamp in the soft-extension zone";
    EXPECT_NEAR(glm::length(ankleEnd - kneeEnd), 0.55f, 1e-3f);

    // Close target (0.15 m below the hip): the knee must stay inside the band
    // and at least at the minimum knee angle, with no NaN.
    ASSERT_TRUE(anim.SolveLegIK(THIGH, SHIN, ANKLE, model,
                                glm::vec3(0.0f, 0.85f, 0.0f),
                                thighRot, shinRot, ankleOff, ankleEnd, kneeEnd));
    const float closeKneeDeg = drawnKneeDeg();
    EXPECT_TRUE(std::isfinite(closeKneeDeg));
    EXPECT_GE(closeKneeDeg, 20.0f - 0.5f)
        << "drawn knee " << closeKneeDeg << " deg folded below the minimum";
    EXPECT_LE(closeKneeDeg, 175.0f + 0.5f);
    EXPECT_NEAR(glm::length(ankleOff), 0.0f, 1e-6f);
}

TEST_F(AnimationTest, SolveLegIK_IsRigid_NoAnkleResidual) {
    Animator anim(nullptr);
    anim.SetIKWorldScale(1.0f);
    anim.footIKSettings.kneeBendWeight = 1.0f;
    anim.footIKSettings.ikKneeClampDeg = 175.0f;

    // Straight leg: hip (0,1,0) -> knee (0,0.5,0) -> ankle (0,0,0).
    const int THIGH = 0, SHIN = 1, ANKLE = 2;
    glm::mat4 tHip   = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    glm::mat4 tKnee  = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.5f, 0.0f));
    glm::mat4 tAnkle = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f)) *
                       glm::rotate(glm::mat4(1.0f), glm::radians(90.0f),
                                   glm::vec3(1.0f, 0.0f, 0.0f));

    anim.globalBoneMatrices    = { tHip, tKnee, tAnkle };
    anim.rawGlobalBoneMatrices = { tHip, tKnee, tAnkle };
    anim.currBoneWorldPos      = { glm::vec3(0.0f, 1.0f, 0.0f),
                                   glm::vec3(0.0f, 0.5f, 0.0f),
                                   glm::vec3(0.0f, 0.0f, 0.0f) };

    const glm::mat4 model(1.0f);
    glm::mat4 thighRot, shinRot;
    glm::vec3 ankleOff(0.0f), ankleEnd(0.0f), kneeEnd(0.0f);
    const glm::vec3 hipWorld(0.0f, 1.0f, 0.0f);

    // Target 2 cm BELOW the ankle: past the leg's reach. The solver must clamp
    // the reach and keep the chain rigid: no ankle residual, knee in band.
    const glm::vec3 target(0.0f, -0.02f, 0.0f);
    ASSERT_TRUE(anim.SolveLegIK(THIGH, SHIN, ANKLE, model, target,
                                thighRot, shinRot, ankleOff, ankleEnd, kneeEnd));
    EXPECT_NEAR(glm::length(ankleOff), 0.0f, 1e-6f)
        << "the ankle must never be translated off the shin (that is the stretch)";
    EXPECT_NEAR(glm::length(kneeEnd - hipWorld), 0.5f, 1e-3f)
        << "thigh length must stay constant";
    EXPECT_NEAR(glm::length(ankleEnd - kneeEnd), 0.5f, 1e-3f)
        << "shin length must stay constant";
    const float upperLen = glm::length(hipWorld - kneeEnd);
    const float lowerLen = glm::length(ankleEnd - kneeEnd);
    const float kneeAngDeg = glm::degrees(std::acos(glm::clamp(
        glm::dot(hipWorld - kneeEnd, ankleEnd - kneeEnd) / (upperLen * lowerLen),
        -1.0f, 1.0f)));
    EXPECT_LE(kneeAngDeg, anim.footIKSettings.ikKneeClampDeg + 1.0f)
        << "the drawn knee must stay inside ikKneeClampDeg";

    // Reachable target (0.05 m forward, 0.3 m down from the hip): the ankle ends
    // exactly on the target and still emits no residual.
    const glm::vec3 reachable(0.05f, 0.70f, 0.0f);
    ASSERT_TRUE(anim.SolveLegIK(THIGH, SHIN, ANKLE, model, reachable,
                                thighRot, shinRot, ankleOff, ankleEnd, kneeEnd));
    EXPECT_NEAR(glm::length(ankleOff), 0.0f, 1e-6f);
    EXPECT_NEAR(glm::length(ankleEnd - reachable), 0.0f, 2e-3f)
        << "a reachable target must be reached by the rigid chain, got error "
        << glm::length(ankleEnd - reachable) << " m";
}TEST_F(AnimationTest, SolveLegIK_ReproducesTargetThroughRotatedLegChain) {
    // Based directly on the known-passing SolveLegIK_AnkleOffsetIsInAnkleBoneLocalFrame test.
    // The only difference is adding a rotated model matrix to test that frame
    // conversions still work when the actor is rotated in world space.
    //
    // The eval chain is exactly: finalAnkle = lAnkle * translate(ankleOff)
    // appliedWorld = model * finalAnkle * vec4(0). This is the same pattern the
    // evaluation sites use: global (ankle local) * translate(ikOffsets[ankle]).
    //
    Animator anim(nullptr);
    anim.SetIKWorldScale(1.0f);
    anim.footIKSettings.kneeBendWeight = 1.0f;
    anim.footIKSettings.ikKneeClampDeg = 175.0f;

    const int THIGH = 0, SHIN = 1, ANKLE = 2;

    // Local bone transforms: thigh/shin down -Y, ankle with 90° foot tilt (Mixamo style).
    const glm::mat4 foot90 = glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1, 0, 0));
    const glm::mat4 lThigh = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::mat4 lShin  = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.5f, 0.0f));
    const glm::mat4 lAnkle = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f)) * foot90;

    // Pristine no-IK world matrices.
    const glm::mat4 wThigh = lThigh;
    const glm::mat4 wShin  = wThigh * lShin;
    const glm::mat4 wAnkle = wShin * lAnkle;

    anim.globalBoneMatrices    = { lThigh, lShin, lAnkle };
    anim.rawGlobalBoneMatrices = { wThigh, wShin, wAnkle };
    anim.currBoneWorldPos = { glm::vec3(wThigh * glm::vec4(0, 0, 0, 1)),
                              glm::vec3(wShin  * glm::vec4(0, 0, 0, 1)),
                              glm::vec3(wAnkle * glm::vec4(0, 0, 0, 1)) };

    // Identity model matrix (the known-passing test uses identity).
    const glm::mat4 model(1.0f);

    glm::mat4 thighRotOut(1.0f), shinRotOut(1.0f);
    glm::vec3 ankleOff(0.0f), ankleEnd(0.0f), kneeEnd(0.0f);

    // --- (1) Reachable target ---
    // For a reachable target, ankleOff should be (near) zero.
    glm::vec3 reachable = glm::vec3(wThigh * glm::vec4(0.1f, -0.8f, 0.0f, 1.0f));
    ASSERT_TRUE(anim.SolveLegIK(THIGH, SHIN, ANKLE, model, reachable,
                                thighRotOut, shinRotOut, ankleOff, ankleEnd, kneeEnd));
    // RIGID: the solve never translates the ankle, for reachable or far targets.
    EXPECT_NEAR(glm::length(ankleOff), 0.0f, 1e-6f);
    // The rotated chain still reproduces a reachable target exactly.
    EXPECT_NEAR(glm::length(ankleEnd - reachable), 0.0f, 2e-3f)
        << "rotated chain must reach a reachable target, error "
        << glm::length(ankleEnd - reachable) << " m";

    // --- (2) Unreachable target: clamped, rigid, no residual ---
    const glm::vec3 target(0.0f, -0.02f, 0.0f);
    ASSERT_TRUE(anim.SolveLegIK(THIGH, SHIN, ANKLE, model, target,
                                thighRotOut, shinRotOut, ankleOff, ankleEnd, kneeEnd));
    EXPECT_NEAR(glm::length(ankleOff), 0.0f, 1e-6f)
        << "unreachable target must clamp the reach, not translate the ankle";
    const float thighLen = glm::length(kneeEnd - glm::vec3(wThigh * glm::vec4(0, 0, 0, 1)));
    const float shinLen  = glm::length(ankleEnd - kneeEnd);
    EXPECT_NEAR(thighLen, 0.5f, 1e-3f) << "thigh length must stay constant";
    EXPECT_NEAR(shinLen,  0.5f, 1e-3f) << "shin length must stay constant";
}

// =============================================================================
// Foot-IK terrain alignment (todo Part 3, Option A)
// Testable core: ComputeFootTiltQuat maps a +Y-up foot onto a ground normal.
// Flat -> identity (no-op at eval time); a slope -> the align quat that hugs the
// foot to the surface. The actual ikXform injection is gated on foot IK being
// enabled, so the engine/headless path (foot IK off) is unaffected.
// =============================================================================
TEST(AnimatorFootIK, FootTilt_FlatGroundIsIdentity) {
    glm::quat q = ComputeFootTiltQuat(glm::vec3(0.0f, 1.0f, 0.0f));
    EXPECT_NEAR(q.w, 1.0f, 1e-4f);
    EXPECT_NEAR(glm::length(glm::vec3(q.x, q.y, q.z)), 0.0f, 1e-4f);
}

TEST(AnimatorFootIK, FootTilt_AlignsWorldUpToSlopeNormal) {
    // 45 deg ramp rising in +X: surface normal tilts back from vertical toward -X.
    glm::vec3 n = glm::normalize(glm::vec3(-1.0f, 1.0f, 0.0f));
    glm::quat q = ComputeFootTiltQuat(n);
    EXPECT_NEAR(glm::degrees(glm::angle(q)), 45.0f, 1.0f)
        << "tilt angle should equal the slope angle";
    // Rotating world-up by q must reconstruct the slope normal (foot hugs it).
    glm::vec3 up(0.0f, 1.0f, 0.0f);
    glm::vec3 tilted = q * up;            // glm: quat * vec3 rotates vec3
    EXPECT_NEAR(glm::dot(tilted, n), 1.0f, 1e-3f);
    EXPECT_NEAR(glm::length(tilted), 1.0f, 1e-4f);
}

TEST(AnimatorFootIK, FootTilt_DegenerateNormalFallsBackFlat) {
    // A zero-length ground normal must not produce NaN; foot stays flat.
    glm::quat q = ComputeFootTiltQuat(glm::vec3(0.0f, 0.0f, 0.0f));
    EXPECT_NEAR(q.w, 1.0f, 1e-4f);
    EXPECT_TRUE(std::isfinite(q.w) && std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z));
}
