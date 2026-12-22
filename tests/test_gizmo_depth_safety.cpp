// ============================================================================
// Gizmo depth-state safety tests.
//
// Guards the depth-test save/restore guard in GizmoRenderer::Draw()
// (editor/gizmo_renderer.cpp): Draw() turns GL_DEPTH_TEST OFF while rendering
// gizmo handles (so they stay pickable behind scene geometry) and MUST restore
// the caller's prior state on exit. The old code force-called
// glEnable(GL_DEPTH_TEST) at exit, leaking a stale enable into the downstream
// forward / ImGui passes that followed.
//
// These tests exercise that round-trip directly: Draw() is invoked with depth
// testing pre-enabled and pre-disabled, and the post-condition asserts the
// caller's state survived untouched. (The existing GizmoTools tests are pure
// math and never call Draw(), so the guard was previously untested.)
//
// Uses a hidden 64x64 GL context + glad, mirroring tests/test_ecs_render_gl.cpp.
// SKIPs cleanly when no OpenGL context is available (headless CI).
// ============================================================================
#include <gtest/gtest.h>
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "editor/gizmo_renderer.h"
#include "editor/shader_manager.h"
#include "editor/editor_state.h"  // extern Editor::Editor g_editor; setShowGizmo

namespace {
GLFWwindow* g_gizmoWin = nullptr;

bool EnsureGizmoGL() {
    static const bool ok = []() {
        if (!glfwInit()) return false;
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        g_gizmoWin = glfwCreateWindow(64, 64, "gizmo-depth-test", nullptr, nullptr);
        if (!g_gizmoWin) { glfwTerminate(); return false; }
        glfwMakeContextCurrent(g_gizmoWin);
        if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) {
            glfwDestroyWindow(g_gizmoWin);
            g_gizmoWin = nullptr;
            glfwTerminate();
            return false;
        }
        return true;
    }();
    return ok;
}
} // namespace

class GizmoDepthTest : public ::testing::Test {
protected:
    void SetUp() override {
        if (!EnsureGizmoGL()) GTEST_SKIP() << "No OpenGL context available";
        // Draw() early-outs when g_editor.showGizmo() is false, which would make
        // the depth assertions vacuous — force it on so the guard is exercised.
        g_editor.setShowGizmo(true);
        ShaderManager::InitShaders();
        if (ShaderManager::GetGizmoShaderProgram() == 0)
            GTEST_SKIP() << "Gizmo shader failed to compile in this GL context";
    }
    void TearDown() override {
        ShaderManager::CleanupShaders();
    }
};

// Caller had depth testing ON: Draw() must leave it ON (no leak of disable).
TEST_F(GizmoDepthTest, DrawRestoresPreviouslyEnabledDepthTest) {
    glEnable(GL_DEPTH_TEST);
    ASSERT_TRUE(glIsEnabled(GL_DEPTH_TEST));

    GizmoRenderer::Draw(glm::vec3(0.0f), 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                        glm::mat4(1.0f), glm::mat4(1.0f),
                        ShaderManager::GetGizmoShaderProgram(), GizmoRenderer::GizmoType::Rotate);

    EXPECT_TRUE(glIsEnabled(GL_DEPTH_TEST))
        << "Draw() leaked a depth-test disable into the caller's state";
}

// Caller had depth testing OFF: Draw() must NOT re-enable it. This is the parity
// regression — the prior code unconditionally glEnable(GL_DEPTH_TEST) at exit.
TEST_F(GizmoDepthTest, DrawDoesNotEnableDepthTestWhenCallerDisabled) {
    glDisable(GL_DEPTH_TEST);
    ASSERT_FALSE(glIsEnabled(GL_DEPTH_TEST));

    GizmoRenderer::Draw(glm::vec3(0.0f), 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                        glm::mat4(1.0f), glm::mat4(1.0f),
                        ShaderManager::GetGizmoShaderProgram(), GizmoRenderer::GizmoType::Rotate);

    EXPECT_FALSE(glIsEnabled(GL_DEPTH_TEST))
        << "Draw() re-enabled depth testing the caller had explicitly disabled";
}

// Sanity: a no-op Draw (GizmoType::None) must not perturb depth state at all.
TEST_F(GizmoDepthTest, NoneTypeDoesNotAlterDepthState) {
    glDisable(GL_DEPTH_TEST);
    GizmoRenderer::Draw(glm::vec3(0.0f), 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                        glm::mat4(1.0f), glm::mat4(1.0f),
                        ShaderManager::GetGizmoShaderProgram(), GizmoRenderer::GizmoType::None);
    EXPECT_FALSE(glIsEnabled(GL_DEPTH_TEST));

    glEnable(GL_DEPTH_TEST);
    GizmoRenderer::Draw(glm::vec3(0.0f), 1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                        glm::mat4(1.0f), glm::mat4(1.0f),
                        ShaderManager::GetGizmoShaderProgram(), GizmoRenderer::GizmoType::None);
    EXPECT_TRUE(glIsEnabled(GL_DEPTH_TEST));
}

// Locks the inline #version 430 outline GLSL (DrawOutline) green: there is no
// glslangValidator in this environment, so compile-time never inspects those
// strings — only a runtime GL compile (via DrawOutline's lazy
// compileGizmoOutlineProgram) can fail them. Also asserts DrawOutline is
// state-safe (restores blend/depth-test exactly — "blend func owned by caller"
// per gizmo_renderer.cpp:340) and never leaks a drag state.
TEST_F(GizmoDepthTest, OutlineShaderCompilesAndDrawsStateSafe) {
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 3, 5), glm::vec3(0, 0, 0),
                                       glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(45.0f), 1.0f, 0.1f, 100.0f);
    const glm::quat rot  = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

    EXPECT_EQ(glGetError(), GL_NO_ERROR);

    // Forces compileGizmoOutlineProgram() -> locks the VS + FS GLSL green.
    ASSERT_TRUE(GizmoRenderer::GizmoOutlineCompiled())
        << "gizmo outline GLSL (#version 430) failed to compile+link in this GL context";

    // Caller state; DrawOutline must restore these exactly (blend func left to
    // the caller per its contract).
    glEnable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    ASSERT_TRUE(glIsEnabled(GL_BLEND));
    ASSERT_TRUE(glIsEnabled(GL_DEPTH_TEST));

    for (GizmoRenderer::GizmoType t : {GizmoRenderer::GizmoType::Translate,
                                      GizmoRenderer::GizmoType::Rotate,
                                      GizmoRenderer::GizmoType::Scale}) {
        GizmoRenderer::DrawOutline(glm::vec3(0.0f), 1.0f, rot, view, proj, t);
        EXPECT_EQ(glGetError(), GL_NO_ERROR)
            << "GL error during DrawOutline " << static_cast<int>(t);
    }

    // State restored by DrawOutline's tail (:342-345).
    EXPECT_EQ(glIsEnabled(GL_DEPTH_TEST), GL_TRUE);
    EXPECT_EQ(glIsEnabled(GL_BLEND), GL_TRUE);
    // DrawOutline must not touch interaction state.
    EXPECT_FALSE(GizmoRenderer::IsDragging());
}
