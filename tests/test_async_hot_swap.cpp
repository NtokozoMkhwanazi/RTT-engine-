// Headless test: Stage 2 double-buffered swap primitive (forhotswap.txt).
//
// Verifies the invariant the async hot-swap relies on: a fully-loaded
// AnimatedCharacter can ExtractRuntimeSystems() (moving its motion systems +
// load-derived scalars out, leaving it empty) and have them ApplyRuntimeSystems()
// onto ANOTHER live character, which then stays animated (real clip plays,
// bones populate) while preserving the target's world pose. This is the
// single-threaded contract the worker->main-thread handoff depends on; the
// actual worker dispatch (JobSystem) is exercised in-engine only.
//
#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <filesystem>
#include <utility>

#include "editor/AnimatedCharacter.h"
#include "animationSystem/AnimationStateMachine.h"

namespace fs = std::filesystem;

static std::string botAssetDir() {
    if (fs::exists("assets/bot.fbx")) return "assets";
    if (fs::exists("../assets/bot.fbx")) return "../assets";
    return "assets";
}

TEST(AsyncHotSwap, ExtractThenApplyKeepsCharacterAnimatedAndPreservesPose) {
    const std::string dir = botAssetDir();
    const std::string bot = dir + "/bot.fbx";
    if (!fs::exists(bot)) GTEST_SKIP() << "bot.fbx not available in this environment";

    // Staging pack: built fully (load + locomotion KD-tree), then extracted.
    AnimatedCharacter staging;
    ASSERT_TRUE(staging.load(bot));
    ASSERT_GE(staging.loadLocomotion(dir), 1);
    ASSERT_TRUE(staging.ready());
    const size_t bonesBefore = staging.boneCount();
    ASSERT_GT(bonesBefore, 0u);

    AnimatedCharacter::RuntimeSystems rs = staging.ExtractRuntimeSystems();
    // System handed off must carry the real systems.
    ASSERT_NE(rs.animator.get(), nullptr);
    ASSERT_NE(rs.skeleton.get(), nullptr);
    ASSERT_NE(rs.matcher.get(), nullptr);
    ASSERT_FALSE(rs.clips.empty());
    EXPECT_GT(rs.rawSizeY, 0.0f);
    EXPECT_TRUE(rs.mmReady);
    EXPECT_TRUE(rs.loaded);

    // Source is now flushed/empty.
    EXPECT_FALSE(staging.ready());
    EXPECT_EQ(staging.boneCount(), 0u);

    // Target: a pre-loaded character with a known world pose. The swap must
    // adopt the staging systems WITHOUT clobbering the live pose.
    AnimatedCharacter live;
    ASSERT_TRUE(live.load(bot));
    ASSERT_GE(live.loadLocomotion(dir), 1);
    live.position  = glm::vec3(3.0f, 0.0f, -2.0f);
    live.heading   = 0.785f;  // ~45deg
    live.velocity  = glm::vec3(0.0f, 0.0f, 0.0f);

    live.ApplyRuntimeSystems(std::move(rs));

    // Target is now ready, has the staging skeleton/animator/matcher, and its
    // pose survived the swap.
    EXPECT_TRUE(live.ready());
    EXPECT_GT(live.boneCount(), bonesBefore * 0.9);  // same skeleton
    EXPECT_NE(live.animator(), nullptr);
    EXPECT_FLOAT_EQ(live.position.x, 3.0f);
    EXPECT_FLOAT_EQ(live.position.z, -2.0f);
    EXPECT_NEAR(live.heading, 0.785f, 1.0e-4f);
    EXPECT_TRUE(rs.animator == nullptr);  // ownership transferred

    // And it still animates on the next tick (rebuilt FSM acquires clip slots).
    CharacterInput idle;
    idle.grounded = true;
    idle.motionContext = static_cast<int>(AnimatedCharacter::MotionContext::LOCOMOTION);
    live.update(1.0f / 60.0f, idle, [](float, float) -> float { return 0.0f; });
    live.update(1.0f / 60.0f, idle, [](float, float) -> float { return 0.0f; });
    EXPECT_GT(live.animator()->GetCurrentTime(), 0.0f);
    EXPECT_FALSE(live.debugFinalBones().empty());
}

TEST(AsyncHotSwap, EmptyRuntimeSystemsLeavesTargetNonReady) {
    AnimatedCharacter live;
    ASSERT_TRUE(live.load(botAssetDir() + "/bot.fbx"));
    ASSERT_GE(live.loadLocomotion(botAssetDir()), 1);
    ASSERT_TRUE(live.ready());

    AnimatedCharacter::RuntimeSystems empty;  // no systems
    live.ApplyRuntimeSystems(std::move(empty));
    // No skeleton/animator to drive -> not ready, no bones, no crash.
    EXPECT_FALSE(live.ready());
    EXPECT_EQ(live.boneCount(), 0u);
}
