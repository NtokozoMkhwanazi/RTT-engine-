// ============================================================================
// Entity lifetime / dangling-handle tests.
//
// Guards the entity-lifetime liveness validation added to ecs/World.h
// (verify.txt "entity lifetime generation-ID validation"): a destroyed Entity
// must read as invalid and World::getComponent must return nullptr instead of
// silently aliasing the (recycled) id of a new entity, and an INVALID_ENTITY_ID
// handle must be rejected without an out-of-bounds Signature[] lookup.
//
// Harness mirrors tests/test_entity_manager_ops.cpp: uses the global
// g_editor.world() WITHOUT init() (the EntityManager ctor pre-fills the id pool,
// so createEntity/destroyEntity work on an un-initialized world — see the
// EntityManagerOps note). world().destroyEntity() is called directly (not the
// EntityManager::DeleteEntity facade) to avoid UndoRedo/EditorConsole side
// effects across suites. Each case cleans up the entities it creates.
// ============================================================================
#include <gtest/gtest.h>
#include <cstdint>
#include <memory>
#include "editor/editor_state.h"            // g_editor (Editor::Editor) + Editor::world()
#include "ecs/Entity.h"                     // ecs::Entity, ecs::INVALID_ENTITY_ID
#include "ecs/EntityManager.h"              // ecs::EntityManager (drain test)
#include "ecs/components/Components.h"    // ecs::TransformComponent

namespace {
ecs::World& W() { return g_editor.world(); }
} // namespace

TEST(EntityLifecycle, LiveEntityIsAccessible) {
    ecs::Entity e = W().createEntityWithComponents<ecs::TransformComponent>();
    ASSERT_TRUE(e.isValid());
    ASSERT_TRUE(W().valid(e)) << "a freshly-created entity must be valid";

    auto* t = W().getComponent<ecs::TransformComponent>(e);
    ASSERT_NE(t, nullptr);
    t->position = glm::vec3(1.0f, 2.0f, 3.0f);
    EXPECT_EQ(t->position, glm::vec3(1.0f, 2.0f, 3.0f));

    EXPECT_TRUE(W().hasComponent<ecs::TransformComponent>(e));
    EXPECT_NE(W().getComponentArchetype<ecs::TransformComponent>(e), nullptr);

    W().destroyEntity(e);  // keep the shared id pool clean for sibling suites
}

TEST(EntityLifecycle, DestroyedEntityIsInvalidated) {
    ecs::Entity e = W().createEntityWithComponents<ecs::TransformComponent>();
    ASSERT_TRUE(W().valid(e));
    W().destroyEntity(e);

    EXPECT_FALSE(W().valid(e)) << "destroyed entity must be invalid";
    EXPECT_EQ(W().getComponent<ecs::TransformComponent>(e), nullptr);
    EXPECT_FALSE(W().hasComponent<ecs::TransformComponent>(e));
    EXPECT_EQ(W().getComponentArchetype<ecs::TransformComponent>(e), nullptr);

    // Must not assert/crash in a debug build: previously removeComponent forwarded
    // to ComponentManager::remove, which asserts on an absent entity.
    W().removeComponent<ecs::TransformComponent>(e);
    SUCCEED();  // reached => no assertion fired
}

TEST(EntityLifecycle, InvalidHandleIsRejectedWithoutOOB) {
    // INVALID_ENTITY_ID (UINT32_MAX) is never in m_liveEntities -> isAlive() is
    // false, so the World guard short-circuits BEFORE m_signatures[id] (the
    // fixed Signature[10000] array) would be indexed out of bounds.
    static_assert(ecs::INVALID_ENTITY_ID == UINT32_MAX,
                  "the OOB guard relies on INVALID_ENTITY_ID being the max uint32");
    const ecs::Entity bad{};  // id defaults to INVALID_ENTITY_ID (Entity.h:28)
    ASSERT_FALSE(bad.isValid());

    EXPECT_FALSE(W().valid(bad));
    EXPECT_EQ(W().getComponent<ecs::TransformComponent>(bad), nullptr);
    EXPECT_FALSE(W().hasComponent<ecs::TransformComponent>(bad));
    EXPECT_EQ(W().getComponentArchetype<ecs::TransformComponent>(bad), nullptr);

    // destroyEntity early-returns on !isValid(), so destroying a sentinel handle
    // is a no-op (no m_signatures/m_liveEntities mutation).
    W().destroyEntity(bad);
    SUCCEED();
}

// ============================================================================
// Phase B: generation-ID disambiguation of a *recycled* id.
//
// Phase A's id-only isAlive() guard catches a destroyed-but-not-yet-recycled
// handle. It does NOT catch destroy-then-recycle aliasing (the id is live again
// as a new entity). Phase B stamps + bumps a per-slot `gen`; valid() compares
// the handle's gen against the slot's current gen, so a stale handle to the OLD
// occupant is rejected even though the id is now live under a new entity.
// ============================================================================

TEST(EntityLifecycle, GenHandleRejectsStaleGeneration) {
    ecs::Entity e = W().createEntityWithComponents<ecs::TransformComponent>();
    ASSERT_TRUE(e.isValid());
    ASSERT_TRUE(W().valid(e)) << "a fresh gen-0 entity must be valid";
    ASSERT_NE(W().getComponent<ecs::TransformComponent>(e), nullptr);

    // A sibling handle carrying the WRONG generation for a LIVE id must be
    // rejected — this is the recycled-alias case Phase A cannot see.
    const uint8_t wrongGen = static_cast<uint8_t>(e.gen + 1);
    const ecs::Entity stale{e.id, wrongGen};
    ASSERT_TRUE(stale.isValid());             // id is live -> id-only checks pass
    EXPECT_NE(e.id, ecs::INVALID_ENTITY_ID);
    EXPECT_FALSE(W().valid(stale))
        << "a live id with a stale generation must be invalid";
    EXPECT_TRUE(W().valid(e))
        << "the matching-generation handle to the same live id must be valid";

    W().destroyEntity(e);
}

TEST(EntityLifecycle, RecycleDisambiguesGenerations) {
    // Deterministic recycled-id disambiguation on a standalone EntityManager
    // (heap-allocated: m_signatures[10000] ~ 320KB). Draining the free-list to
    // the free-list tail forces the next createEntity to REUSE the destroyed id,
    // so id recycling is deterministic rather than FIFO-dependent.
    auto em = std::make_unique<ecs::EntityManager>();

    ecs::Entity a = em->createEntity();            // id=A, gen=0
    const ecs::EntityID aid = a.id;
    ASSERT_NE(aid, ecs::INVALID_ENTITY_ID);
    ASSERT_EQ(a.gen, 0u);
    ASSERT_TRUE(em->isAlive(aid));                 // a is live

    em->destroyEntity(a);                          // gen[A] -> 1, id A recycled to free-list tail
    ASSERT_NE(em->generation(aid), a.gen)
        << "destroyEntity must bump the slot generation";

    // Drain the free-list so id A reaches the head and is recycled next.
    for (ecs::EntityID i = 0; i < ecs::MAX_ENTITIES - 1; ++i) {
        ecs::Entity z = em->createEntity();
        ASSERT_TRUE(z.isValid());
        ASSERT_FALSE(z.id == aid) << "id A must not be recycled until the drain completes";
    }
    ecs::Entity b = em->createEntity();            // recycles id A, gen=1
    ASSERT_EQ(b.id, aid) << "createEntity must recycle the destroyed id A";
    ASSERT_NE(b.gen, a.gen) << "recycled id must carry a new generation";
    ASSERT_EQ(b.gen, em->generation(aid))
        << "handle gen must equal the slot's current generation";

    // id-only liveness CANNOT distinguish the destroyed a from the live b that
    // now owns id A — this is precisely the alias Phase A cannot close:
    EXPECT_TRUE(em->isAlive(aid)) << "id-only isAlive cannot see the generation swap";
    // and the generation-epoch check (what World::valid uses) CAN:
    EXPECT_NE(a.gen, em->generation(aid)) << "stale gen handle != current slot gen";

    EXPECT_TRUE(em->isAlive(b.id)) << "the reborn handle must be live";
}

// ============================================================================
// Phase B (full): migrate every bare-id reconstruction that reads components
// (editor/ui.cpp inspector, editor_application selectedEntity, undo_redo
// snapshots, blueprint) to either carry full Entity (with gen) or use an
// id-only World::getComponent<T>(EntityID) overload so the gen-aware
// getComponent(Entity) guard does not null the slot. This Session defers that
// migration: valid(Entity) [gen-aware] is the opt-in disambiguation API; the
// hot getComponent/hasComponent/removeComponent guards remain id-only
// (Phase A), so the 102 bare-id reconstruction sites are behaviorally unchanged.
// ============================================================================
