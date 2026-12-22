// ============================================================================
//  Shader link-status regression guard
// ----------------------------------------------------------------------------
//  Pin-down test for the "invisible terrain despite being loaded" class of bug.
//
//  Background: glCreateProgram() always returns a NON-ZERO handle, even when
//  glLinkProgram() FAILS. The old code judged link success with `ID != 0`,
//  which is therefore always true — a program that failed to compile/link was
//  treated as valid, glUseProgram() silently emitted GL_INVALID_OPERATION, and
//  the draw produced zero pixels with no error reported. The most visible
//  victim was the height-map splat path (Terrain::renderSplat), which rendered
//  the whole chunk batch through GL_PATCHES against a non-linked program.
//
//  Fix: Shader now records GL_LINK_STATUS in `m_linked` and exposes isLinked();
//  Shader::use() refuses to bind a non-linked program. These tests verify
//  that contract directly (deterministic, no assets) and confirm the real
//  terrain_splat.* files load + link when a GL context is available.
//
//  They SKIP cleanly when there is no OpenGL context (headless CI), matching
//  the convention in test_terrain_pipeline.cpp.
// ============================================================================
#include <gtest/gtest.h>
#include <glad/glad.h>
#include <GLFW/glfw3.h>

#include "shaderSystem/Shader.h"
#include "shaderSystem/terrain_splat.h"

namespace {
// Lazily create a single hidden GL 4.5 core context for the whole process,
// mirroring TerrainPipelineGLTest::ensureGL(). Returns cached result so every
// TEST_F re-use the same context (program handles are context-local).
bool ensureGLContext(GLFWwindow*& outWindow) {
    static bool tried  = false;
    static bool ok     = false;
    if (tried) {
        outWindow = nullptr;
        return ok;
    }
    tried = true;
    if (!glfwInit()) return false;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 5);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    outWindow = glfwCreateWindow(64, 64, "shader-link-status", nullptr, nullptr);
    if (!outWindow) { glfwTerminate(); return false; }
    glfwMakeContextCurrent(outWindow);
    if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) {
        glfwDestroyWindow(outWindow); outWindow = nullptr; glfwTerminate(); return false;
    }
    return ok = true;
}

// Drain any pending GL errors so a test starts from a clean error state.
void clearGLErrors() { while (glGetError() != GL_NO_ERROR) {} }
} // namespace

class ShaderLinkStatusTest : public ::testing::Test {
protected:
    static GLFWwindow* s_window;
    void SetUp() override {
        if (!ensureGLContext(s_window))
            GTEST_SKIP() << "No OpenGL context available (headless CI)";
        clearGLErrors();
    }
    void TearDown() override { clearGLErrors(); }
};
GLFWwindow* ShaderLinkStatusTest::s_window = nullptr;

// --- The core contract: a failed link must NOT report "linked" --------------

TEST_F(ShaderLinkStatusTest, BadVertexShaderReportsNotLinked) {
    // Deliberately broken VS source -> compile + link MUST fail.
    const char* badVs = "#version 330 core\nvoid main(){ @@ intentionally broken @@ }";
    const char* okFs  = "#version 330 core\nout vec4 c; void main(){ c = vec4(1.0); }";

    Shader s(badVs, okFs, true);
    EXPECT_FALSE(s.isLinked())
        << "isLinked() must be false when the program fails to link";
}

TEST_F(ShaderLinkStatusTest, GoodShaderReportsLinked) {
    const char* vs = "#version 330 core\n"
                     "layout(location=0) in vec3 aPos; void main(){ gl_Position = vec4(aPos,1.0); }";
    const char* fs = "#version 330 core\nout vec4 c; void main(){ c = vec4(1.0); }";

    Shader s(vs, fs, true);
    EXPECT_TRUE(s.isLinked());
}

// --- use() must not bind a broken program (the silent no-op) -----------------

TEST_F(ShaderLinkStatusTest, UseIsNoOpOnUnlinkedProgram) {
    const char* badVs = "#version 330 core\nvoid main(){ broken source }";
    const char* okFs  = "#version 330 core\nout vec4 c; void main(){ c = vec4(1.0); }";

    Shader s(badVs, okFs, true);
    ASSERT_FALSE(s.isLinked());       // precondition: program is broken
    clearGLErrors();
    s.use();                           // must NOT emit GL_INVALID_OPERATION
    EXPECT_EQ(glGetError(), GL_NO_ERROR)
        << "Shader::use() must not bind a non-linked program";
}

// --- No assets required, but the real contract the renderer relies on ---------

TEST_F(ShaderLinkStatusTest, LinkFailureLeavesIDNonZeroButIsLinkedFalse) {
    // Documents/defends against the original mis-diagnosis: the handle is
    // non-zero (glCreateProgram always returns one) yet the program is NOT
    // linked. Callers must check isLinked(), never ID.
    const char* badVs = "#version 330 core\nvoid main(){ syntax error }";
    const char* okFs  = "#version 330 core\nout vec4 c; void main(){ c = vec4(0.0); }";

    Shader s(badVs, okFs, true);
    EXPECT_NE(s.ID, 0u)       << "glCreateProgram returns a non-zero handle even on link failure";
    EXPECT_FALSE(s.isLinked())<< "…but isLinked() must be false: this is the signal renderers use";
}

// --- Integration: the actual terrain splat shaders must load + link ----------

TEST_F(ShaderLinkStatusTest, TerrainSplatLoadsAndLinks) {
    // terrainSplatLoad() resolves shader paths via Config::getShaderPath
    // (default "./shaderSystem"), so it must find terrain_splat.{vert,tesc,tese,frag}.
    Shader* s = terrainSplatLoad();
    ASSERT_NE(s, nullptr) << "terrain_splat.* must load & link on a 4.5+ driver";
    EXPECT_TRUE(s->isLinked()) << "splat program must be linked (DEFECT-1 regression guard)";
    // The renderer's primitive choice (renderSplat: GL_PATCHES vs GL_TRIANGLES)
    // is driven entirely by this flag — it must reflect real link state, not
    // be forced true regardless. This is what kept GL_PATCHES from drawing
    // against a broken program.
    EXPECT_EQ(terrainSplatTessEnabled(), s->isLinked());
}
