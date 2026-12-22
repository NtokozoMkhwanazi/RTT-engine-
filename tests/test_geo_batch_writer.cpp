// Unit tests for the async batch writer (Todo 6: TimeSeriesDB::recordBatch).
#include <gtest/gtest.h>

#include <vector>

#include "geospatial/TimeSeriesDB.h"

namespace {
TimeSeriesPoint mkPt(uint32_t /*id*/, const std::string& entityId,
                     const std::string& assetKind, double lat = -33.8568,
                     double lon = 151.2153, double alt = 50.0, double t = 1.0) {
    TimeSeriesPoint p;
    p.entityId = entityId;
    p.assetKind = assetKind;
    p.latitude = lat;
    p.longitude = lon;
    p.altitude = alt;
    p.speed = 1.4;
    p.heading = 90.0;
    p.accuracy = 2.0;
    p.timestamp = t;
    return p;
}
} // namespace

// ---- The assetKind tag must reach the InfluxDB line-protocol point ----
TEST(GeoBatchWriter, MakeInfluxPointCarriesAssetKindTag) {
    {
        TimeSeriesPoint p = mkPt(0, "entity_7", "machinery");
        InfluxPoint ip = TimeSeriesDB::makeInfluxPoint(p);
        EXPECT_EQ(ip.measurement, "points");
        EXPECT_EQ(ip.tags.at("entityId"), "entity_7");
        EXPECT_EQ(ip.tags.at("assetKind"), "machinery");
        EXPECT_DOUBLE_EQ(ip.fields["latitude"], -33.8568);
        EXPECT_DOUBLE_EQ(ip.fields["altitude"], 50.0);
    }
    // An unclassified point is tagged "unknown" rather than omitted.
    TimeSeriesPoint q = mkPt(0, "entity_9", "");
    InfluxPoint iq = TimeSeriesDB::makeInfluxPoint(q);
    EXPECT_EQ(iq.tags.at("assetKind"), "unknown");
}

// ---- recordBatch buffers points synchronously (no connection, no dispatch) ----
TEST(GeoBatchWriter, RecordBatchIsBufferedAndRetrievable) {
    TimeSeriesDB db;
    ASSERT_FALSE(db.isInfluxDBConnected());

    int dispatches = 0;
    db.setFlushDispatcher([&](std::function<void()> work) {
        ++dispatches;
        work();  // run synchronously in this test
    });

    std::vector<TimeSeriesPoint> pts = {
        mkPt(1, "truck_1", "machinery", -33.856, 151.215, 48.0, 1.0),
        mkPt(2, "truck_1", "machinery", -33.855, 151.215, 48.5, 2.0),
        mkPt(3, "person_1", "personnel", -33.857, 151.216, 50.0, 3.0),
    };
    db.recordBatch(pts);

    // Buffered in memory, retrievable via trajectory query.
    EXPECT_EQ(db.getTotalPoints(), 3u);
    EXPECT_EQ(dispatches, 0) << "no dispatch while InfluxDB is disconnected";
    const auto traj = db.getTrajectory("truck_1");
    ASSERT_EQ(traj.size(), 2u);
    EXPECT_EQ(traj[0].entityId, "truck_1");
    EXPECT_EQ(traj[0].assetKind, "machinery");
}

// ---- With a (mock-connected) InfluxDB the flush is dispatched off-thread ----
TEST(GeoBatchWriter, RecordBatchDispatchesFlushWhenConnected) {
    TimeSeriesDB db;
    // InfluxDBClient::connect() sets initialized=true (no real server check),
    // so isConnected() becomes true without network access.
    db.initialize("http://127.0.0.1:1", 1, "geospatial");
    ASSERT_TRUE(db.isInfluxDBConnected());

    int dispatches = 0;
    db.setFlushDispatcher([&](std::function<void()> work) {
        ++dispatches;
        // Intentionally do NOT run work(): writePoints would curl-loop on 127.0.0.1:1.
        // We only assert that recordBatch hands the flush off to the dispatcher.
    });

    std::vector<TimeSeriesPoint> pts = {
        mkPt(1, "sensor_1", "sensor", -33.8568, 151.2153, 50.0, 10.0),
        mkPt(2, "sensor_1", "sensor", -33.8569, 151.2154, 50.1, 11.0),
    };
    db.recordBatch(pts);

    EXPECT_EQ(db.getTotalPoints(), 2u);
    EXPECT_EQ(dispatches, 1) << "connected batch should be dispatched (async)";
    // (local db; no clear() needed -- avoids no-op curl queries to the dummy port)
}

// ---- Without a dispatcher, connected recordBatch falls back to sync flush ----
TEST(GeoBatchWriter, RecordBatchSyncFallbackCallsWritePoints) {
    TimeSeriesDB db;
    db.initialize("http://127.0.0.1:1", 1, "geospatial");
    ASSERT_TRUE(db.isInfluxDBConnected());
    // No setFlushDispatcher() -> synchronous writePoints on the caller thread.
    int dispatches = 0;
    (void)dispatches;

    std::vector<TimeSeriesPoint> pts = { mkPt(1, "e_42", "vehicle", 0, 0, 0, 5.0) };
    // writePoints will attempt a curl to 127.0.0.1:1 (refused) and return false;
    // we only assert this path is reached & does not crash/throw.
    EXPECT_NO_THROW(db.recordBatch(pts));
    EXPECT_EQ(db.getTotalPoints(), 1u);
}
