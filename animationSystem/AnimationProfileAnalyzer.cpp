#include "AnimationProfileAnalyzer.h"
#include "Animator.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iomanip>
#include <sstream>
#include <unordered_map>

namespace {

std::vector<std::string> SplitCSVLine(const std::string& line)
{
    std::vector<std::string> out;
    std::string cur;
    bool inQuotes = false;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (c == '"') {
            inQuotes = !inQuotes;
        } else if (c == ',' && !inQuotes) {
            out.push_back(cur);
            cur.clear();
        } else if (c != '\r') {
            cur.push_back(c);
        }
    }
    out.push_back(cur);
    for (auto& s : out) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
    }
    return out;
}

float ParseFloat(const std::string& s)
{
    if (s.empty()) return 0.0f;
    try { return std::stof(s); } catch (...) { return 0.0f; }
}

bool ParseBool(const std::string& s)
{
    if (s.empty()) return false;
    if (s == "1" || s == "true" || s == "True" || s == "TRUE") return true;
    return ParseFloat(s) > 0.5f;
}

AnimationMetricStat ComputeStat(const std::vector<float>& values)
{
    AnimationMetricStat st;
    if (values.empty()) return st;
    double sum = 0.0;
    st.min = values[0];
    st.max = values[0];
    for (float v : values) {
        sum += v;
        st.min = std::min(st.min, v);
        st.max = std::max(st.max, v);
    }
    st.avg = static_cast<float>(sum / (double)values.size());
    std::vector<float> sorted = values;
    std::sort(sorted.begin(), sorted.end());
    size_t idx = std::min(sorted.size() - 1, (size_t)std::floor(sorted.size() * 0.95));
    st.p95 = sorted[idx];
    return st;
}

std::string Fmt(const char* fmt, ...)
{
    char buf[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return std::string(buf);
}

} // namespace

const char* AnimationProfileAnalyzer::SeverityName(AnimationIssue::Severity s)
{
    switch (s) {
        case AnimationIssue::Severity::Error: return "ERROR";
        case AnimationIssue::Severity::Warning: return "WARNING";
        default: return "INFO";
    }
}

bool AnimationProfileAnalyzer::LoadCSV(const std::string& path,
                                       std::vector<AnimationProfileSample>& out,
                                       std::string* error)
{
    out.clear();
    std::ifstream in(path);
    if (!in.is_open()) {
        if (error) *error = "Could not open CSV file: " + path;
        return false;
    }
    std::string headerLine;
    if (!std::getline(in, headerLine)) {
        if (error) *error = "CSV file is empty: " + path;
        return false;
    }
    if (headerLine.size() >= 3 &&
        (unsigned char)headerLine[0] == 0xEF &&
        (unsigned char)headerLine[1] == 0xBB &&
        (unsigned char)headerLine[2] == 0xBF) {
        headerLine.erase(0, 3);
    }
    std::vector<std::string> headers = SplitCSVLine(headerLine);
    std::unordered_map<std::string, int> col;
    for (int i = 0; i < (int)headers.size(); ++i) col[headers[i]] = i;
    if (!col.count("time_s") && !col.count("update_ms")) {
        if (error) *error = "CSV header does not match animation profile columns.";
        return false;
    }

    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line == "\r") continue;
        std::vector<std::string> cells = SplitCSVLine(line);
        auto cell = [&](const char* name) -> std::string {
            auto it = col.find(name);
            if (it == col.end() || it->second >= (int)cells.size()) return std::string();
            return cells[it->second];
        };
        auto f = [&](const char* name, float def = 0.0f) -> float {
            auto it = col.find(name);
            if (it == col.end() || it->second >= (int)cells.size()) return def;
            return ParseFloat(cells[it->second]);
        };
        auto b = [&](const char* name) -> bool {
            return ParseBool(cell(name));
        };

        AnimationProfileSample s;
        s.time = f("time_s");
        s.updateMs = f("update_ms");
        s.rawEvalMs = f("raw_eval_ms");
        s.pelvisMs = f("pelvis_ms");
        s.finalEvalMs = f("final_eval_ms");
        s.footIKMs = f("footIK_ms");
        s.solveLegIKMs = f("solveLegIK_ms");
        s.revalidateMs = f("revalidate_ms");
        s.activeLayers = (int)std::lround(f("active_layers"));

        s.lLocked = b("left_locked");
        s.lLockWeight = f("left_lock_weight");
        s.lReachRatio = f("left_reach_ratio");
        s.lHipToTargetM = f("left_hip_to_target_m");
        s.lKneeDeg = f("left_knee_deg");
        s.lKneeDeltaDeg = f("left_knee_delta_deg");
        s.lAxisDeltaDeg = f("left_axis_delta_deg");
        s.lAnkleOffsetM = f("left_ankle_offset_m");
        s.lPlantedErrorM = f("left_planted_error_m");
        s.lFootSpeedMps = f("left_foot_speed_mps");
        s.lReachClamped = b("left_reach_clamped");
        s.lDampingActive = b("left_damping_active");
        s.lDampingFactor = f("left_damping_factor");
        s.lDampingLagDeg = f("left_damping_lag_deg");

        s.rLocked = b("right_locked");
        s.rLockWeight = f("right_lock_weight");
        s.rReachRatio = f("right_reach_ratio");
        s.rHipToTargetM = f("right_hip_to_target_m");
        s.rKneeDeg = f("right_knee_deg");
        s.rKneeDeltaDeg = f("right_knee_delta_deg");
        s.rAxisDeltaDeg = f("right_axis_delta_deg");
        s.rAnkleOffsetM = f("right_ankle_offset_m");
        s.rPlantedErrorM = f("right_planted_error_m");
        s.rFootSpeedMps = f("right_foot_speed_mps");
        s.rReachClamped = b("right_reach_clamped");
        s.rDampingActive = b("right_damping_active");
        s.rDampingFactor = f("right_damping_factor");
        s.rDampingLagDeg = f("right_damping_lag_deg");

        s.pelvisDropM = f("pelvis_drop_m");
        s.pelvisDropVelMps = f("pelvis_drop_vel_mps");
        s.pelvisDampingRate = f("pelvis_damping_rate");
        s.pelvisDampingAlpha = f("pelvis_damping_alpha");
        s.hipsAngularVelDps = f("hips_angular_vel_dps");
        s.hipsJitterM = f("hips_jitter_m");
        s.spineBendDeg = f("spine_bend_deg");
        s.spineAngularVelDps = f("spine_angular_vel_dps");
        s.spineJitterDeg = f("spine_jitter_deg");
        s.cervicalBendDeg = f("cervical_bend_deg");
        s.cervicalAngularVelDps = f("cervical_angular_vel_dps");
        s.cervicalJitterDeg = f("cervical_jitter_deg");

        s.lElbowDeg = f("left_elbow_deg");
        s.lArmReachRatio = f("left_arm_reach_ratio");
        s.lHandSpeedMps = f("left_hand_speed_mps");
        s.lHandJitterDeg = f("left_hand_jitter_deg");
        s.rElbowDeg = f("right_elbow_deg");
        s.rArmReachRatio = f("right_arm_reach_ratio");
        s.rHandSpeedMps = f("right_hand_speed_mps");
        s.rHandJitterDeg = f("right_hand_jitter_deg");
        s.nanDetected = b("nan_detected");
        out.push_back(s);
    }
    return !out.empty();
}

AnimationAnalysisReport AnimationProfileAnalyzer::Analyze(
    const std::vector<AnimationProfileSample>& samples, const std::string& source)
{
    AnimationAnalysisReport rep;
    rep.source = source;
    rep.sampleCount = (int)samples.size();
    if (samples.empty()) {
        AnimationIssue issue;
        issue.severity = AnimationIssue::Severity::Info;
        issue.category = "Data";
        issue.title = "No samples to analyze";
        issue.detail = "The profile buffer is empty or the CSV has no data rows.";
        issue.suggestion = "Enable play mode and wait a few seconds, save the last window to CSV, then analyze again.";
        rep.issues.push_back(issue);
        return rep;
    }
    rep.durationSeconds = std::max(0.0f, samples.back().time - samples.front().time);
    const int n = rep.sampleCount;
    auto stat = [&](const std::function<float(const AnimationProfileSample&)>& get) {
        std::vector<float> vals;
        vals.reserve(n);
        for (const auto& s : samples) vals.push_back(get(s));
        return ComputeStat(vals);
    };
    auto countFrames = [&](const std::function<bool(const AnimationProfileSample&)>& pred) {
        int c = 0;
        for (const auto& s : samples) if (pred(s)) ++c;
        return c;
    };
    auto pct = [&](int c) { return 100.0f * (float)c / (float)n; };
    auto addIssue = [&](AnimationIssue::Severity sev, const std::string& category,
                        const std::string& title, const std::string& detail,
                        const std::string& suggestion, float framePct) {
        AnimationIssue i;
        i.severity = sev;
        i.category = category;
        i.title = title;
        i.detail = detail;
        i.suggestion = suggestion;
        i.affectedFramePercent = framePct;
        rep.issues.push_back(i);
    };

    // ---- Core metric statistics ----
    const auto updateSt = stat([](const AnimationProfileSample& s) { return s.updateMs; });
    const auto footSt = stat([](const AnimationProfileSample& s) { return s.footIKMs; });
    const auto solveSt = stat([](const AnimationProfileSample& s) { return s.solveLegIKMs; });
    const auto lReachSt = stat([](const AnimationProfileSample& s) { return s.lReachRatio; });
    const auto rReachSt = stat([](const AnimationProfileSample& s) { return s.rReachRatio; });
    const auto lKneeSt = stat([](const AnimationProfileSample& s) { return s.lKneeDeg; });
    const auto rKneeSt = stat([](const AnimationProfileSample& s) { return s.rKneeDeg; });
    const auto lAnkleSt = stat([](const AnimationProfileSample& s) { return s.lAnkleOffsetM; });
    const auto rAnkleSt = stat([](const AnimationProfileSample& s) { return s.rAnkleOffsetM; });
    const auto lKneeDeltaSt = stat([](const AnimationProfileSample& s) { return std::abs(s.lKneeDeltaDeg); });
    const auto rKneeDeltaSt = stat([](const AnimationProfileSample& s) { return std::abs(s.rKneeDeltaDeg); });
    const auto lAxisDeltaSt = stat([](const AnimationProfileSample& s) { return s.lAxisDeltaDeg; });
    const auto rAxisDeltaSt = stat([](const AnimationProfileSample& s) { return s.rAxisDeltaDeg; });
    const auto pelvisSt = stat([](const AnimationProfileSample& s) { return s.pelvisDropM; });
    const auto pelvisVelSt = stat([](const AnimationProfileSample& s) { return std::abs(s.pelvisDropVelMps); });
    const auto hipsJitSt = stat([](const AnimationProfileSample& s) { return s.hipsJitterM; });
    const auto spineJitSt = stat([](const AnimationProfileSample& s) { return s.spineJitterDeg; });
    const auto cervJitSt = stat([](const AnimationProfileSample& s) { return s.cervicalJitterDeg; });
    const auto lLagSt = stat([](const AnimationProfileSample& s) { return s.lDampingLagDeg; });
    const auto rLagSt = stat([](const AnimationProfileSample& s) { return s.rDampingLagDeg; });

    rep.metrics.push_back(Fmt("Samples: %d over %.2f s", n, rep.durationSeconds));
    rep.metrics.push_back(Fmt("Update time: avg %.2f ms, p95 %.2f ms, max %.2f ms",
                              updateSt.avg, updateSt.p95, updateSt.max));
    rep.metrics.push_back(Fmt("Leg reach: L avg %.4f (max %.4f) | R avg %.4f (max %.4f)",
                              lReachSt.avg, lReachSt.max, rReachSt.avg, rReachSt.max));
    rep.metrics.push_back(Fmt("Knee angle: L avg %.1f deg (min %.1f, max %.1f) | R avg %.1f deg (min %.1f, max %.1f)",
                              lKneeSt.avg, lKneeSt.min, lKneeSt.max,
                              rKneeSt.avg, rKneeSt.min, rKneeSt.max));
    rep.metrics.push_back(Fmt("Ankle residual: L avg %.4f m (max %.4f) | R avg %.4f m (max %.4f)",
                              lAnkleSt.avg, lAnkleSt.max, rAnkleSt.avg, rAnkleSt.max));
    rep.metrics.push_back(Fmt("Pelvis drop: avg %.4f m, max %.4f m, max speed %.3f m/s",
                              pelvisSt.avg, pelvisSt.max, pelvisVelSt.max));
    rep.metrics.push_back(Fmt("Jitter: hips %.4f m | spine %.2f deg | cervical %.2f deg | knee L/R max %.2f/%.2f deg",
                              hipsJitSt.max, spineJitSt.max, cervJitSt.max,
                              lKneeDeltaSt.max, rKneeDeltaSt.max));

    // ---- NaN ----
    const int nanFrames = countFrames([](const AnimationProfileSample& s) { return s.nanDetected; });
    if (nanFrames > 0) {
        addIssue(AnimationIssue::Severity::Error, "Pose", "NaN values detected in animation pose",
                 Fmt("nan_detected is set in %d frames (%.1f%%).", nanFrames, pct(nanFrames)),
                 "Find the first NaN frame in the CSV. Check the active clip, root motion and IK inputs at that time.",
                 pct(nanFrames));
    }

    // ---- Per-leg reach / ankle / knee analysis ----
    const int lClamped = countFrames([](const AnimationProfileSample& s) { return s.lReachClamped; });
    const int rClamped = countFrames([](const AnimationProfileSample& s) { return s.rReachClamped; });
    const int lAtReach = countFrames([](const AnimationProfileSample& s) { return s.lReachRatio > 0.995f; });
    const int rAtReach = countFrames([](const AnimationProfileSample& s) { return s.rReachRatio > 0.995f; });
    const float maxAnkleSeen = std::max(lAnkleSt.max, rAnkleSt.max);
    auto ankleIsSaturated = [&](float a) {
        return maxAnkleSeen > 0.02f && a >= 0.99f * maxAnkleSeen;
    };
    const int lAnklePinned = countFrames([&](const AnimationProfileSample& s) { return ankleIsSaturated(s.lAnkleOffsetM); });
    const int rAnklePinned = countFrames([&](const AnimationProfileSample& s) { return ankleIsSaturated(s.rAnkleOffsetM); });
    const int lAnkleBig = countFrames([&](const AnimationProfileSample& s) { return s.lAnkleOffsetM > 0.03f; });
    const int rAnkleBig = countFrames([&](const AnimationProfileSample& s) { return s.rAnkleOffsetM > 0.03f; });

    auto analyzeLeg = [&](const char* name, bool left, const AnimationMetricStat& reachSt,
                          const AnimationMetricStat& kneeSt, const AnimationMetricStat& ankleSt,
                          const AnimationMetricStat& kneeDeltaSt, const AnimationMetricStat& axisDeltaSt,
                          int clampedFrames, int atReachFrames, int anklePinned, int ankleBig) {
        if (clampedFrames > 0 || atReachFrames > (int)(0.25f * n)) {
            const float frac = pct(clampedFrames);
            const auto sev = (clampedFrames > n * 0.7f || atReachFrames > n * 0.7f)
                                 ? AnimationIssue::Severity::Error
                                 : AnimationIssue::Severity::Warning;
            const auto hipSt = stat([&](const AnimationProfileSample& s) {
                return left ? s.lHipToTargetM : s.rHipToTargetM;
            });
            std::string detail = Fmt(
                "%s leg has reach_clamped=1 in %d/%d frames (%.1f%%). Avg reach ratio %.4f, avg knee %.1f deg, "
                "avg hip-to-target %.3f m, avg ankle residual %.4f m.",
                name, clampedFrames, n, frac, reachSt.avg, kneeSt.avg, hipSt.avg, ankleSt.avg);
            std::string suggestion =
                "The IK target is farther from the hip than the leg can reach. Check the planted foot target: "
                "keep the ankle bone at its natural height above the floor (do not snap the ankle bone to ground height). "
                "Also check foot lock radius and pelvis drop cap.";
            addIssue(sev, "Legs", std::string(name) + " leg reaches the IK limit", detail, suggestion, frac);
        }
        if (ankleBig > 0) {
            const float frac = pct(ankleBig);
            const auto sev = (anklePinned > n * 0.5f) ? AnimationIssue::Severity::Error
                                                      : AnimationIssue::Severity::Warning;
            std::string detail = Fmt(
                "%s ankle residual is above 3 cm in %d/%d frames (%.1f%%): avg %.4f m, max %.4f m, "
                "at max observed budget in %d frames.",
                name, ankleBig, n, frac, ankleSt.avg, ankleSt.max, anklePinned);
            addIssue(sev, "Legs", std::string(name) + " ankle residual stretch", detail,
                     "The solver uses ankle translation to bridge an unreachable foot target. "
                     "Fix the hip-to-target distance first (planted anchor height and pelvis drop). "
                     "The leg chain must stay rigid: ankle residual must be 0.",
                     frac);
        }
        if (kneeSt.avg > 172.0f || atReachFrames > n * 0.5f) {
            const float frac = pct(atReachFrames);
            addIssue(AnimationIssue::Severity::Warning, "Legs",
                     std::string(name) + " knee is nearly straight (hyperextension risk)",
                     Fmt("%s knee avg %.1f deg (min %.1f, max %.1f) and reach > 99.5%% in %.1f%% of frames.",
                         name, kneeSt.avg, kneeSt.min, kneeSt.max, frac),
                     "Lower the hip relative to the planted foot or shorten the foot lock target so the knee keeps a small bend. "
                     "Check the IK knee clamp and pelvis drop cap.", frac);
        }
        if (kneeDeltaSt.p95 > 2.0f || kneeDeltaSt.max > 8.0f || axisDeltaSt.p95 > 2.0f) {
            addIssue(AnimationIssue::Severity::Warning, "Jitter",
                     std::string(name) + " leg jitters",
                     Fmt("%s knee delta avg %.2f deg, p95 %.2f deg, max %.2f deg; leg axis delta max %.2f deg.",
                         name, kneeDeltaSt.avg, kneeDeltaSt.p95, kneeDeltaSt.max, axisDeltaSt.max),
                     "Remove IK feedback loops: solve from raw reference bone matrices, one clamp per solve. "
                     "Check rest damping lag and pelvis drop oscillation.", pct(atReachFrames));
        }
    };
    analyzeLeg("Left", true, lReachSt, lKneeSt, lAnkleSt, lKneeDeltaSt, lAxisDeltaSt,
               lClamped, lAtReach, lAnklePinned, lAnkleBig);
    analyzeLeg("Right", false, rReachSt, rKneeSt, rAnkleSt, rKneeDeltaSt, rAxisDeltaSt,
               rClamped, rAtReach, rAnklePinned, rAnkleBig);

    // ---- Foot lock / planted telemetry ----
    const int lLockedFrames = countFrames([](const AnimationProfileSample& s) { return s.lLocked || s.lLockWeight > 0.05f; });
    const int rLockedFrames = countFrames([](const AnimationProfileSample& s) { return s.rLocked || s.rLockWeight > 0.05f; });
    const int anyDamping = countFrames([](const AnimationProfileSample& s) {
        return s.lDampingActive || s.rDampingActive;
    });
    if ((lClamped + rClamped) > n * 0.5f && anyDamping > n * 0.5f &&
        lLockedFrames == 0 && rLockedFrames == 0) {
        addIssue(AnimationIssue::Severity::Warning, "Telemetry",
                 "Foot lock flags are zero while IK is solving",
                 Fmt("Both legs show active IK/damping in %.1f%% of frames, but left_locked/right_locked and lock weights are zero.",
                     pct(anyDamping)),
                 "Publish the motion-matcher foot lock state (locked, lock weight, target) to Animator debug telemetry. "
                 "Without it, reports cannot tell planted feet from swing feet.",
                 pct(anyDamping));
    }
    for (int leg = 0; leg < 2; ++leg) {
        const char* name = leg == 0 ? "Left" : "Right";
        const auto plantedSt = stat([&](const AnimationProfileSample& s) {
            return leg == 0 ? s.lPlantedErrorM : s.rPlantedErrorM;
        });
        const auto speedSt = stat([&](const AnimationProfileSample& s) {
            return leg == 0 ? s.lFootSpeedMps : s.rFootSpeedMps;
        });
        const auto lagSt = stat([&](const AnimationProfileSample& s) {
            return leg == 0 ? s.lDampingLagDeg : s.rDampingLagDeg;
        });
        const int locked = leg == 0 ? lLockedFrames : rLockedFrames;
        const int plantedBad = countFrames([&](const AnimationProfileSample& s) {
            const bool lockedNow = leg == 0 ? (s.lLocked || s.lLockWeight > 0.05f)
                                            : (s.rLocked || s.rLockWeight > 0.05f);
            const float err = leg == 0 ? s.lPlantedErrorM : s.rPlantedErrorM;
            return lockedNow && err > 0.02f;
        });
        if (plantedBad > 0) {
            addIssue(AnimationIssue::Severity::Warning, "Feet",
                     std::string(name) + " planted foot drifts from its lock",
                     Fmt("%s planted error > 2 cm in %d frames (%.1f%%), avg %.4f m, max %.4f m; avg foot speed %.3f m/s.",
                         name, plantedBad, pct(plantedBad), plantedSt.avg, plantedSt.max, speedSt.avg),
                     "Check foot lock release thresholds and the IK target. A planted anchor must not move. "
                     "If the leg cannot reach it, release the lock or move the body.",
                     pct(plantedBad));
        }
        if (lagSt.avg > 1.5f || lagSt.max > 5.0f) {
            addIssue(AnimationIssue::Severity::Warning, "Damping",
                     std::string(name) + " rest damping lags the solve",
                     Fmt("%s damping lag avg %.2f deg, p95 %.2f deg, max %.2f deg.",
                         name, lagSt.avg, lagSt.p95, lagSt.max),
                     "Lower the damping time constant or gate damping off when the leg is at its reach limit. "
                     "A large lag means the rendered leg trails the IK solve.", 0.0f);
        }
        (void)locked;
    }

    // ---- Pelvis / spine / cervical ----
    const bool pelvisPinned = pelvisSt.max > 0.01f &&
                              std::abs(pelvisSt.max - pelvisSt.min) <= 0.002f &&
                              (lClamped + rClamped) > n * 0.5f;
    if (pelvisPinned) {
        addIssue(AnimationIssue::Severity::Warning, "Pelvis",
                 "Pelvis drop is pinned at its cap",
                 Fmt("pelvis_drop_m is constant at %.4f m for all frames while legs are reach-clamped.", pelvisSt.avg),
                 "The required sink exceeds the cap. Fix the planted foot anchor height first. "
                 "If the character still needs more sink, scale the pelvis drop cap to the character height.",
                 100.0f);
    }
    if (pelvisVelSt.max > 1.0f && pelvisSt.max > 0.01f) {
        addIssue(AnimationIssue::Severity::Warning, "Pelvis", "Pelvis drop snaps quickly",
                 Fmt("pelvis_drop_vel max %.3f m/s (avg %.3f).", pelvisVelSt.max, pelvisVelSt.avg),
                 "Check pelvis drop smoothing when the foot plant changes. Avoid step changes in required sink.", 0.0f);
    }
    if (hipsJitSt.max > 0.02f || spineJitSt.max > 2.0f || cervJitSt.max > 2.0f) {
        addIssue(AnimationIssue::Severity::Warning, "Spine",
                 "Hips or spine jitter detected",
                 Fmt("Max hips jitter %.4f m, spine %.2f deg, cervical %.2f deg per frame.",
                     hipsJitSt.max, spineJitSt.max, cervJitSt.max),
                 "Check pelvis drop velocity and spine/cervical damping. Large per-frame deltas point to IK or blend pops.",
                 0.0f);
    }
    const auto armReachSt = stat([](const AnimationProfileSample& s) {
        return std::max(s.lArmReachRatio, s.rArmReachRatio);
    });
    const auto handJitSt = stat([](const AnimationProfileSample& s) {
        return std::max(s.lHandJitterDeg, s.rHandJitterDeg);
    });
    if (handJitSt.max > 3.0f) {
        addIssue(AnimationIssue::Severity::Warning, "Arms", "Hand jitter detected",
                 Fmt("Max hand rotation delta %.2f deg per frame.", handJitSt.max),
                 "Check arm blending and hand bone rotation keys for large single-frame changes.", 0.0f);
    }
    if (armReachSt.max > 1.02f) {
        addIssue(AnimationIssue::Severity::Info, "Arms", "Arm reach exceeds 100%",
                 Fmt("Arm reach ratio max %.4f.", armReachSt.max),
                 "Check arm targets or retargeting scale. The elbow may hyperextend.", 0.0f);
    }

    // ---- Performance ----
    if (updateSt.avg > 8.0f || updateSt.max > 16.0f || updateSt.p95 > 12.0f) {
        addIssue(updateSt.max > 16.0f ? AnimationIssue::Severity::Warning : AnimationIssue::Severity::Info,
                 "Performance", "Animation update is slow",
                 Fmt("update_ms avg %.2f, p95 %.2f, max %.2f ms (frame budget at 60 fps is 16.7 ms).",
                     updateSt.avg, updateSt.p95, updateSt.max),
                 "Check bone evaluation caching, active layer count, and clip count. Profile SolveLegIK and matcher search.",
                 0.0f);
    }
    const auto implEffort = std::max(footSt.avg, solveSt.avg);
    if (implEffort > 1.0f) {
        addIssue(AnimationIssue::Severity::Info, "Performance", "IK solver cost is noticeable",
                 Fmt("Avg ms: footIK %.3f, solveLegIK %.3f.",
                     footSt.avg, solveSt.avg),
                 "If this grows with many characters, reduce solver calls per frame or skip solves for far-away characters.",
                 0.0f);
    }

    // ---- Combined root-cause diagnosis ----
    const bool overExtended = (lClamped + rClamped) > n * 0.5f &&
                              maxAnkleSeen > 0.05f &&
                              (lAnklePinned + rAnklePinned) > n * 0.5f &&
                              (lKneeSt.avg > 170.0f || rKneeSt.avg > 170.0f);
    if (overExtended) {
        rep.diagnoses.push_back(
            "Likely root cause: both legs are over-extended and the ankle residual is pinned at its budget. "
            "The planted foot target sits too far below the hips. The most common cause is snapping the ankle bone "
            "to the floor height instead of keeping the ankle bone at its natural height above the floor.");
        if (pelvisPinned) {
            rep.diagnoses.push_back(
                "The pelvis drop is already pinned at its cap, so the sink cannot absorb the extra distance. "
                "Fix the planted target height first; then check the height-scaled pelvis drop cap.");
        }
    }
    if (lLockedFrames == 0 && rLockedFrames == 0 && anyDamping > n * 0.5f) {
        rep.diagnoses.push_back(
            "The CSV lock columns are zero while the IK solver is active. In motion-matching mode the solver uses "
            "FootPlantingSystem state, but Animator's debug profile reads its own unused FootIKState. "
            "Publish the matcher lock state to Animator telemetry so the report can separate planted and swing feet.");
    }
    if (rep.issues.empty()) {
        addIssue(AnimationIssue::Severity::Info, "General", "No animation issues detected",
                 "All checked thresholds are within normal ranges.", "Keep recording profiles after changes.", 0.0f);
    }
    return rep;
}

AnimationAnalysisReport AnimationProfileAnalyzer::AnalyzeAnimator(const Animator& animator,
                                                                  float lastSeconds,
                                                                  const std::string& source)
{
    return Analyze(animator.GetProfileSamples(lastSeconds), source);
}

AnimationAnalysisReport AnimationProfileAnalyzer::AnalyzeCSVFile(const std::string& path,
                                                                 std::string* error)
{
    std::vector<AnimationProfileSample> samples;
    if (!LoadCSV(path, samples, error)) {
        AnimationAnalysisReport rep;
        rep.source = path;
        AnimationIssue issue;
        issue.severity = AnimationIssue::Severity::Error;
        issue.category = "CSV";
        issue.title = "Could not read CSV";
        issue.detail = error ? *error : ("Failed to read " + path);
        issue.suggestion = "Check the path and make sure the file was saved by the animation profile recorder.";
        rep.issues.push_back(issue);
        return rep;
    }
    return Analyze(samples, path);
}

std::string AnimationProfileAnalyzer::FormatTextReport(const AnimationAnalysisReport& report)
{
    std::ostringstream out;
    out << "Animation Profile Report\n";
    out << "Source: " << report.source << "\n";
    out << "Samples: " << report.sampleCount << "  Duration: "
        << std::fixed << std::setprecision(2) << report.durationSeconds << " s\n";
    out << "\n--- Key Metrics ---\n";
    for (const auto& m : report.metrics) out << "  " << m << "\n";
    out << "\n--- Issues (" << report.issues.size() << ") ---\n";
    for (const auto& i : report.issues) {
        out << "[" << SeverityName(i.severity) << "] " << i.category << ": " << i.title;
        if (i.affectedFramePercent > 0.0f) {
            out << " (" << std::fixed << std::setprecision(1) << i.affectedFramePercent << "% frames)";
        }
        out << "\n  " << i.detail << "\n  Fix: " << i.suggestion << "\n";
    }
    if (!report.diagnoses.empty()) {
        out << "\n--- Likely Root Causes ---\n";
        for (const auto& d : report.diagnoses) out << "  * " << d << "\n";
    }
    return out.str();
}

bool AnimationProfileAnalyzer::SaveTextReport(const AnimationAnalysisReport& report,
                                              const std::string& path)
{
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) return false;
    out << FormatTextReport(report);
    return out.good();
}
