/**
 * ScreenDeadZone Tests (forCam.txt §1 "Pillar 1: Screen-Space Framing Dead Zone")
 *
 * The dead-zone replaces centre-tracking: while the tracked anchor projects
 * inside an inner 15% screen-space box the pivot (look-at) is HELD, and only
 * resumes chasing the anchor once it breaches a boundary. It is an OPT-IN mode
 * (config.enableScreenDeadZone, default false) so the 116 existing camera tests
 * that exercise the plain updatePivot() path are untouched.
 *
 * These are pure-math tests (projection + screen-space clamping); no GL context.
 */
#include <gtest/gtest.h>
#include "../cameraSystem/ThirdPersonCamera.h"
#include "../cameraSystem/CameraTypes.h"
#include <glm/glm.hpp>
#include <cmath>

namespace {
    constexpr float DT = 1.0f / 60.0f;
}

// Default (dead-zone OFF): pivot still eases toward the character chest
// (charPos + pivotHeight) via updatePivot -- the existing behaviour.
TEST(ScreenDeadZone, DisabledEasesPivotToCharacter) {
    ThirdPersonCamera cam;                       // enableScreenDeadZone == false
    ASSERT_FALSE(cam.config.enableScreenDeadZone);
    CameraInput in;
    in.characterPosition = glm::vec3(0.0f, 0.0f, 0.0f);
    for (int i = 0; i < 60; ++i)
        cam.update(DT, in, 16.0f / 9.0f);

    // updatePivot drives pivot -> charPos + pivotHeight = (0, 1.3, 0).
    EXPECT_NEAR(cam.pivot.x, 0.0f, 0.05f);
    EXPECT_NEAR(cam.pivot.y, cam.config.pivotHeight, 0.05f);
    EXPECT_NEAR(cam.pivot.z, 0.0f, 0.05f);
}

// Dead-zone ON, anchor stays inside the inner 15% box: the pivot is HELD
// (camera eye/pivot stationary) instead of chasing the small offset.
TEST(ScreenDeadZone, HoldsFrameWhileAnchorStaysInBox) {
    ThirdPersonCamera cam;
    cam.config.enableScreenDeadZone = true;
    CameraInput in;
    in.characterPosition = glm::vec3(0.0f, 0.0f, 0.0f);   // anchor -> screen centre

    // Init frame: m_screenSpaceSmoothedPivot seeds to the centre anchor.
    cam.update(DT, in, 16.0f / 9.0f);
    const glm::vec3 pivotCentered = cam.pivot;
    ASSERT_NEAR(pivotCentered.y, cam.config.pivotHeight, 0.05f);

    // Nudge the anchor slightly off centre -- still well inside [0.425,0.575]:
    // 0.3 m at a ~10 m orbit is ~1.7 deg, i.e. ~0.51 screen-x -> inside box.
    in.characterPosition = glm::vec3(0.3f, 0.0f, 0.0f);
    for (int i = 0; i < 60; ++i)
        cam.update(DT, in, 16.0f / 9.0f);

    // The pivot must NOT have chased the 0.3 m offset (held by the dead-zone).
    EXPECT_LT(glm::length(cam.pivot - pivotCentered), 0.1f);
}

// Dead-zone ON, anchor breaches the inner box: the pivot resumes the chase.
TEST(ScreenDeadZone, TracksAnchorOnBreach) {
    ThirdPersonCamera cam;
    cam.config.enableScreenDeadZone = true;
    CameraInput in;
    in.characterPosition = glm::vec3(0.0f, 0.0f, 0.0f);
    cam.update(DT, in, 16.0f / 9.0f);                 // init
    const glm::vec3 pivotInit = cam.pivot;

    // 50 m off the orbit radius -> projects hard off-screen -> boundary breach.
    in.characterPosition = glm::vec3(50.0f, 0.0f, 0.0f);
    for (int i = 0; i < 120; ++i)
        cam.update(DT, in, 16.0f / 9.0f);

    EXPECT_GT(glm::length(cam.pivot - pivotInit), 1.0f);   // chased significantly
}
