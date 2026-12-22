// Headless test: an NPC built on AnimatedCharacter shares the play character's
// full animation properties (locomotion FSM + motion-matching + foot IK) rather
// than a single static-clip / T-pose Animator.
//
// Verifies (no GL needed):
//  1. TickAnimatedCharacter advances the Animator (a real clip plays - not T-pose)
//     and populates bone matrices.
//  2. The character's pose is mirrored into the ECS TransformComponent twin so
//     the selection-driven camera / CameraFocusSystem can target the NPC.
//
#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <filesystem>

#include "editor/AnimatedCharacter.h"
#include "ecs/components/AnimatedCharacterComponent.h"
#include "ecs/components/TransformComponent.h"
#include "animationSystem/AnimationStateMachine.h"

namespace fs = std::filesystem;

static std::string npcAssetDir() {
    if (fs::exists("assets/bot.fbx")) return "assets";
    if (fs::exists("../assets/bot.fbx")) return "../assets";
    return "assets";
}

TEST(NpcAnimatedCharacter, SharesPlayCharacterAnimationAndSyncsTransform) {
    const std::string dir  = npcAssetDir();
    const std::string bot  = dir + "/bot.fbx";
    if (!fs::exists(bot)) GTEST_SKIP() << "bot.fbx not available in this environment";

    AnimatedCharacter npc;
    ASSERT_TRUE(npc.load(bot)) << "AnimatedCharacter::load failed for " << bot;
    const int clips = npc.loadLocomotion(dir);
    if (clips <= 0) GTEST_SKIP() << "no locomotion clips available for NPC test";

    // Match the play character's visual convention (1.8 m authored -> 0.7
    // visualScale -> 1.26 m render) exactly like EditorApplication does.
    npc.visualScale = 0.7f;
    npc.position = glm::vec3(3.0f, 0.0f, 0.0f);
    npc.heading  = 1.3f;           // arbitrary facing so we can assert sync

    ecs::TransformComponent t;
    t.scale = glm::vec3(1.0f);

    CharacterInput idle;
    idle.grounded = true;
    idle.motionContext = static_cast<int>(AnimatedCharacter::MotionContext::LOCOMOTION);

    const float dt = 1.0f / 60.0f;
    ASSERT_NE(npc.animator(), nullptr);
    const float time0 = npc.animator()->GetCurrentTime();

    // Two idle ticks through the shared character path.
    ecs::TickAnimatedCharacter(npc, t, dt, idle);
    ecs::TickAnimatedCharacter(npc, t, dt, idle);
    const float time1 = npc.animator()->GetCurrentTime();

    // (1) The Animator advanced and bone matrices populated -> the NPC is
    // animated via the play character's FSM/motion-matching, NOT a T-pose.
    EXPECT_GT(time1, time0);
    EXPECT_FALSE(npc.debugFinalBones().empty());

    // (2) ECS transform twin mirrors the character pose so the
    // selection-driven camera / focus system targets the NPC correctly.
    EXPECT_EQ(t.position, npc.position);
    EXPECT_NEAR(std::abs(glm::angle(t.rotation)), std::abs(npc.heading), 1e-3f);
}

TEST(NpcAnimatedCharacter, HotSwapsPackInPlaceAndStaysAnimated) {
    const std::string dir = npcAssetDir();
    const std::string bot = dir + "/bot.fbx";
    if (!fs::exists(bot)) GTEST_SKIP() << "bot.fbx not available";

    ecs::AnimatedCharacterComponent comp;
    comp.character = std::make_unique<AnimatedCharacter>();
    ASSERT_TRUE(comp.character->load(bot));
    ASSERT_GE(comp.character->loadLocomotion(dir), 1);
    comp.character->visualScale = 0.7f;
    comp.character->position = glm::vec3(3.0f, 0.0f, 0.0f);
    comp.character->heading  = 1.3f;

    ecs::TransformComponent t;
    t.scale = glm::vec3(1.0f);
    CharacterInput idle;
    idle.grounded = true;
    idle.motionContext = static_cast<int>(AnimatedCharacter::MotionContext::LOCOMOTION);
    const float dt = 1.0f / 60.0f;

    ecs::TickAnimatedCharacter(*comp.character, t, dt, idle);
    ASSERT_FALSE(comp.character->debugFinalBones().empty());
    ASSERT_GT(comp.character->animator()->GetCurrentTime(), 0.0f);

    // Hot-swap the NPC's pack IN PLACE (flush + reload, reusing the verified
    // stage-1 primitive the component's reload() delegates to). Pose is
    // preserved (position), the character stays ready, and ticking re-animates.
    const glm::vec3 posBefore = comp.character->position;
    ASSERT_TRUE(comp.character->HotSwapCharacterPack(bot, dir));
    EXPECT_TRUE(comp.character->ready());
    EXPECT_GT(comp.character->boneCount(), 0u);
    EXPECT_EQ(comp.character->position, posBefore);  // pose preserved

    ecs::TickAnimatedCharacter(*comp.character, t, dt, idle);
    ecs::TickAnimatedCharacter(*comp.character, t, dt, idle);
    EXPECT_FALSE(comp.character->debugFinalBones().empty());
    EXPECT_GT(comp.character->animator()->GetCurrentTime(), 0.0f);
}
