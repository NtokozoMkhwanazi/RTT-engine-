#include <gtest/gtest.h>
#include "editor/ui.h"
#include "editor/editor_state.h"
#include "editor/entity_manager.h"
#include <glm/glm.hpp>

TEST(UIPanelsSafety, OutlinerSurvivesInvalidSelection) {
    Editor::Editor editor;
    editor.setSelectedEntity(999999);
    EntityCache cache;
    // Contract: the call must NOT crash even without an ImGui context.
    // (Selection clearing is the caller's job via EntityManager::ValidateOrClear.)
    ecs::EntityID sel = editor.selectedEntity();
    UI::RenderOutlinerPanel(sel, cache);
    SUCCEED();
}

TEST(UIPanelsSafety, DetailsPanelSurvivesInvalidSelection) {
    Editor::Editor editor;
    editor.setSelectedEntity(999999);
    ecs::EntityID sel = editor.selectedEntity();
    UI::RenderDetailsPanel(editor.world(), sel);
    SUCCEED();
}

TEST(UIPanelsSafety, StatusBarWithInvalidSelectionDoesNotCrash) {
    Editor::Editor editor;
    editor.setSelectedEntity(999999);
    glm::vec3 dummyPos(0, 10, 20);
    glm::vec3 dummyTarget(0, 0, 0);
    // Contract: the new signature takes editor + camera pointers (nullable).
    // Must NOT crash even without an ImGui context.
    UI::RenderStatusBar(editor, 0, ecs::INVALID_ENTITY_ID, 60.0f,
                        false, false, 1920, 1080,
                        &dummyPos, &dummyTarget, "Free");
    SUCCEED();
}
