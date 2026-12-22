/**
 * forcam.txt §1 regression guard (standalone, header-only camera).
 *
 * Guards the "Hard-Floor Ground Shudder" fix: the camera's FINAL smoothed
 * position is clamped above the terrain floor every frame, so it can never sink
 * below the ground even when the ideal target or the exponential smoothing lag
 * would carry it below. The pre-fix code clamped idealPosition.y BEFORE the
 * blend, which let the lagging physical camera sit below the floor profile.
 *
 * These tests compile/run without the full engine (cameraSystem is header-only),
 * so they bypass the pre-existing rhi/RHIVulkan.cpp build break.
 */
#include <gtest/gtest.h>
#include "cameraSystem/ThirdPersonCamera.h"
#include <glm/glm.hpp>
#include <cmath>

namespace {
// Raised flat plateau: the floor the camera must never sink through.
float plateauFloor(float clearance) { return 10.0f + clearance; }
}

// Starts below the floor; the clamp must arrest the FINAL position at the floor
// on every frame (the old pre-shrink clamp let the lagged camera dip below).
TEST(GroundClampFix, FinalPositionNeverSinksBelowTerrainFloor) {
    ThirdPersonCamera cam;
    cam.config.collisionEnabled = false;   // isolate the ground-clamp path
    cam.config.groundClearance  = 0.4f;
    cam.config.distance = 4.0f;
    cam.groundHeightFn = [](float, float) { return 10.0f; };  // raised plateau

    CameraInput in;
    in.characterPosition = glm::vec3(0.0f, 10.0f, 0.0f);  // character on plateau
    in.animState = CameraState::IDLE;
    in.moveMagnitude = 0.0f;
    in.targetIsAnimated = false;

    // Camera begins below the 10.4 floor (just stepped onto the plateau from a
    // lower area) - exactly the "lifts onto a rising floor" case the clamp
    // exists to handle.
    cam.position = glm::vec3(0.0f, 5.0f, 10.0f);
    cam.target   = glm::vec3(0.0f, 10.3f, 0.0f);
    cam.pivot    = cam.target;

    for (int i = 0; i < 12; ++i) {
        cam.update(1.0f / 60.0f, in, 16.0f / 9.0f);
        // forcam.txt §1 fix: final smoothed position is clamped to the floor.
        EXPECT_GE(cam.position.y, plateauFloor(0.4f) - 1e-3f)
            << "camera sank below the terrain floor on frame " << i;
    }
}

// When the ideal target sits well above a flat floor, the clamp must be inert
// but the camera must still converge smoothly (no regression / no NaN).
TEST(GroundClampFix, FlatGroundClampIsNoopAndFinite) {
    ThirdPersonCamera cam;
    cam.config.collisionEnabled = false;
    cam.groundHeightFn = [](float, float) { return 0.0f; };

    CameraInput in;
    in.characterPosition = glm::vec3(0.0f, 0.0f, 0.0f);
    in.animState = CameraState::IDLE;
    in.moveMagnitude = 0.0f;

    for (int i = 0; i < 20; ++i) cam.update(1.0f / 60.0f, in);

    EXPECT_TRUE(std::isfinite(cam.position.y));
    EXPECT_GE(cam.position.y, -1e-3f);  // never below the 0.0 floor
}

// Local shoulder framing (forcam.txt §3): at the default (level) pitch the
// rightward 0.35f component shifts the camera slightly off the centerline and
// the vertical component drops from the old 0.56f (height*0.35) to 0.24f
// (height*0.15). Verify the camera lands at the expected local-space offset.
TEST(LocalShoulderFix, LevelPitchAppliesLocalRightAndReducedUpOffset) {
    ThirdPersonCamera cam;
    cam.config.collisionEnabled = false;
    cam.groundHeightFn = nullptr;          // no terrain clamp interference

    CameraInput in;
    in.characterPosition = glm::vec3(0.0f, 0.0f, 0.0f);
    in.animState = CameraState::IDLE;
    in.moveMagnitude = 0.0f;

    // Drive to the resting pose (high smoothing so it converges hard).
    cam.config.idleFollowSmooth = 50.0f;
    for (int i = 0; i < 40; ++i) cam.update(1.0f / 60.0f, in);

    // At yaw=180, pitch=0 the look direction is (0,0,-1); right = (+X), up = (+Y).
    // Expected level-pitch offsets: +0.35 X, +height*0.15 = +0.24 Y.
    const glm::vec3 pivotPos = in.characterPosition + glm::vec3(0.0f, cam.config.pivotHeight, 0.0f);
    const glm::vec3 wanted   = pivotPos + glm::vec3(0.35f, cam.config.height * 0.15f, 0.0f)
                             - glm::vec3(0.0f, 0.0f, -1.0f) * cam.config.distance;

    EXPECT_NEAR(cam.output.position.x, wanted.x, 0.15f);
    EXPECT_NEAR(cam.output.position.y, wanted.y, 0.15f);
    EXPECT_NEAR(cam.output.position.z, wanted.z, 0.15f);
}

// forcam.txt §3 "Lack of Lens Profile FOV Expansion" spike: the lens widens as
// ground speed rises (open at fovExpandRate) and narrows again after sprinting
// (close at fovContractRate). Pure vertical velocity (falls/jumps) must NOT
// widen the lens.
TEST(DynamicFovFix, ExpandsOnGroundSpeedAndContractsAfter) {
    ThirdPersonCamera cam;
    cam.config.collisionEnabled = false;
    cam.groundHeightFn = nullptr;

    ASSERT_FLOAT_EQ(cam.currentFOV, cam.config.fov);  // rests at idle FOV

    CameraInput in;
    in.animState = CameraState::RUN;
    in.moveMagnitude = 1.0f;

    // Sprint at fovMaxSpeed: lens should open toward fovMax (72 > 60).
    in.characterVelocity = glm::vec3(6.0f, 0.0f, 0.0f);
    for (int i = 0; i < 60; ++i) cam.update(1.0f / 60.0f, in);
    EXPECT_GT(cam.currentFOV, cam.config.fov + 2.0f) << "lens must widen under sprint";
    EXPECT_LE(cam.currentFOV, cam.config.fovMax + 1e-3f);
    EXPECT_FLOAT_EQ(cam.output.currentFOV, cam.currentFOV);  // output mirrors live FOV

    // Let go: lens must close back toward the resting FOV.
    in.characterVelocity = glm::vec3(0.0f);
    for (int i = 0; i < 60; ++i) cam.update(1.0f / 60.0f, in);
    EXPECT_LT(cam.currentFOV, cam.config.fov + 1.0f) << "lens must settle back to idle";

    // Pure vertical fall must not touch the lens (horizontal speed only).
    cam.currentFOV = cam.config.fov;  // reset
    in.characterVelocity = glm::vec3(0.0f, 20.0f, 0.0f);
    for (int i = 0; i < 30; ++i) cam.update(1.0f / 60.0f, in);
    EXPECT_NEAR(cam.currentFOV, cam.config.fov, 1e-3f) << "vertical velocity must not widen the lens";
}

// forcam.txt §4 "Massless Collision Spring Compression": geometry contact is
// resolved with a critical-damping spring instead of a fixed-rate geometric
// snap. The camera is pulled smoothly onto the safe shell when occluded and
// eases back to the full orbit distance when the path clears (no pop, no NaN).
TEST(SpringCollisionFix, PullsToShellOnContactAndEasesBackWhenClear) {
    ThirdPersonCamera cam;
    cam.config.collisionEnabled = true;
    cam.config.collisionRadius = 5.0f;       // > ideal distance (~2.55) -> contact
    cam.config.distance = 2.0f;              // tight orbit so the ideal sits in the shell
    cam.config.collisionBuffer = 0.15f;
    cam.config.collisionSpringRate = 30.0f;  // fast to settle within the test
    cam.config.idleFollowSmooth = 60.0f;
    cam.groundHeightFn = nullptr;

    CameraInput in;
    in.characterPosition = glm::vec3(0.0f, 0.0f, 0.0f);
    in.animState = CameraState::IDLE;
    in.moveMagnitude = 0.0f;

    for (int i = 0; i < 120; ++i) cam.update(1.0f / 60.0f, in);
    EXPECT_TRUE(cam.isColliding);                       // contact detected
    const float dContact = cam.getDistanceToCharacter(in.characterPosition);
    EXPECT_GE(dContact, 3.5f) << "spring must pull the camera onto the shell";
    EXPECT_LE(dContact, 5.5f);
    EXPECT_TRUE(std::isfinite(dContact));

    // Clear the path: shrink the shell below the ideal orbit distance.
    cam.config.collisionRadius = 0.5f;
    for (int i = 0; i < 120; ++i) cam.update(1.0f / 60.0f, in);
    EXPECT_FALSE(cam.isColliding);                      // shell no longer intruded
    const float dClear = cam.getDistanceToCharacter(in.characterPosition);
    EXPECT_TRUE(std::isfinite(dClear));
    EXPECT_LT(dClear, dContact) << "camera eased back off the shell toward the ideal orbit";
}

// forcam.txt §2 "Linear-Space Euler Snapping and Pole Flips": the original
// auto-orient eased yaw via atan2 + manual 360-wrap loops (brittle at the
// +/-180 seam) and clamped pitch NOWHERE, so extreme input could sail the orbit
// vector through the gimbal pole. The fix (a) blends a quaternion heading (slerp
// shortest-arc, no wrap bookkeeping) and (b) enforces pitch limits every frame.
TEST(QuaternionOrientFix, ExtremePitchClampedAndNoGimbalNaN) {
    ThirdPersonCamera cam;
    cam.config.orientToCharacterForward = true;
    cam.config.orientSmoothRate = 60.0f;   // settle fast
    cam.yaw = 0.0f;
    cam.pitch = 89.0f;                     // well past maxPitch(55): the gimbal pole

    CameraInput in;
    in.targetIsAnimated = true;
    in.moveMagnitude = 1.0f;               // > 0.1 -> auto-orient active
    in.animState = CameraState::RUN;
    in.characterPosition = glm::vec3(0.0f);

    for (int i = 0; i < 120; ++i) cam.update(1.0f / 60.0f, in);

    // §2 pole guard: pitch held inside config limits (would be 89 without the fix).
    EXPECT_GE(cam.pitch, cam.config.minPitch - 1e-3f);
    EXPECT_LE(cam.pitch, cam.config.maxPitch + 1e-3f);
    // Orientation + pose stay finite (no NaN propagated from the pole region).
    EXPECT_TRUE(std::isfinite(cam.position.x));
    EXPECT_TRUE(std::isfinite(cam.position.y));
    EXPECT_TRUE(std::isfinite(cam.position.z));
}

// forcam.txt §3 "while increasing the position lag": when the lens is open (high
// ground speed) the position follow rate is scaled down, so in one frame the
// open-lens camera has moved LESS of the way to the ideal target than a closed-
// lens camera with the same target (and same initial follow smooth).
TEST(PositionLagFix, SprintSpeedIncreasesPositionLag) {
    const ThirdPersonCamera ref;
    ThirdPersonCamera idle, sprint;
    idle.config = sprint.config = ref.config;

    const glm::vec3 start(0.0f, 1.6f, 4.0f);
    idle.position = sprint.position = start;
    idle.pivot = sprint.pivot = glm::vec3(0.0f, 1.3f, 0.0f);
    idle.target = sprint.target = glm::vec3(0.0f, 1.3f, 0.0f);
    idle.yaw = sprint.yaw = 180.0f;
    // Same starting follow rate for both -> the only difference is the lag coupling.
    idle.currentFollowSmooth = sprint.currentFollowSmooth = ref.config.runFollowSmooth;

    CameraInput idleIn, runIn;
    idleIn.animState = runIn.animState = CameraState::RUN;
    idleIn.isGrounded = runIn.isGrounded = true;
    idleIn.characterPosition = runIn.characterPosition = glm::vec3(0.0f);
    idleIn.moveMagnitude = 0.0f;                       // no heading input -> no auto-orient
    idleIn.characterVelocity = glm::vec3(0.0f);        // lens stays closed -> lag off
    runIn.moveMagnitude = 1.0f;
    runIn.characterVelocity = glm::vec3(ref.config.fovMaxSpeed, 0.0f, 0.0f); // 6 -> lens open

    idle.update(1.0f / 60.0f, idleIn);
    sprint.update(1.0f / 60.0f, runIn);

    const float idleMoved   = glm::distance(idle.position, start);
    const float sprintMoved = glm::distance(sprint.position, start);
    EXPECT_GT(idleMoved, 0.0f) << "closed-lens follow must still blend toward the ideal";
    EXPECT_LT(sprintMoved, idleMoved) << "open lens must increase position follow lag";
}
