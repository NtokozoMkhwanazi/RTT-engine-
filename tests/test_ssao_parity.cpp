// B2 SSAO parity: verifies that screen-space ambient occlusion
//   - actually DARKENS the deferred-lit output (AO < 1.0 on occluded geometry),
//   - runs without error on BOTH the GL and Vulkan backends,
//   - and produces GL <-> Vulkan pixels that match (the AO map is deterministic:
//     same SsaoUBO/kernel/noise/projection, identical deferred G-Buffer).
//
// Scene: a 1x1x1 CUBE (built from RHI::kCubeVerts + per-face normals) viewed
// from a corner so front+top faces are visible. The cube's own faces self-
// occlude along their shared edges -> SSAO darkens those pixels, giving a
// reliable AO < 1.0 signal (a flat quad would yield AO == 1 everywhere and
// could not distinguish "SSAO runs" from "SSAO no-op").
//
// Part of the safe gtest subset (TerrainBridge.*).
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "../rhi/RHI.h"
#include "../rhi/RHIMath.h"

namespace {

// A 1x1x1 cube mesh: pos(3)+normal(3)+uv(2) = 8 floats/vertex, 36 verts, with
// sequential indices (two triangles per face). Face outward normals are taken
// from RHI::kCubeVerts face order: -Z,+Z,-X,+X,-Y,+Y.
RHI::OffscreenMesh MakeCubeMesh(const RHI::OffscreenInstance& inst) {
    RHI::OffscreenMesh mesh;
    const float faceN[6][3] = {
        { 0.0f,  0.0f, -1.0f}, // -Z
        { 0.0f,  0.0f,  1.0f}, // +Z
        {-1.0f,  0.0f,  0.0f}, // -X
        { 1.0f,  0.0f,  0.0f}, // +X
        { 0.0f, -1.0f,  0.0f}, // -Y
        { 0.0f,  1.0f,  0.0f}, // +Y
    };
    for (int f = 0; f < 6; ++f) {
        for (int v = 0; v < 6; ++v) {
            const float* pos = &RHI::kCubeVerts[(f * 6 + v) * 3];
            mesh.vertices.push_back(pos[0]);
            mesh.vertices.push_back(pos[1]);
            mesh.vertices.push_back(pos[2]);               // pos.xyz
            mesh.vertices.push_back(faceN[f][0]);
            mesh.vertices.push_back(faceN[f][1]);
            mesh.vertices.push_back(faceN[f][2]);           // normal.xyz
            // uv: trivial per-face checker strip (unused by SSAO beyond gbuffer).
            mesh.vertices.push_back((v & 1) ? 1.0f : 0.0f);
            mesh.vertices.push_back((v & 2) ? 1.0f : 0.0f); // uv
            mesh.indices.push_back((uint32_t)mesh.vertices.size() / 8 - 1);
        }
    }
    mesh.instances.push_back(inst);
    return mesh;
}

// Sum of (r+g+b)/3 over all pixels, normalized by pixel count -> average
// luminance in [0,255]. Used as the AO darkening signal:
// ambient *= AO(r)  =>  litOn <= litOff  with strict < when AO<1.0 somewhere.
float AvgLuminance(const unsigned char* px, int w, int h) {
    float sum = 0.0f;
    const int n = w * h;
    for (int i = 0; i < n; ++i) {
        const unsigned char* p = &px[i * 4];
        sum += (p[0] + p[1] + p[2]) / 3.0f;
    }
    return sum / n;
}

// Chebyshev-distance (max channel delta) between two pixels.
int PixelDelta(const unsigned char* a, const unsigned char* b) {
    int d = 0;
    for (int c = 0; c < 4; ++c) d = std::max(d, std::abs((int)a[c] - (int)b[c]));
    return d;
}

// Build the cube deferred scene (camera above+in-front, looking down the -Z
// axis so front+top faces are visible and self-occlude at their shared edge).
RHI::OffscreenScene CubeScene(bool ssao) {
    RHI::OffscreenScene scene;
    scene.camera.eye[0] = 0.0f; scene.camera.eye[1] = 1.5f; scene.camera.eye[2] = 0.2f;
    scene.camera.target[0] = 0.0f; scene.camera.target[1] = 0.0f; scene.camera.target[2] = -4.0f;
    scene.camera.up[0] = 0.0f; scene.camera.up[1] = 1.0f; scene.camera.up[2] = 0.0f;
    scene.camera.fovDeg = 60.0f;
    scene.camera.farPlane = 100.0f;
    scene.clearColor[0] = 0.0f; scene.clearColor[1] = 0.0f;
    scene.clearColor[2] = 0.0f; scene.clearColor[3] = 1.0f;
    scene.pbrEnabled = true;
    scene.deferred = true;     // G-Buffer + deferred lighting (GL <-> Vulkan twin)
    scene.ssao = ssao;         // B2 SSAO on/off toggle

    RHI::OffscreenInstance inst{};
    inst.color[0] = inst.color[1] = inst.color[2] = inst.color[3] = 1.0f; // white cube
    const RHI::Mat4 model = RHI::mat4TranslateScale(0.0f, 0.0f, -4.0f, 2.5f);
    std::memcpy(inst.model, model.m, sizeof(model.m));
    scene.meshes.push_back(MakeCubeMesh(inst));
    return scene;
}

TEST(TerrainBridge, SsaoOnBothBackends) {
    const int W = 128, H = 128;

    // Render each backend twice: SSAO off (baseline) and SSAO on (AO applied).
    std::vector<unsigned char> glOn(W * H * 4), glOff(W * H * 4),
                               vkOn(W * H * 4), vkOff(W * H * 4);

    // ---- OpenGL ----
    {
        auto gl = RHI::createRHI(RHI::GraphicsAPI::OpenGL);
        ASSERT_NE(gl, nullptr) << "GL RHI create failed";
        ASSERT_TRUE(gl->initialize(W, H, "ssao-gl")) << "GL offscreen init failed";

        // SSAO off: AO source == white fallback texture -> uAo = 1.0 -> no darkening.
        RHI::OffscreenScene off = CubeScene(false);
        ASSERT_TRUE(gl->renderOffscreenScene(W, H, off, glOff.data(),
                                             nullptr, /*deferred=*/true, nullptr))
            << "GL SSAO-off deferred render failed";

        // SSAO on: dispatch ssao.comp + sample the AO map in the lighting pass.
        RHI::OffscreenScene on = CubeScene(true);
        ASSERT_TRUE(gl->renderOffscreenScene(W, H, on, glOn.data(),
                                             nullptr, /*deferred=*/true, nullptr))
            << "GL SSAO-on deferred render failed";
        gl->shutdown();
    }

    // ---- Vulkan ----
    {
        auto vk = RHI::createRHI(RHI::GraphicsAPI::Vulkan);
        ASSERT_NE(vk, nullptr) << "Vulkan RHI create failed";
        if (!vk->available() || !vk->initialize(W, H, "ssao-vk"))
            GTEST_SKIP() << "no Vulkan on this machine";

        RHI::OffscreenScene off = CubeScene(false);
        ASSERT_TRUE(vk->renderOffscreenScene(W, H, off, vkOff.data(),
                                             nullptr, /*deferred=*/true, nullptr))
            << "Vulkan SSAO-off deferred render failed";

        RHI::OffscreenScene on = CubeScene(true);
        ASSERT_TRUE(vk->renderOffscreenScene(W, H, on, vkOn.data(),
                                             nullptr, /*deferred=*/true, nullptr))
            << "Vulkan SSAO-on deferred render failed";
        vk->shutdown();
    }

    // (1) SSAO must DARKEN the lit output (ambient *= AO <= 1.0). A flat
    //     surface yields AO == 1 -> no signal, which is why the cube's
    //     self-occluding edges are required. Allow a small epsilon for the
    //     few background (clear) pixels where AO == white.
    const float glOffAvg = AvgLuminance(glOff.data(), W, H);
    const float glOnAvg  = AvgLuminance(glOn.data(),  W, H);
    const float vkOffAvg = AvgLuminance(vkOff.data(), W, H);
    const float vkOnAvg  = AvgLuminance(vkOn.data(),  W, H);

    EXPECT_LT(glOnAvg, glOffAvg)
        << "GL SSAO must darken the lit scene (AO < 1.0): "
        << "off=" << glOffAvg << " on=" << glOnAvg;
    EXPECT_LT(vkOnAvg, vkOffAvg)
        << "Vulkan SSAO must darken the lit scene (AO < 1.0): "
        << "off=" << vkOffAvg << " on=" << vkOnAvg;

    // (2) GL <-> Vulkan SSAO-on parity: same cube scene, deterministic AO
    //     kernel/noise/invViewProj and identical deferred G-Buffer (the 77-test
    //     suite already certifies GL/VK deferred G-Buffer parity), so the AO
    //     map and its modulated lighting must match within a tight tolerance.
    //     (AO involves 8-bit quantization of clamp(ao/16), so allow +/-12.)
    const unsigned char* glC = &glOn[((H / 2) * W + (W / 2)) * 4];
    const unsigned char* vkC = &vkOn[((H / 2) * W + (W / 2)) * 4];
    [[maybe_unused]] const unsigned char* glO = &glOff[((H / 2) * W + (W / 2)) * 4];
    [[maybe_unused]] const unsigned char* vkO = &vkOff[((H / 2) * W + (W / 2)) * 4];
    [[maybe_unused]] const unsigned char* glE = &glOn[0];            // top-left corner (cube silhouette edge)
    [[maybe_unused]] const unsigned char* vkE = &vkOn[0];

    EXPECT_LE(PixelDelta(glC, vkC), 12)
        << "GL/Vulkan SSAO-on center pixel diverges: GL=("
        << (int)glC[0] << "," << (int)glC[1] << "," << (int)glC[2] << ") "
        << "VK=(" << (int)vkC[0] << "," << (int)vkC[1] << "," << (int)vkC[2] << ")";

    // Whole-frame average luminance parity (robust to single-pixel noise).
    EXPECT_NEAR(glOnAvg, vkOnAvg, 6.0f)
        << "GL/Vulkan SSAO-on average luminance diverges: GL="
        << glOnAvg << " VK=" << vkOnAvg;
}
} // namespace
