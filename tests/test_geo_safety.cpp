// Unit tests for SafetyGeofenceSystem (Todo 5: Proximity Geofencing).
// Exercises the safety-concentric distance logic, the per-pair cooldown and
// the Personnel<->HeavyMachinery classification without dragging in the
// editor console (AlertSink is a std::function).
#include <gtest/gtest.h>

#include <vector>

#include "geospatial/SafetyGeofenceSystem.h"

namespace {
geo::EntitySnapshot mk(uint32_t id, geo::AssetKind kind, double lat, double lon,
                       double alt = 50.0, double timestamp = 100.0) {
    geo::EntitySnapshot s{};
    s.id = id;
    s.kind = kind;
    s.latitude = lat;
    s.longitude = lon;
    s.altitude = alt;
    s.speed = 0.0;
    s.heading = 0.0;
    s.accuracy = 0.0;
    s.timestamp = timestamp;
    s.isValid = true;
    return s;
}

// ~111.139 km per degree latitude; used to step positions by metres.
constexpr double DEG_PER_METER_LAT = 1.0 / 111139.0;
} // namespace

TEST(GeoSafetyGeofence, FiresWhenPersonnelWithin15mOfMachinery) {
    geo::SafetyGeofenceSystem fence;
    int calls = 0;
    fence.setAlertSink([&](const auto&) { ++calls; });
    fence.setSafetyRadiusMeters(15.0f);
    fence.setPairCooldownSeconds(0.0);

    const double lat0 = -33.8568, lon0 = 151.2153;
    // ~10m north -> inside the 15 m concentric cylinder.
    const double d = 10.0 * DEG_PER_METER_LAT;
    std::vector<geo::EntitySnapshot> snaps = {
        mk(1, geo::AssetKind::HeavyMachinery, lat0, lon0),
        mk(2, geo::AssetKind::Personnel, lat0 + d, lon0),
    };
    EXPECT_EQ(1u, fence.checkMineSafetyConcentric(snaps, 1.0));
    EXPECT_EQ(1, calls);
    ASSERT_EQ(1u, fence.recentAlerts().size());
    EXPECT_LT(fence.recentAlerts()[0].horizontalMeters, 15.0);
}

TEST(GeoSafetyGeofence, SilentBeyondRadius) {
    geo::SafetyGeofenceSystem fence;
    int calls = 0;
    fence.setAlertSink([&](const auto&) { ++calls; });
    fence.setSafetyRadiusMeters(15.0f);
    fence.setPairCooldownSeconds(0.0);

    const double lat0 = -33.8568, lon0 = 151.2153;
    const double d = 50.0 * DEG_PER_METER_LAT;  // ~50 m, outside 15 m
    std::vector<geo::EntitySnapshot> snaps = {
        mk(1, geo::AssetKind::HeavyMachinery, lat0, lon0),
        mk(2, geo::AssetKind::Personnel, lat0 + d, lon0),
    };
    EXPECT_EQ(0u, fence.checkMineSafetyConcentric(snaps, 1.0));
    EXPECT_EQ(0, calls);
}

TEST(GeoSafetyGeofence, PerPairCooldownSuppressesRepeat) {
    geo::SafetyGeofenceSystem fence;
    int calls = 0;
    fence.setAlertSink([&](const auto&) { ++calls; });
    fence.setSafetyRadiusMeters(15.0f);
    fence.setPairCooldownSeconds(1.0);

    const double lat0 = -33.8568, lon0 = 151.2153;
    const double d = 5.0 * DEG_PER_METER_LAT;  // ~5 m
    std::vector<geo::EntitySnapshot> snaps = {
        mk(1, geo::AssetKind::HeavyMachinery, lat0, lon0),
        mk(2, geo::AssetKind::Personnel, lat0 + d, lon0),
    };
    EXPECT_EQ(1u, fence.checkMineSafetyConcentric(snaps, 0.0));
    EXPECT_EQ(1, calls);
    // Within the 1 s cooldown -> suppressed.
    EXPECT_EQ(0u, fence.checkMineSafetyConcentric(snaps, 0.5));
    EXPECT_EQ(1, calls);
    // After the cooldown elapses -> fires again.
    EXPECT_EQ(1u, fence.checkMineSafetyConcentric(snaps, 2.0));
    EXPECT_EQ(2, calls);
}

TEST(GeoSafetyGeofence, IgnoresSameKindPair) {
    geo::SafetyGeofenceSystem fence;
    int calls = 0;
    fence.setAlertSink([&](const auto&) { ++calls; });
    fence.setSafetyRadiusMeters(15.0f);
    fence.setPairCooldownSeconds(0.0);

    const double lat0 = -33.8568, lon0 = 151.2153;
    const double d = 5.0 * DEG_PER_METER_LAT;
    std::vector<geo::EntitySnapshot> snaps = {
        mk(1, geo::AssetKind::Personnel, lat0, lon0),
        mk(2, geo::AssetKind::Personnel, lat0 + d, lon0),
    };
    EXPECT_EQ(0u, fence.checkMineSafetyConcentric(snaps, 1.0));
    EXPECT_EQ(0, calls);
}

TEST(GeoSafetyGeofence, HaversineOneDegreeLatitudeIsApprox111km) {
    // Sanity check on the distance primitive the geofence relies on.
    const double d = GeospatialConverter::haversineDistance(-33.0, 0.0, -34.0, 0.0);
    EXPECT_GT(d, 100000.0);
    EXPECT_LT(d, 112000.0);
}

TEST(GeoSafetyGeofence, EvacuationEscapeBearingPointsAwayFromMachinery) {
    // Personnel 10 m NORTH of machinery (inside the 15 m cylinder).
    // The inbound bearing personnel->machinery is due South (180 deg); its
    // reciprocal evacuation heading must be due North (~0 deg), and stepping
    // one safety radius along it must clear the cylinder.
    geo::SafetyGeofenceSystem fence;
    geo::SafetyGeofenceSystem::ProximityAlert captured{};
    fence.setAlertSink([&](const geo::SafetyGeofenceSystem::ProximityAlert& a) {
        captured = a;
    });
    fence.setSafetyRadiusMeters(15.0f);
    fence.setPairCooldownSeconds(0.0);

    const double lat0 = -33.8568, lon0 = 151.2153;
    const double d = 10.0 * DEG_PER_METER_LAT;  // 10 m north
    std::vector<geo::EntitySnapshot> snaps = {
        mk(1, geo::AssetKind::HeavyMachinery, lat0, lon0),
        mk(2, geo::AssetKind::Personnel,    lat0 + d, lon0),
    };
    ASSERT_EQ(1u, fence.checkMineSafetyConcentric(snaps, 1.0));
    ASSERT_TRUE(fence.recentAlerts().size() == 1);

    const auto& a = captured;
    EXPECT_EQ(a.entityA, 2u);  // personnel id
    EXPECT_EQ(a.entityB, 1u);  // machinery id
    // Reciprocal of due-South inbound == due-North evacuation.
    EXPECT_NEAR(a.escapeBearingDeg, 0.0, 1.0);
    // Target moved NORTH (away), past the cylinder edge.
    EXPECT_GT(a.evacLatitude, snaps[1].latitude);
    // The evacuation point must lie OUTSIDE the safety cylinder.
    const double evacDistFromMach = GeospatialConverter::haversineDistance(
        lat0, lon0, a.evacLatitude, a.evacLongitude);
    EXPECT_GE(evacDistFromMach, 15.0);
    EXPECT_NEAR(a.evacuationDistance, 15.0, 1e-6);
    EXPECT_DOUBLE_EQ(a.evacAltitude, snaps[1].altitude);  // follows the crew
}

TEST(GeoSafetyGeofence, EvacuationEscapeBearingEastWestCase) {
    // Personnel 10 m EAST of machinery. Inbound personnel->machinery is West
    // (270 deg); reciprocal evacuation heading must be East (~90 deg), and the
    // target must step eastward (increasing longitude).
    geo::SafetyGeofenceSystem fence;
    geo::SafetyGeofenceSystem::ProximityAlert captured{};
    fence.setAlertSink([&](const auto& a) { captured = a; });
    fence.setSafetyRadiusMeters(15.0f);
    fence.setPairCooldownSeconds(0.0);

    const double lat0 = -33.8568, lon0 = 151.2153;
    const double dlon = 10.0 / (111000.0 * std::cos(lat0 * M_PI / 180.0));  // 10 m east
    std::vector<geo::EntitySnapshot> snaps = {
        mk(1, geo::AssetKind::HeavyMachinery, lat0, lon0),
        mk(2, geo::AssetKind::Personnel,    lat0, lon0 + dlon),
    };
    ASSERT_EQ(1u, fence.checkMineSafetyConcentric(snaps, 1.0));
    const auto& a = captured;
    EXPECT_NEAR(a.escapeBearingDeg, 90.0, 1.0);
    EXPECT_GT(a.evacLongitude, snaps[1].longitude);
    const double evacDistFromMach = GeospatialConverter::haversineDistance(
        lat0, lon0, a.evacLatitude, a.evacLongitude);
    EXPECT_GE(evacDistFromMach, 15.0);
}
