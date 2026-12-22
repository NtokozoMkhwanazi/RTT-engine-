// Unit tests for the perspective-aware GizmoAxis picker (Todo 8).
//
// HitTest() is pure math (projects world geometry to screen, measures pixel
// distance) - no GL context needed. The key regression: at a FAR camera the
// drawn gizmo is scaled up by distScale, so the pick volume must scale too or
// the cursor lands "past" the (unscaled) pick line and the gizmo is unclicable.
#include <gtest/gtest.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "editor/gizmo_renderer.h"

namespace {
// Replicates gizmo_renderer.cpp's file-static WorldToScreen so we can place the
// cursor at an exact world position on the drawn gizmo (the pick volume must
// agree with the drawn geometry for the same view/proj matrices).
glm::vec2 projectToScreen(const glm::vec3& wp, const glm::mat4& view,
                          const glm::mat4& proj, int vpX, int vpY, int vpW, int vpH) {
    glm::vec4 clip = proj * view * glm::vec4(wp, 1.0f);
    glm::vec3 ndc = glm::vec3(clip) / clip.w;
    return glm::vec2(
        vpX + (ndc.x * 0.5f + 0.5f) * vpW,
        vpY + (1.0f - (ndc.y * 0.5f + 0.5f)) * vpH);
}
float distScaleFor(float camDist) {
    return glm::clamp(camDist * 0.05f, 0.5f, 4.0f);
}
} // namespace

TEST(GizmoHitTest, NullGizmoTypeReturnsNone) {
    GizmoRenderer::SetGizmoType(GizmoRenderer::GizmoType::None);
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 0, 10), glm::vec3(0, 0, 0),
                                     glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 800.0f / 600.0f,
                                            0.1f, 2000.0f);
    EXPECT_EQ(GizmoRenderer::HitTest(glm::vec3(0), 2.0f, glm::quat(1, 0, 0, 0),
                                     view, proj, 0, 0, 800, 600, 400, 300),
              GizmoRenderer::GizmoAxis::None);
}

TEST(GizmoHitTest, PerspectiveScalesPickVolumeAtDistance) {
    // Far camera (camZ=100 -> distScale = clamp(5, .5, 4) = 4). The DRAWN X axis
    // has half-length gizmoSize*0.8*4 = 25.6 (size=8). Cursor on the drawn tip
    // must pick X; without the distance-scaled pick volume the unscaled pick
    // line (half-length gizmoSize*0.8 = 6.4) is too short and the tip lands
    // ~50px past it -> None.
    GizmoRenderer::SetGizmoType(GizmoRenderer::GizmoType::Translate);
    const float size = 8.0f;
    const glm::vec3 gizmoPos(0, 0, 0);
    const glm::quat rot(1, 0, 0, 0);
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 0, 100), gizmoPos,
                                     glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 800.0f / 600.0f,
                                            0.1f, 2000.0f);
    const float drawnLen = size * 0.8f * distScaleFor(100.0f);  // 25.6
    const glm::vec3 tip = gizmoPos + glm::vec3(drawnLen, 0, 0);
    const glm::vec2 mouse = projectToScreen(tip, view, proj, 0, 0, 800, 600);
    EXPECT_EQ(GizmoRenderer::HitTest(gizmoPos, size, rot, view, proj,
                                     0, 0, 800, 600, mouse.x, mouse.y),
              GizmoRenderer::GizmoAxis::X);
}

TEST(GizmoHitTest, PicksCorrectAxisNearCamera) {
    GizmoRenderer::SetGizmoType(GizmoRenderer::GizmoType::Translate);
    const float size = 2.0f;
    const glm::vec3 gizmoPos(0, 0, 0);
    const glm::quat rot(1, 0, 0, 0);
    // Near camera: camZ=10 -> distScale = clamp(0.5, .5, 4) = 0.5.
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 0, 10), gizmoPos,
                                     glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 800.0f / 600.0f,
                                            0.1f, 2000.0f);
    const float drawnLen = size * 0.8f * distScaleFor(10.0f);  // 1.0
    const glm::vec3 tipY = gizmoPos + glm::vec3(0, drawnLen, 0);
    const glm::vec2 mouse = projectToScreen(tipY, view, proj, 0, 0, 800, 600);
    EXPECT_EQ(GizmoRenderer::HitTest(gizmoPos, size, rot, view, proj,
                                     0, 0, 800, 600, mouse.x, mouse.y),
              GizmoRenderer::GizmoAxis::Y);
}

TEST(GizmoHitTest, OffGizmoReturnsNone) {
    GizmoRenderer::SetGizmoType(GizmoRenderer::GizmoType::Translate);
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 0, 50), glm::vec3(0, 0, 0),
                                     glm::vec3(0, 1, 0));
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 800.0f / 600.0f,
                                            0.1f, 2000.0f);
    // Cursor in the top-left corner, far from the gizmo centred on screen.
    EXPECT_EQ(GizmoRenderer::HitTest(glm::vec3(0, 0, 0), 2.0f, glm::quat(1, 0, 0, 0),
                                     view, proj, 0, 0, 800, 600, 10, 10),
              GizmoRenderer::GizmoAxis::None);
}
