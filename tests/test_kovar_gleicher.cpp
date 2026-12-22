/**
 * Kovar & Gleicher "Motion Graphs" (SIGGRAPH 2002) math verification.
 *
 * Exercises the closed-form 2D rigid alignment (equations 1-4) and the
 * C¹-continuous blend weight (equation 7) used by TransitionClipGenerator to
 * pre-compute motion-graph transition clips, against analytic results.
 *
 * Run with: make test-motion-matching   (or: make test)
 */

#include <gtest/gtest.h>
#include "motionMatching/TransitionClipGenerator.h"
#include "motionMatching/MotionTransitionGraph.h"
#include <glm/glm.hpp>
#include <cmath>
#include <random>
#include <vector>
#include <iostream>

namespace {

constexpr float kPi = 3.14159265358979323846f;

// T(p) = R(θ)·p + t  with the SAME rotation convention as
// TransitionClipGenerator::Apply2DTransform, so the induced rotation used to
// synthesize the test clouds cannot silently differ from the one under test.
glm::vec3 InducedRotation(const glm::vec3& v, float theta) {
    const float c = std::cos(theta), s = std::sin(theta);
    return glm::vec3(c * v.x + s * v.z, v.y, -s * v.x + c * v.z);
}

// Target cloud b such that Apply2DTransform(b, theta, t) == a exactly:
//     R(θ)·b + t = a   =>   b = R(-θ)·(a - t)
std::vector<glm::vec3> MakeRigidlyRelatedTarget(
    const std::vector<glm::vec3>& src, float theta, const glm::vec2& t) {
    std::vector<glm::vec3> out;
    out.reserve(src.size());
    for (const glm::vec3& a : src) {
        const glm::vec3 v(a.x - t.x, a.y, a.z - t.y);
        out.push_back(InducedRotation(v, -theta));
    }
    return out;
}

// Weighted mean squared residual of the alignment T(b) ≈ a.
float WeightedResidual(const std::vector<glm::vec3>& src,
                       const std::vector<glm::vec3>& tgt,
                       const std::vector<float>& w,
                       float theta, const glm::vec2& t) {
    float num = 0.0f, den = 0.0f;
    for (size_t i = 0; i < src.size(); ++i) {
        const float wi = w.empty() ? 1.0f : w[i];
        const glm::vec3 aligned =
            TransitionClipGenerator::Apply2DTransform(tgt[i], theta, t);
        const glm::vec3 d = src[i] - aligned;
        num += wi * glm::dot(d, d);
        den += wi;
    }
    return den > 0.0f ? num / den : 0.0f;
}

std::vector<glm::vec3> MakeCloud(size_t n, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> pos(-100.0f, 100.0f);
    std::uniform_real_distribution<float> height(-5.0f, 5.0f);
    std::vector<glm::vec3> pts;
    pts.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        pts.push_back(glm::vec3(pos(rng), height(rng), pos(rng)));
    }
    return pts;
}

}  // namespace

// ---------------------------------------------------------------------------
// Regression: the translation must be t = ā − R(θ)·b̄ (mapping target onto
// source), not b̄ − R⁻¹(θ)·ā. With the inverted form a pure translation of d
// between two otherwise identical clouds scored as 2·d at θ = 0.
// ---------------------------------------------------------------------------
TEST(MotionMatchingKovarGleicher, PureTranslationIsNotDoubled) {
    const std::vector<glm::vec3> src = MakeCloud(29, 1234u);
    const glm::vec2 tTrue(3.5f, -1.25f);          // pure translation
    const std::vector<glm::vec3> tgt = MakeRigidlyRelatedTarget(src, 0.0f, tTrue);

    float theta = 0.0f;
    glm::vec2 t(0.0f);
    TransitionClipGenerator::ComputeOptimal2DAlignment(src, tgt, {}, theta, t);

    EXPECT_NEAR(theta, 0.0f, 1e-5f);
    EXPECT_NEAR(t.x, tTrue.x, 1e-3f) << "translation must not be inverted";
    EXPECT_NEAR(t.y, tTrue.y, 1e-3f) << "translation must not be inverted";

    // The aligned target must land on the source: residual ~ 0.
    EXPECT_LT(WeightedResidual(src, tgt, {}, theta, t), 1e-4f);
}

// ---------------------------------------------------------------------------
// The closed form must recover an arbitrary known (θ, t) exactly for a
// rigidly-related pair of clouds.
// ---------------------------------------------------------------------------
TEST(MotionMatchingKovarGleicher, AlignmentRecoversKnownRigidTransform) {
    const float angles[] = {0.0f, 0.25f, 1.0f, -1.0f, 2.5f, -2.9f, kPi - 0.01f};
    const glm::vec2 translations[] = {
        {0.0f, 0.0f}, {5.0f, 0.0f}, {0.0f, -7.0f}, {-12.5f, 9.25f}, {0.0f, 0.0f}};

    for (float thetaTrue : angles) {
        for (const glm::vec2& tTrue : translations) {
            const std::vector<glm::vec3> src = MakeCloud(37, 77u);
            const std::vector<glm::vec3> tgt =
                MakeRigidlyRelatedTarget(src, thetaTrue, tTrue);

            float theta = 0.0f;
            glm::vec2 t(0.0f);
            TransitionClipGenerator::ComputeOptimal2DAlignment(src, tgt, {}, theta, t);

            // Rotation is only defined modulo 2pi.
            float dTheta = std::fmod(theta - thetaTrue, 2.0f * kPi);
            if (dTheta > kPi) dTheta -= 2.0f * kPi;
            if (dTheta < -kPi) dTheta += 2.0f * kPi;
            EXPECT_NEAR(dTheta, 0.0f, 1e-3f) << "theta=" << thetaTrue;
            EXPECT_NEAR(t.x, tTrue.x, 2e-2f) << "theta=" << thetaTrue;
            EXPECT_NEAR(t.y, tTrue.y, 2e-2f) << "theta=" << thetaTrue;
            EXPECT_LT(WeightedResidual(src, tgt, {}, theta, t), 1e-3f)
                << "theta=" << thetaTrue;
        }
    }
}

// ---------------------------------------------------------------------------
// The recovered (θ, t) must be the minimizer: no small perturbation of either
// parameter may lower the weighted residual.
// ---------------------------------------------------------------------------
TEST(MotionMatchingKovarGleicher, AlignmentSolutionIsOptimal) {
    const std::vector<glm::vec3> src = MakeCloud(53, 909u);
    const float thetaTrue = 0.7f;
    const glm::vec2 tTrue(2.0f, -3.0f);
    // Perturb the target cloud so the optimum is genuinely non-trivial
    // (a perfect correspondence trivially drives the residual to zero).
    std::vector<glm::vec3> tgt = MakeRigidlyRelatedTarget(src, thetaTrue, tTrue);
    std::mt19937 rng(4242u);
    std::uniform_real_distribution<float> noise(-0.05f, 0.05f);
    for (glm::vec3& p : tgt) {
        p.x += noise(rng);
        p.y += noise(rng);
        p.z += noise(rng);
    }

    float theta = 0.0f;
    glm::vec2 t(0.0f);
    TransitionClipGenerator::ComputeOptimal2DAlignment(src, tgt, {}, theta, t);
    const float best = WeightedResidual(src, tgt, {}, theta, t);

    for (float dTheta : {-0.02f, 0.02f}) {
        for (float dx : {-0.5f, 0.5f}) {
            for (float dz : {-0.5f, 0.5f}) {
                const float r =
                    WeightedResidual(src, tgt, {}, theta + dTheta, t + glm::vec2(dx, dz));
                EXPECT_GE(r, best - 1e-4f)
                    << "perturbation improved the residual (not a minimizer)";
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Unequal weights and a cloud size that exercises the SIMD tail lanes.
// ---------------------------------------------------------------------------
TEST(MotionMatchingKovarGleicher, WeightedAlignmentHandlesTailLanes) {
    for (size_t n : {size_t(1), size_t(7), size_t(8), size_t(9), size_t(13), size_t(31)}) {
        const std::vector<glm::vec3> src = MakeCloud(n, 55u + (unsigned)n);
        const float thetaTrue = -0.9f;
        const glm::vec2 tTrue(-4.0f, 6.0f);
        const std::vector<glm::vec3> tgt =
            MakeRigidlyRelatedTarget(src, thetaTrue, tTrue);

        std::vector<float> w(n, 1.0f);
        for (size_t i = 0; i < n; ++i) w[i] = 0.5f + 0.1f * static_cast<float>(i);

        float theta = 0.0f;
        glm::vec2 t(0.0f);
        TransitionClipGenerator::ComputeOptimal2DAlignment(src, tgt, w, theta, t);

        // A single point determines no rotation (any θ with the matching
        // translation fits exactly), so only the residual is meaningful there.
        if (n > 1) {
            EXPECT_NEAR(theta, thetaTrue, 2e-3f) << "n=" << n;
            EXPECT_NEAR(t.x, tTrue.x, 3e-2f) << "n=" << n;
            EXPECT_NEAR(t.y, tTrue.y, 3e-2f) << "n=" << n;
        }
        EXPECT_LT(WeightedResidual(src, tgt, w, theta, t), 1e-3f) << "n=" << n;
    }
}

// ---------------------------------------------------------------------------
// Equation (7): α(p) = 2((p+1)/k)³ − 3((p+1)/k)² + 1 on (−1, k), clamped to 1
// at p ≤ −1 and 0 at p ≥ k, with vanishing derivative at both ends (C¹).
// ---------------------------------------------------------------------------
TEST(MotionMatchingKovarGleicher, SmoothstepMatchesEquationSeven) {
    const float k = 40.0f;

    EXPECT_FLOAT_EQ(TransitionClipGenerator::SmoothstepC1(-1.0f, k), 1.0f);
    EXPECT_FLOAT_EQ(TransitionClipGenerator::SmoothstepC1(-5.0f, k), 1.0f);
    EXPECT_FLOAT_EQ(TransitionClipGenerator::SmoothstepC1(k, k), 0.0f);
    EXPECT_FLOAT_EQ(TransitionClipGenerator::SmoothstepC1(k + 10.0f, k), 0.0f);

    // Interior points match the cubic exactly.
    for (float p : {-0.5f, 0.0f, 5.0f, 19.5f, 30.0f, 39.0f}) {
        const float u = (p + 1.0f) / k;
        const float expected = 2.0f * u * u * u - 3.0f * u * u + 1.0f;
        EXPECT_NEAR(TransitionClipGenerator::SmoothstepC1(p, k), expected, 1e-6f)
            << "p=" << p;
    }

    // Monotonically decreasing across the window.
    float prev = TransitionClipGenerator::SmoothstepC1(0.0f, k);
    for (int p = 1; p < static_cast<int>(k); ++p) {
        const float cur = TransitionClipGenerator::SmoothstepC1(static_cast<float>(p), k);
        EXPECT_LE(cur, prev + 1e-6f) << "p=" << p;
        prev = cur;
    }

    // C¹: the derivative of the cubic vanishes at both ends of its span, i.e.
    // at p = -1 and p = k-1 (where the cubic evaluates to 1 and 0). Measured
    // just inside the span, so the p >= k clamp is not part of the difference.
    const float h = 1e-3f;
    const float dStart = (TransitionClipGenerator::SmoothstepC1(-1.0f + h, k) -
                          TransitionClipGenerator::SmoothstepC1(-1.0f, k)) / h;
    const float dEnd = (TransitionClipGenerator::SmoothstepC1(k - 1.0f, k) -
                        TransitionClipGenerator::SmoothstepC1(k - 1.0f - h, k)) / h;
    EXPECT_NEAR(dStart, 0.0f, 1e-2f);
    EXPECT_NEAR(dEnd, 0.0f, 1e-2f);

    // The span maps to the pure source (α=1) / pure target (α=0) poses, so the
    // generated clip starts at the source and finishes exactly at the target.
    EXPECT_NEAR(TransitionClipGenerator::SmoothstepC1(0.0f, k), 1.0f, 5e-3f);
    EXPECT_FLOAT_EQ(TransitionClipGenerator::SmoothstepC1(k - 1.0f, k), 0.0f);

    // Documented boundary behaviour: the cubic's span is p ∈ (−1, k), so the
    // first SAMPLED frame (p = 0) is already 3/k² − 2/k³ ≈ 0.0019 blended
    // toward the target rather than the pure source pose, and the last sampled
    // frame (p = k-1) lands exactly on the target. Asserted explicitly so the
    // off-by-one is a conscious choice rather than a silent drift.
    EXPECT_NEAR(TransitionClipGenerator::SmoothstepC1(0.0f, k),
                1.0f + 2.0f / (k * k * k) - 3.0f / (k * k), 1e-6f);
}

// ---------------------------------------------------------------------------
// Equation (1): the 2D transform is rigid - it must preserve the distance
// between any two points (only rotated + translated, never scaled/sheared).
// ---------------------------------------------------------------------------
TEST(MotionMatchingKovarGleicher, Apply2DTransformIsRigid) {
    const std::vector<glm::vec3> cloud = MakeCloud(24, 31u);
    for (float theta : {-2.0f, -0.3f, 0.0f, 0.9f, 2.7f}) {
        const glm::vec2 t(11.0f, -6.5f);
        for (size_t i = 0; i < cloud.size(); ++i) {
            for (size_t j = i + 1; j < cloud.size(); j += 7) {
                const glm::vec3 a =
                    TransitionClipGenerator::Apply2DTransform(cloud[i], theta, t);
                const glm::vec3 b =
                    TransitionClipGenerator::Apply2DTransform(cloud[j], theta, t);
                EXPECT_NEAR(glm::length(a - b), glm::length(cloud[i] - cloud[j]),
                            1e-3f);
            }
        }
    }
}

// ===========================================================================
// MOTION GRAPH TOPOLOGY (Kovar & Gleicher §3.4)
// ===========================================================================
// PruneTopology keeps the largest SCC INSIDE each weakly-connected component.
// Pruning one global SCC over the whole macro-graph is what was deleting whole
// gameplay contexts (e.g. a Capoeira database that is internally healthy but
// never links back into Locomotion).

namespace {

using Graph = MotionTransitionGraph;

std::vector<bool> KeepFlags(const std::set<int>& nodes,
                           const std::vector<std::pair<int, int>>& edges,
                           Graph::TopologyResult& stats) {
    std::vector<bool> keep;
    stats = Graph::PruneTopology(nodes, edges, keep);
    return keep;
}

}  // namespace

TEST(MotionMatchingKovarGleicher, PruningKeepsAnIsolatedContextAlive) {
    // Component A: a 3-node cycle (Locomotion-like).
    // Component B: a 2-node cycle (Capoeira-like) with NO link to A.
    // Under one global SCC pass every edge of B was deleted - the entire
    // context died. Per-component pruning must keep both.
    std::set<int> nodes{0, 1, 2, 10, 11};
    std::vector<std::pair<int, int>> edges{
        {0, 1}, {1, 2}, {2, 0},      // A
        {10, 11}, {11, 10}           // B
    };

    Graph::TopologyResult stats;
    const std::vector<bool> keep = KeepFlags(nodes, edges, stats);

    ASSERT_EQ(keep.size(), edges.size());
    for (size_t i = 0; i < keep.size(); ++i) {
        EXPECT_TRUE(keep[i]) << "edge " << edges[i].first << "->" << edges[i].second
                             << " was wrongly pruned";
    }
    EXPECT_EQ(stats.components, 2u);
    EXPECT_EQ(stats.largestScc, 3u);
}

TEST(MotionMatchingKovarGleicher, PruningRemovesDeadEndsWithinAContext) {
    // 0 <-> 1 is a healthy loop; 2 is a sink reachable only from 1. The sink
    // and the edge leading to it must go, while the loop survives.
    std::set<int> nodes{0, 1, 2};
    std::vector<std::pair<int, int>> edges{{0, 1}, {1, 0}, {1, 2}};

    Graph::TopologyResult stats;
    const std::vector<bool> keep = KeepFlags(nodes, edges, stats);

    EXPECT_TRUE(keep[0]);    // 0 -> 1
    EXPECT_TRUE(keep[1]);    // 1 -> 0
    EXPECT_FALSE(keep[2]);   // 1 -> 2 (sink)
    EXPECT_EQ(stats.components, 1u);
    EXPECT_EQ(stats.largestScc, 2u);
}

TEST(MotionMatchingKovarGleicher, PruningOnEmptyGraphIsSafe) {
    Graph::TopologyResult stats;
    const std::vector<bool> keep = KeepFlags({}, {}, stats);
    EXPECT_TRUE(keep.empty());
    EXPECT_EQ(stats.nodes, 0u);
    EXPECT_EQ(stats.edges, 0u);
    EXPECT_EQ(stats.components, 0u);
}

TEST(MotionMatchingKovarGleicher, HubStateIsLocomotion) {
    // The N-star hub every context can be bridged through.
    EXPECT_EQ(MotionTransitionGraph::HubState(), 0);   // HybridState::LOCOMOTION
}

// ---------------------------------------------------------------------------
// Degenerate inputs must not crash or produce NaN.
// ---------------------------------------------------------------------------
TEST(MotionMatchingKovarGleicher, DegenerateInputsAreSafe) {
    float theta = 123.0f;
    glm::vec2 t(1.0f, 2.0f);

    // Mismatched sizes.
    TransitionClipGenerator::ComputeOptimal2DAlignment(
        MakeCloud(5, 1u), MakeCloud(6, 2u), {}, theta, t);
    EXPECT_FLOAT_EQ(theta, 0.0f);
    EXPECT_FLOAT_EQ(t.x, 0.0f);
    EXPECT_FLOAT_EQ(t.y, 0.0f);

    // Empty clouds.
    theta = 9.0f;
    t = glm::vec2(3.0f, 4.0f);
    TransitionClipGenerator::ComputeOptimal2DAlignment({}, {}, {}, theta, t);
    EXPECT_FLOAT_EQ(theta, 0.0f);
    EXPECT_FLOAT_EQ(t.x, 0.0f);
    EXPECT_FLOAT_EQ(t.y, 0.0f);
}
