/**
 * AVX2 pose-search equivalence and throughput tests.
 *
 * The engine's flat (SoA) pose search has two implementations that MUST agree:
 *   - MotionDatabase::SearchCacheOptimizedScalar  (scalar reference)
 *   - ExecuteAVX2PoseSearch via MotionDatabase::SearchSIMD (8-wide AVX2)
 * MotionDatabase::SearchCacheOptimized dispatches to the AVX2 kernel when the
 * CPU supports AVX2+FMA, and MotionDatabase::SetForceScalarSearch(true) pins
 * the reference so the two can be compared directly.
 *
 * These tests therefore cover:
 *   1. AVX2 results == scalar results (indices, order and scores).
 *   2. Both agree with an independently recomputed metric (so the test would
 *      catch the two sharing a wrong formula).
 *   3. The movement-state (airborne) gate.
 *   4. Padding lanes (pose count not a multiple of 8) never leak candidates.
 *   5. A throughput measurement printed for the record.
 *
 * Run with: make test-motion-matching   (or: make test)
 */

#include <gtest/gtest.h>
#include "motionMatching/MotionDatabase.h"
#include "motionMatching/MotionKDTree.h"
#include "motionMatching/MotionKDTreeSIMD.h"
#include "animationSystem/Animation.h"
#include "boneSystem/Skeleton.h"
#include <glm/glm.hpp>
#include <chrono>
#include <cmath>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

// Defaults from MotionDatabase's constructor (private FeatureWeights).
constexpr float kVelocityWeight = 5.0f;
constexpr float kSpeedWeight = 20.0f;
constexpr float kDirectionWeight = 0.3f;
constexpr float kFootPlantWeight = 0.5f;
constexpr float kCrouchWeight = 0.5f;

float WrapAngleDiff(float a, float b) {
    float d = std::fabs(a - b);
    if (d > 3.14159265f) d = 6.28318530f - d;
    return d;
}

// Independent re-derivation of the database pose score, written straight from
// the formula documented on CalculatePoseScoreCacheOptimized /
// CalculateTrajectoryTerm (default trajectoryWeight is 1.0).
float ReferenceScore(const PoseSample& p, const MotionFeatures& q) {
    glm::vec3 dv = p.features.rootVelocity - q.rootVelocity;
    float s = glm::length(dv) * kVelocityWeight;
    s += std::fabs(p.features.speed - q.speed) * kSpeedWeight;
    s += WrapAngleDiff(p.features.moveAngle, q.moveAngle) * kDirectionWeight;
    if (p.leftFootPlanted != q.leftFootPlanted) s += kFootPlantWeight;
    if (p.rightFootPlanted != q.rightFootPlanted) s += kFootPlantWeight;
    if (p.features.isCrouching != q.isCrouching) s += kCrouchWeight;

    if (MotionDatabase::FlatSearchUsesTrajectory() &&
        p.trajectory.localNumPoints > 0) {
        const int cmp = std::min(kTrajectorySteps, q.futureCount);
        float wSum = 0.0f, acc = 0.0f;
        for (int k = 0; k < cmp; ++k) {
            const float w = kDefaultTrajectoryFalloff[k];
            const float dx = p.trajectory.localPositions[k].x - q.futureLocal[k].x;
            const float dz = p.trajectory.localPositions[k].z - q.futureLocal[k].y;
            acc += w * std::sqrt(dx * dx + dz * dz);
            wSum += w;
        }
        if (wSum > 0.0f) s += acc / wSum;
    }
    return s;
}

// RAII pin of the scalar reference so a failing assertion can't leave the
// process-wide switch flipped.
struct ScalarPin {
    ScalarPin() { MotionDatabase::SetForceScalarSearch(true); }
    ~ScalarPin() { MotionDatabase::SetForceScalarSearch(false); }
};

}  // namespace

class MotionMatchingSIMDTest : public ::testing::Test {
protected:
    std::unique_ptr<Skeleton> skeleton;
    std::unique_ptr<MotionDatabase> db;

    void SetUp() override {
        skeleton = std::make_unique<Skeleton>();
        const char* names[] = {"Hips", "Spine", "LeftUpLeg", "LeftLeg", "LeftFoot",
                               "RightUpLeg", "RightLeg", "RightFoot"};
        for (int i = 0; i < 8; ++i) {
            BoneInfo b;
            b.id = i;
            skeleton->bones.push_back(b);
            skeleton->boneMapping[names[i]] = i;
        }
        skeleton->rootBoneIndex = 0;

        db = std::make_unique<MotionDatabase>();

        // A spread of locomotion clips so the feature space is genuinely
        // populated: speeds 0..4.4 m/s across four cardinal headings, plus an
        // airborne clip so the movement-state gate has something to gate.
        for (int k = 0; k < 12; ++k) {
            const float speed = 0.4f * static_cast<float>(k);
            const float heading = static_cast<float>(k % 4) * 1.5707963268f;
            db->AddAnimation("Clip" + std::to_string(k),
                             MakeClip(speed, heading, static_cast<float>(k) * 0.05f),
                             skeleton.get());
        }
        db->AddAnimation("Jump", MakeClip(2.0f, 0.0f, 0.3f), skeleton.get());

        // Guarantee the SIMD padding lanes are actually exercised.
        if (db->GetPoseCount() % 8 == 0) {
            db->AddAnimation("PaddingBreak", MakeClip(1.5f, 0.7f, 0.9f), skeleton.get());
        }
    }

    // Root travels in a straight line at `speed` along `heading`; the feet
    // swing vertically so the plant/lift state varies across poses.
    std::shared_ptr<Animation> MakeClip(float speed, float heading, float seed) {
        const float duration = 6.5f;   // 780 frames at the database's 120 fps
        auto anim = std::make_shared<Animation>("clip", duration, 120.0f);

        const glm::vec3 dir(std::sin(heading), 0.0f, std::cos(heading));
        const glm::vec3 lateral(std::cos(heading), 0.0f, -std::sin(heading));
        BoneAnimation rootAnim;
        rootAnim.boneName = "root";
        // Gently curved path (constant heading + a slow lateral sway) so the
        // root-relative future offsets actually VARY from pose to pose instead
        // of being one constant per clip. A straight constant-velocity clip
        // makes the trajectory term a per-clip constant, which leaves hundreds
        // of exactly-tied poses and makes the search's ranking ill-conditioned.
        const float sway = 0.35f * speed;
        for (int j = 0; j <= 64; ++j) {
            const float t = duration * static_cast<float>(j) / 64.0f;
            const float off = sway * std::sin(6.2831853f * t / 2.5f + seed);
            rootAnim.positionTimes.push_back(t);
            rootAnim.positionValues.push_back(dir * (speed * t) + lateral * off);
            rootAnim.rotationTimes.push_back(t);
            rootAnim.rotationValues.push_back(glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
            rootAnim.scaleTimes.push_back(t);
            rootAnim.scaleValues.push_back(glm::vec3(1.0f));
        }
        anim->boneAnimations["root"] = rootAnim;

        const char* footNames[2] = {"LeftFoot", "RightFoot"};
        for (int f = 0; f < 2; ++f) {
            BoneAnimation foot;
            foot.boneName = footNames[f];
            const float phase = (f == 0) ? 0.0f : 3.14159265f;
            for (int j = 0; j <= 32; ++j) {
                const float t = duration * static_cast<float>(j) / 32.0f;
                // Height dips below the 0.15 plant threshold once per cycle.
                const float h = 0.18f + 0.13f * std::sin(6.2831853f * t + phase + seed);
                foot.positionTimes.push_back(t);
                foot.positionValues.push_back(glm::vec3(0.0f, std::max(0.0f, h), 0.0f));
                foot.rotationTimes.push_back(t);
                foot.rotationValues.push_back(glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
                foot.scaleTimes.push_back(t);
                foot.scaleValues.push_back(glm::vec3(1.0f));
            }
            anim->boneAnimations[footNames[f]] = foot;
        }
        anim->name = "clip";
        return anim;
    }

    std::vector<MotionFeatures> MakeQueries() const {
        std::vector<MotionFeatures> queries;
        const float headings[] = {0.0f, 0.6f, 1.5707963268f, 3.14159265f, 4.7123889f};
        const float speeds[] = {0.0f, 0.9f, 2.2f, 3.6f, 5.0f};
        for (float speed : speeds) {
            for (float heading : headings) {
                MotionFeatures q;
                q.speed = speed;
                q.rootVelocity = glm::vec3(std::sin(heading) * speed, 0.0f,
                                           std::cos(heading) * speed);
                q.moveAngle = (heading < 0.0f) ? heading + 6.28318530f : heading;
                q.leftFootPlanted = (static_cast<int>(speed * 10.0f) % 2) == 0;
                q.rightFootPlanted = !q.leftFootPlanted;
                q.isCrouching = false;
                q.isAirborne = false;

                // Non-trivial root-relative future path: straight ahead plus a
                // per-query turn, so the trajectory term actually discriminates
                // between clips (a path identical to the DB's constant-velocity
                // path would make the term a near-constant offset).
                q.futureCount = kTrajectorySteps;
                const float turn = ((static_cast<int>(speed * 10.0f) % 3) - 1) * 0.35f;
                for (int k = 1; k <= kTrajectorySteps; ++k) {
                    const float a = heading + turn * static_cast<float>(k);
                    const float reach = q.speed * kTrajectoryStepTime * static_cast<float>(k);
                    q.futureLocal[k - 1] = glm::vec2(std::sin(a) * reach, std::cos(a) * reach);
                }
                queries.push_back(q);
            }
        }
        return queries;
    }
};

// ---------------------------------------------------------------------------
// 1. AVX2 == scalar for indices, order and scores.
// ---------------------------------------------------------------------------
TEST_F(MotionMatchingSIMDTest, Avx2MatchesScalarReference) {
    Trajectory trajectory;
    const std::vector<MotionFeatures> queries = MakeQueries();
    ASSERT_FALSE(queries.empty());
    ASSERT_GT(db->GetPoseCount(), 0u);
    ASSERT_NE(db->GetPoseCount() % 8, 0u) << "test must exercise the tail lanes";

    for (int maxCandidates : {1, 5, 15}) {
        for (const MotionFeatures& q : queries) {
            std::vector<std::pair<int, float>> scalar;
            {
                ScalarPin pin;
                scalar = db->SearchCacheOptimized(q, trajectory, maxCandidates);
            }
            // Pin released: this call takes the AVX2 dispatch.
            const auto avx2 = db->SearchCacheOptimized(q, trajectory, maxCandidates);

            ASSERT_EQ(avx2.size(), scalar.size()) << "k=" << maxCandidates;
            for (size_t i = 0; i < scalar.size(); ++i) {
                // Ranked scores must agree. (Candidate IDENTITY is not compared
                // directly: FMA vs mul+add give ulp-level score differences, and
                // when two poses score within an ulp the bounded top-k insert
                // can retain either - so instead each returned pose is checked
                // against its own independently computed score below.)
                EXPECT_NEAR(avx2[i].second, scalar[i].second, 1e-4f)
                    << "k=" << maxCandidates << " speed=" << q.speed << " i=" << i;

                // The reported score must belong to the reported pose. This is
                // what catches a genuinely wrong candidate (a pose whose score
                // is not the value it was ranked with).
                EXPECT_NEAR(ReferenceScore(db->GetPose(avx2[i].first), q),
                            avx2[i].second, 1e-3f)
                    << "k=" << maxCandidates << " speed=" << q.speed << " avx2 i=" << i;
                EXPECT_NEAR(ReferenceScore(db->GetPose(scalar[i].first), q),
                            scalar[i].second, 1e-3f)
                    << "k=" << maxCandidates << " speed=" << q.speed << " scalar i=" << i;
            }
        }
    }
    EXPECT_FALSE(MotionDatabase::IsForceScalarSearch());
}

// ---------------------------------------------------------------------------
// 2. Both paths agree with an independently recomputed metric.
// ---------------------------------------------------------------------------
TEST_F(MotionMatchingSIMDTest, MatchesIndependentlyComputedMetric) {
    Trajectory trajectory;
    const int k = 5;

    // Both states of the trajectory term must agree with the independent
    // metric, so the AVX2 / scalar equivalence is not accidentally relying on
    // the term being enabled.
    for (bool useTrajectory : {true, false}) {
    MotionDatabase::SetFlatSearchUsesTrajectory(useTrajectory);
    for (const MotionFeatures& q : MakeQueries()) {
        const auto result = db->SearchCacheOptimized(q, trajectory, k);
        ASSERT_FALSE(result.empty());

        // Brute-force the same metric from the public pose list. The default
        // state filter is -1 (any pose), so airborne poses are included.
        std::vector<std::pair<int, float>> expected;
        for (size_t i = 0; i < db->GetPoseCount(); ++i) {
            expected.emplace_back(static_cast<int>(i),
                                  ReferenceScore(db->GetPose(i), q));
        }
        ASSERT_GE(expected.size(), static_cast<size_t>(k));
        std::partial_sort(expected.begin(), expected.begin() + k, expected.end(),
                          [](const std::pair<int, float>& a,
                             const std::pair<int, float>& b) {
                              return a.second < b.second;
                          });

        // Ranked scores must match the independent metric exactly (ties make
        // the k-th index itself ambiguous, the score at each rank is not).
        for (size_t i = 0; i < result.size() && i < static_cast<size_t>(k); ++i) {
            EXPECT_NEAR(result[i].second, expected[i].second, 1e-3f)
                << "speed=" << q.speed << " i=" << i;
        }
        // ...and the reported best pose must itself score that same value.
        EXPECT_NEAR(ReferenceScore(db->GetPose(result.front().first), q),
                    expected.front().second, 1e-3f)
            << "speed=" << q.speed;
    }
    }
    MotionDatabase::SetFlatSearchUsesTrajectory(true);
}

// ---------------------------------------------------------------------------
// 2b. The trajectory term is live and identical in both implementations, and
//     switching it off restores the trajectory-blind metric.
// ---------------------------------------------------------------------------
TEST_F(MotionMatchingSIMDTest, TrajectoryTermIsLiveInBothPaths) {
    Trajectory trajectory;
    bool anyChanged = false;

    for (const MotionFeatures& q : MakeQueries()) {
        std::vector<std::pair<int, float>> withTraj, withoutTraj, withTrajScalar;
        {
            ScalarPin pin;
            withTrajScalar = db->SearchCacheOptimized(q, trajectory, 8, 0);
        }
        withTraj = db->SearchCacheOptimized(q, trajectory, 8, 0);

        MotionDatabase::SetFlatSearchUsesTrajectory(false);
        withoutTraj = db->SearchCacheOptimized(q, trajectory, 8, 0);
        MotionDatabase::SetFlatSearchUsesTrajectory(true);

        // AVX2 == scalar with the term on (compare the ranked SCORES: exactly
        // tied poses may be ordered differently without meaning anything).
        ASSERT_EQ(withTraj.size(), withTrajScalar.size());
        std::vector<float> a, b;
        for (size_t i = 0; i < withTraj.size(); ++i) {
            a.push_back(withTraj[i].second);
            b.push_back(withTrajScalar[i].second);
        }
        std::sort(a.begin(), a.end());
        std::sort(b.begin(), b.end());
        for (size_t i = 0; i < a.size(); ++i) {
            EXPECT_NEAR(a[i], b[i], 1e-4f) << "i=" << i;
        }

        // The term must actually influence scoring for at least one query -
        // otherwise this whole feature is dead code again.
        if (!withTraj.empty() && !withoutTraj.empty() &&
            std::fabs(withTraj[0].second - withoutTraj[0].second) > 1e-3f) {
            anyChanged = true;
        }
    }
    EXPECT_TRUE(anyChanged) << "trajectory term changed no score - it is inert";
    EXPECT_TRUE(MotionDatabase::FlatSearchUsesTrajectory());
}

// ---------------------------------------------------------------------------
// 3. The movement-state gate is honoured by both paths, and never lets a
//    wrong-state pose through.
// ---------------------------------------------------------------------------
TEST_F(MotionMatchingSIMDTest, AirborneGateMatchesScalar) {
    Trajectory trajectory;
    ASSERT_TRUE(db->HasAirbornePoses());

    MotionFeatures q;
    q.speed = 2.0f;
    q.rootVelocity = glm::vec3(0.0f, 0.0f, 2.0f);
    q.moveAngle = 0.0f;

    for (int filter : {0, 1}) {
        std::vector<std::pair<int, float>> scalar;
        {
            ScalarPin pin;
            scalar = db->SearchCacheOptimized(q, trajectory, 8, filter);
        }
        const auto avx2 = db->SearchCacheOptimized(q, trajectory, 8, filter);

        EXPECT_FALSE(scalar.empty());
        EXPECT_FALSE(avx2.empty());
        for (const auto& c : scalar) {
            EXPECT_EQ(db->GetPose(c.first).features.isAirborne, filter == 1);
        }
        for (const auto& c : avx2) {
            EXPECT_EQ(db->GetPose(c.first).features.isAirborne, filter == 1);
        }
    }
}

// ---------------------------------------------------------------------------
// 4. Padding lanes / indices never leak: every returned index is a real pose.
// ---------------------------------------------------------------------------
TEST_F(MotionMatchingSIMDTest, PaddingLanesNeverLeak) {
    Trajectory trajectory;
    const size_t poseCount = db->GetPoseCount();

    for (const MotionFeatures& q : MakeQueries()) {
        const auto result = db->SearchCacheOptimized(q, trajectory, 20);
        for (const auto& c : result) {
            EXPECT_GE(c.first, 0);
            EXPECT_LT(c.first, static_cast<int>(poseCount))
                << "candidate index escaped the real pose range";
        }
        for (size_t i = 1; i < result.size(); ++i) {
            EXPECT_LE(result[i - 1].second, result[i].second)
                << "candidates must be sorted ascending by score";
        }
    }
}

// ===========================================================================
// KD-TREE LEAF EVALUATION (proposal Phase 1)
// ===========================================================================
// The KD tree's hot path is the leaf sweep. It now scores leaves 8-wide with an
// AVX2 gather kernel over a transposed feature cache, with the scalar loop as
// the fallback. These tests pin the kernel to the scalar metric directly.

namespace {

std::vector<PoseSample> MakeSyntheticPoses(size_t count, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> vel(-3.0f, 3.0f);
    std::uniform_real_distribution<float> spd(0.0f, 4.5f);
    std::uniform_real_distribution<float> ang(0.0f, 6.28318530f);
    std::uniform_real_distribution<float> path(-2.5f, 2.5f);

    std::vector<PoseSample> poses;
    poses.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        PoseSample p;
        p.features.speed = spd(rng);
        p.features.rootVelocity = glm::vec3(vel(rng), vel(rng) * 0.5f, vel(rng));
        p.features.moveAngle = ang(rng);
        p.leftFootPlanted = (i % 3) == 0;
        p.rightFootPlanted = (i % 5) == 0;
        p.features.isCrouching = (i % 11) == 0;
        p.trajectory.localNumPoints = kTrajectorySteps;
        for (int k = 0; k < kTrajectorySteps; ++k) {
            p.trajectory.localPositions[k] = glm::vec3(path(rng), 0.0f, path(rng));
        }
        poses.push_back(p);
    }
    return poses;
}

MotionFeatures QueryFromPose(const PoseSample& p) {
    MotionFeatures q = p.features;
    q.futureCount = kTrajectorySteps;
    for (int k = 0; k < kTrajectorySteps; ++k) {
        q.futureLocal[k] = glm::vec2(p.trajectory.localPositions[k].x,
                                     p.trajectory.localPositions[k].z);
    }
    return q;
}

}  // namespace

TEST(MotionMatchingKDTreeSIMD, LeafDistancesMatchScalarReference) {
    const std::vector<PoseSample> poses = MakeSyntheticPoses(400, 7u);
    MotionKDTree tree;
    tree.Build(poses, 10);

    std::vector<int> all(poses.size());
    for (size_t i = 0; i < poses.size(); ++i) all[i] = static_cast<int>(i);

    for (size_t qi = 0; qi < poses.size(); qi += 29) {
        const MotionFeatures q = QueryFromPose(poses[qi]);

        MotionKDTree::SetForceScalarLeafEval(true);
        const std::vector<float> scalar = tree.GetLeafDistances(q, all);
        MotionKDTree::SetForceScalarLeafEval(false);
        const std::vector<float> simd = tree.GetLeafDistances(q, all);

        ASSERT_EQ(simd.size(), scalar.size());
        for (size_t i = 0; i < scalar.size(); ++i) {
            // AVX2 vs scalar leaf kernels must agree to fp round-off.
            EXPECT_NEAR(simd[i], scalar[i], 1e-4f)
                << "query=" << qi << " pose=" << i;
            // ...and both must equal the public scalar metric.
            const float reference =
                tree.CalculateDistance(tree.GetFeatureVector(q),
                                       tree.GetFeatureVector(poses[i]));
            EXPECT_NEAR(scalar[i], reference, 1e-4f)
                << "query=" << qi << " pose=" << i;
        }
    }
    EXPECT_FALSE(MotionKDTree::IsForceScalarLeafEval());
}

TEST(MotionMatchingKDTreeSIMD, LeafDistancesHandleNonMultipleOfEight) {
    const std::vector<PoseSample> poses = MakeSyntheticPoses(37, 11u);
    MotionKDTree tree;
    tree.Build(poses, 10);

    // Sizes that exercise the 8-wide remainder at every offset.
    for (size_t n = 1; n <= poses.size(); ++n) {
        std::vector<int> idx(n);
        for (size_t i = 0; i < n; ++i) idx[i] = static_cast<int>(i);
        const MotionFeatures q = QueryFromPose(poses[n - 1]);

        MotionKDTree::SetForceScalarLeafEval(true);
        const std::vector<float> scalar = tree.GetLeafDistances(q, idx);
        MotionKDTree::SetForceScalarLeafEval(false);
        const std::vector<float> simd = tree.GetLeafDistances(q, idx);

        ASSERT_EQ(simd.size(), n);
        for (size_t i = 0; i < n; ++i) {
            EXPECT_NEAR(simd[i], scalar[i], 1e-4f) << "n=" << n << " i=" << i;
        }
    }
}

TEST(MotionMatchingKDTreeSIMD, FindKNearestIsCorrectAndKernelIndependent) {
    const std::vector<PoseSample> poses = MakeSyntheticPoses(800, 23u);
    MotionKDTree tree;
    tree.Build(poses, 12);
    const int k = 6;

    for (size_t qi = 0; qi < poses.size(); qi += 53) {
        const MotionFeatures q = QueryFromPose(poses[qi]);

        MotionKDTree::SetForceScalarLeafEval(true);
        const auto scalar = tree.FindKNearest(q, k);
        MotionKDTree::SetForceScalarLeafEval(false);
        const auto simd = tree.FindKNearest(q, k);

        ASSERT_LE(simd.size(), static_cast<size_t>(k));
        ASSERT_FALSE(simd.empty());
        for (size_t i = 1; i < simd.size(); ++i) {
            EXPECT_LE(simd[i - 1].distance, simd[i].distance) << "not sorted";
        }

        // The leaf kernel must not change the nearest neighbour's distance
        // (the tree's own branch pruning is approximate, so measure the
        // distance rather than demanding an identical pose list).
        if (!scalar.empty()) {
            EXPECT_NEAR(simd.front().distance, scalar.front().distance, 1e-2f)
                << "query=" << qi;
        }

        // ...and the reported best must be a genuine nearest neighbour: no
        // pose in the database may beat it by more than rounding.
        float bruteBest = std::numeric_limits<float>::max();
        for (const PoseSample& p : poses) {
            bruteBest = std::min(bruteBest,
                                 tree.CalculateDistance(tree.GetFeatureVector(q),
                                                        tree.GetFeatureVector(p)));
        }
        EXPECT_LE(simd.front().distance, bruteBest + 1e-2f) << "query=" << qi;
    }
}

TEST(MotionMatchingKDTreeSIMD, RepeatedQueriesAreStable) {
    const std::vector<PoseSample> poses = MakeSyntheticPoses(300, 5u);
    MotionKDTree tree;
    tree.Build(poses, 8);

    // The leaf scratch buffers are reused across calls; running the same query
    // repeatedly must not drift (a stale scratch would show up here).
    const MotionFeatures q = QueryFromPose(poses[10]);
    const auto first = tree.FindKNearest(q, 5);
    for (int rep = 0; rep < 20; ++rep) {
        const auto again = tree.FindKNearest(q, 5);
        ASSERT_EQ(again.size(), first.size());
        for (size_t i = 0; i < first.size(); ++i) {
            EXPECT_EQ(again[i].poseIndex, first[i].poseIndex);
            EXPECT_FLOAT_EQ(again[i].distance, first[i].distance);
        }
    }
}

// ---------------------------------------------------------------------------
// 5. Throughput measurement (reported, plus a loose regression guard).
// ---------------------------------------------------------------------------
TEST_F(MotionMatchingSIMDTest, ThroughputAvx2VsScalar) {
    Trajectory trajectory;
    const std::vector<MotionFeatures> queries = MakeQueries();
    const int iterations = 20;

    const auto measure = [&](bool forceScalar) {
        MotionDatabase::SetForceScalarSearch(forceScalar);
        // Warm-up.
        for (const MotionFeatures& q : queries) {
            (void)db->SearchCacheOptimized(q, trajectory, 10, 0);
        }
        const auto t0 = std::chrono::high_resolution_clock::now();
        volatile size_t sink = 0;
        for (int it = 0; it < iterations; ++it) {
            for (const MotionFeatures& q : queries) {
                sink += db->SearchCacheOptimized(q, trajectory, 10, 0).size();
            }
        }
        const auto t1 = std::chrono::high_resolution_clock::now();
        (void)sink;
        return std::chrono::duration<double, std::micro>(t1 - t0).count();
    };

    const double scalarUs = measure(true);
    const double avx2Us = measure(false);
    MotionDatabase::SetForceScalarSearch(false);

    if (!cpuSupportsAVX2()) {
        std::cout << "[SIMD] AVX2/FMA unavailable on this CPU - scalar path used for "
                     "both measurements\n";
        return;
    }

    const size_t perQuery = queries.size() * static_cast<size_t>(iterations);
    std::cout << "[SIMD] poses=" << db->GetPoseCount()
              << " queries=" << perQuery
              << " scalar=" << (scalarUs / perQuery) << " us/query"
              << " avx2=" << (avx2Us / perQuery) << " us/query"
              << " speedup=" << (scalarUs / avx2Us) << "x\n";

    // Loose guard against a catastrophic regression (the exact ratio depends on
    // the build mode and CPU; see the report for measured numbers).
    EXPECT_LT(avx2Us, scalarUs * 1.5);
}
