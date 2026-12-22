/**
 * SkeletonRetargeter mismatch rejection (Point 3 - FBX-skeleton hardening).
 * Pure CPU: Skeleton / SkeletonRetargeter are plain structs (no GL, no assimp).
 * Run with: make test
 */
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "../animationSystem/SkeletonRetargeter.h"
#include "../boneSystem/Skeleton.h"

namespace {
// Build a Skeleton with `boneCount` bones, optionally named so a matching
// target can resolve them by canonical name.
Skeleton MakeSkeleton(int boneCount,
                      const std::vector<std::string>& names = {}) {
    Skeleton s;
    s.bones.resize(boneCount);
    for (int i = 0; i < boneCount; ++i) {
        const std::string n =
            (i < static_cast<int>(names.size())) ? names[i]
                                                 : ("bone" + std::to_string(i));
        s.boneMapping[n] = i;
        s.bones[i].id = i;
    }
    return s;
}
} // namespace

// Mismatched FBX skeletons (different bone counts) must be REJECTED, not
// mapped with -1 holes that read past the smaller target's bones.
TEST(SkelRetargeter, MismatchedSkeletonsRejected) {
    Skeleton src = MakeSkeleton(3);
    Skeleton dst = MakeSkeleton(5);
    SkeletonRetargeter r;
    r.initialize(&src, &dst);
    EXPECT_FALSE(r.ok())
        << "retargeter must refuse source/target with differing bone counts";
}

TEST(SkelRetargeter, NullSkeletonRejected) {
    Skeleton a = MakeSkeleton(3);
    SkeletonRetargeter r;
    r.initialize(&a, nullptr);
    EXPECT_FALSE(r.ok());
}

TEST(SkelRetargeter, MatchingSkeletonsAccepted) {
    Skeleton src = MakeSkeleton(3, {"spine", "head", "lhand"});
    Skeleton dst = MakeSkeleton(3, {"spine", "head", "lhand"});
    SkeletonRetargeter r;
    r.initialize(&src, &dst);
    EXPECT_TRUE(r.ok());
}

TEST(SkelRetargeter, MismatchedAfterAcceptThenReject) {
    // Re-initializing from a matched pair to a mismatched pair must flip ok().
    Skeleton src = MakeSkeleton(3, {"spine", "head", "lhand"});
    Skeleton dst = MakeSkeleton(3, {"spine", "head", "lhand"});
    SkeletonRetargeter r;
    r.initialize(&src, &dst);
    EXPECT_TRUE(r.ok());

    Skeleton bigger = MakeSkeleton(6);
    r.initialize(&src, &bigger);
    EXPECT_FALSE(r.ok());
}
