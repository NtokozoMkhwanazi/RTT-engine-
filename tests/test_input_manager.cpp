// ============================================================================
// InputManager delta-time regression test.
//
// Guards the parity fix in editor/input_manager.cpp: the per-frame `dt` handed to
// held-key bindings must come from glfwGetTime (real monotonic time), NOT the
// legacy hardcoded 0.016f, and implausible deltas (>0.25s, e.g. pause/hang) must
// clamp to a 60Hz fallback so a held action never injects a huge spike.
//
// The test is deterministic: time is advanced with glfwSetTime() (which sets the
// GLFW monotonic epoch) rather than sleeping on wall-clock time, so it is
// stable under ASan and on slow CI. It mirrors the hidden-window GL-test pattern
// in tests/test_ecs_render_gl.cpp.
//
// InputManager is a singleton; no other test in suite touches it, so the
// create/shutdown lifecycle here is isolated to this test.
// ============================================================================
#include <gtest/gtest.h>
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>

#include "editor/input_manager.h"

namespace {
GLFWwindow* g_inputTestWindow = nullptr;

// Hidden 64x64 GLFW window (GL context allocated but never made current or used
// for GL calls — we only need the window handle for user-pointer/callback wiring
// and glfwGetTime). SKIPs cleanly when no windowing backend is present.
bool EnsureGlfwWindow() {
    if (!glfwInit()) return false;
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    g_inputTestWindow = glfwCreateWindow(64, 64, "input-manager-test", nullptr, nullptr);
    if (!g_inputTestWindow) {
        glfwTerminate();
        return false;
    }
    return true;
}
} // namespace

TEST(InputManager, HeldBindingReceivesRealDeltaTime) {
    if (!EnsureGlfwWindow()) GTEST_SKIP() << "No GLFW/window available";

    // keyCallback() forwards to ImGui_ImplGlfw_KeyCallback(), which dereferences
    // ImGui::GetIO() unconditionally — a context MUST exist first.
    ImGui::CreateContext();
    ImGui::StyleColorsDark();
    // Backend init is GL-call-free (sets BackendFlags + user pointer); safe with
    // no context made current. Makes the ImGui forward in keyCallback official.
    ImGui_ImplGlfw_InitForOpenGL(g_inputTestWindow, /*install_callbacks=*/false);

    auto& im = Input::InputManager::getInstance();
    // Don't let ImGui swallow the synthetic key event in the callback.
    im.setImGuiCapture(false, false);
    im.initialize(g_inputTestWindow); // installs keyCallback + window user pointer

    glfwSetTime(0.0);
    float captured = -999.0f;
    constexpr int KEY = GLFW_KEY_W;
    im.bindKeyHold(KEY, [&](float dt) { captured = dt; });

    // The GLFW-installed key callback is the only seam that reaches the private
    // keyCallback (it sets m_inputState.currentKeys). GLFW <=3.3 has no
    // glfwGetKeyCallback getter, so extract it via glfwSetKeyCallback (which
    // returns the previously-installed callback and accepts nullptr), then
    // invoke it directly to simulate a key-down without synthetic-event APIs.
    const GLFWkeyfun keyCb = glfwSetKeyCallback(g_inputTestWindow, nullptr);
    ASSERT_NE(keyCb, nullptr);

    // Frame 0: prime the static lastTime (glfwGetTime()==0.0 here). No key is
    // pressed yet, so onHeld must NOT fire.
    im.update();

    // Press W, then advance the monotonic clock 30ms. onHeld must receive ~0.030
    // (proving real-time dt), not the hardcoded 0.016f.
    glfwSetTime(0.0);
    keyCb(g_inputTestWindow, KEY, /*scancode=*/0, GLFW_PRESS, /*mods=*/0);
    glfwSetTime(0.030);
    im.update();
    EXPECT_NEAR(captured, 0.030f, 2e-4f);
    EXPECT_NE(captured, 0.016f) << "held binding still using hardcoded 0.016f dt";

    // Implausible delta (>0.25s wall-clock, e.g. pause/hang) must clamp to the
    // 60Hz fallback rather than inject a ~0.47s spike into the held action.
    // lastTime was ~0.030 at the previous update(); now we read 0.500 -> raw
    // dt 0.47 exceeds the 0.25s guard.
    glfwSetTime(0.500);
    im.update();
    EXPECT_FLOAT_EQ(captured, 0.016667f);

    // Reverse-order cleanup (leave the global singleton + glfw state for exit).
    keyCb(g_inputTestWindow, KEY, /*scancode=*/0, GLFW_RELEASE, /*mods=*/0);
    im.unbindKey(KEY);
    im.shutdown(); // clears callbacks on the still-valid window; marks shutdown
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(g_inputTestWindow);
    g_inputTestWindow = nullptr;
}
