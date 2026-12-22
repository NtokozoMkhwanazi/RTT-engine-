/**
 * LightingEnvironment temporal-interpolation unit tests.
 *
 * Verifies suggestion #6: a cvar hot-reload sets a private TARGET snapshot, the
 * first applyCvars() snaps live==target (instant startup, no fade), and
 * update(dt) blends the live fields toward the target at a frame-rate-
 * independent rate. LightingEnvironment is GL-free, so these run without a
 * context.
 */
#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <cmath>
#include <filesystem>

#include "lighting/LightingEnvironment.h"
#include "lighting/CVar.h"

namespace {
// Snapshot/restore the handful of shared singleton cvars this test mutates, so
// it can't pollute (or be polluted by) other tests in the same process.
struct CVarSnapshot {
    bool      hadSunIntensity;
    float     sunIntensity;
    bool      hadSunDir;
    glm::vec3 sunDir;
    void save() {
        hadSunIntensity = CVar::Instance().has("sun_intensity");
        sunIntensity    = CVar::Instance().getFloat("sun_intensity", 1.0f);;
        hadSunDir       = CVar::Instance().has("sun_direction");
        sunDir          = CVar::Instance().getVec3("sun_direction",
                                            glm::vec3(0.5f, 1.0f, 0.3f));
    }
    void restore() {
        if (hadSunIntensity) CVar::Instance().setFloat("sun_intensity", sunIntensity);
        else                 CVar::Instance().setFloat("sun_intensity", 1.0f);
        CVar::Instance().setVec3("sun_direction",
            hadSunDir ? sunDir : glm::vec3(0.5f, 1.0f, 0.3f));
    }
};
} // namespace

TEST(LightingEnvTemporal, FirstApplySnapsInstantlyNoStartupFade) {
    CVarSnapshot snap; snap.save();
    CVar::Instance().setFloat("sun_intensity", 4.0f);

    LightingEnvironment env;                  // fresh: live == shipped defaults
    env.applyCvars();                         // first apply -> snap
    EXPECT_FLOAT_EQ(env.sunIntensity, 4.0f);  // live == target immediately
    EXPECT_FALSE(glm::any(glm::notEqual(
        env.sunDirection, glm::normalize(glm::vec3(0.5f, 1.0f, 0.3f)))));

    snap.restore();
}

TEST(LightingEnvTemporal, ReloadSetsTargetOnly_LiveUntouchedUntilUpdate) {
    CVarSnapshot snap; snap.save();

    LightingEnvironment env;
    CVar::Instance().setFloat("sun_intensity", 1.0f);
    env.applyCvars();                         // snap: live == 1.0
    ASSERT_FLOAT_EQ(env.sunIntensity, 1.0f);

    CVar::Instance().setFloat("sun_intensity", 9.0f);
    env.applyCvars();                         // reload: target==9, live stays 1.0
    EXPECT_FLOAT_EQ(env.sunIntensity, 1.0f);  // NOT snapped on reload

    // A single 60Hz tick should move live toward 9 but not reach it.
    env.update(1.0f / 60.0f);
    EXPECT_GT(env.sunIntensity, 1.0f);
    EXPECT_LT(env.sunIntensity, 9.0f);

    snap.restore();
}

TEST(LightingEnvTemporal, UpdateConvergesToTarget) {
    CVarSnapshot snap; snap.save();

    LightingEnvironment env;
    CVar::Instance().setFloat("sun_intensity", 0.0f);
    env.applyCvars();                         // snap: live == 0.0
    CVar::Instance().setFloat("sun_intensity", 1.0f);
    env.applyCvars();                         // target == 1.0

    // At ~8 units/sec, a full second of 60Hz ticks converges to ~0.9997 (well
    // within 1e-3 of the target) with no overshoot.
    for (int i = 0; i < 60; ++i) env.update(1.0f / 60.0f);
    EXPECT_NEAR(env.sunIntensity, 1.0f, 1e-3f);
    EXPECT_LE(env.sunIntensity, 1.0f + 1e-6f); // never overshoots

    // A giant dt snaps exactly to target (t -> 1, fast path).
    env.update(100.0f);
    EXPECT_FLOAT_EQ(env.sunIntensity, 1.0f);

    snap.restore();
}

TEST(LightingEnvTemporal, Vec3SunDirectionFadesAndStaysNormalized) {
    CVarSnapshot snap; snap.save();

    LightingEnvironment env;
    glm::vec3 a = glm::normalize(glm::vec3(0.2f, 0.9f, 0.2f));
    glm::vec3 b = glm::normalize(glm::vec3(1.0f, 0.0f, 0.0f));
    CVar::Instance().setVec3("sun_direction", a);
    env.applyCvars();                         // snap to A
    ASSERT_FLOAT_EQ(glm::length(env.sunDirection), 1.0f);

    CVar::Instance().setVec3("sun_direction", b);
    env.applyCvars();                         // target B, live stays A

    // After one tick it has begun moving from A toward B.
    env.update(1.0f / 60.0f);
    EXPECT_GT(glm::dot(env.sunDirection, b), glm::dot(a, b) - 1e-9f);

    // A full second of fading lands on B, still unit-length.
    for (int i = 0; i < 59; ++i) env.update(1.0f / 60.0f);
    EXPECT_LT(glm::distance(env.sunDirection, b), 1e-2f);
    EXPECT_FLOAT_EQ(glm::length(env.sunDirection), 1.0f);

    snap.restore();
}

// Artists edit lighting via the World Settings atmosphere panel (writes the
// LightingEnvironment::Instance() LIVE fields) and hit "Save cvars.ini",
// which calls syncCvarsFromLive() -> CVar::saveToFile(). This pins the bridge:
// it must write the live values under the EXACT keys applyCvars() reads, so a
// reload of config/cvars.ini recovers the artist's look. Uses a temp file so
// the shipped cvars.ini is never touched. Runs last (after the CVarSnapshot
// tests) since it mutates 14 shared singleton cvars.
TEST(LightingEnvTemporal, SyncCvarsFromLivePersistsEditedValues) {
    LightingEnvironment env;
    env.sunDirection = glm::vec3(0.5f, 1.0f, 0.3f);
    env.sunColor = glm::vec3(1.0f, 0.8f, 0.6f);
    env.sunIntensity = 7.5f;
    env.skyLightColor = glm::vec3(0.1f, 0.2f, 0.3f);
    env.skyLightStrength = 0.25f;
    env.groundBounce = glm::vec3(0.12f, 0.09f, 0.06f);
    env.fogZenith = glm::vec3(0.33f, 0.44f, 0.55f);
    env.ambientStrength = 0.42f;
    env.fogEnabled = false;
    env.fogHorizon = glm::vec3(0.1f, 0.1f, 0.1f);
    env.fogNear = 200.0f;
    env.fogFar = 1234.0f;
    env.fogHeight = 12.0f;
    env.fogHeightFalloff = 0.05f;
    env.fogMaxOpacity = 0.8f;
    env.detailNormalStrength = 0.9f;

    env.syncCvarsFromLive();

    const std::string tmp = "cvar_sync_test.ini";
    CVar::Instance().saveToFile(tmp);
    ASSERT_TRUE(std::filesystem::exists(tmp));
    CVar::Instance().loadFromFile(tmp);

    auto expectVec3 = [&](const std::string& k, const glm::vec3& v) {
        glm::vec3 got = CVar::Instance().getVec3(k, glm::vec3(1.0f, 0.0f, 0.0f));
        EXPECT_FLOAT_EQ(got.x, v.x);
        EXPECT_FLOAT_EQ(got.y, v.y);
        EXPECT_FLOAT_EQ(got.z, v.z);
    };
    expectVec3("sun_direction",          env.sunDirection);
    expectVec3("sun_color",              env.sunColor);
    expectVec3("sky_light_color",        env.skyLightColor);
    expectVec3("ground_bounce",          env.groundBounce);
    expectVec3("fog_horizon",            env.fogHorizon);
    expectVec3("fog_zenith",             env.fogZenith);
    EXPECT_FLOAT_EQ(CVar::Instance().getFloat("sun_intensity",          0), env.sunIntensity);
    EXPECT_FLOAT_EQ(CVar::Instance().getFloat("ambient_strength",        0), env.ambientStrength);
    EXPECT_FLOAT_EQ(CVar::Instance().getFloat("sky_light_strength",      0), env.skyLightStrength);
    EXPECT_FLOAT_EQ(CVar::Instance().getFloat("fog_near",                0), env.fogNear);
    EXPECT_FLOAT_EQ(CVar::Instance().getFloat("fog_far",                 0), env.fogFar);
    EXPECT_FLOAT_EQ(CVar::Instance().getFloat("fog_height",              0), env.fogHeight);
    EXPECT_FLOAT_EQ(CVar::Instance().getFloat("fog_height_falloff",      0), env.fogHeightFalloff);
    EXPECT_FLOAT_EQ(CVar::Instance().getFloat("fog_max_opacity",         0), env.fogMaxOpacity);
    EXPECT_FLOAT_EQ(CVar::Instance().getFloat("detail_normal_strength",  0), env.detailNormalStrength);
    EXPECT_EQ(CVar::Instance().getString("fog_enabled", "x"), "false");

    std::filesystem::remove(tmp);
    std::cout << "[CVarSync] live->cvars->file->reloaded round-trip OK\n";
}
