// Unit tests for the 3D Kalman upgrade (Todos 9-10).
// Verifies vertical-climb tracking in the filter itself and that altitude
// flows end-to-end: addObservation(lat,lon,alt) -> geoToLocal3D -> kalman3D
// -> predictWithKalman -> PredictedState::altitude.
#include <gtest/gtest.h>

#include <cmath>

#include "geospatial/PredictiveModel.h"

TEST(GeoKalman3D, Kalman3DPropagatesVerticalClimb) {
    KalmanFilter3D k;
    k.init(0, 0, 0, 0, 0, 5.0);   // z=0, vz=+5 m/s (climbing)
    k.update(0, 0, 0);            // observe origin
    k.predict(10.0);              // 10 s of climb -> z += 5*10
    double x, y, z, vx, vy, vz;
    k.getState(x, y, z, vx, vy, vz);
    EXPECT_NEAR(z, 50.0, 1.0);    // climbed 5 m/s * 10 s
    EXPECT_NEAR(vz, 5.0, 1e-9);   // vertical velocity preserved (not observed)
    EXPECT_NEAR(x, 0.0, 1e-6);    // horizontal stayed put (no climb leakage)
}

TEST(GeoKalman3D, Kalman3DUpdatesOnAltitudeObservation) {
    KalmanFilter3D k;
    k.init(0, 0, 0);
    k.update(0, 0, 30.0);         // observe z=30
    double x, y, z, vx, vy, vz;
    k.getState(x, y, z, vx, vy, vz);
    EXPECT_NEAR(z, 30.0, 5.0);    // pulled toward the measurement (within noise)
}

TEST(GeoKalman3D, AddObservationFeedsAltitudeEndToEnd) {
    PredictiveModel m;
    m.initialize(-33.0, 151.0, 100.0);   // originAlt = 100 m
    // Observe the twin climbing 100 -> 200 m over two samples.
    m.addObservation(-33.0, 151.0, 1.0, 0.0, 0.0, 100.0);
    m.addObservation(-33.0, 151.0, 2.0, 0.0, 0.0, 200.0);
    const auto preds = m.predictTrajectory(2.0, 10.0, 5);
    ASSERT_FALSE(preds.empty());
    // Altitude flowed all the way through: the prediction reflects the 200m
    // observation. Under the old 2D filter (no Z channel) altitude was always 0.
    EXPECT_GT(preds.back().altitude, 150.0);
}

TEST(GeoKalman3DPrediction, PredictsForwardAlongHeading) {
    PredictiveModel m;
    m.initialize(-33.0, 151.0, 100.0);
    // Walk south-east at ~1 m/s (lat decreasing, lon increasing) for 6 s.
    for (int i = 0; i < 6; ++i) {
        m.addObservation(-33.0 - 0.00001 * i, 151.0 + 0.00001 * i,
                         1.0 + i, 1.4, 135.0, 100.0);
    }
    const auto preds = m.predictTrajectory(6.0, 20.0, 10);
    ASSERT_FALSE(preds.empty());
    // Predictions must EXTRAPOLATE forward (not collapse to a point):
    // later samples are further south + further east than the first one.
    EXPECT_LT(preds.back().latitude, preds.front().latitude);
    EXPECT_GT(preds.back().longitude, preds.front().longitude);
    // The cone widens with time (uncertainty grows).
    EXPECT_GT(preds.back().uncertaintyRadius, preds.front().uncertaintyRadius);
    EXPECT_GT(preds.back().confidence, 0.0);   // still a meaningful read-out
}
