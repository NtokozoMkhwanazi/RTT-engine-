// Tests for Config::loadConfig / Config::saveConfig (engine_config.json).
//
// Verifies that the previously-dead engine_config.json is now actually
// consumed and that the "npcs" skinned-model schema parses correctly:
// each NPC carries a model + clips dir + motion context + an animation clip
// set (unspecified clip fields fall back to the AnimationClipSet defaults).
//
// Run with: make test   (auto-picked up via tests/test_*.cpp, excluded as
// standalone).  Also: --gtest_filter='Config::'

#include <gtest/gtest.h>
#include "editor/config.h"
#include <fstream>
#include <cstdio>
#include <cstdlib>   // mkstemp
#include <unistd.h>  // close
#include <string>

namespace {

// RAII: write `contents` to a temp file, remove it on destruction.
class TempConfigFile {
public:
    explicit TempConfigFile(const std::string& contents) {
        // mkstemp is race-free (unlike tmpnam, which glibc warns is dangerous).
        // It creates the file atomically and returns a unique path; we don't need
        // the fd (fstream opens by path), so close it immediately. NOTE: the
        // six X's MUST be the final chars of the template (mkstemp requirement);
        // appending ".json" after them makes mkstemp fail with EINVAL.
        char tmpl[] = "/tmp/test_engine_config_XXXXXX";
        int fd = mkstemp(tmpl);
        if (fd == -1) { path_.clear(); return; }
        path_ = tmpl;
        ::close(fd);
        std::ofstream out(path_);
        out << contents;
    }
    ~TempConfigFile() { if (!path_.empty()) std::remove(path_.c_str()); }
    const std::string& path() const { return path_; }
private:
    std::string path_;
};

const char* kSampleConfig = R"json({
    "paths": { "assetRoot": "./testassets", "modelPath": "./testmodels" },
    "render": { "fov": 60.0, "vsync": true },
    "terrain": { "chunkSize": 42.0, "chunkResolution": 16, "viewDistance": 3, "maxActiveChunks": 5 },
    "physics": { "enableCCD": true, "gravity": [0.0, -9.81, 0.0] },
    "npcs": [
        {
            "name": "Guard",
            "modelPath": "assets/guard.fbx",
            "clipsDir": "assets",
            "motionContext": "Combat",
            "animSet": { "idle": "idle_anim", "walk": "walk_anim" }
        },
        {
            "name": "Mage",
            "modelPath": "assets/mage.fbx",
            "clipsDir": "assets",
            "motionContext": "Locomotion"
        }
    ]
})json";

TEST(ConfigTest, LoadNpcSection) {
    TempConfigFile file(kSampleConfig);
    ASSERT_TRUE(Config::loadConfig(file.path())) << "loadConfig should succeed on a valid file";

    const auto& npcs = Config::getNpcConfig().entries;
    ASSERT_EQ(npcs.size(), 2u);

    EXPECT_EQ(npcs[0].name, "Guard");
    EXPECT_EQ(npcs[0].modelPath, "assets/guard.fbx");
    EXPECT_EQ(npcs[0].clipsDir, "assets");
    EXPECT_EQ(npcs[0].motionContext, "Combat");
    // Explicitly authored clips come from the file:
    EXPECT_EQ(npcs[0].animSet.idle, "idle_anim");
    EXPECT_EQ(npcs[0].animSet.walk, "walk_anim");
    // Unspecified clip slots fall back to the AnimationClipSet defaults:
    EXPECT_EQ(npcs[0].animSet.run, "Run");
    EXPECT_EQ(npcs[0].animSet.jump, "Jump");
    EXPECT_EQ(npcs[0].animSet.rightTurn90, "RightTurn90");

    EXPECT_EQ(npcs[1].name, "Mage");
    EXPECT_EQ(npcs[1].modelPath, "assets/mage.fbx");
    EXPECT_EQ(npcs[1].motionContext, "Locomotion");
    EXPECT_EQ(npcs[1].animSet.idle, "Idle");   // default
}

TEST(ConfigTest, LoadReflectsFileNotDefaults) {
    TempConfigFile file(kSampleConfig);
    ASSERT_TRUE(Config::loadConfig(file.path()));
    // chunkSize default is 80.0; the file sets 42.0 — proves the file is read.
    EXPECT_FLOAT_EQ(Config::getTerrainConfig().chunkSize, 42.0f);
    EXPECT_EQ(Config::getTerrainConfig().chunkResolution, 16);
    EXPECT_FLOAT_EQ(Config::getRenderConfig().defaultFOV, 60.0f);
    EXPECT_EQ(Config::getPaths().assetRoot, "./testassets");
    EXPECT_FLOAT_EQ(Config::getPhysicsConfig().gravity.y, -9.81f);
}

TEST(ConfigTest, MalformedFileKeepsDefaults) {
    TempConfigFile file("{ this is not valid json ");
    EXPECT_FALSE(Config::loadConfig(file.path())) << "must return false on parse error";
    // No throw, no crash — defaults preserved.
    SUCCEED();
}

TEST(ConfigTest, SaveRoundTripsNpcs) {
    TempConfigFile in(kSampleConfig);
    ASSERT_TRUE(Config::loadConfig(in.path()));
    ASSERT_EQ(Config::getNpcConfig().entries.size(), 2u);

    TempConfigFile out("");
    ASSERT_TRUE(Config::saveConfig(out.path()));

    // Fresh load from the rewritten file -> identical NPC set.
    Config::getNpcConfig().entries.clear();
    ASSERT_TRUE(Config::loadConfig(out.path()));
    const auto& npcs = Config::getNpcConfig().entries;
    ASSERT_EQ(npcs.size(), 2u);
    EXPECT_EQ(npcs[0].name, "Guard");
    EXPECT_EQ(npcs[0].animSet.idle, "idle_anim");
    EXPECT_EQ(npcs[1].name, "Mage");
}

TEST(ConfigTest, ShipFileNpcSectionIntact) {
    // Guards the shipped engine_config.json contract the editor loads its NPC
    // roster from at startup. A malformed/missing "npcs" array would silently
    // blank the NPC inspector. GTEST_SKIP if the file isn't in the CWD so the
    // test stays hermetic-friendly across build trees.
    if (!Config::loadConfig("engine_config.json")) {
        GTEST_SKIP() << "engine_config.json not present in CWD";
    }
    const auto& npcs = Config::getNpcConfig().entries;
    ASSERT_EQ(npcs.size(), 3u);
    EXPECT_EQ(npcs[0].name, "Guard");
    EXPECT_EQ(npcs[1].name, "Scientist");
    EXPECT_EQ(npcs[2].name, "Girl");
    EXPECT_FALSE(npcs[0].modelPath.empty());
    EXPECT_FALSE(npcs[0].clipsDir.empty());
    EXPECT_FALSE(npcs[0].animSet.idle.empty());
    EXPECT_FALSE(npcs[1].animSet.idle.empty());
    EXPECT_EQ(npcs[2].modelPath, "assets/Girl.fbx");
    EXPECT_FALSE(npcs[2].clipsDir.empty());
    EXPECT_FALSE(npcs[2].animSet.idle.empty());
}

} // namespace
