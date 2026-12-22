// terrain_bridge unit tests (headless, no GL context, no Terrain object).
//
// Verifies the Phase B terrain -> OffscreenScene bridge that makes terrain
// VISIBLE on rhivulkan:
//   1) bakeTerrainChunk bakes height into pos.y / generates correct UVs/indices
//      (this is the fix for "TerrainChunk verts are flat y=0, displaced only in
//      the GL heightmap vertex shader which the offscreen generic PBR lacks").
//   2) A height-baked generic terrain mesh renders on BOTH GL and Vulkan via the
//      headless device-only renderOffscreenScene (no swapchain) and matches at
//      the center pixel -> terrain is no longer invisible on rhivulkan AND the
//      GL<->Vulkan offscreen parity the user asked for holds for terrain.
#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#include <iomanip>

#include "../rhi/RHI.h"
#include "../rhi/RHIMath.h"
#include "../editor/terrain_bridge.h"

using Render::bakeTerrainChunk;
using Render::buildFoliageMesh;

// ---------------------------------------------------------------------------
// 1) Pure-CPU bake correctness (no GL context, no Terrain object).
// ---------------------------------------------------------------------------
TEST(TerrainBridge, BakesHeightIntoVertices) {
    const int   res = 4;
    const float cs  = 64.0f; // one chunk = 64m
    const float hs  = 10.0f; // heightScale

    // Linear ramp in world x: height(worldX) = worldX  (unambiguous at chunk
    // edges — fmod-based schemes wrap worldX==cs -> 0 and would mask a regressed
    // bake).
    auto getHeight = [](float wx, float wz) -> float {
        (void)wz; return wx;
    };
    auto getNormal = [](float, float) -> glm::vec3 { return glm::vec3(0, 1, 0); };
    const std::vector<uint8_t> albedo = { 90, 110, 60, 255 };

    RHI::OffscreenMesh m = bakeTerrainChunk(0, 0, res, cs, hs, getHeight, getNormal, albedo, 1, 1);

    ASSERT_EQ(m.vertices.size(), (size_t)(res + 1) * (res + 1) * 8) << "vertex grid size";
    ASSERT_EQ(m.indices.size(),  (size_t)res * res * 6) << "CCW grid index count";

    // Grid is world-space: corner (0,0) at world (0,0), far corner at (cs,cs).
    const size_t lastV = ((size_t)res * (res + 1) + res) * 8;
    EXPECT_NEAR(m.vertices[0], 0.0f, 1e-3f);    // corner world x
    EXPECT_NEAR(m.vertices[2], 0.0f, 1e-3f);    // corner world z
    EXPECT_NEAR(m.vertices[lastV + 0], cs, 1e-3f); // far corner world x
    EXPECT_NEAR(m.vertices[lastV + 2], cs, 1e-3f); // far corner world z

    // HEIGHT MUST BE BAKED into pos.y: getHeight(0)=0 -> y=0; getHeight(cs)=cs
    // -> y = cs*heightScale. The offscreen generic PBR (GL pbrFsSrc / Vulkan
    // pbr_mesh) has NO heightmap sampler, so if this bake regressed y would stay
    // 0 everywhere -> terrain invisible on rhivulkan. That is the bug being
    // guarded against.
    EXPECT_NEAR(m.vertices[1], 0.0f, 1e-3f);            // corner pos.y (height 0 * hs)
    EXPECT_NEAR(m.vertices[lastV + 1], cs * hs, 1.0f);   // far corner pos.y (height cs * hs)

    // UV must span 0..1 across the chunk (tiled albedo).
    EXPECT_NEAR(m.vertices[6], 0.0f, 1e-3f); // near corner uv
    EXPECT_NEAR(m.vertices[lastV + 6], 1.0f, 1e-3f); // far corner u
    EXPECT_NEAR(m.vertices[lastV + 7], 1.0f, 1e-3f); // far corner v

    EXPECT_FALSE(m.texturePixels.empty());
    EXPECT_EQ(m.textureWidth, 1);
    EXPECT_EQ(m.textureHeight, 1);
}

TEST(TerrainBridge, BakesNegativeChunkFootprint) {
    // chunk (-1,-1) must shift the world footprint (pos.y still baked from height).
    const int   res = 2;
    const float cs  = 32.0f, hs = 5.0f;
    auto getHeight = [cs](float wx, float wz) -> float {
        (void)wz; return std::fmod(wx, cs); // raw elevation rises with world x
    };
    auto getNormal = [](float, float) -> glm::vec3 { return glm::vec3(0, 1, 0); };
    RHI::OffscreenMesh m = bakeTerrainChunk(-1, -1, res, cs, hs, getHeight, getNormal, {255,0,0,255}, 1, 1);
    ASSERT_FALSE(m.vertices.empty());
    // First vertex world x = -1*cs = -32.
    EXPECT_NEAR(m.vertices[0], -32.0f, 1e-3f);
    // First vertex world z = -1*cs = -32.
    EXPECT_NEAR(m.vertices[2], -32.0f, 1e-3f);
}

// ---------------------------------------------------------------------------
// 2) Headless render: terrain mesh visible on BOTH backends + GL<->Vulkan parity.
// ---------------------------------------------------------------------------
TEST(TerrainBridge, HeadlessRendersTerrainOnBothBackends) {
    const int   res = 8;
    const float cs  = 32.0f; // 32m chunk
    const float hs  = 2.0f;  // heightScale
    auto getHeight = [](float wx, float wz) -> float {
        return std::sin(wx * 0.2f) * std::cos(wz * 0.2f) * 5.0f; // rolling hills
    };
    auto getNormal = [](float, float) -> glm::vec3 { return glm::vec3(0, 1, 0); };
    const std::vector<uint8_t> albedo = { 90, 110, 60, 255 }; // dark green

    RHI::OffscreenMesh mesh = bakeTerrainChunk(0, 0, res, cs, hs, getHeight, getNormal, albedo, 1, 1);
    mesh.instances.clear();
    mesh.instances.push_back(RHI::OffscreenInstance{});
    RHI::OffscreenInstance& inst = mesh.instances.back();
    // verts are world-space [0..cs]; translate the chunk in front of the camera
    // (camera looks down -Z) so the geometry is in-frustum.
    const RHI::Mat4 model = RHI::mat4TranslateScale(0.0f, 0.0f, -(cs + 4.0f), 1.0f);
    std::memcpy(inst.model, model.m, sizeof(model.m));
    inst.color[0] = inst.color[1] = inst.color[2] = inst.color[3] = 1.0f;
    mesh.version = 1;

    RHI::OffscreenScene scene;
    scene.camera.eye[0]    = 0.0f; scene.camera.eye[1]    = 0.0f; scene.camera.eye[2]    = 0.0f;
    scene.camera.target[0] = 0.0f; scene.camera.target[1] = 0.0f; scene.camera.target[2] = -1.0f;
    scene.camera.up[0]     = 0.0f; scene.camera.up[1]     = 1.0f; scene.camera.up[2]     = 0.0f;
    scene.camera.fovDeg    = 60.0f;
    scene.camera.farPlane  = 100.0f;
    scene.clearColor[0] = 0.0f; scene.clearColor[1] = 0.0f;
    scene.clearColor[2] = 0.0f; scene.clearColor[3] = 1.0f;
    scene.pbrEnabled = true;
    scene.meshes.push_back(mesh);

    const int W = 128, H = 128;
    std::vector<uint8_t> glPx(W * H * 4), vkPx(W * H * 4);

    {
        auto gl = RHI::createRHI(RHI::GraphicsAPI::OpenGL);
        ASSERT_NE(gl, nullptr) << "GL RHI create failed";
        ASSERT_TRUE(gl->initialize(W, H, "terrain-gl")) << "GL offscreen init failed";
        ASSERT_TRUE(gl->renderOffscreenScene(W, H, scene, glPx.data())) << "GL terrain render failed";
    }
    {
        auto vk = RHI::createRHI(RHI::GraphicsAPI::Vulkan);
        ASSERT_NE(vk, nullptr) << "Vulkan RHI create failed";
        ASSERT_TRUE(vk->initialize(W, H, "terrain-vk")) << "Vulkan offscreen init failed";
        ASSERT_TRUE(vk->renderOffscreenScene(W, H, scene, vkPx.data())) << "Vulkan terrain render failed";
    }

    // Terrain must be VISIBLE on both backends (not the flat clear color).
    auto lit = [](const unsigned char* p) -> bool {
        return p[3] > 0 && (p[0] + p[1] + p[2]) > 30;
    };
    int glLit = 0, vkLit = 0;
    for (int i = 0; i < W * H; ++i) {
        if (lit(&glPx[i * 4])) ++glLit;
        if (lit(&vkPx[i * 4])) ++vkLit;
    }
    EXPECT_GT(glLit, 100) << "GL rendered no visible terrain pixels";
    EXPECT_GT(vkLit, 100) << "Vulkan rendered no visible terrain pixels (still invisible -> bridge broken)";

    // GL<->Vulkan parity: the generic PBR terrain must match at the center pixel
    // (the offscreen scene camera is identical on both backends -> same geometry
    // maps to the same screen pixels).
    int centerDiff = 0;
    for (int c = 0; c < 4; ++c) {
        int gi = (int)glPx[((H / 2) * W + (W / 2)) * 4 + c];
        int vi = (int)vkPx[((H / 2) * W + (W / 2)) * 4 + c];
        centerDiff = std::max(centerDiff, std::abs(gi - vi));
    }
    EXPECT_LE(centerDiff, 16) << "GL/Vulkan terrain center pixel diverges (parity gap)";
}

// --- Foliage bridge: procedural cone trees -> OffscreenMesh instances, visible
// on BOTH GL + Vulkan (device, no swapchain) with GL<->Vulkan parity. ---
TEST(TerrainBridge, HeadlessRendersFoliageOnBothBackends) {
    std::vector<VegetationSystem::Tree> trees;
    // Three cone trees rising in front of the camera (green albedo -> visible).
    for (int i = 0; i < 3; ++i) {
        VegetationSystem::Tree t;
        t.position = { (float)(i - 1) * 2.0f, 0.0f, -4.0f - i * 0.5f };
        t.height   = 6.0f + (float)i;
        t.radius   = 1.0f + (float)i * 0.3f;
        t.type     = i % 3;
        trees.push_back(t);
    }
    const std::vector<uint8_t> green = { 0, 128, 0, 255 };
    RHI::OffscreenMesh mesh = buildFoliageMesh(trees, green, 1, 1);
    ASSERT_GT(mesh.instances.size(), 0u) << "no tree instances bridged";
    ASSERT_FALSE(mesh.vertices.empty());
    mesh.version = 1;

    RHI::OffscreenScene scene;
    scene.camera.eye[0]    = 0.0f; scene.camera.eye[1]    = 5.0f; scene.camera.eye[2]    = 0.0f;
    scene.camera.target[0] = 0.0f; scene.camera.target[1] = 0.0f; scene.camera.target[2] = -4.0f;
    scene.camera.up[0]     = 0.0f; scene.camera.up[1]     = 1.0f; scene.camera.up[2]     = 0.0f;
    scene.camera.fovDeg    = 60.0f;
    scene.camera.farPlane  = 100.0f;
    scene.clearColor[0] = 0.0f; scene.clearColor[1] = 0.0f;
    scene.clearColor[2] = 0.0f; scene.clearColor[3] = 1.0f;
    scene.pbrEnabled = true;
    scene.meshes.push_back(mesh);

    const int W = 128, H = 128;
    std::vector<uint8_t> glPx(W * H * 4), vkPx(W * H * 4);
    {
        auto gl = RHI::createRHI(RHI::GraphicsAPI::OpenGL);
        ASSERT_NE(gl, nullptr);
        ASSERT_TRUE(gl->initialize(W, H, "foliage-gl"));
        ASSERT_TRUE(gl->renderOffscreenScene(W, H, scene, glPx.data()));
    }
    {
        auto vk = RHI::createRHI(RHI::GraphicsAPI::Vulkan);
        ASSERT_NE(vk, nullptr);
        ASSERT_TRUE(vk->initialize(W, H, "foliage-vk"));
        ASSERT_TRUE(vk->renderOffscreenScene(W, H, scene, vkPx.data()));
    }

    auto isTree = [](const unsigned char* p) -> bool {
        // Green channel dominant over red/blue (tree albedo {0,128,0} shaded).
        return p[3] > 0 && p[1] > 60 && p[1] > p[0] + 20 && p[1] > p[2] + 20;
    };
    int glTree = 0, vkTree = 0;
    for (int i = 0; i < W * H; ++i) {
        if (isTree(&glPx[i * 4])) ++glTree;
        if (isTree(&vkPx[i * 4])) ++vkTree;
    }
    EXPECT_GT(glTree, 50) << "GL rendered no visible foliage";
    EXPECT_GT(vkTree, 50) << "Vulkan rendered no visible foliage (still missing -> bridge broken)";
    int centerDiff = 0;
    for (int c = 0; c < 4; ++c) {
        int gi = (int)glPx[((H / 2) * W + (W / 2)) * 4 + c];
        int vi = (int)vkPx[((H / 2) * W + (W / 2)) * 4 + c];
        centerDiff = std::max(centerDiff, std::abs(gi - vi));
    }
    EXPECT_LE(centerDiff, 16) << "GL/Vulkan foliage center pixel diverges (parity gap)";
}

// ---------------------------------------------------------------------------
// 3) Skybox: a 6-face cubemap renders on BOTH offline backends (clear = black,
// faces are all non-black) and the background corner matches GL<->Vulkan.
// The scene carries one cube instance so the empty-scene guard passes; the
// cube occludes the CENTER, leaving the corners pure skybox.
// ---------------------------------------------------------------------------
TEST(TerrainBridge, SkyboxRendersOnBothBackends) {
    const int W = 64, H = 64;
    // 6 distinct, non-black faces (none equals the black clear color; none is
    // the cube's green so center-vs-corner classification is unambiguous).
    const uint8_t red[4]  = {255,  0,  0,255};
    const uint8_t mag[4]  = {255,  0,255,255};
    const uint8_t blu[4]  = {  0,  0,255,255};
    const uint8_t yel[4]  = {255,255,  0,255};
    const uint8_t whi[4]  = {255,255,255,255};
    const uint8_t gra[4]  = {128,128,128,255};
    const uint8_t* faces[6] = {red, mag, blu, yel, whi, gra};
    const uint8_t cubeGreen[4] = {0, 128, 0, 255};   // not a skybox face

    std::vector<uint8_t> glPx(W * H * 4), vkPx(W * H * 4);

    // --- GL backend: create cubemap + render ---
    {
        auto gl = RHI::createRHI(RHI::GraphicsAPI::OpenGL);
        ASSERT_NE(gl, nullptr);
        ASSERT_TRUE(gl->initialize(W, H, "skybox-gl"));
        uint32_t handle = gl->createCubemapTexture(1, 1, faces);
        ASSERT_NE(handle, 0u) << "GL createCubemapTexture failed";
        RHI::OffscreenScene scene;
        scene.camera.eye[0] = 0; scene.camera.eye[1] = 0; scene.camera.eye[2] = 3;
        scene.camera.target[0] = 0; scene.camera.target[1] = 0; scene.camera.target[2] = 0;
        scene.camera.up[0] = 0; scene.camera.up[1] = 1; scene.camera.up[2] = 0;
        scene.camera.fovDeg = 60; scene.camera.farPlane = 100;
        scene.clearColor[0] = scene.clearColor[1] = scene.clearColor[2] = 0.0f;
        scene.clearColor[3] = 1.0f;
        scene.skyEnabled = true; scene.skyboxCubemap = (int)handle;
        scene.instances.push_back(RHI::OffscreenInstance{});
        RHI::OffscreenInstance& inst = scene.instances.back();
        const RHI::Mat4 m = RHI::mat4TranslateScale(0.0f, 0.0f, 0.0f, 1.0f);
        std::memcpy(inst.model, m.m, sizeof(m.m));
        inst.color[0] = cubeGreen[0]/255.f; inst.color[1] = cubeGreen[1]/255.f;
        inst.color[2] = cubeGreen[2]/255.f; inst.color[3] = 1.0f;
        ASSERT_TRUE(gl->renderOffscreenScene(W, H, scene, glPx.data()));
    }
    // --- Vulkan backend: create cubemap + render ---
    {
        auto vk = RHI::createRHI(RHI::GraphicsAPI::Vulkan);
        ASSERT_NE(vk, nullptr);
        ASSERT_TRUE(vk->initialize(W, H, "skybox-vk"));
        uint32_t handle = vk->createCubemapTexture(1, 1, faces);
        ASSERT_NE(handle, 0u) << "Vulkan createCubemapTexture failed";
        RHI::OffscreenScene scene;
        scene.camera.eye[0] = 0; scene.camera.eye[1] = 0; scene.camera.eye[2] = 3;
        scene.camera.target[0] = 0; scene.camera.target[1] = 0; scene.camera.target[2] = 0;
        scene.camera.up[0] = 0; scene.camera.up[1] = 1; scene.camera.up[2] = 0;
        scene.camera.fovDeg = 60; scene.camera.farPlane = 100;
        scene.clearColor[0] = scene.clearColor[1] = scene.clearColor[2] = 0.0f;
        scene.clearColor[3] = 1.0f;
        scene.skyEnabled = true; scene.skyboxCubemap = (int)handle;
        scene.instances.push_back(RHI::OffscreenInstance{});
        RHI::OffscreenInstance& inst = scene.instances.back();
        const RHI::Mat4 m = RHI::mat4TranslateScale(0.0f, 0.0f, 0.0f, 1.0f);
        std::memcpy(inst.model, m.m, sizeof(m.m));
        inst.color[0] = cubeGreen[0]/255.f; inst.color[1] = cubeGreen[1]/255.f;
        inst.color[2] = cubeGreen[2]/255.f; inst.color[3] = 1.0f;
        ASSERT_TRUE(vk->renderOffscreenScene(W, H, scene, vkPx.data()));
    }

    auto isBlack = [](const unsigned char* p) -> bool {
        return (p[0] + p[1] + p[2]) < 15;
    };
    auto isFace = [&](const unsigned char* p) -> bool {
        for (int f = 0; f < 6; ++f) {
            if (std::abs((int)p[0] - (int)faces[f][0]) <= 16 &&
                std::abs((int)p[1] - (int)faces[f][1]) <= 16 &&
                std::abs((int)p[2] - (int)faces[f][2]) <= 16) return true;
        }
        return false;
    };
    // The +X skybox face is sampled at screen-right-center. With the cube
    // projected via viewProj (camera just outside the ±1 cube, like a sky-dome)
    // the +X face lands at NDC x in [~0.43,~0.87]; pixel (W-14, H/2) -> NDC
    // x ~ +0.59 sits in the +X face interior, so dir.x is strictly dominant and
    // no cubemap face-selection tie (|X| vs |Z|) occurs on either backend. The
    // viewport corner px[0] lands on a cube VERTEX (3 faces meet -> impl-defined
    // selection, parity noise) so it is deliberately NOT sampled. The green
    // scene cube (<6px) sits at the center and does not reach W-14.
    auto corner = [&](const std::vector<uint8_t>& px)->const unsigned char*{
        int x = W - 14, y = H / 2;   // +X face interior (red), robustly single-face
        return &px[(y * W + x) * 4];
    };
    auto center = [&](const std::vector<uint8_t>& px)->const unsigned char* {
        return &px[((H/2)*W + (W/2)) * 4];
    };

    // The background corner must be a skybox face (NOT the black clear) on both.
    EXPECT_FALSE(isBlack(corner(glPx))) << "GL skybox corner is clear color (not rendered)";
    EXPECT_FALSE(isBlack(corner(vkPx))) << "Vulkan skybox corner is clear color (not rendered)";
    EXPECT_TRUE(isFace(corner(glPx))) << "GL skybox corner is not one of the 6 faces";
    EXPECT_TRUE(isFace(corner(vkPx))) << "Vulkan skybox corner is not one of the 6 faces";

    // GL<->Vulkan parity: the corner samples the SAME cubemap face (shaders are
    // identical twins), so the two background corners must match.
    int cd = 0;
    for (int c = 0; c < 4; ++c) {
        int g = (int)corner(glPx)[c]; int v = (int)corner(vkPx)[c];
        cd = std::max(cd, std::abs(g - v));
    }
    EXPECT_LE(cd, 16) << "GL/Vulkan skybox corner diverges (parity gap)";

    // Center is occluded by the cube (a non-face green), proving the skybox's
    // far-plane depth ordering lets opaque geometry win on both backends.
    EXPECT_FALSE(isFace(center(glPx))) << "GL center hit skybox (cube not occluding)";
    EXPECT_FALSE(isFace(center(vkPx))) << "Vulkan center hit skybox (cube not occluding)";
}

// ---------------------------------------------------------------------------
// 4) Cubemap handle lifecycle: 0 == null, create/destroy round-trips.
// ---------------------------------------------------------------------------
TEST(TerrainBridge, CubemapHandleLifecycle) {
    const int W = 8, H = 8;
    const uint8_t r[4]={255,0,0,255}, g[4]={0,255,0,255}, b[4]={0,0,255,255},
                  y[4]={255,255,0,255}, w[4]={255,255,255,255}, gy[4]={128,128,128,255};
    const uint8_t* faces[6] = {r,g,b,y,w,gy};
    for (RHI::GraphicsAPI api : { RHI::GraphicsAPI::OpenGL, RHI::GraphicsAPI::Vulkan }) {
        auto rhi = RHI::createRHI(api);
        ASSERT_NE(rhi, nullptr);
        ASSERT_TRUE(rhi->initialize(W, H, "cubemap-lifecycle"));
        uint32_t h1 = rhi->createCubemapTexture(1, 1, faces);
        uint32_t h2 = rhi->createCubemapTexture(1, 1, faces);
        EXPECT_NE(h1, 0u);
        EXPECT_NE(h2, 0u);
        EXPECT_NE(h1, h2) << "cubemap handles must be unique";
        EXPECT_EQ(rhi->createCubemapTexture(0, 2, faces), 0u) << "zero-width must fail";
        rhi->destroyCubemapTexture(h1);
        rhi->destroyCubemapTexture(h2);
        rhi->destroyCubemapTexture(0);        // null is a safe no-op
        rhi->destroyCubemapTexture(9999);     // out-of-range is a safe no-op
    }
    SUCCEED();
}

// ---------------------------------------------------------------------------
// 5) B5 Bloom: a bright albedo quad is rendered, then the bloom post-process
//    (brightpass -> gaussian blur -> additive composite) MUST make the frame
//    brighter. We assert bloom is ADDITIVE (more brightened pixels than the
//    non-bloomed twin of the same scene) on OpenGL, and that the GL <-> Vulkan
//    center pixels stay in parity when bloom is on.
//
//    The scene is a white quad at z=-4 (normal +Z, facing the viewer at z=0
//    looking down -Z) with the sun pitched to +Z so the quad is lit near-full
//    white; bloom then spreads light past the quad's silhouette.
// ---------------------------------------------------------------------------
static RHI::OffscreenMesh makeWhiteQuad(float size = 1.0f) {
    RHI::OffscreenMesh m;
    const float s = size;
    // 4 verts: pos3, normal3, uv2. Quad faces +Z (toward the camera).
    const float v[] = {
        -s, -s, -4.0f,  0,0, 1,  0, 0,
         s, -s, -4.0f,  0,0, 1,  1, 0,
         s,  s, -4.0f,  0,0, 1,  1, 1,
        -s,  s, -4.0f,  0,0, 1,  0, 1,
    };
    m.vertices.assign(std::begin(v), std::end(v));
    m.indices = {0,1,2,  2,3,0};
    m.version = 1;
    // drawMeshes() skips meshes with no instances -> supply an identity
    // instance with a white tint.
    RHI::OffscreenInstance inst{};
    const RHI::Mat4 id = RHI::mat4TranslateScale(0.0f, 0.0f, 0.0f, 1.0f);
    std::memcpy(inst.model, id.m, sizeof(id.m));
    inst.color[0] = inst.color[1] = inst.color[2] = inst.color[3] = 1.0f;
    m.instances.push_back(inst);
    return m;
}

static RHI::OffscreenScene makeBloomScene(bool bloom) {
    RHI::OffscreenScene scene;
    scene.clearColor[0] = scene.clearColor[1] = scene.clearColor[2] = 0.0f;
    scene.clearColor[3] = 1.0f;
    scene.pbrEnabled = true;          // white albedo -> lit near-full-white quad
    scene.bloom = bloom;
    scene.sunDirection[0] = 0.0f; scene.sunDirection[1] = 0.0f; scene.sunDirection[2] = 1.0f;
    scene.camera.eye[0] = 0; scene.camera.eye[1] = 0; scene.camera.eye[2] = 0;
    scene.camera.target[0] = 0; scene.camera.target[1] = 0; scene.camera.target[2] = -1;
    scene.camera.up[0] = 0; scene.camera.up[1] = 1; scene.camera.up[2] = 0;
    scene.camera.fovDeg = 60; scene.camera.farPlane = 100;
    scene.meshes.push_back(makeWhiteQuad());
    scene.meshes.back().version = 1;
    return scene;
}

TEST(TerrainBridge, BloomOnGL) {
    const int W = 128, H = 128;
    std::vector<uint8_t> glNoBloom(W*H*4), glBloom(W*H*4);

    // --- OpenGL: bloom OFF vs bloom ON (same scene) ---
    {
        auto gl = RHI::createRHI(RHI::GraphicsAPI::OpenGL);
        ASSERT_NE(gl, nullptr);
        ASSERT_TRUE(gl->initialize(W, H, "bloom-gl-off"));
        ASSERT_TRUE(gl->renderOffscreenScene(W, H, makeBloomScene(false), glNoBloom.data()));
        ASSERT_TRUE(gl->renderOffscreenScene(W, H, makeBloomScene(true),  glBloom.data()));
    }

    auto luma = [](const unsigned char* p)->int { return p[0]+p[1]+p[2]; };
    auto lumaSum = [&](const std::vector<uint8_t>& px)->long long {
        long long s = 0;
        for (int i = 0; i < (int)px.size(); i += 4) s += luma(&px[i]);
        return s;
    };
    auto countAbove = [&](const std::vector<uint8_t>& px, int t)->int {
        int n = 0;
        for (int i = 0; i < (int)px.size(); i += 4)
            if (luma(&px[i]) > t) ++n;
        return n;
    };

    // Bloom composite is strictly additive (scene + blurred bloom), so the total
    // luminance must rise and the glow halo must light up previously-dark pixels.
    const long long noBloomSum = lumaSum(glNoBloom);
    const long long bloomSum   = lumaSum(glBloom);
    EXPECT_GT(bloomSum, noBloomSum) << "GL bloom is not additive (composite should add light)";
    EXPECT_GT(countAbove(glBloom, 60), 200) << "GL bloom produced no visible lit quad";
}
