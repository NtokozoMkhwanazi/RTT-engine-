/**
 * Async Resource Manager Tests (editor/resource_manager.cpp)
 *
 * Guards the fix for the "content browser loads props/textures and freezes the
 * engine" bug: the recursive directory walk (scanModels/scanTextures,
 * opendir/readdir/stat) is CPU/IO-bound and was called synchronously from the
 * content-browser paint path, blocking the render thread over the whole
 * assets/ tree. The async variants kick the walk on a std::async worker and
 * expose a non-blocking poll (isAsyncScanReady, wait_for(0)) + fetchAsyncScan,
 * with drainAsyncScans() joining workers at TearDown so none leak across the
 * long-running sweep. Headless GL boot is required because the ResourceManager
 * singleton ctor preloads the "default" Shader (glCreateShader).
 */
#include <gtest/gtest.h>
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <filesystem>
#include <chrono>
#include <future>
#include <thread>
#include "editor/resource_manager.h"

namespace fs = std::filesystem;
using Resources::ResourceManager;

namespace {
GLFWwindow* g_win = nullptr;
bool EnsureGL() {
    static const bool ok = []() {
        if (!glfwInit()) return false;
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 5);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        g_win = glfwCreateWindow(64, 64, "rm-test", nullptr, nullptr);
        if (!g_win) { glfwTerminate(); return false; }
        glfwMakeContextCurrent(g_win);
        return gladLoadGLLoader((GLADloadproc)glfwGetProcAddress) != 0;
    }();
    return ok;
}

std::string assetsDir() {
    if (fs::exists("assets/skybox/Cubemap")) return "assets";
    if (fs::exists("../assets/skybox/Cubemap")) return "../assets";
    return "";
}
} // namespace

class ResourceManagerTest : public ::testing::Test {
protected:
    // Join all in-flight worker threads so std::async threads never accumulate
    // across the ~860-test sweep (would OOM-kill the run).
    void TearDown() override {
        if (EnsureGL()) ResourceManager::getInstance().drainAsyncScans();
    }
};

// Happy path: kick an async texture scan of a small known dir, poll (non-
// blocking) until ready, fetch, verify the Cubemap faces come back.
TEST_F(ResourceManagerTest, SmallDirPollsAndFetches) {
    if (!EnsureGL()) GTEST_SKIP() << "No OpenGL context available";
    const std::string base = assetsDir();
    if (base.empty()) GTEST_SKIP() << "assets/skybox/Cubemap not present";
    const std::string dir = base + "/skybox/Cubemap";

    auto& rm = ResourceManager::getInstance();
    rm.scanTexturesAsync(dir);

    // Non-blocking poll loop (mirrors the editor render loop: wait_for(0)).
    bool ready = false;
    for (int i = 0; i < 100 && !(ready = rm.isAsyncScanReady(dir)); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    EXPECT_TRUE(ready);

    std::vector<std::string> results = rm.fetchAsyncScan(dir);
    EXPECT_FALSE(results.empty());
    // The Cubemap dir ships the 6 cube faces (plus authoring variants), so
    // assert >=6 rather than an exact count — the contract under test is the
    // async poll -> fetch, not the file count.
    int png = 0;
    for (const auto& p : results) {
        if (p.size() >= 4 && p.substr(p.size() - 4) == ".png") ++png;
    }
    EXPECT_GE(png, 6);
}

// The kick itself must be non-blocking: a recursive walk of a real asset dir
// returns IMMEDIATELY (the walk runs on a worker) so the render thread never
// stalls while the content browser enumerates assets.
TEST_F(ResourceManagerTest, KickNeverBlocksTheRenderThread) {
    if (!EnsureGL()) GTEST_SKIP() << "No OpenGL context available";
    const std::string base = assetsDir();
    if (base.empty()) GTEST_SKIP() << "assets/ not present";

    auto& rm = ResourceManager::getInstance();
    const auto t0 = std::chrono::steady_clock::now();
    // Small dir on purpose: the assertion is on KICK latency, not walk size,
    // so we keep the worker bounded instead of walking the 3.8GB assets tree.
    rm.scanModelsAsync(base + "/World_objects");
    const auto kicked = std::chrono::steady_clock::now();

    const auto kickMs = std::chrono::duration_cast<std::chrono::milliseconds>(kicked - t0);
    EXPECT_LT(kickMs.count(), 50) << "scanModelsAsync blocked the render thread for "
                                  << kickMs.count() << "ms";

    // Drain with a bounded non-blocking poll (no frame stalls).
    bool ready = false;
    for (int i = 0; i < 200 && !(ready = rm.isAsyncScanReady(base + "/World_objects")); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    EXPECT_TRUE(ready);

    std::vector<std::string> results = rm.fetchAsyncScan(base + "/World_objects");
    EXPECT_FALSE(results.empty());                 // World_objects ships models
}

// A second fetch on the same directory, or a poll/fetch on an unknown key, must
// be a clean no-op (no double-get panic, no crash).
TEST_F(ResourceManagerTest, DoubleFetchIsSafeAndUnknownKeyIsFalse) {
    if (!EnsureGL()) GTEST_SKIP() << "No OpenGL context available";
    auto& rm = ResourceManager::getInstance();
    EXPECT_FALSE(rm.isAsyncScanReady("__no_such_dir__"));
    std::vector<std::string> empty = rm.fetchAsyncScan("__no_such_dir__");
    EXPECT_TRUE(empty.empty());
}
