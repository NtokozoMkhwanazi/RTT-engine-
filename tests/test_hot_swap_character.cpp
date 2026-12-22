// Headless test: AnimatedCharacter stage-1 hot-swap (forhotswap.txt).
//
// Verifies the synchronous HotSwapCharacterPack path: flushing the live
// motion systems (Animator -> Matcher -> Databases -> Clips) and reloading the
// pack IN PLACE does not corrupt state - the character leaves clean, stays
// animated (a real clip plays, not T-pose), and an external caller keeps a
// valid AnimatedCharacter reference across the swap. No GL needed.
//
#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <filesystem>

#include "editor/AnimatedCharacter.h"
#include "animationSystem/AnimationStateMachine.h"

namespace fs = std::filesystem;

static std::string botAssetDir() {
    if (fs::exists("assets/bot.fbx")) return "assets";
    if (fs::exists("../assets/bot.fbx")) return "../assets";
    return "assets";
}

TEST(HotSwap, ReloadsMotionSystemsInPlaceAndStaysAnimated) {
    const std::string dir  = botAssetDir();
    const std::string bot  = dir + "/bot.fbx";
    if (!fs::exists(bot)) GTEST_SKIP() << "bot.fbx not available in this environment";

    AnimatedCharacter cc;
    ASSERT_TRUE(cc.load(bot)) << "AnimatedCharacter::load failed for " << bot;
    ASSERT_GE(cc.loadLocomotion(dir), 1) << "no locomotion clips loaded";
    ASSERT_TRUE(cc.ready());
    ASSERT_GT(cc.boneCount(), 0u);
    ASSERT_NE(cc.animator(), nullptr);

    // Establish a live pose first (FSM playing a clip).
    CharacterInput idle;
    idle.grounded = true;
    idle.motionContext = static_cast<int>(AnimatedCharacter::MotionContext::LOCOMOTION);
    cc.update(1.0f / 60.0f, idle, [](float, float) -> float { return 0.0f; });
    ASSERT_GT(cc.animator()->GetCurrentTime(), 0.0f);

    // Stage 1 sync hot-swap: flush + reload the SAME pack in place. The object
    // stays alive and usable; the rebuilt Animator/Matcher/DBs must work.
    ASSERT_TRUE(cc.HotSwapCharacterPack(bot, dir));
    EXPECT_TRUE(cc.ready());
    EXPECT_GT(cc.boneCount(), 0u);
    EXPECT_NE(cc.animator(), nullptr);

    // After the swap, ticking again still animates (rebuilt animator + FSM work).
    cc.update(1.0f / 60.0f, idle, [](float, float) -> float { return 0.0f; });
    cc.update(1.0f / 60.0f, idle, [](float, float) -> float { return 0.0f; });
    EXPECT_FALSE(cc.debugFinalBones().empty());
    EXPECT_GT(cc.animator()->GetCurrentTime(), 0.0f);

    // rawSizeY_ is (re)set by load() during the swap -> a real, positive value.
    EXPECT_GT(cc.rawSizeY(), 0.0f);
}

TEST(HotSwap, RejectsEmptyPaths) {
    AnimatedCharacter cc;
    EXPECT_FALSE(cc.HotSwapCharacterPack("", "assets"));
    EXPECT_FALSE(cc.HotSwapCharacterPack("assets/bot.fbx", ""));
}

TEST(Preview, PlayPreviewOverridesFsmAndPlaysSelectedClip) {
    const std::string dir = botAssetDir();
    const std::string bot = dir + "/bot.fbx";
    if (!std::filesystem::exists(bot)) GTEST_SKIP() << "bot.fbx not available";

    AnimatedCharacter cc;
    ASSERT_TRUE(cc.load(bot));
    ASSERT_GE(cc.loadLocomotion(dir), 1);
    cc.visualScale = 0.7f;

    CharacterInput idle;
    idle.grounded = true;
    idle.motionContext = static_cast<int>(AnimatedCharacter::MotionContext::LOCOMOTION);
    cc.update(1.0f / 60.0f, idle, [](float, float) -> float { return 0.0f; });
    ASSERT_GT(cc.animator()->GetCurrentTime(), 0.0f);

    // Multi-clip preview: load a real clip (Walk) from the clips dir and play it,
    // overriding the locomotion FSM for its duration - NOT a prebaked pose.
    cc.playPreview(AnimatedCharacter::CLIP_WALK, 5.0f);
    cc.update(1.0f / 60.0f, idle, [](float, float) -> float { return 0.0f; });
    cc.update(1.0f / 60.0f, idle, [](float, float) -> float { return 0.0f; });

    // driveFsm routes preview through clips_[previewClipIndex_]; activeClipIndex()
    // reflects the previewed slot while the timer is still running.
    EXPECT_EQ(cc.activeClipIndex(), AnimatedCharacter::CLIP_WALK);
    EXPECT_FALSE(cc.debugFinalBones().empty());
}
