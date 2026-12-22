/**
 * Camera Focus / Selection-Driven Camera Tests
 *
 * Verifies the selection-driven camera focus introduced for the "camera is
 * independent of the character" milestone:
 *  - CameraFocusSystem resolves to the SELECTED entity when one is selected,
 *    and falls back to the playable character otherwise.
 *  - Animated / playable selections set targetIsAnimated so the follow camera
 *    orbits behind their forward; static props (trees) do NOT (they are framed
 *    in place without spinning onto an arbitrary heading).
 *  - ThirdPersonCamera respects targetIsAnimated: with orientToCharacterForward
 *    on, yaw eases toward an animated target's forward but stays fixed for a
 *    static target.
 *
 * Run with: make test
 */

#include <gtest/gtest.h>
#include "cameraSystem/CameraFocusSystem.h"
#include "cameraSystem/ThirdPersonCamera.h"
#include <glm/glm.hpp>

namespace {
constexpr float kEps = 1e-4f;

EntityFocus AnimatedEntity(const glm::vec3& pos, const glm::vec3& fwd = {0, 0, 1}) {
    EntityFocus e;
    e.position = pos;
    e.forward = fwd;
    e.animated = true;
    e.valid = true;
    e.animState = CameraState::IDLE;
    return e;
}

EntityFocus StaticProp(const glm::vec3& pos) {
    EntityFocus e;
    e.position = pos;
    e.forward = {0, 0, 1};   // meaningless for a prop
    e.animated = false;
    e.valid = true;
    return e;
}

EntityFocus CharacterFallback(const glm::vec3& pos, CameraState st = CameraState::IDLE,
                              const glm::vec3& fwd = {0, 0, 1}) {
    EntityFocus e;
    e.position = pos;
    e.forward = fwd;
    e.animated = true;
    e.valid = true;
    e.animState = st;
    return e;
}
} // namespace

// --- Resolution: selection wins over the fallback character -------------------

TEST(CameraFocus, SelectedEntityDrivesCamera) {
    CameraFocusSystem focus;
    focus.setFallback(CharacterFallback({0, 0, 0}));
    focus.setSelected(AnimatedEntity({5, 1, 2}, {0, 0, 1}));   // 5m away on +X

    EXPECT_TRUE(focus.followingSelection());
    const auto& a = focus.activeFocus();
    EXPECT_EQ(a.position, (glm::vec3{5, 1, 2}));

    const CameraInput in = focus.resolveCameraInput();
    EXPECT_EQ(in.characterPosition, (glm::vec3{5, 1, 2}));
    EXPECT_EQ(in.characterForward, (glm::vec3{0, 0, 1}));
    EXPECT_TRUE(in.targetIsAnimated);                 // animated -> may orbit behind
    EXPECT_EQ(in.animState, CameraState::IDLE);
}

TEST(CameraFocus, InvalidSelectionFallsBackToCharacter) {
    CameraFocusSystem focus;
    focus.setFallback(CharacterFallback({0, 0, 0}, CameraState::RUN, {0, 0, 1}));
    EntityFocus none;                 // valid == false -> no selection
    focus.setSelected(none);

    EXPECT_FALSE(focus.followingSelection());
    const CameraInput in = focus.resolveCameraInput();
    // Falls back to the character position; animated so the follow resumes.
    EXPECT_EQ(in.characterPosition, (glm::vec3{0, 0, 0}));
    EXPECT_TRUE(in.targetIsAnimated);
    EXPECT_EQ(in.animState, CameraState::RUN);
}

// --- Animated vs static distinction -----------------------------------------

TEST(CameraFocus, StaticPropIsFocusOnly) {
    CameraFocusSystem focus;
    focus.setFallback(CharacterFallback({0, 0, 0}));
    focus.setSelected(StaticProp({8, 0, 0}));         // a tree 8m away

    EXPECT_TRUE(focus.followingSelection());
    const CameraInput in = focus.resolveCameraInput();
    EXPECT_EQ(in.characterPosition, (glm::vec3{8, 0, 0}));
    EXPECT_FALSE(in.targetIsAnimated);               // a tree has no heading to chase
}

TEST(CameraFocus, AnimatedNpcOrbitsBehind) {
    CameraFocusSystem focus;
    focus.setFallback(CharacterFallback({0, 0, 0}));
    // An NPC facing +X (heading turned 90deg from the default +Z).
    focus.setSelected(AnimatedEntity({3, 0, 0}, {1, 0, 0}));

    const CameraInput in = focus.resolveCameraInput();
    EXPECT_TRUE(in.targetIsAnimated);
    EXPECT_EQ(in.characterPosition, (glm::vec3{3, 0, 0}));
}

// --- ThirdPersonCamera orbit gating -------------------------------------------

TEST(CameraFocus, StaticFocusDoesNotAutoOrient) {
    ThirdPersonCamera cam;
    cam.config.orientToCharacterForward = true;
    cam.yaw = 180.0f;   // start looking down -Z (behind a +Z-facing target)

    // Point a static prop directly ahead on -Z (in front of the camera). The
    // camera should re-frame it but YAW must not swing to chase a forward.
    EntityFocus tree;
    tree.position = {0, 0, -4};
    tree.animated = false;
    tree.valid = true;

    CameraFocusSystem focus;
    focus.setFallback(CharacterFallback({0, 0, 0}));
    focus.setSelected(tree);

    CameraInput in = focus.resolveCameraInput();
    in.characterForward = {0, 0, -1};   // arbitrary; must be ignored for static
    for (int i = 0; i < 30; ++i) cam.update(0.016f, in);

    // No auto-orientation toward the (meaningless) forward: yaw is unchanged.
    ASSERT_NEAR(cam.yaw, 180.0f, kEps);
}

TEST(CameraFocus, AnimatedTargetOrbitsToFacing) {
    ThirdPersonCamera cam;
    cam.config.orientToCharacterForward = true;
    cam.yaw = 180.0f;                       // looking down -Z
    cam.position = {0, 1.6f, 6.0f};         // start behind the target
    cam.target = {0, 1.3f, 0.0f};
    cam.pivot = {0, 1.3f, 0.0f};

    // Animated target facing +X (90deg turn) — the camera should ease yaw from
    // 180 toward +90 (view down +X, so the camera sits behind at -X).
    EntityFocus npc;
    npc.position = {0, 0, 0};
    npc.forward = {1, 0, 0};
    npc.animated = true;
    npc.valid = true;

    CameraFocusSystem focus;
    focus.setFallback(CharacterFallback({0, 0, 0}));
    focus.setSelected(npc);

    CameraInput in = focus.resolveCameraInput();
    in.moveMagnitude = 1.0f;  // animated subject walks into the turn: engage auto-orient
    for (int i = 0; i < 120; ++i) cam.update(0.016f, in);

    // yaw should have moved substantially toward +90 (view down +X, behind a
    // +X-facing target), not stayed at 180. Normalize to [-180,180] first so a
    // wrap (e.g. 450 -> 90) still compares correctly.
    float nyaw = cam.yaw;
    while (nyaw > 180.0f)  nyaw -= 360.0f;
    while (nyaw < -180.0f) nyaw += 360.0f;
    ASSERT_LT(std::abs(nyaw - 90.0f), 90.0f)
        << "camera did not orbit to face behind the +X-facing target"
        << " [rawYaw=" << cam.yaw << " normYaw=" << nyaw << "]";
}
