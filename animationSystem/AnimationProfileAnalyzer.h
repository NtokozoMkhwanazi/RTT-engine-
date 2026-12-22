#pragma once

#include <string>
#include <vector>

class Animator;

// One row of the animation profile CSV. Field order matches the header written
// by Animator::SaveProfileCSV.
struct AnimationProfileSample {
    float time = 0.0f;
    float updateMs = 0.0f, rawEvalMs = 0.0f, pelvisMs = 0.0f, finalEvalMs = 0.0f;
    float footIKMs = 0.0f, solveLegIKMs = 0.0f, revalidateMs = 0.0f;
    int activeLayers = 0;

    bool lLocked = false, rLocked = false;
    float lLockWeight = 0.0f, rLockWeight = 0.0f;
    float lReachRatio = 0.0f, rReachRatio = 0.0f;
    float lHipToTargetM = 0.0f, rHipToTargetM = 0.0f;
    float lKneeDeg = 0.0f, rKneeDeg = 0.0f;
    float lKneeDeltaDeg = 0.0f, rKneeDeltaDeg = 0.0f;
    float lAxisDeltaDeg = 0.0f, rAxisDeltaDeg = 0.0f;
    float lAnkleOffsetM = 0.0f, rAnkleOffsetM = 0.0f;
    float lPlantedErrorM = 0.0f, rPlantedErrorM = 0.0f;
    float lFootSpeedMps = 0.0f, rFootSpeedMps = 0.0f;
    bool lReachClamped = false, rReachClamped = false;
    bool lDampingActive = false, rDampingActive = false;
    float lDampingFactor = 0.0f, rDampingFactor = 0.0f;
    float lDampingLagDeg = 0.0f, rDampingLagDeg = 0.0f;

    float pelvisDropM = 0.0f, pelvisDropVelMps = 0.0f;
    float pelvisDampingRate = 0.0f, pelvisDampingAlpha = 0.0f;
    float hipsAngularVelDps = 0.0f, hipsJitterM = 0.0f;
    float spineBendDeg = 0.0f, spineAngularVelDps = 0.0f, spineJitterDeg = 0.0f;
    float cervicalBendDeg = 0.0f, cervicalAngularVelDps = 0.0f, cervicalJitterDeg = 0.0f;

    float lElbowDeg = 0.0f, rElbowDeg = 0.0f;
    float lArmReachRatio = 0.0f, rArmReachRatio = 0.0f;
    float lHandSpeedMps = 0.0f, rHandSpeedMps = 0.0f;
    float lHandJitterDeg = 0.0f, rHandJitterDeg = 0.0f;
    bool nanDetected = false;
};

struct AnimationIssue {
    enum class Severity { Info, Warning, Error };
    Severity severity = Severity::Info;
    std::string category;
    std::string title;
    std::string detail;
    std::string suggestion;
    float affectedFramePercent = 0.0f;
};

struct AnimationMetricStat {
    float avg = 0.0f, min = 0.0f, max = 0.0f, p95 = 0.0f;
};

struct AnimationAnalysisReport {
    std::string source;
    int sampleCount = 0;
    float durationSeconds = 0.0f;
    std::vector<AnimationIssue> issues;
    std::vector<std::string> metrics;    // readable key statistics
    std::vector<std::string> diagnoses;  // likely root causes from combined patterns
};

class AnimationProfileAnalyzer {
public:
    // Read an animation_profile.csv file. Returns false on open/header error.
    static bool LoadCSV(const std::string& path,
                        std::vector<AnimationProfileSample>& out,
                        std::string* error = nullptr);

    // Analyze already-loaded samples.
    static AnimationAnalysisReport Analyze(const std::vector<AnimationProfileSample>& samples,
                                           const std::string& source = "buffer");

    // Pull the live rolling buffer from an Animator and analyze the last
    // lastSeconds (pass <= 0 for the whole buffer).
    static AnimationAnalysisReport AnalyzeAnimator(const Animator& animator,
                                                   float lastSeconds = 10.0f,
                                                   const std::string& source = "live buffer");

    // Convenience: load a CSV and analyze it.
    static AnimationAnalysisReport AnalyzeCSVFile(const std::string& path,
                                                  std::string* error = nullptr);

    // Plain-text report (for saving or reading in a console).
    static std::string FormatTextReport(const AnimationAnalysisReport& report);
    static bool SaveTextReport(const AnimationAnalysisReport& report,
                               const std::string& path);

    static const char* SeverityName(AnimationIssue::Severity s);
};

// Implemented in animationSystem/Animator.cpp.
std::vector<AnimationProfileSample> GetAnimatorProfileSamples(const Animator& animator,
                                                              float lastSeconds);
