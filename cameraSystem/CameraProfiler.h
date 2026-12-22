#pragma once
// ============================================================================
// CameraProfiler — debug profiler + benchmark for the camera modes.
//
// Two jobs:
//   1. Capture a live CameraDebugSnapshot (pose, lens, follow state, health
//      flags) and Analyze() it into human-readable issues. Pure math; no GL.
//   2. RunBenchmark() times the real camera update for every mode
//      (Free fly / Third-person / First-person / Orbit / Cinematic), plus mode
//      switching and the selection-focus glide, with a synthetic moving target.
//
// The editor's Scene Profiling & Debug panel reads this snapshot every frame,
// and the tests (tests/test_camera_profiler.cpp) exercise it headless.
// ============================================================================

#include "CameraTypes.h"
#include "ThirdPersonCamera.h"
#include "flyCamera.h"

#include <string>
#include <vector>

// Viewport camera mode ids used by editor.uiState.playCameraMode, the engine
// loop and this profiler: 0 = Free (fly camera), 1 = Third-person follow,
// 2 = First-person.
extern const char* const kViewportCameraModeNames[3];
const char* ViewportCameraModeName(int mode);
int ClampViewportCameraMode(int mode);

struct CameraIssue {
    enum class Severity { Info, Warning, Error };
    Severity severity = Severity::Info;
    std::string category;
    std::string title;
    std::string detail;
    std::string suggestion;
};

struct CameraDebugSnapshot {
    std::string source;        // "Play follow camera" / "Editor free camera"
    std::string modeName;      // "Free" / "Third-person" / "First-person"
    int modeIndex = 0;

    glm::vec3 position{0.0f};
    glm::vec3 target{0.0f};
    float yaw = 0.0f;
    float pitch = 0.0f;
    float distance = 0.0f;     // rest/zoom distance of the camera config
    float fov = 0.0f;
    float roll = 0.0f;
    float aspect = 0.0f;
    float eyeToTargetDistance = 0.0f;

    CameraState state = CameraState::IDLE;
    float followSmooth = 0.0f;
    bool colliding = false;
    bool gliding = false;
    bool finite = true;
    bool belowGround = false;
    float groundHeight = 0.0f;

    float updateMs = 0.0f;     // time of the last camera update (0 = unknown)

    // Derived health flags (filled by Capture + Analyze)
    bool eyeEqualsTarget = false;
    bool fovOutOfRange = false;
    bool pitchClamped = false;
    bool distanceOutOfRange = false;
};

struct CameraModeBenchmark {
    std::string mode;          // "Free (fly)", "Third-person", ...
    std::string note;          // controller summary for this mode
    int iterations = 0;
    float totalMs = 0.0f;
    float avgUpdateMs = 0.0f;
    float minUpdateMs = 0.0f;
    float maxUpdateMs = 0.0f;
    float avgDistance = 0.0f;  // avg eye -> target distance during the run
    float avgFov = 0.0f;
    float maxRoll = 0.0f;
    float maxStep = 0.0f;      // largest per-frame eye jump (world units)
    bool finite = true;
};

struct CameraBenchmarkResult {
    int iterations = 0;
    float totalMs = 0.0f;
    std::vector<CameraModeBenchmark> modes;
    float modeSwitchAvgMs = 0.0f;  // avg setMode() cycle across all modes
    float glideAvgMs = 0.0f;       // avg update time while FocusOnEntity glides
    int modesBenchmarked = 0;
    bool allFinite = true;
};

class CameraProfiler {
public:
    // Capture the live play / follow camera (ThirdPersonCamera).
    static CameraDebugSnapshot CapturePlay(int mode, const ThirdPersonCamera& cam,
                                           float aspect, float updateMs = 0.0f);
    // Capture the editor free-fly camera (flyCamera).
    static CameraDebugSnapshot CaptureFree(int mode, const flyCamera& cam,
                                           float aspect, float updateMs = 0.0f);

    // Diagnose a snapshot (NaN, eye==target, below ground, lens, distance...).
    static std::vector<CameraIssue> Analyze(const CameraDebugSnapshot& snapshot);

    // Time every camera mode with a synthetic moving target. No GL required.
    static CameraBenchmarkResult RunBenchmark(int iterations = 200);

    static std::string FormatTextReport(const CameraDebugSnapshot& snapshot,
                                        const std::vector<CameraIssue>& issues,
                                        const CameraBenchmarkResult* bench = nullptr);
    static std::string FormatBenchmarkTable(const CameraBenchmarkResult& result);
    static bool SaveTextReport(const std::string& path, const std::string& text);
    static const char* SeverityName(CameraIssue::Severity severity);
};
