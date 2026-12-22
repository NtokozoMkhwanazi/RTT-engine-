// Unit tests for AssetKind twin tracking (Task 2: tie outliner-created entities
// into the geospatial pipeline). A registered GeospatialComponent carrying an
// AssetKind must surface through getEntitySnapshots().kind so the dashboard
// physics[] panel colors the twin correctly (not "unknown").
#include <gtest/gtest.h>

#include "ecs/systems/GeospatialSystem.h"
#include "ecs/components/GeospatialComponent.h"
#include "ecs/components/TransformComponent.h"
#include "ecs/components/PredictionComponent.h"

TEST(GeoTwinTracking, RegisteredTwinSnapshotCarriesAssetKind) {
    // Note: deliberately NOT calling initialize() - that loads the tflite
    // predictor which is unavailable here; registerEntity/snapshot do not need it.
    ecs::GeospatialSystem sys;
    const ecs::EntityID id = 42;

    ecs::GeospatialComponent geo(-33.8568, 151.2153, 50.0);
    geo.assetKind = static_cast<int>(geo::AssetKind::HeavyMachinery);
    ecs::TransformComponent tr;
    ecs::PredictionComponent pc;

    sys.registerEntity(id, &geo, &tr, &pc);

    const auto snaps = sys.getEntitySnapshots();
    ASSERT_EQ(snaps.size(), 1u);
    EXPECT_EQ(snaps[0].kind, geo::AssetKind::HeavyMachinery);
    EXPECT_NE(snaps[0].kind, geo::AssetKind::Unknown);
    EXPECT_TRUE(snaps[0].isValid);
    EXPECT_NEAR(snaps[0].latitude, -33.8568, 1e-9);
    EXPECT_NEAR(snaps[0].longitude, 151.2153, 1e-9);
    EXPECT_NEAR(snaps[0].altitude, 50.0, 1e-9);
}

TEST(GeoTwinTracking, UnregisteredTwinHasNoSnapshot) {
    ecs::GeospatialSystem sys;
    ecs::GeospatialComponent geo(-33.0, 151.0, 50.0);
    ecs::TransformComponent tr;
    const auto snaps = sys.getEntitySnapshots();   // nothing registered
    EXPECT_TRUE(snaps.empty());
}
