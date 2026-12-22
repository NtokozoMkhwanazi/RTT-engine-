// Unit tests for the web-dashboard enrichment (Todo 7: web enrich).
// Verifies that the engine's under-the-hood activity - the live walker
// trajectory and the geofence proximity alerts - is actually surfaced on the
// /feed JSON that the dashboard polls.
#include <gtest/gtest.h>

#include <string>

#include "geospatial/GeoAPI.h"
#include "geospatial/GeoHTTPServer.h"

namespace {
// GPSFix lives in the global namespace (GPSTracker.h).
GPSFix validFix(double lat, double lon, double t = 0.0) {
    GPSFix f;
    f.latitude = lat; f.longitude = lon; f.altitude = 50.0; f.speed = 1.4;
    f.heading = 246.0; f.horizontalAccuracy = 2.0; f.verticalAccuracy = 2.0;
    f.timestamp = t; f.satelliteCount = 8; f.isValid = true;
    return f;
}
geo::GeoStats emptyStats() {
    geo::GeoStats st{};
    st.trackedEntityCount = 0; st.totalPointsStored = 0;
    st.ingestionRate = 0.0; st.lastUpdateTime = 0.0;
    return st;
}
int countTrajectoryPoints(const std::string& j) {
    int n = 0; size_t pos = 0;
    while ((pos = j.find("\"lat\":", pos)) != std::string::npos) { ++n; pos += 5; }
    return n;
}
} // namespace

TEST(GeoDashboardLive, EmitsTrajectoryAndAlertsKeys) {
    geo::GeoAPI api;
    const std::string j = api.buildFeedJson();
    EXPECT_NE(j.find("\"trajectory\":[]"), std::string::npos);
    EXPECT_NE(j.find("\"alerts\":[]"), std::string::npos);
}

TEST(GeoDashboardLive, TrajectorySurfacedFromSyncFrom) {
    geo::GeoAPI api;
    api.syncFrom(validFix(-33.856, 151.215, 100.0), {}, emptyStats());
    api.syncFrom(validFix(-33.855, 151.216, 101.0), {}, emptyStats());
    const std::string j = api.buildFeedJson();
    EXPECT_NE(j.find("\"trajectory\":["), std::string::npos);
    EXPECT_EQ(countTrajectoryPoints(j), 2);            // both walker fixes surfaced
    EXPECT_NE(j.find("\"lat\":-33.856"), std::string::npos);
    EXPECT_NE(j.find("\"lat\":-33.855"), std::string::npos);
}

TEST(GeoDashboardLive, AlertsSurfacedViaRecordAlert) {
    geo::GeoAPI api;
    EXPECT_NE(api.buildFeedJson().find("\"alerts\":[]"), std::string::npos);  // none initially
    geo::LiveAlert a{};
    a.entityA = 11; a.entityB = 22;
    a.kindA = geo::AssetKind::Personnel;
    a.kindB = geo::AssetKind::HeavyMachinery;
    a.distanceMeters = 12.0; a.horizontalMeters = 12.0; a.verticalDeltaM = 0.0;
    a.timestamp = 100.0; a.level = 2;
    a.message = "GEO SAFETY: personnel 11 within 12m of machinery 22 [CRITICAL]";
    api.recordAlert(a);
    const std::string j = api.buildFeedJson();
    EXPECT_NE(j.find("\"alerts\":["), std::string::npos);
    EXPECT_NE(j.find("\"entityA\":11"), std::string::npos);
    EXPECT_NE(j.find("\"entityB\":22"), std::string::npos);
    EXPECT_NE(j.find("\"level\":2"), std::string::npos);
    EXPECT_NE(j.find(std::string("\"kindA\":\"") + geo::AssetKindToString(geo::AssetKind::Personnel) + "\""),
              std::string::npos);
    EXPECT_NE(j.find("within 12m"), std::string::npos);
}

TEST(GeoDashboardLive, TrajectoryRingCapsAtMax) {
    geo::GeoAPI api;
    // The live trajectory is a bounded ring; flooding well past the cap must not
    // grow it without bound (the canvas shouldn't receive a 10k-element array).
    for (int i = 0; i < 600; ++i) {
        api.syncFrom(validFix(-33.0 - i * 0.001, 151.0, (double)i), {}, emptyStats());
    }
    const std::string j = api.buildFeedJson();
    EXPECT_EQ(countTrajectoryPoints(j), 500);   // kMaxLiveTrajectory
}

TEST(GeoDashboardLive, PredictionsSurfacedOnFeed) {
    // Todo 9/10: the 3D Kalman is driven live, so /feed must expose a
    // predictions[] array (each point with altitude/confidence/uncertainty) so
    // the dashboard can draw a cone instead of a bare dot.
    geo::GeoAPI api;
    api.initialize(-33.856, 151.215, 50.0);
    api.syncFrom(validFix(-33.856, 151.215, 100.0), {}, emptyStats());
    api.syncFrom(validFix(-33.855, 151.216, 101.0), {}, emptyStats());
    api.syncFrom(validFix(-33.854, 151.217, 102.0), {}, emptyStats());
    api.updatePredictions();                       // feeds fixes + refreshes cache
    const std::string j = api.buildFeedJson();
    EXPECT_NE(j.find("\"predictions\":["), std::string::npos);
    EXPECT_NE(j.find("\"altitude\":"), std::string::npos);
    EXPECT_NE(j.find("\"confidence\":"), std::string::npos);
    EXPECT_NE(j.find("\"uncertaintyRadius\":"), std::string::npos);
    // predictions[] should be non-empty (one confidence per predicted point).
    int confCount = 0; size_t pos = 0;
    while ((pos = j.find("\"confidence\":", pos)) != std::string::npos) { ++confCount; pos += 12; }
    EXPECT_GT(confCount, 0);
}

TEST(GeoDashboardLive, DescriptivePredictionUi) {
    // The canvas must EXPLAIN the dot for a non-technical viewer: a labelled
    // "You are here" marker + heading arrow, an "Observed path" label, a
    // prediction-cone legend, and a "Predicted Next Fix" card.
    const std::string page = geo::GeoHTTPServer::DefaultPage();
    EXPECT_NE(page.find("Predicted Next Fix"), std::string::npos);
    EXPECT_NE(page.find("You are here"), std::string::npos);
    EXPECT_NE(page.find("Observed path"), std::string::npos);
    EXPECT_NE(page.find("prediction cone"), std::string::npos);
    EXPECT_NE(page.find("Waiting for sensor data"), std::string::npos);
}
