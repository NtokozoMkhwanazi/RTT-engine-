// Unit tests for the AssetKind -> render mesh mapping (Todo 7).
// GL-free: only depends on geo::AssetKind (via GeoAPI.h) + the mapping helper.
#include <gtest/gtest.h>

#include <string>

#include "editor/AssetKindMesh.h"

TEST(GeoAssetMesh, MapsEveryKindToAPath) {
    EXPECT_STREQ(Editor::meshPathForAssetKind(geo::AssetKind::Personnel),      "assets/bot.fbx");
    EXPECT_STREQ(Editor::meshPathForAssetKind(geo::AssetKind::HeavyMachinery), "assets/excavator.fbx");
    EXPECT_STREQ(Editor::meshPathForAssetKind(geo::AssetKind::LightVehicle),   "assets/utility_car.fbx");
    EXPECT_STREQ(Editor::meshPathForAssetKind(geo::AssetKind::StaticSensor),   "assets/sensor_node.fbx");
    EXPECT_STREQ(Editor::meshPathForAssetKind(geo::AssetKind::Unknown),        "assets/bot.fbx");
}

TEST(GeoAssetMesh, FallbackAlwaysRendersHuman) {
    EXPECT_STREQ(Editor::fallbackMeshPath(), "assets/bot.fbx");
    EXPECT_STRNE(Editor::meshPathForAssetKind(geo::AssetKind::HeavyMachinery),
                                  Editor::fallbackMeshPath());
}
