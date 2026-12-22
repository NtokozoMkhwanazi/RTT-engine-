// Validates the forArena.txt rewrite end-to-end under the GL driver:
//   * ArenaScene::initialize() compiles the new instanced + grid shaders and
//     sets up the cube VAO + per-instance (model/normal/color) VBO.
//   * render() issues a single glDrawElementsInstanced for the whole arena
//     (walls + floor + step/ramp props) with zero GL errors.
//
// glslc cannot validate this (it enforces SPIR-V rules like mandatory
// layout(location) on uniforms); the real validator is the GL driver, so this
// test compiles the embedded shaders through the production Shader class.
#include <gtest/gtest.h>
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include "editor/arena.h"

namespace {
GLFWwindow* g_win = nullptr;
bool EnsureGL() {
    static const bool ok = []() {
        if (!glfwInit()) return false;
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 5);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE); // headless — no visible window
        g_win = glfwCreateWindow(64, 64, "arena-test", nullptr, nullptr);
        if (!g_win) { glfwTerminate(); return false; }
        glfwMakeContextCurrent(g_win);
        return gladLoadGLLoader((GLADloadproc)glfwGetProcAddress) != 0;
    }();
    return ok;
}
} // namespace

TEST(ArenaGL, InitializeCompilesInstancedShaderAndDraws) {
    if (!EnsureGL()) GTEST_SKIP() << "No OpenGL context available";

    Arena::ArenaScene arena;
    ASSERT_TRUE(arena.initialize())
        << "ArenaScene::initialize() failed (shader compile / VAO / instance VBO)";

    // One instanced draw call for the entire procedural arena.
    glm::mat4 view       = glm::lookAt(glm::vec3(0, 5, 15), glm::vec3(0, 0, 0),
                                       glm::vec3(0, 1, 0));
    glm::mat4 projection = glm::perspective(glm::radians(45.0f), 1.0f, 0.1f, 500.0f);
    arena.render(view, projection, glm::vec3(0, 5, 15));

    GLenum err = glGetError();
    EXPECT_EQ(err, GL_NO_ERROR) << "GL error after arena render: " << err;

    // rebuild() (invoked by the World Settings sliders) must re-bake the
    // instance list + re-upload the instance VBO without leaking or erroring.
    arena.rebuild();
    EXPECT_EQ(glGetError(), GL_NO_ERROR);
}
