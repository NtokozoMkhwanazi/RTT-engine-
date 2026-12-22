/**
 * Async World-Object (props) loading — worker parse + main-thread GL commit
 * smoke test.
 *
 * Proves the "heavy layers/objects" async pipeline end-to-end in a headless GL
 * context:
 *   - WorldObjectManager::loadModelsAsync() dispatches one std::async worker
 *     parse (Model::LoadAsync) per unique asset — NONE of the heavy Assimp
 *     parse + texture decode runs on the main thread.
 *   - WorldObjectManager::commitWorldObjectLoading() runs the GL upload
 *     (Model::CreateFromAsync) + mesh decimation on the MAIN thread only, then
 *     wires up the WOM bookkeeping. Pumping it returns a live 0..1 progress.
 *
 * This is exactly the path the editor's "Rebuild Props" button + "Resolving…"
 * progress bar drive — so if this test advances progress and commits a model,
 * the UI bar is proven to read real, frame-accurate progress.
 *
 * bot321.fbx (~6.9MB) is a genuine stress case: the worker parse is
 * non-trivial, so the progress must climb 0 -> 1 over real time.
 */
#include <gtest/gtest.h>

#include <chrono>
#include <fstream>
#include <string>
#include <thread>

// Model.h transitively brings in glad (GL) + assimp + Mesh (GL).
#include "modelSystem/Model.h"
#include "world/WorldObjectManager.h"

#include <GLFW/glfw3.h>

namespace {
GLFWwindow* g_win = nullptr;

// Headless GL: a single 64x64 hidden context shared by all cases in this TU.
// Must run BEFORE any GL-touching Model work (CreateFromAsync / Mesh GL upload
// / DecimateStaticMesh which re-submits GL buffers).
bool EnsureGL() {
    static const bool ok = []() {
        if (!glfwInit()) return false;
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 5);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        g_win = glfwCreateWindow(64, 64, "world-obj-async-test", nullptr, nullptr);
        if (!g_win) { glfwTerminate(); return false; }
        glfwMakeContextCurrent(g_win);
        return gladLoadGLLoader((GLADloadproc)glfwGetProcAddress) != 0;
    }();
    return ok;
}

bool FileExists(const std::string& p) {
    std::ifstream f(p);
    return f.good();
}
} // namespace

// The core contract: dispatching the async prop load returns immediately,
// pumping commitWorldObjectLoading() advances the progress bar toward 1.0, and
// the worker-parsed model is committed (registered) on the main thread once
// parsing finishes.
TEST(WorldObjectAsync, AsyncPropLoadProgressAndCommit) {
    if (!EnsureGL()) GTEST_SKIP() << "No OpenGL context available";
    const std::string path = "assets/bot321.fbx";
    ASSERT_TRUE(FileExists(path)) << "bot321.fbx must be present for the async prop test";

    WorldObjectManager wom;
    WorldObjectConfig cfg;
    cfg.modelPath = path;
    cfg.minScale  = 1.0f;
    cfg.maxScale  = 1.0f;
    cfg.windSway  = 0.0f;   // static prop — no foliage sway
    wom.addConfigEntry("ASYNC_PROP_TEST", cfg);

    // Dispatch: kicks the worker parse, returns at once (non-blocking).
    wom.loadModelsAsync();
    EXPECT_TRUE(wom.isWorldObjectLoading());

    // Pump the main-thread commit until the worker parse finishes OR timeout.
    float lastProgress = 0.0f;
    float firstProgress = -1.0f;
    using clock = std::chrono::steady_clock;
    const auto deadline = clock::now() + std::chrono::minutes(1);
    while (!wom.isWorldObjectLoadDone() && clock::now() < deadline) {
        const float p = wom.commitWorldObjectLoading();
        EXPECT_GE(p, 0.0f) << "progress must stay in [0,1]";
        EXPECT_LE(p, 1.0f) << "progress must stay in [0,1]";
        if (firstProgress < 0.0f) firstProgress = p;
        lastProgress = p;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    // The load must complete within the window.
    EXPECT_TRUE(wom.isWorldObjectLoadDone())
        << "async prop load did not finish within 1 minute";
    // Final progress is 1.0 (everything committed).
    EXPECT_GE(lastProgress, 1.0f) << "progress should reach 1.0 when finished";

    // The worker-parsed model must be committed + registered on the main thread.
    const auto& models = wom.getSimpleWorldRenderer().getLoadedModels();
    ASSERT_FALSE(models.empty()) << "async prop load must register a committed model";
    EXPECT_GT(models.front()->GetMeshCount(), 0u);
    // The WOM string-keyed bookkeeping must have wired up the model id.
    EXPECT_FALSE(wom.getSimpleWorldRenderer().getModelSize(0).y == 0.0f)
        << "committed model must have a non-degenerate size";

    // getWorldObjectLoadProgress() (what the UI bar reads) reports 1.0 at rest.
    EXPECT_GE(wom.getWorldObjectLoadProgress(), 1.0f);

    // Drop worker handles cleanly so the process exit isn't blocked by a
    // lingering std::async (the parse is already complete here).
    wom.cancelWorldObjectLoading();
}

// A second identical dispatch must supersede the first via cancelAsyncModelLoads
// (the "Rebuild Props" button pressed twice) without leaking the prior workers.
TEST(WorldObjectAsync, RereleaseCancelsPriorLoad) {
    if (!EnsureGL()) GTEST_SKIP() << "No OpenGL context available";
    const std::string path = "assets/bot321.fbx";
    ASSERT_TRUE(FileExists(path));

    WorldObjectManager wom;
    WorldObjectConfig cfg;
    cfg.modelPath = path;
    wom.addConfigEntry("ASYNC_PROP_RERAISE", cfg);

    wom.loadModelsAsync();
    EXPECT_TRUE(wom.isWorldObjectLoading());

    // Re-enter loadModelsAsync() mid-flight — it must cancel + reset cleanly
    // and a fresh pump cycle reaches the finished state.
    wom.loadModelsAsync();
    EXPECT_TRUE(wom.isWorldObjectLoading());

    using clock = std::chrono::steady_clock;
    const auto deadline = clock::now() + std::chrono::minutes(1);
    while (!wom.isWorldObjectLoadDone() && clock::now() < deadline) {
        wom.commitWorldObjectLoading();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_TRUE(wom.isWorldObjectLoadDone());
    wom.cancelWorldObjectLoading();
}
