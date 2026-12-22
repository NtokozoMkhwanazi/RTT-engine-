#include "CameraProfiler.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>

const char* const kViewportCameraModeNames[3] = {
    "Free", "Third-person", "First-person"
};

const char* ViewportCameraModeName(int mode) {
    return kViewportCameraModeNames[ClampViewportCameraMode(mode)];
}

int ClampViewportCameraMode(int mode) {
    return std::clamp(mode, 0, 2);
}

namespace {

bool Finite3(const glm::vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool FiniteSnapshot(const CameraDebugSnapshot& s) {
    return Finite3(s.position) && Finite3(s.target) &&
           std::isfinite(s.yaw) && std::isfinite(s.pitch) &&
           std::isfinite(s.fov) && std::isfinite(s.roll) &&
           std::isfinite(s.distance);
}

std::string SFmt(const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return std::string(buf);
}

void FillDerived(CameraDebugSnapshot& s) {
    s.finite = FiniteSnapshot(s);
    s.eyeToTargetDistance = glm::length(s.target - s.position);
    s.eyeEqualsTarget = s.eyeToTargetDistance < 1e-3f;
    s.fovOutOfRange = !(s.fov > 1.0f && s.fov < 179.0f);
    s.pitchClamped = !(s.pitch > -89.5f && s.pitch < 89.5f);
    s.distanceOutOfRange = !(s.distance > 0.0f);
    if (!s.finite) {
        // Avoid NaN leaking into UI comparisons/plots.
        s.eyeToTargetDistance = 0.0f;
        s.eyeEqualsTarget = true;
    }
}

} // namespace

const char* CameraProfiler::SeverityName(CameraIssue::Severity s) {
    switch (s) {
        case CameraIssue::Severity::Error: return "ERROR";
        case CameraIssue::Severity::Warning: return "WARNING";
        default: return "INFO";
    }
}

CameraDebugSnapshot CameraProfiler::CapturePlay(int mode, const ThirdPersonCamera& cam,
                                                float aspect, float updateMs) {
    CameraDebugSnapshot s;
    s.source = "Play follow camera";
    s.modeIndex = ClampViewportCameraMode(mode);
    s.modeName = ViewportCameraModeName(s.modeIndex);
    s.position = cam.position;
    s.target = cam.target;
    s.yaw = cam.yaw;
    s.pitch = cam.pitch;
    s.distance = cam.config.distance;
    s.fov = cam.currentFOV;
    s.roll = cam.roll;
    s.aspect = aspect;
    s.state = cam.currentState;
    s.followSmooth = cam.currentFollowSmooth;
    s.colliding = cam.isColliding;
    s.gliding = cam.m_isGliding;
    s.updateMs = std::max(0.0f, updateMs);
    if (cam.groundHeightFn && Finite3(cam.position)) {
        s.groundHeight = cam.groundHeightFn(cam.position.x, cam.position.z);
        s.belowGround = cam.position.y < s.groundHeight - 0.01f;
    }
    FillDerived(s);
    return s;
}

CameraDebugSnapshot CameraProfiler::CaptureFree(int mode, const flyCamera& cam,
                                                float aspect, float updateMs) {
    CameraDebugSnapshot s;
    s.source = "Editor free camera";
    s.modeIndex = ClampViewportCameraMode(mode);
    s.modeName = ViewportCameraModeName(s.modeIndex);
    s.position = cam.Position;
    s.target = cam.Target;
    s.yaw = cam.Yaw;
    s.pitch = cam.Pitch;
    s.distance = cam.DistanceToTarget;
    s.fov = cam.FieldOfView;
    s.roll = 0.0f;
    s.aspect = aspect;
    s.state = CameraState::IDLE;
    s.followSmooth = cam.followSpeed;
    s.colliding = false;
    s.gliding = cam.IsGlidingToFocus;
    s.updateMs = std::max(0.0f, updateMs);
    FillDerived(s);
    return s;
}

std::vector<CameraIssue> CameraProfiler::Analyze(const CameraDebugSnapshot& s) {
    std::vector<CameraIssue> issues;
    auto add = [&](CameraIssue::Severity sev, const char* category,
                   const char* title, const std::string& detail,
                   const char* suggestion) {
        CameraIssue i;
        i.severity = sev;
        i.category = category;
        i.title = title;
        i.detail = detail;
        i.suggestion = suggestion;
        issues.push_back(std::move(i));
    };

    if (!s.finite) {
        add(CameraIssue::Severity::Error, "Camera", "Camera pose has non-finite values",
            SFmt("pos=(%.2f,%.2f,%.2f) target=(%.2f,%.2f,%.2f) yaw=%.2f pitch=%.2f fov=%.2f",
                 s.position.x, s.position.y, s.position.z,
                 s.target.x, s.target.y, s.target.z,
                 s.yaw, s.pitch, s.fov),
            "Guard the input target / forward vector for zero length before update().");
    } else if (s.eyeEqualsTarget) {
        add(CameraIssue::Severity::Error, "Camera", "Camera eye sits on its look-at target",
            SFmt("Eye-to-target distance is %.4f (mode %s).", s.eyeToTargetDistance,
                 s.modeName.c_str()),
            "Keep the focus position and pivotHeight apart, and clamp the orbit distance to > 0.");
    }

    if (s.belowGround) {
        add(CameraIssue::Severity::Warning, "Camera", "Camera is below the ground",
            SFmt("Eye y=%.2f is under ground y=%.2f.", s.position.y, s.groundHeight),
            "Keep groundHeightFn set and raise config.groundClearance.");
    }
    if (s.fovOutOfRange) {
        add(CameraIssue::Severity::Warning, "Camera", "Field of view is out of range",
            SFmt("FOV %.2f deg (safe range 1..179).", s.fov),
            "Clamp the FOV sliders and check fovMax / resting fov.");
    }
    if (s.pitchClamped) {
        add(CameraIssue::Severity::Warning, "Camera", "Pitch is near vertical",
            SFmt("Pitch %.2f deg can make the up-vector singular.", s.pitch),
            "Clamp pitch inside [-89, 89] (follow camera uses [-30, 55]).");
    }
    if (s.distanceOutOfRange) {
        add(CameraIssue::Severity::Warning, "Camera", "Zoom distance is not positive",
            SFmt("Distance %.3f (mode %s).", s.distance, s.modeName.c_str()),
            "Clamp config.distance to [config.minDistance, config.maxDistance].");
    }
    if (s.finite && s.eyeToTargetDistance > 200.0f) {
        add(CameraIssue::Severity::Info, "Camera", "Camera is far from its target",
            SFmt("Eye-to-target distance is %.1f world units.", s.eyeToTargetDistance),
            "Zoom in or re-focus the camera to keep culling/streaming local.");
    }
    if (std::isfinite(s.roll) && std::abs(s.roll) > 15.0f) {
        add(CameraIssue::Severity::Warning, "Camera", "Camera roll is large",
            SFmt("Roll %.2f deg (maxBankRoll is usually <= 10).", s.roll),
            "Lower config.bankScale or maxBankRoll to keep the horizon level.");
    }
    if (s.updateMs > 1.0f) {
        add(CameraIssue::Severity::Warning, "Camera", "Camera update is above 1 ms",
            SFmt("Last camera update took %.3f ms.", s.updateMs),
            "Check groundHeightFn / collision callbacks; camera math alone is microseconds.");
    }
    if (s.state != CameraState::IDLE && s.followSmooth <= 0.0f) {
        add(CameraIssue::Severity::Info, "Camera", "Follow smoothing is zero",
            SFmt("State %s has follow smooth %.2f.", CameraStateToString(s.state).c_str(),
                 s.followSmooth),
            "Use a positive follow smoothing value for the current camera state.");
    }

    if (issues.empty()) {
        add(CameraIssue::Severity::Info, "Camera", "Camera state is healthy",
            SFmt("Mode %s, eye-target %.2f, FOV %.1f, roll %.2f, update %.4f ms.",
                 s.modeName.c_str(), s.eyeToTargetDistance, s.fov, s.roll, s.updateMs),
            "Keep this panel open while switching camera modes.");
    }
    return issues;
}

CameraBenchmarkResult CameraProfiler::RunBenchmark(int iterations) {
    CameraBenchmarkResult result;
    iterations = std::clamp(iterations, 1, 10000);
    result.iterations = iterations;

    using Clock = std::chrono::steady_clock;
    const auto msSince = [](Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<float, std::milli>(b - a).count();
    };
    constexpr float kDt = 1.0f / 60.0f;
    constexpr float kAspect = 16.0f / 9.0f;

    // Synthetic target: walks a ~3.5 m-radius circle at ~4.5 m/s and turns
    // sharply twice per loop so banking, auto-orient and follow lag all run.
    auto InputAt = [&](int i) {
        const float t = static_cast<float>(i) * kDt;
        const float ang = t * 1.3f;                       // rad
        const float radius = 3.5f;
        CameraInput in;
        in.characterPosition = glm::vec3(std::cos(ang) * radius, 0.0f,
                                         std::sin(ang) * radius);
        const float heading = ang + glm::radians(90.0f);
        in.characterForward = glm::vec3(-std::sin(heading), 0.0f, -std::cos(heading));
        const float speed = 4.5f;
        in.characterVelocity = in.characterForward * speed;
        in.moveMagnitude = 1.0f;
        in.isGrounded = true;
        in.animState = (i % 120 < 60) ? CameraState::WALK : CameraState::RUN;
        if ((i % 45) < 6) in.animState = CameraState::JUMP;
        in.targetIsAnimated = true;
        return in;
    };

    auto runControllerMode = [&](CameraController::CameraMode mode,
                                 const char* name, const char* note) {
        CameraModeBenchmark b;
        b.mode = name;
        b.note = note;
        b.iterations = iterations;
        b.minUpdateMs = std::numeric_limits<float>::max();

        ThirdPersonCamera cam(glm::vec3(0.0f, 5.0f, 10.0f),
                              glm::vec3(0.0f, 2.0f, 0.0f));
        CameraController ctrl(&cam);
        ctrl.setMode(mode);
        // Warm up 10 frames so caches/smoothing settle before timing.
        for (int i = 0; i < 10; ++i) ctrl.update(kDt, InputAt(i), kAspect);

        double sumDist = 0.0, sumFov = 0.0;
        float maxStep = 0.0f;
        glm::vec3 prevPos = cam.position;
        const auto start = Clock::now();
        for (int i = 0; i < iterations; ++i) {
            const CameraInput in = InputAt(i + 10);
            const auto t0 = Clock::now();
            ctrl.update(kDt, in, kAspect);
            const float ms = msSince(t0, Clock::now());
            b.totalMs += ms;
            b.maxUpdateMs = std::max(b.maxUpdateMs, ms);
            b.minUpdateMs = std::min(b.minUpdateMs, ms);
            const glm::vec3 step = cam.position - prevPos;
            if (Finite3(cam.position) && Finite3(cam.target) && Finite3(step)) {
                maxStep = std::max(maxStep, glm::length(step));
                sumDist += glm::length(cam.target - cam.position);
            } else {
                b.finite = false;
            }
            if (!std::isfinite(cam.currentFOV) || !std::isfinite(cam.roll)) {
                b.finite = false;
            } else {
                sumFov += cam.currentFOV;
                b.maxRoll = std::max(b.maxRoll, std::abs(cam.roll));
            }
            prevPos = cam.position;
        }
        const float wallMs = msSince(start, Clock::now());
        b.avgUpdateMs = b.totalMs / iterations;
        if (b.minUpdateMs == std::numeric_limits<float>::max()) b.minUpdateMs = 0.0f;
        b.avgDistance = static_cast<float>(sumDist / iterations);
        b.avgFov = static_cast<float>(sumFov / iterations);
        b.maxStep = maxStep;
        (void)wallMs;
        result.totalMs += b.totalMs;
        result.allFinite = result.allFinite && b.finite;
        result.modes.push_back(b);
    };

    // ---- Free fly camera (flyCamera, mode 0) --------------------------------
    {
        CameraModeBenchmark b;
        b.mode = "Free (fly)";
        b.note = "FollowPlayerSmooth + UpdateEngineCamera";
        b.iterations = iterations;
        b.minUpdateMs = std::numeric_limits<float>::max();
        flyCamera cam(glm::vec3(0.0f, 5.0f, 10.0f));
        cam.FollowPlayer(glm::vec3(0.0f));
        for (int i = 0; i < 10; ++i) {
            const CameraInput in = InputAt(i);
            cam.FollowPlayerSmooth(in.characterPosition, kDt);
            cam.UpdateEngineCamera(kDt);
        }
        double sumDist = 0.0, sumFov = 0.0;
        float maxStep = 0.0f;
        glm::vec3 prevPos = cam.Position;
        for (int i = 0; i < iterations; ++i) {
            const CameraInput in = InputAt(i + 10);
            const auto t0 = Clock::now();
            cam.FollowPlayerSmooth(in.characterPosition, kDt);
            cam.UpdateEngineCamera(kDt);
            const float ms = msSince(t0, Clock::now());
            b.totalMs += ms;
            b.maxUpdateMs = std::max(b.maxUpdateMs, ms);
            b.minUpdateMs = std::min(b.minUpdateMs, ms);
            if (Finite3(cam.Position) && Finite3(cam.Target)) {
                maxStep = std::max(maxStep, glm::length(cam.Position - prevPos));
                sumDist += glm::length(cam.Target - cam.Position);
                sumFov += cam.FieldOfView;
            } else {
                b.finite = false;
            }
            prevPos = cam.Position;
        }
        b.avgUpdateMs = b.totalMs / iterations;
        if (b.minUpdateMs == std::numeric_limits<float>::max()) b.minUpdateMs = 0.0f;
        b.avgDistance = static_cast<float>(sumDist / iterations);
        b.avgFov = static_cast<float>(sumFov / iterations);
        b.maxStep = maxStep;
        result.totalMs += b.totalMs;
        result.allFinite = result.allFinite && b.finite;
        result.modes.push_back(b);
    }

    runControllerMode(CameraController::CameraMode::THIRD_PERSON, "Third-person",
                      "state-aware follow + auto-orient + banking");
    runControllerMode(CameraController::CameraMode::FIRST_PERSON, "First-person",
                      "snappy lens + short follow distance");
    runControllerMode(CameraController::CameraMode::ORBIT, "Orbit",
                      "manual orbit distance");
    runControllerMode(CameraController::CameraMode::CINEMATIC, "Cinematic",
                      "forever orbit + eased intro height");

    result.modesBenchmarked = static_cast<int>(result.modes.size());

    // ---- Mode switching cost (setMode full cycle) ---------------------------
    {
        ThirdPersonCamera cam;
        CameraController ctrl(&cam);
        const int cycles = std::max(1, iterations / 4);
        const auto t0 = Clock::now();
        for (int i = 0; i < cycles; ++i) {
            ctrl.setMode(CameraController::CameraMode::THIRD_PERSON);
            ctrl.setMode(CameraController::CameraMode::FIRST_PERSON);
            ctrl.setMode(CameraController::CameraMode::ORBIT);
            ctrl.setMode(CameraController::CameraMode::CINEMATIC);
        }
        const float ms = msSince(t0, Clock::now());
        result.modeSwitchAvgMs = ms / static_cast<float>(cycles * 4);
    }

    // ---- Selection-focus glide update cost ----------------------------------
    {
        ThirdPersonCamera cam;
        double sumMs = 0.0;
        int samples = 0;
        const int runs = std::max(1, iterations / 10);
        for (int r = 0; r < runs; ++r) {
            cam.FocusOnEntity(glm::vec3(5.0f, 0.0f, 2.0f), 2.0f,
                              glm::vec3(0.0f, 0.0f, 1.0f), true);
            for (int f = 0; f < 40 && cam.m_isGliding; ++f) {
                const auto t0 = Clock::now();
                cam.update(kDt, InputAt(f), kAspect);
                sumMs += msSince(t0, Clock::now());
                ++samples;
            }
        }
        result.glideAvgMs = samples > 0
            ? static_cast<float>(sumMs / samples)
            : 0.0f;
    }

    return result;
}

std::string CameraProfiler::FormatBenchmarkTable(const CameraBenchmarkResult& r) {
    std::ostringstream out;
    out << "Camera benchmark: " << r.iterations << " iterations, "
        << r.modesBenchmarked << " modes, total " << r.totalMs << " ms, "
        << (r.allFinite ? "all finite" : "NON-FINITE DETECTED") << "\n";
    out << "  mode          | avg ms   | min ms   | max ms   | avg dist | avg fov | max roll | max step | note\n";
    for (const auto& m : r.modes) {
        out << "  " << m.mode;
        for (size_t p = m.mode.size(); p < 14; ++p) out << ' ';
        out << "| " << m.avgUpdateMs << " | " << m.minUpdateMs << " | "
            << m.maxUpdateMs << " | " << m.avgDistance << " | " << m.avgFov
            << " | " << m.maxRoll << " | " << m.maxStep << " | " << m.note << "\n";
    }
    out << "  mode switch cycle: " << r.modeSwitchAvgMs << " ms per setMode call\n";
    out << "  focus glide update: " << r.glideAvgMs << " ms per frame\n";
    return out.str();
}

std::string CameraProfiler::FormatTextReport(const CameraDebugSnapshot& s,
                                             const std::vector<CameraIssue>& issues,
                                             const CameraBenchmarkResult* bench) {
    std::ostringstream out;
    out << "Camera Debug Report\n";
    out << "Source: " << s.source << " | mode: " << s.modeName
        << " (" << s.modeIndex << ")\n";
    out << "Position: (" << s.position.x << ", " << s.position.y << ", "
        << s.position.z << ")\n";
    out << "Target:   (" << s.target.x << ", " << s.target.y << ", "
        << s.target.z << ")\n";
    out << "Yaw " << s.yaw << " deg | Pitch " << s.pitch << " deg | Distance "
        << s.distance << " | FOV " << s.fov << " deg | Roll " << s.roll << " deg\n";
    out << "Eye-target " << s.eyeToTargetDistance << " | State "
        << CameraStateToString(s.state) << " | Follow smooth " << s.followSmooth
        << " | Colliding " << (s.colliding ? "yes" : "no")
        << " | Gliding " << (s.gliding ? "yes" : "no")
        << " | Update " << s.updateMs << " ms\n";
    out << "\n--- Issues (" << issues.size() << ") ---\n";
    for (const auto& i : issues) {
        out << "[" << SeverityName(i.severity) << "] " << i.category << ": "
            << i.title << "\n  " << i.detail << "\n  Fix: " << i.suggestion << "\n";
    }
    if (bench) {
        out << "\n--- Benchmark ---\n" << FormatBenchmarkTable(*bench);
    }
    return out.str();
}

bool CameraProfiler::SaveTextReport(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) return false;
    out << text;
    return out.good();
}
