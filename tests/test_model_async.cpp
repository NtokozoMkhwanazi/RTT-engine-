/**
 * Async Model Loading — full async (CPU parse on worker, GL upload on host)
 *
 * Proves the Model::LoadAsync -> Model::CreateFromAsync pipeline that unblocks
 * "full async" for every Model/Terrain/Prop load: Assimp + stbi decoding runs on
 * a std::async worker (GL-free), then the *calling* thread (which owns the GL
 * context) does ONLY the GL buffer/texture upload via Model::setupFromAsyncData —
 * no FBX re-parse on the render thread.
 *
 * bot321.fbx (~6.9MB) makes the worker cost non-trivial, so this is a real
 * stress case: the worker must finish independently while the main thread polls.
 */
#include <gtest/gtest.h>

#include <chrono>
#include <fstream>
#include <string>
#include <thread>

// glad (via Model.h -> Mesh.h) must be seen before glfw3.h's GL/gl.h, so include
// Model.h first. Model.h transitively brings in glad + assimp + Mesh (GL).
#include "modelSystem/Model.h"

#include <GLFW/glfw3.h> // GLFWwindow / glfw*, pulls in GL/gl.h after glad is locked in

namespace {
GLFWwindow* g_win = nullptr;

// Headless GL: a single 64x64 hidden context shared by all cases in this TU.
// Must run BEFORE any GL-touching Model work (CreateFromAsync / Mesh GL upload).
bool EnsureGL() {
    static const bool ok = []() {
        if (!glfwInit()) return false;
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 5);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE); // headless — no visible window
        g_win = glfwCreateWindow(64, 64, "model-async-test", nullptr, nullptr);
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

// Bounded poll — never hangs the suite. Returns true iff the worker finished.
bool WaitComplete(Model::AsyncLoadHandle& h, int ms = 30000) {
    using clock = std::chrono::steady_clock;
    const auto end = clock::now() + std::chrono::milliseconds(ms);
    while (!h.isComplete()) {
        if (clock::now() >= end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return true;
}
} // namespace

// bot321.fbx (~6.9MB): worker does the heavy Assimp parse off-thread, then
// CreateFromAsync uploads GL buffers on this (main) thread only.
TEST(ModelAsync, Bot321WorkerParseThenMainGLUpload) {
    if (!EnsureGL()) GTEST_SKIP() << "No OpenGL context available";
    const std::string path = "assets/bot321.fbx";
    ASSERT_TRUE(FileExists(path)) << "bot321.fbx must be present for the async stress test";

    // Kick the worker (CPU parse only — no GL). Main thread is NOT blocked here.
    Model::AsyncLoadHandle handle = Model::LoadAsync(path);
    ASSERT_TRUE(handle.isValid()) << "LoadAsync should hand back a valid future";

    // The worker is now parsing FBX off the main thread. Poll until done.
    ASSERT_TRUE(WaitComplete(handle)) << "async FBX parse did not complete in 30s";

    // GL upload happens HERE, on the main thread (the only GL owner) — no parse.
    std::string err;
    Model* model = Model::CreateFromAsync(handle, &err);
    ASSERT_NE(model, nullptr) << "CreateFromAsync failed: " << err;

    EXPECT_GT(model->GetMeshCount(), 0u) << "async upload should yield meshes";
    EXPECT_GT(model->GetTotalTriangleCount(), 0) << "async upload should yield triangles";
    delete model;
}

// A missing path must not hang the worker or crash CreateFromAsync; it must
// report a clean error with a null model.
TEST(ModelAsync, InvalidPathFailsCleanly) {
    if (!EnsureGL()) GTEST_SKIP() << "No OpenGL context available";

    Model::AsyncLoadHandle handle = Model::LoadAsync("__nonexistent__/nope.fbx");
    ASSERT_TRUE(handle.isValid());
    ASSERT_TRUE(WaitComplete(handle, 10000)) << "async parse of a bad path timed out";

    std::string err;
    Model* model = Model::CreateFromAsync(handle, &err);
    EXPECT_EQ(model, nullptr);
    EXPECT_FALSE(err.empty()) << "missing model should produce a non-empty error";
}

// A handle whose future was never launched (e.g. a load that was never
// kicked) must be rejected without dereferencing an empty future.
TEST(ModelAsync, CreateFromAsyncRejectsUnlaunchedHandle) {
    if (!EnsureGL()) GTEST_SKIP() << "No OpenGL context available";

    Model::AsyncLoadHandle handle; // default-constructed: no future launched
    std::string err;
    Model* model = Model::CreateFromAsync(handle, &err);
    EXPECT_EQ(model, nullptr);
    EXPECT_FALSE(err.empty());
}
