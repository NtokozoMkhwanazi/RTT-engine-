/**
 * CameraProfiler tests (headless, pure math + timing).
 *
 * Covers: live snapshot capture (play + free camera), health analysis,
 * per-mode benchmark over Free / Third-person / First-person / Orbit /
 * Cinematic, mode-switch + glide timing, and the text report.
 */
#include <gtest/gtest.h>
#include "cameraSystem/CameraProfiler.h"
#include <glm/glm.hpp>
#include <cmath>
#include <string>

TEST(CameraProfilerTest, ModeNamesAndClamp) {
    EXPECT_STREQ(ViewportCameraModeName(0), "Free");
    EXPECT_STREQ(ViewportCameraModeName(1), "Third-person");
    EXPECT_STREQ(ViewportCameraModeName(2), "First-person");
    EXPECT_STREQ(ViewportCameraModeName(-5), "Free");
    EXPECT_STREQ(ViewportCameraModeName(99), "First-person");
    EXPECT_EQ(ClampViewportCameraMode(7), 2);
}

TEST(CameraProfilerTest, CapturePlayProducesFiniteSnapshot) {
    ThirdPersonCamera cam(glm::vec3(0.0f, 5.0f, 10.0f), glm::vec3(0.0f, 2.0f, 0.0f));
    cam.groundHeightFn = [](float, float) { return 0.0f; };
    CameraInput in;
    in.characterPosition = glm::vec3(0.0f);
    in.characterForward = glm::vec3(0.0f, 0.0f, 1.0f);
    for (int i = 0; i < 30; ++i) cam.update(1.0f / 60.0f, in);
    const CameraDebugSnapshot s = CameraProfiler::CapturePlay(1, cam, 16.0f / 9.0f, 0.05f);
    EXPECT_EQ(s.modeIndex, 1);
    EXPECT_STREQ(s.modeName.c_str(), "Third-person");
    EXPECT_TRUE(s.finite);
    EXPECT_FALSE(s.eyeEqualsTarget);
    EXPECT_GT(s.eyeToTargetDistance, 0.5f);
    EXPECT_FALSE(s.belowGround);
    EXPECT_FALSE(s.fovOutOfRange);
    EXPECT_NEAR(s.updateMs, 0.05f, 1e-6f);
}

TEST(CameraProfilerTest, CaptureFreeUsesFlyCameraPose) {
    flyCamera cam(glm::vec3(1.0f, 2.0f, 3.0f));
    cam.Position = glm::vec3(1.0f, 2.0f, 3.0f);
    cam.Target = glm::vec3(0.0f, 1.0f, 0.0f);
    cam.FieldOfView = 60.0f;
    const CameraDebugSnapshot s = CameraProfiler::CaptureFree(0, cam, 1.5f);
    EXPECT_TRUE(s.finite);
    EXPECT_STREQ(s.modeName.c_str(), "Free");
    EXPECT_NEAR(s.eyeToTargetDistance, glm::length(glm::vec3(1.0f, 1.0f, 3.0f)), 1e-4f);
    EXPECT_FALSE(s.eyeEqualsTarget);
}

TEST(CameraProfilerTest, AnalyzeHealthyCameraReportsNoProblems) {
    ThirdPersonCamera cam(glm::vec3(0.0f, 5.0f, 10.0f), glm::vec3(0.0f, 2.0f, 0.0f));
    cam.groundHeightFn = [](float, float) { return 0.0f; };
    cam.currentFOV = 60.0f;
    const CameraDebugSnapshot s = CameraProfiler::CapturePlay(1, cam, 16.0f / 9.0f, 0.01f);
    const auto issues = CameraProfiler::Analyze(s);
    bool anyProblem = false;
    for (const auto& i : issues)
        if (i.severity != CameraIssue::Severity::Info) anyProblem = true;
    EXPECT_FALSE(anyProblem);
    EXPECT_FALSE(issues.empty());
}

TEST(CameraProfilerTest, AnalyzeFlagsNonFinitePose) {
    ThirdPersonCamera cam;
    cam.position = glm::vec3(std::nanf(""), 1.0f, 2.0f);
    const CameraDebugSnapshot s = CameraProfiler::CapturePlay(1, cam, 1.5f);
    EXPECT_FALSE(s.finite);
    const auto issues = CameraProfiler::Analyze(s);
    bool hasError = false;
    for (const auto& i : issues)
        if (i.severity == CameraIssue::Severity::Error) hasError = true;
    EXPECT_TRUE(hasError);
}

TEST(CameraProfilerTest, AnalyzeFlagsEyeOnTargetAndBelowGround) {
    ThirdPersonCamera cam;
    cam.position = glm::vec3(0.0f, -2.0f, 0.0f);
    cam.target = cam.position;
    cam.groundHeightFn = [](float, float) { return 0.0f; };
    const CameraDebugSnapshot s = CameraProfiler::CapturePlay(1, cam, 1.5f);
    EXPECT_TRUE(s.eyeEqualsTarget);
    EXPECT_TRUE(s.belowGround);
    const auto issues = CameraProfiler::Analyze(s);
    bool eyeError = false, groundWarn = false;
    for (const auto& i : issues) {
        if (i.title.find("eye sits") != std::string::npos &&
            i.severity == CameraIssue::Severity::Error) eyeError = true;
        if (i.title.find("below the ground") != std::string::npos) groundWarn = true;
    }
    EXPECT_TRUE(eyeError);
    EXPECT_TRUE(groundWarn);
}

TEST(CameraProfilerTest, AnalyzeFlagsBadFovAndLargeRoll) {
    ThirdPersonCamera cam;
    cam.position = glm::vec3(0.0f, 5.0f, 10.0f);
    cam.target = glm::vec3(0.0f, 2.0f, 0.0f);
    cam.currentFOV = 250.0f;
    cam.roll = 45.0f;
    const CameraDebugSnapshot s = CameraProfiler::CapturePlay(1, cam, 1.5f, 2.5f);
    EXPECT_TRUE(s.fovOutOfRange);
    const auto issues = CameraProfiler::Analyze(s);
    bool fovIssue = false, rollIssue = false, slowIssue = false;
    for (const auto& i : issues) {
        if (i.title.find("Field of view") != std::string::npos) fovIssue = true;
        if (i.title.find("roll is large") != std::string::npos) rollIssue = true;
        if (i.title.find("above 1 ms") != std::string::npos) slowIssue = true;
    }
    EXPECT_TRUE(fovIssue);
    EXPECT_TRUE(rollIssue);
    EXPECT_TRUE(slowIssue);
}

TEST(CameraProfilerTest, BenchmarkCoversAllModesAndStaysFinite) {
    const CameraBenchmarkResult r = CameraProfiler::RunBenchmark(60);
    EXPECT_EQ(r.iterations, 60);
    EXPECT_EQ(r.modesBenchmarked, 5);
    EXPECT_TRUE(r.allFinite);
    EXPECT_EQ(static_cast<int>(r.modes.size()), 5);
    bool sawFree = false, sawThird = false, sawFirst = false, sawOrbit = false, sawCine = false;
    for (const auto& m : r.modes) {
        EXPECT_TRUE(m.finite) << m.mode;
        EXPECT_EQ(m.iterations, 60) << m.mode;
        EXPECT_GE(m.avgUpdateMs, 0.0f) << m.mode;
        EXPECT_GT(m.avgDistance, 0.0f) << m.mode;
        EXPECT_GT(m.avgFov, 1.0f) << m.mode;
        EXPECT_TRUE(std::isfinite(m.avgUpdateMs));
        if (m.mode == "Free (fly)") sawFree = true;
        if (m.mode == "Third-person") sawThird = true;
        if (m.mode == "First-person") sawFirst = true;
        if (m.mode == "Orbit") sawOrbit = true;
        if (m.mode == "Cinematic") sawCine = true;
    }
    EXPECT_TRUE(sawFree);
    EXPECT_TRUE(sawThird);
    EXPECT_TRUE(sawFirst);
    EXPECT_TRUE(sawOrbit);
    EXPECT_TRUE(sawCine);
    EXPECT_GE(r.modeSwitchAvgMs, 0.0f);
    EXPECT_GE(r.glideAvgMs, 0.0f);
}

TEST(CameraProfilerTest, CinematicModeMovesOnUpdate) {
    // Regression: the Cinematic branch used to re-arm a glide every frame and
    // never advance it, so the camera stayed frozen.
    ThirdPersonCamera cam;
    CameraController ctrl(&cam);
    ctrl.setMode(CameraController::CameraMode::CINEMATIC);
    CameraInput in;
    in.characterPosition = glm::vec3(0.0f);
    in.characterForward = glm::vec3(0.0f, 0.0f, 1.0f);
    const glm::vec3 start = cam.position;
    for (int i = 0; i < 120; ++i) ctrl.update(1.0f / 60.0f, in);
    EXPECT_GT(glm::length(cam.position - start), 0.25f);
    EXPECT_LT(glm::length(cam.target - cam.position), 30.0f);
}

TEST(CameraProfilerTest, ActiveSmoothedVelocityIsPerInstance) {
    // Regression: the look-ahead filter used a function-local static shared by
    // all cameras, so two live cameras contaminated each other's pivot.
    CameraInput moving;
    moving.characterPosition = glm::vec3(0.0f);
    moving.characterVelocity = glm::vec3(0.0f, 0.0f, 6.0f);
    moving.characterForward = glm::vec3(0.0f, 0.0f, 1.0f);

    ThirdPersonCamera fast;
    fast.config.positionLookAhead = 0.3f;
    ThirdPersonCamera still;
    still.config.positionLookAhead = 0.3f;
    for (int i = 0; i < 60; ++i) {
        fast.update(1.0f / 60.0f, moving);
        still.update(1.0f / 60.0f, CameraInput{});
    }
    // The still camera must not inherit the moving camera's velocity bias.
    const float stillAhead = glm::length(still.pivot - glm::vec3(0.0f, still.config.pivotHeight, 0.0f));
    EXPECT_LT(stillAhead, 0.05f);
}

TEST(CameraProfilerTest, TextReportContainsKeySections) {
    ThirdPersonCamera cam;
    cam.position = glm::vec3(0.0f, 5.0f, 10.0f);
    cam.target = glm::vec3(0.0f, 2.0f, 0.0f);
    const CameraDebugSnapshot s = CameraProfiler::CapturePlay(1, cam, 1.5f);
    const auto issues = CameraProfiler::Analyze(s);
    CameraBenchmarkResult bench;
    bench.iterations = 4;
    const std::string report = CameraProfiler::FormatTextReport(s, issues, &bench);
    EXPECT_NE(report.find("Camera Debug Report"), std::string::npos);
    EXPECT_NE(report.find("--- Issues"), std::string::npos);
    EXPECT_NE(report.find("--- Benchmark ---"), std::string::npos);
    EXPECT_NE(report.find("Third-person"), std::string::npos);
}
