/**
 * Scene Manager - Async Scene Load Tests
 *
 * Verifies the engine-layer async scene open (SceneManager::LoadScene): when
 * Editor::uiState.sceneLoadAsync.active is set, the heavy model parse + texture
 * decode are dispatched to the bounded JobSystem worker pool and the GL upload
 * (CreateFromAsync + registerModel + ModelHandle attach) is deferred to
 * SceneManager::CommitSceneModelLoads() (called per-frame by the editor) instead
 * of running synchronously on the main thread.
 *
 * The CPU Assimp parse is GL-free, so this test pumps the worker and confirms
 * the entity's ModelComponent handle is STILL invalid after the parse finishes —
 * proving the GL commit was deferred (a synchronous load() of the same asset
 * would have produced a valid, registered handle immediately).
 */

#include <gtest/gtest.h>

#include <filesystem>
#include <string>

#include "../editor/scene_manager.h"
#include "../editor/editor_state.h"          // g_editor, SceneLoadAsyncState
#include "../ecs/ECS.h"
#include "../ecs/components/Components.h"
#include "../ecs/components/ModelComponent.h"
#include "../modelSystem/Model.h"           // Model::LoadModelData (worker entry)

namespace {
constexpr const char* kScene = "/tmp/rtt_scene_async_defer_test.json";
}  // namespace

TEST(SceneManager, AsyncSceneLoadDefersModelLoadWhenActive) {
    const std::string kAsset = "assets/bot321.fbx";
    ASSERT_TRUE(std::filesystem::exists(kAsset))
        << "bot321.fbx is required for the async scene-load test";

    // Author a 1-prop scene on disk.
    {
        ecs::World w;
        w.init();
        auto e = w.createEntityWithComponents<ecs::TransformComponent,
                                              ecs::NameComponent,
                                              ecs::ModelComponent>();
        ASSERT_TRUE(e.isValid());
        if (auto* n = w.getComponent<ecs::NameComponent>(e)) n->setName("AsyncProp");
        if (auto* m = w.getComponent<ecs::ModelComponent>(e)) m->setModelPath(kAsset);
        ASSERT_TRUE(SceneManager::SaveScene(kScene, w));
    }

    // Opt into the async scene-load path (the sync boot path is untouched).
    auto& sla = g_editor.uiState.sceneLoadAsync;
    sla.active    = true;
    sla.isLoading = true;
    sla.requests.clear();
    sla.totalIssued = 0;

    ecs::World w2;
    w2.init();
    ASSERT_TRUE(SceneManager::LoadScene(kScene, w2));

    // Deferral invariants: a parse request was enqueued on the worker pool
    // (totalIssued), and the entity's handle was NOT loaded synchronously. A
    // synchronous load() of bot321.fbx would register a valid handle inline.
    EXPECT_EQ(sla.requests.size(), 1u) << "active=true must enqueue a deferred parse";
    EXPECT_EQ(sla.totalIssued, 1u);

    auto expectHandleInvalid = [&w2]() {
        bool found = false;
        w2.forEach<ecs::TransformComponent, ecs::NameComponent>(
            [&](ecs::EntityID id, ecs::TransformComponent&, ecs::NameComponent& n) {
                if (std::string(n.name) == "AsyncProp") {
                    found = true;
                    auto* m = w2.getComponentArchetype<ecs::ModelComponent>(id);
                    ASSERT_NE(m, nullptr);
                    EXPECT_FALSE(m->modelHandle.isValid())
                        << "sync load() must be bypassed while sceneLoadAsync.active is set";
                }
            });
        EXPECT_TRUE(found) << "restored entity must exist with its ModelComponent";
    };
    expectHandleInvalid();

    // Let the worker finish the (GL-free) Assimp parse + texture decode. The
    // handle must STILL be invalid: the GL upload only runs in
    // CommitSceneModelLoads(), which the editor drives per-frame and which we do
    // NOT pump here — so an unfinished parse can't leak into a GL commit.
    ASSERT_EQ(sla.requests.size(), 1u);
    sla.requests.front().dataFuture.wait();
    EXPECT_EQ(sla.requests.size(), 1u) << "commit not pumped -> request still pending";
    expectHandleInvalid();

    // Tear down: reset global state so subsequent SceneManager tests use the
    // synchronous path. The worker has already satisfied its promise (we
    // waited), so dropping the deque + future here is safe (no dangling writes).
    sla.active    = false;
    sla.isLoading = false;
    sla.requests.clear();
    sla.totalIssued = 0;
    std::remove(kScene);
}
