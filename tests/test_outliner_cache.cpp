// Outliner entity-cache pruning.
//
// The Scene Outliner draws from a cached flat list of entity rows and only
// rebuilds it on a dirty flag. A row whose entity was destroyed without the
// flag being set lingered for a frame, and because a dead row submitted no
// ImGui item, ImGuiListClipper aborted with "Failed to calculate item height!"
// (IM_ASSERT_USER_ERROR -> abort/SIGABRT) whenever such a row was first in its
// visible range. UI::PruneDeadEntityCache removes those rows in the same frame.
//
// These tests exercise the compaction with an injected liveness predicate, so
// they need no ECS world / ImGui context.

#include <gtest/gtest.h>

#include <cstdio>   // std::snprintf

#include "ui_cache.h"

namespace {

EntityCache::Entry MakeEntry(ecs::EntityID id, const char* name) {
    EntityCache::Entry e;
    e.id = id;
    e.kind = EntityCache::Kind::Mesh;
    std::snprintf(e.name, sizeof(e.name), "%s", name);
    return e;
}

} // namespace

TEST(OutlinerCache, PruneRemovesDeadRowsAndKeepsOrder) {
    EntityCache cache;
    cache.entries = { MakeEntry(1, "alive-a"), MakeEntry(2, "dead"),
                      MakeEntry(3, "alive-b"), MakeEntry(4, "dead"),
                      MakeEntry(5, "alive-c") };
    cache.dirty = false;
    ecs::EntityID selected = ecs::INVALID_ENTITY_ID;

    const std::size_t removed = UI::PruneDeadEntityCache(
        cache, selected, [](ecs::EntityID id) { return id == 1 || id == 3 || id == 5; });

    EXPECT_EQ(removed, 2u);
    ASSERT_EQ(cache.entries.size(), 3u);
    EXPECT_EQ(cache.entries[0].id, 1u);
    EXPECT_EQ(cache.entries[1].id, 3u);
    EXPECT_EQ(cache.entries[2].id, 5u);
    // Names travel with their rows through the in-place compaction.
    EXPECT_STREQ(cache.entries[0].name, "alive-a");
    EXPECT_STREQ(cache.entries[2].name, "alive-c");
}

TEST(OutlinerCache, PruneClearsSelectionPointingAtPrunedRow) {
    EntityCache cache;
    cache.entries = { MakeEntry(7, "dead"), MakeEntry(8, "alive") };
    ecs::EntityID selected = 7;

    UI::PruneDeadEntityCache(cache, selected,
                             [](ecs::EntityID id) { return id == 8; });

    EXPECT_EQ(selected, ecs::INVALID_ENTITY_ID);
    ASSERT_EQ(cache.entries.size(), 1u);
    EXPECT_EQ(cache.entries[0].id, 8u);
}

TEST(OutlinerCache, PruneKeepsSelectionOfALiveRow) {
    EntityCache cache;
    cache.entries = { MakeEntry(11, "dead"), MakeEntry(12, "selected") };
    ecs::EntityID selected = 12;

    UI::PruneDeadEntityCache(cache, selected,
                             [](ecs::EntityID id) { return id == 12; });

    EXPECT_EQ(selected, 12u);
    ASSERT_EQ(cache.entries.size(), 1u);
    EXPECT_EQ(cache.entries[0].id, 12u);
}

TEST(OutlinerCache, PruneOnEmptyOrFullyLiveCacheIsANoOp) {
    EntityCache empty;
    ecs::EntityID selected = ecs::INVALID_ENTITY_ID;
    EXPECT_EQ(UI::PruneDeadEntityCache(empty, selected,
                                       [](ecs::EntityID) { return false; }), 0u);
    EXPECT_TRUE(empty.entries.empty());

    EntityCache live;
    live.entries = { MakeEntry(21, "a"), MakeEntry(22, "b") };
    EXPECT_EQ(UI::PruneDeadEntityCache(live, selected,
                                       [](ecs::EntityID) { return true; }), 0u);
    EXPECT_EQ(live.entries.size(), 2u);
    EXPECT_EQ(live.entries[1].id, 22u);
}

TEST(OutlinerCache, PruneRemovingEveryRowLeavesAnEmptyList) {
    // This is the exact shape of the crash: every row in the clip range was
    // stale. After pruning the clipper is begun with 0 items and never aborts.
    EntityCache cache;
    cache.entries = { MakeEntry(31, "dead"), MakeEntry(32, "dead") };
    ecs::EntityID selected = 31;

    const std::size_t removed = UI::PruneDeadEntityCache(
        cache, selected, [](ecs::EntityID) { return false; });

    EXPECT_EQ(removed, 2u);
    EXPECT_TRUE(cache.entries.empty());
    EXPECT_EQ(selected, ecs::INVALID_ENTITY_ID);
}
