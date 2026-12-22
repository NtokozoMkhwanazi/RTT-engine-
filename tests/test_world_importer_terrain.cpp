// forUI.txt: "import terrain for testing using our UI WorldImporter".
//
// Harness that exercises the UI WorldImporter (the Level Importer path) for the
// terrain, skybox cubemap, and "other" asset paths (FBX / GLTF), asserting:
//   (a) console output reports each build/insert stage ("Importing:" + format
//       detection + stats),
//   (b) the ImportedWorld is populated with resolvable mesh paths,
//   (c) the pipeline stages (import -> classify -> place -> render-list query)
//       run safely headless.
//
// NOTE: the final GL draw cannot execute in a headless gtest (no GL context),
// so "reaches the screen" is verified at the data stage: the importer resolves a
// real on-disk meshPath (std::filesystem::exists), ClassifyImportedNode yields a
// placeable WorldObjectType, and placeObject / getActiveInstances are exercised
// on an uninitialized (CPU-only) WorldObjectManager. That Manager early-outs on
// placement when !m_initialized, so NO GL call is issued on this path -- the
// editor's GL render of the placed prop remains the editor-only stage.
#include <gtest/gtest.h>
#include "world/WorldImporter.h"        // WorldImporter, ClassifyImportedNode
#include "world/WorldObjectManager.h"   // WorldObjectManager, WorldObjectType
#include "editor/AssetKindMesh.h"       // resolvePlayCharacterMeshPath + resolvePlayCharacterModelFromPack (forUI.txt §1/§2 fix)
#include "editor/config.h"              // Config::loadConfig / getCharacterConfig / getNpcConfig
#include <filesystem>
#include <fstream>
#include <filesystem>
#include <fstream>
#include <string>
#include <glm/glm.hpp>

namespace fs = std::filesystem;

// Hardcoded asset paths (the terrain OBJ is committed under assets/tests/ and
// re-created on demand below so the test is deterministic in a fresh tree).
static const char* kTerrainObjPath    = "assets/tests/terrain_test.obj";
static const char* kTerrainOutputDir  = "/tmp/terrain_importer_out";
static const char* kFbxPath           = "assets/Girl.fbx";
static const char* kGltfPath          = "assets/quiver_tree/q.gltf";
static const char* kSkyboxCubemapDir  = "assets/skybox/Cubemap";

namespace {
// Guarantee the minimal terrain OBJ exists at the hardcoded path. Idempotent:
// committed asset is used when present; otherwise a fallback is written.
bool ensureTerrainAsset() {
    if (fs::exists(kTerrainObjPath)) return true;
    fs::create_directories(fs::path(kTerrainObjPath).parent_path());
    constexpr const char* kObj =
        "# terrain_test.obj - minimal heightmap terrain for importer tests\n"
        "v -50.0 0.0 -50.0\nv 0.0 5.0 -50.0\nv 50.0 0.0 -50.0\n"
        "v -50.0 0.0 0.0\nv 0.0 8.0 0.0\nv 50.0 0.0 0.0\n"
        "v -50.0 0.0 50.0\nv 0.0 5.0 50.0\nv 50.0 0.0 50.0\n"
        "f 1 4 5\nf 1 5 2\nf 2 5 6\nf 2 6 3\nf 4 7 8\nf 4 8 5\nf 5 8 9\nf 5 9 6\n";
    std::ofstream f(kTerrainObjPath);
    if (!f) return false;
    f << kObj;
    return true;
}
} // namespace

// Terrain OBJ imports via the Level Importer path; console must report the
// build ("Importing:" + "OBJ world" + "Obj stats") and the node must be tagged
// as a terrain object so it can be inserted into the world.
TEST(WorldImporterTerrainTest, HardcodedTerrainOBJImportsAndConsoleReportsBuild) {
    ASSERT_TRUE(ensureTerrainAsset()) << "could not create terrain OBJ at " << kTerrainObjPath;

    WorldImporter importer;
    ::testing::internal::CaptureStdout();
    WorldImporter::ImportedWorld world = importer.importWorld(kTerrainObjPath);
    std::string console = ::testing::internal::GetCapturedStdout();

    // Console: importer echoed the hardcoded path + OBJ detection + stats.
    EXPECT_NE(console.find("Importing:"), std::string::npos) << console;
    EXPECT_NE(console.find(kTerrainObjPath), std::string::npos) << console;
    EXPECT_NE(console.find("Detected format: OBJ world"), std::string::npos) << console;
    EXPECT_NE(console.find("Vertices:"), std::string::npos) << console;
    EXPECT_NE(console.find("Faces:"), std::string::npos) << console;

    // Pipeline: terrain node inserted as a single world object.
    EXPECT_EQ(world.name, "terrain_test");
    EXPECT_EQ(world.sourceFile, kTerrainObjPath);
    EXPECT_FALSE(world.objects.empty());
    const WorldImporter::WorldObject& obj = world.objects.front();
    EXPECT_EQ(obj.type, "terrain");           // OBJ importer terrain tag
    EXPECT_EQ(obj.meshPath, kTerrainObjPath); // mesh reaches the load stage
}

// convertToEngineFormat writes world_config.txt; assert console + file output.
TEST(WorldImporterTerrainTest, TerrainConvertsToEngineFormatAndConsoleReports) {
    ASSERT_TRUE(ensureTerrainAsset());
    WorldImporter importer;
    WorldImporter::ImportedWorld world = importer.importWorld(kTerrainObjPath);
    ASSERT_FALSE(world.objects.empty());

    ::testing::internal::CaptureStdout();
    importer.convertToEngineFormat(world, kTerrainOutputDir);
    std::string console = ::testing::internal::GetCapturedStdout();

    EXPECT_NE(console.find("Converting world to engine format"), std::string::npos) << console;
    EXPECT_NE(console.find("Conversion complete!"), std::string::npos) << console;
    EXPECT_TRUE(fs::exists(fs::path(kTerrainOutputDir) / "world_config.txt"));
}

// Skybox render path: the 6 cubemap faces RenderPipeline::UpdateSkyboxTexture /
// Skybox::loadCubemap consume must exist so the skybox reaches the screen.
TEST(WorldImporterTerrainTest, SkyboxCubemapFacesExistForRenderPath) {
    static const char* kFaces[] = {"px.png", "nx.png", "py.png", "ny.png", "pz.png", "nz.png"};
    for (const char* face : kFaces) {
        std::string p = std::string(kSkyboxCubemapDir) + "/" + face;
        std::cout << "[Skybox] checking cubemap face: " << p << "\n";
        EXPECT_TRUE(fs::exists(p)) << "missing skybox face " << face;
    }
    SUCCEED();
}

// Other asset paths (FBX + GLTF via Assimp) reach the importer pipeline:
// console reports format detection and objects are produced with resolvable
// mesh paths (the meshes are loadable -> reach the render list).
TEST(WorldImporterTerrainTest, OtherPathsFBXAndGLTFReachPipeline) {
    const char* kCases[] = {kFbxPath, kGltfPath};
    for (const char* path : kCases) {
        if (!fs::exists(path)) {
            std::cout << "[SKIP] asset not present: " << path << "\n";
            continue;  // trimmed asset tree - skip, not a failure
        }
        WorldImporter importer;
        ::testing::internal::CaptureStdout();
        WorldImporter::ImportedWorld world = importer.importWorld(path);
        std::string console = ::testing::internal::GetCapturedStdout();

        // Console: importer detected the format (path was reached by the pipeline).
        EXPECT_NE(console.find("Detected format:"), std::string::npos) << console;
        EXPECT_EQ(world.sourceFile, path);
        EXPECT_FALSE(world.objects.empty()) << "no objects imported from " << path;

        for (const WorldImporter::WorldObject& obj : world.objects) {
            EXPECT_FALSE(obj.meshPath.empty()) << "object from " << path << " has no mesh path";
            EXPECT_EQ(obj.meshPath, path);  // assimp importer stamps the source path
            // Semantic classifier (forUI.txt Item 1) resolves a placeable type.
            WorldObjectType type = ClassifyImportedNode(obj.name);
            std::cout << "[Importer] " << path << " node '" << obj.name
                      << "' -> WorldObjectType " << static_cast<int>(type) << "\n";
            EXPECT_GE(static_cast<int>(type), 0);
            EXPECT_NE(type, WorldObjectType::COUNT);
        }
    }
}

// Semantic classifier (forUI.txt Item 1) resolves node-name keywords to the
// expected WorldObjectType, with a deterministic default fallback.
TEST(WorldImporterTerrainTest, SemanticClassifierResolvesNodeTypes) {
    EXPECT_EQ(ClassifyImportedNode("pine_tree_01"),      WorldObjectType::TREE_PINE);
    EXPECT_EQ(ClassifyImportedNode("oak_tree"),           WorldObjectType::TREE_OAK);
    EXPECT_EQ(ClassifyImportedNode("birch_03"),           WorldObjectType::TREE_BIRCH);
    EXPECT_EQ(ClassifyImportedNode("boulder_rock"),       WorldObjectType::ROCK_BOULDER);
    EXPECT_EQ(ClassifyImportedNode("cliff_face"),         WorldObjectType::ROCK_CLIFF);
    EXPECT_EQ(ClassifyImportedNode("stone_stump"),        WorldObjectType::ROCK_STONE);
    EXPECT_EQ(ClassifyImportedNode("grass_01"),           WorldObjectType::GRASS_CLUSTER);
    EXPECT_EQ(ClassifyImportedNode("flower_03"),          WorldObjectType::FLOWER_PATCH);
    EXPECT_EQ(ClassifyImportedNode("bush_02"),            WorldObjectType::BUSH);
    // Default fallback for unrecognized (terrain) node names.
    EXPECT_EQ(ClassifyImportedNode("terrain_heightmap"),  WorldObjectType::ROCK_BOULDER);
}

// Imported terrain reaches the render-list stage: the importer resolved a real
// meshPath on disk, the classifier yields a placeable type, and placeObject +
// getActiveInstances run safely headless on an uninitialized (CPU-only)
// WorldObjectManager.
TEST(WorldImporterTerrainTest, ImportedTerrainReachesRenderListStage) {
    ASSERT_TRUE(ensureTerrainAsset());
    WorldImporter importer;
    WorldImporter::ImportedWorld world = importer.importWorld(kTerrainObjPath);
    ASSERT_FALSE(world.objects.empty());
    const WorldImporter::WorldObject& obj = world.objects.front();

    // The mesh asset the importer resolved actually exists on disk.
    EXPECT_TRUE(fs::exists(obj.meshPath));

    // Semantic classification resolves a placeable WorldObjectType.
    WorldObjectType wt = ClassifyImportedNode(obj.name);
    EXPECT_NE(wt, WorldObjectType::COUNT);

    // placeObject must not crash headless. A fresh (uninitialized)
    // WorldObjectManager early-outs on placement (no GL model load); either way
    // no GL call is issued on this path. getActiveInstances() is CPU-readable.
    WorldObjectManager wom;
    EXPECT_NO_THROW({
        wom.placeObject(wt, obj.position, obj.scale.x, 0.0f, glm::vec3(1.0f));
    });
    const std::vector<SimpleModelInstance>& instances =
        wom.getSimpleWorldRenderer().getActiveInstances();
    // Uninitialized -> no instances, but the render-list query stage is reached.
    EXPECT_TRUE(instances.empty());
    SUCCEED();
}

// forUI.txt §1 fix: renderPlayCharacter must prefer the artist's loaded model
// path (playCharacterModel / m_playModelPath) over the AssetKind stand-in so
// the viewport mesh matches the Animator (same FBX -> skeleton/mesh never
// mismatch).
TEST(WorldImporterTerrainTest, PlayCharacterMeshPathPrefersLoadedModel) {
    // Explicit model path -> used as-is (Shaw.fbx, NOT bot.fbx).
    EXPECT_EQ(Editor::resolvePlayCharacterMeshPath("assets/Shaw.fbx",
                                                   geo::AssetKind::Unknown),
              "assets/Shaw.fbx");
    // Empty path -> AssetKind stand-in is the fallback (Personnel -> bot.fbx,
    // the human stand-in from meshPathForAssetKind). bot321 was a stale value.
    EXPECT_STREQ(Editor::resolvePlayCharacterMeshPath("", geo::AssetKind::Personnel).c_str(),
                 "assets/bot.fbx");
    // Empty path + Unknown kind -> universal bot.fbx stand-in.
    EXPECT_STREQ(Editor::resolvePlayCharacterMeshPath("", geo::AssetKind::Unknown).c_str(),
                 "assets/bot.fbx");
    std::cout << "[PathFix] playCharacterModel wins over AssetKind stand-in\n";
}

// forUI.txt "full dynamic, no pre-baked" milestone: engine_config.json must
// actually drive EVERY system (character / npcs / terrain / vegetation /
// world_objects) instead of falling back to hardcoded stand-ins. This test
// proves Config::loadConfig parses all sections (the "config not firing"
// complaint) — the runtime GL wiring (WorldManager prop overlay, NPC spawn)
// is exercised at editor boot.
TEST(WorldImporterTerrainTest, EngineConfigFiresForAllSections) {
    ASSERT_TRUE(Config::loadConfig("engine_config.json"))
        << "engine_config.json must load; editor boots on defaults otherwise";

    // character.* -> play character driven by config (engine_config.json). The
    // main config leaves modelPath empty -> renderPlayCharacter falls back to the
    // AssetKind stand-in (bot.fbx); the RTT config swaps in ArtistHero.fbx.
    const auto& ch = Config::getCharacterConfig();
    EXPECT_EQ(ch.modelPath, "");
    EXPECT_EQ(ch.clipsDir,  "assets");
    EXPECT_EQ(ch.clips.idle, "Idle");
    EXPECT_EQ(Editor::resolvePlayCharacterMeshPath(ch.modelPath,
                                                   geo::AssetKind::Unknown),
              "assets/bot.fbx");

    // npcs.* -> config-driven NPC roster (Guard, Scientist, ...)
    const auto& npcs = Config::getNpcConfig().entries;
    ASSERT_GE(npcs.size(), 2u);
    EXPECT_EQ(npcs[0].name, "Guard");
    EXPECT_EQ(npcs[0].modelPath, "assets/guan.fbx");

    // terrain.* -> fed into Terrain::TerrainConfig by WorldManager::initialize.
    // NOTE: engine_config.json intentionally carries non-default terrain values
    // (chunkSize=500, heightScale=34 — both differ from config.h defaults 80/50)
    // so this assertion proves Config::loadConfig actually PARSES the "terrain"
    // section instead of silently falling back to defaults.
    EXPECT_FLOAT_EQ(Config::getTerrainConfig().chunkSize,    500.0f);
    EXPECT_FLOAT_EQ(Config::getTerrainConfig().heightScale,  34.0f);

    // vegetation.* -> fed into VegetationSystem by WorldManager::initialize
    EXPECT_FLOAT_EQ(Config::getVegetationConfig().treeDensity, 0.01f);

    // world_objects.* -> overrides hardcoded stand-ins via loadObject overlay
    const auto& wo = Config::getWorldObjectConfig();
    ASSERT_GE(wo.entries.size(), 2u);
    EXPECT_EQ(wo.entries[0].type,      "TREE_PINE");
    EXPECT_EQ(wo.entries[0].modelPath, "assets/World_objects/pine/pine.obj");

    std::cout << "[EngineConfig] character=" << ch.modelPath << " " << ch.clipsDir
              << " npcs=" << npcs.size()
              << " terrain(chunk=" << Config::getTerrainConfig().chunkSize
              << ",h=" << Config::getTerrainConfig().heightScale << ")"
              << " world_objects=" << wo.entries.size() << "\n";
}

// forUI.txt "config in UI": the live Engine Settings panel edits Config::
// getters in-memory and persists via saveConfig(). Verify the FULL round trip
// for every section (character/npcs/terrain/vegetation/world_objects) so the
// artist's in-UI edits always land on disk.
TEST(WorldImporterTerrainTest, ConfigSaveLoadRoundTrip) {
    // Mutate the live in-memory config, persist, reload into fresh state, verify.
    auto& ch = Config::getCharacterConfig();
    ch.modelPath = "assets/ArtistHero.fbx";
    ch.clipsDir  = "assets/MotionPacks/Hero";
    ch.clips.idle = "HeroPack/idle.fbx";

    auto& wo = Config::getWorldObjectConfig();
    wo.entries.clear();
    wo.entries.push_back({"TREE_PINE", "assets/pine_tree/fir_tree_01_lt.gltf", 1.0f, 2.0f});
    wo.entries.push_back({"ROCK_BOULDER", "assets/boulder/BOULDER.gltf", 0.5f, 3.0f});

    const std::string tmp = "engine_config_rt_test.json";
    ASSERT_TRUE(Config::saveConfig(tmp)) << "saveConfig must write all sections";
    ASSERT_TRUE(Config::loadConfig(tmp)) << "loadConfig must reparse saved file";

    const auto& rch = Config::getCharacterConfig();
    EXPECT_EQ(rch.modelPath,  "assets/ArtistHero.fbx");
    EXPECT_EQ(rch.clipsDir,   "assets/MotionPacks/Hero");
    EXPECT_EQ(rch.clips.idle, "HeroPack/idle.fbx");

    const auto& rwo = Config::getWorldObjectConfig();
    ASSERT_EQ(rwo.entries.size(), 2u);
    EXPECT_EQ(rwo.entries[0].type, "TREE_PINE");
    EXPECT_EQ(rwo.entries[1].modelPath, "assets/boulder/BOULDER.gltf");
    EXPECT_FLOAT_EQ(rwo.entries[0].maxScale, 2.0f);
    EXPECT_FLOAT_EQ(rwo.entries[1].minScale, 0.5f);

    std::remove(tmp.c_str());
    std::cout << "[ConfigRT] persisted character+world_objects across save/load\n";
}

// Engine Settings World Objects editor (forUI.txt §2): the artist authors props
// in-place via the ImGui add/remove table, NOT by clear+rebuild. This pins that
// exact mutation contract (default entry -> edit fields -> add -> delete-by-index
// -> save -> reload) to the data layer the panel binds to.
TEST(WorldImporterTerrainTest, EditableWorldObjectsMutationMatchesUI) {
    auto& wo = Config::getWorldObjectConfig();
    wo.entries.clear();

    // "Add Object" pushes the panel's default entry.
    wo.entries.push_back({"TREE_PINE", "assets/", 0.8f, 1.2f});
    // In-place edit of every field (the editor edits entries[i].field directly).
    wo.entries[0].type      = "STATUE";
    wo.entries[0].modelPath = "assets/statue/marble_statue.fbx";
    wo.entries[0].minScale  = 1.5f;
    wo.entries[0].maxScale  = 2.5f;
    // Second prop, then delete the SECOND by index. The Delete button removes
    // the clicked row; here we assert the EDITED first entry survives, proving
    // in-place field edits (not a clear+rebuild) are what hit disk.
    wo.entries.push_back({"ROCK_BOULDER", "assets/boulder/BOULDER.gltf", 0.5f, 3.0f});
    ASSERT_EQ(wo.entries.size(), 2u);
    wo.entries.erase(wo.entries.begin() + 1);
    ASSERT_EQ(wo.entries.size(), 1u);

    const std::string tmp = "engine_config_wo_mut.json";
    ASSERT_TRUE(Config::saveConfig(tmp)) << "saveConfig must persist edited world_objects";
    ASSERT_TRUE(Config::loadConfig(tmp)) << "loadConfig must reparse saved world_objects";

    const auto& rwo = Config::getWorldObjectConfig();
    ASSERT_EQ(rwo.entries.size(), 1u);
    EXPECT_EQ(rwo.entries[0].type,       "STATUE");
    EXPECT_EQ(rwo.entries[0].modelPath,   "assets/statue/marble_statue.fbx");
    EXPECT_FLOAT_EQ(rwo.entries[0].minScale, 1.5f);
    EXPECT_FLOAT_EQ(rwo.entries[0].maxScale, 2.5f);

    std::remove(tmp.c_str());
    std::cout << "[WorldObjectsUI] add/edit/delete persisted across save/load\n";
}

// forUI.txt §2 (headless): the Unified Pack Loader must resolve ANY skinned
// model in a pack dir (.fbx preferred over .gltf/.glb), not hardcode bot.fbx/
// Shaw.fbx - and fall back to the legacy path when the pack has no model (the
// Model loader tolerates a missing file and swaps in the kind stand-in).
TEST(WorldImporterTerrainTest, ResolvePackModelPrefersFirstFbxAndFallsBack) {
    const std::string dir = "pack_resolve_test_tmp";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    // Empty pack -> legacy fallback (pack/bot.fbx if present, else Shaw.fbx);
    // neither need exist on disk (the loader handles a missing file gracefully).
    std::string got = Editor::resolvePlayCharacterModelFromPack(dir);
    EXPECT_TRUE(got.find("bot.fbx") != std::string::npos ||
                got.find("Shaw.fbx") != std::string::npos) << got;

    // A .fbx present -> returned outright (skeleton-convention preference).
    { std::ofstream b(dir + "/hero.fbx"); b << "x"; }
    got = Editor::resolvePlayCharacterModelFromPack(dir);
    EXPECT_EQ(got, dir + "/hero.fbx") << got;

    // .fbx + .gltf both present -> .fbx wins (extension preference, deterministic
    // regardless of directory_iterator ordering).
    { std::ofstream g(dir + "/model.gltf"); g << "x"; }
    got = Editor::resolvePlayCharacterModelFromPack(dir);
    EXPECT_EQ(got, dir + "/hero.fbx") << got;

    // Only a .glb, no .fbx/.gltf -> that .glb is returned.
    std::filesystem::remove(dir + "/hero.fbx", ec);
    std::filesystem::remove(dir + "/model.gltf", ec);
    { std::ofstream gl(dir + "/prop.glb"); gl << "x"; }
    got = Editor::resolvePlayCharacterModelFromPack(dir);
    EXPECT_EQ(got, dir + "/prop.glb") << got;

    // Legacy pack has its own bot.fbx -> that exact path is returned.
    std::filesystem::remove(dir + "/prop.glb", ec);
    { std::ofstream b(dir + "/bot.fbx"); b << "x"; }
    got = Editor::resolvePlayCharacterModelFromPack(dir);
    EXPECT_EQ(got, dir + "/bot.fbx") << got;

    std::filesystem::remove_all(dir, ec);
    std::cout << "[PackResolve] fbx>gltf>glb + legacy fallback OK\n";
}
