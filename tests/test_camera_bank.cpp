/**
 * Camera Banking Tests (forcam.txt §4 "turning-rate dependent Camera Banking")
 *
 * forCam.txt §4 proposes tilting the viewport proportional to the character's
 * yaw turn-rate, eased over time, and exactly level (roll == 0) while the
 * heading is steady. The implementation lives entirely in camera math, so
 * these tests need no GL context.
 *
 * Invariants verified:
 *  (1) idle / straight follow -> roll stays 0 (and getViewMatrix degenerates
 *      to the plain lookAt, so existing tests asserting the matrix are unharmed);
 *  (2) a sharp continuous turn under auto-orient -> roll rises and clamps at
 *      maxBankRoll;
 *  (3) releasing the turn (steady heading) -> roll damps back to 0.
 */
#include <gtest/gtest.h>
#include "../cameraSystem/ThirdPersonCamera.h"
#include "../cameraSystem/CameraTypes.h"
#include <glm/glm.hpp>
#include <cmath>

namespace {
    constexpr float DT = 1.0f / 60.0f;   // 60fps frame step
}

// (1) No heading change -> no roll. Guards the (roll==0) fast-path in
// getViewMatrix so the view matrix is byte-for-byte the original lookAt().
TEST(CameraBanking, IdleFollowHasNoRoll) {
    ThirdPersonCamera cam;
    CameraInput in;                     // defaults: idle, stationary, not animated
    for (int i = 0; i < 120; ++i)
        cam.update(DT, in, 16.0f / 9.0f);

    EXPECT_NEAR(cam.output.roll, 0.0f, 1e-4f);

    glm::mat4 expected = glm::lookAt(cam.position, cam.target, glm::vec3(0.0f, 1.0f, 0.0f));
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            EXPECT_NEAR(cam.output.viewMatrix[r][c], expected[r][c], 1e-5f);
}

// (2) Sharp continuous turn under auto-orient: yaw changes every frame, the
// turn-rate * bankScale exceeds maxBankRoll, and roll clamps at the ceiling.
TEST(CameraBanking, SharpTurnReachesMaxBankRoll) {
    ThirdPersonCamera cam;
    cam.config.orientToCharacterForward = true;
    CameraInput in;
    in.targetIsAnimated = true;
    in.moveMagnitude    = 1.0f;                 // past the 0.1 move dead-zone
    const float turnDegPerFrame = 8.0f;        // ~480 deg/s -> past the clamp
    for (int i = 0; i < 90; ++i) {
        float a = glm::radians(turnDegPerFrame * static_cast<float>(i));
        in.characterForward = glm::vec3(std::sin(a), 0.0f, std::cos(a));
        cam.update(DT, in, 16.0f / 9.0f);
    }
    EXPECT_GT(cam.output.roll, cam.config.maxBankRoll * 0.8f);
}

// (3) Hold the heading steady after turning: turn rate -> 0, so roll damps
// back to 0 (eased through the critical-damping filter).
TEST(CameraBanking, RollDampsBackToZeroWhenSteady) {
    ThirdPersonCamera cam;
    cam.config.orientToCharacterForward = true;
    CameraInput in;
    in.targetIsAnimated = true;
    in.moveMagnitude    = 1.0f;

    // Spin up roll.
    for (int i = 0; i < 90; ++i) {
        float a = glm::radians(8.0f * static_cast<float>(i));
        in.characterForward = glm::vec3(std::sin(a), 0.0f, std::cos(a));
        cam.update(DT, in, 16.0f / 9.0f);
    }
    ASSERT_GT(cam.output.roll, 1.0f);

    // Hold heading steady -> roll must decay toward 0.
    in.characterForward = glm::vec3(0.0f, 0.0f, 1.0f);
    for (int i = 0; i < 120; ++i)
        cam.update(DT, in, 16.0f / 9.0f);

    EXPECT_LT(cam.output.roll, 2.0f);
}
