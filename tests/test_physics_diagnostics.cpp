/**
 * Physics diagnostics tests.
 *
 * Checks the built-in self-diagnostic layer: tunneling detection, CCD stops
 * for box/sphere/capsule and terrain, state checks (NaN, bad mass), the
 * persistent issue log and the debug report export.
 */

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>

#include "../physicsSystem/Physics.h"

namespace {

bool hasIssueCode(const PhysicsWorld& w, const char* code) {
    for (const auto& i : w.issueLog) {
        if (i.code == code) return true;
    }
    return false;
}

RigidBody makeStaticWall(float x) {
    RigidBody wall(glm::vec3(x, 0.0f, 0.0f), glm::vec3(0.1f, 6.0f, 6.0f), 0.0f, true, ColliderType::BOX);
    wall.layer = LAYER_STATIC;
    return wall;
}

PhysicsWorld makeFlatWorld() {
    PhysicsWorld w;
    w.floor.enabled = false;
    w.gravity = glm::vec3(0.0f);
    return w;
}

} // namespace

TEST(PhysicsDiagnostics, FastNonCcdBox_TunnelsAndLogsError) {
    PhysicsWorld w = makeFlatWorld();
    w.addBody(makeStaticWall(0.0f));
    RigidBody fast(glm::vec3(-5.0f, 0.0f, 0.0f), glm::vec3(0.5f), 1.0f, false, ColliderType::BOX);
    fast.velocity = glm::vec3(2000.0f, 0.0f, 0.0f);
    fast.useGravity = false;
    fast.useContinuousCollisionDetection = false;
    w.addBody(fast);

    w.step(1.0f / 60.0f);

    EXPECT_GT(w.tunnelEventCount, 0);
    EXPECT_GT(w.tunnelSuspectCount, 0);
    EXPECT_TRUE(hasIssueCode(w, "TUNNELED"));
    EXPECT_FALSE(w.debugTunnels.empty());
    bool sawCrossed = false;
    for (const auto& td : w.debugTunnels) if (td.crossed) sawCrossed = true;
    EXPECT_TRUE(sawCrossed);
}

TEST(PhysicsDiagnostics, CcdBox_StopsAtThinWall) {
    PhysicsWorld w = makeFlatWorld();
    w.addBody(makeStaticWall(0.0f));
    RigidBody fast(glm::vec3(-5.0f, 0.0f, 0.0f), glm::vec3(0.5f), 1.0f, false, ColliderType::BOX);
    fast.velocity = glm::vec3(2000.0f, 0.0f, 0.0f);
    fast.useGravity = false;
    fast.useContinuousCollisionDetection = true;
    w.addBody(fast);

    w.step(1.0f / 60.0f);

    EXPECT_GT(w.ccdChecks, 0);
    EXPECT_GT(w.ccdEvents, 0);
    EXPECT_FALSE(hasIssueCode(w, "TUNNELED"));
    // The wall's near face is at x = -0.05; with half extents 0.25 the box
    // center must stay on the near side.
    EXPECT_LT(w.bodies[1].position.x, 0.0f);
}

TEST(PhysicsDiagnostics, CcdSphere_StopsAtThinWall) {
    PhysicsWorld w = makeFlatWorld();
    w.addBody(makeStaticWall(0.0f));
    RigidBody sphere(glm::vec3(-5.0f, 0.0f, 0.0f), glm::vec3(1.0f), 1.0f, false, ColliderType::SPHERE);
    sphere.velocity = glm::vec3(2000.0f, 0.0f, 0.0f);
    sphere.useGravity = false;
    sphere.useContinuousCollisionDetection = true;
    w.addBody(sphere);

    w.step(1.0f / 60.0f);

    EXPECT_GT(w.ccdEvents, 0);
    EXPECT_FALSE(hasIssueCode(w, "TUNNELED"));
    EXPECT_LT(w.bodies[1].position.x, 0.0f);
}

TEST(PhysicsDiagnostics, CcdCapsule_StopsAtThinWall) {
    PhysicsWorld w = makeFlatWorld();
    w.addBody(makeStaticWall(0.0f));
    RigidBody capsule(glm::vec3(-5.0f, 0.0f, 0.0f), glm::vec3(1.0f, 1.8f, 1.0f), 1.0f, false, ColliderType::CAPSULE);
    capsule.velocity = glm::vec3(2000.0f, 0.0f, 0.0f);
    capsule.useGravity = false;
    capsule.useContinuousCollisionDetection = true;
    w.addBody(capsule);

    w.step(1.0f / 60.0f);

    EXPECT_GT(w.ccdEvents, 0);
    EXPECT_FALSE(hasIssueCode(w, "TUNNELED"));
    EXPECT_LT(w.bodies[1].position.x, 0.0f);
}

TEST(PhysicsDiagnostics, FastHorizontalBody_CrossingHillIsFlaggedOrStopped) {
    // Ridge: terrain is a hill at x=0, flat 0 elsewhere. A fast box flying
    // horizontally just above the ground crosses the hill and ends clear.
    auto hill = [](float x, float z) {
        (void)z;
        return (std::abs(x) < 0.6f) ? 3.0f : 0.0f;
    };
    {
        PhysicsWorld w = makeFlatWorld();
        w.terrainHeightFn = hill;
        RigidBody fast(glm::vec3(-10.0f, 0.8f, 0.0f), glm::vec3(0.5f), 1.0f, false, ColliderType::BOX);
        fast.velocity = glm::vec3(4000.0f, 0.0f, 0.0f);
        fast.useGravity = false;
        fast.useContinuousCollisionDetection = false;
        w.addBody(fast);
        w.diagnostics.maxIssuesPerStep = 128;
        w.step(1.0f / 60.0f);
        bool terrainTunnel = false;
        for (const auto& is : w.issueLog) {
            if (is.code == "TUNNELED" && is.otherId == 0) terrainTunnel = true;
        }
        EXPECT_TRUE(terrainTunnel) << "non-CCD body crossing a hill should raise TUNNELED";
    }
    {
        PhysicsWorld w = makeFlatWorld();
        w.terrainHeightFn = hill;
        RigidBody fast(glm::vec3(-10.0f, 0.8f, 0.0f), glm::vec3(0.5f), 1.0f, false, ColliderType::BOX);
        fast.velocity = glm::vec3(4000.0f, 0.0f, 0.0f);
        fast.useGravity = false;
        fast.useContinuousCollisionDetection = true;
        w.addBody(fast);
        w.step(1.0f / 60.0f);
        bool stoppedBeforeHill = true;
        for (const auto& is : w.issueLog) {
            if (is.code == "TUNNELED") stoppedBeforeHill = false;
        }
        EXPECT_TRUE(stoppedBeforeHill) << "CCD body should not raise TUNNELED";
        EXPECT_LT(w.bodies[0].position.x, 0.6f);
    }
}

TEST(PhysicsDiagnostics, NanStateAndInvalidMass_AreFlagged) {
    PhysicsWorld w = makeFlatWorld();
    RigidBody bad(glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(1.0f), 1.0f, false, ColliderType::BOX);
    bad.velocity = glm::vec3(std::nanf(""), 0.0f, 0.0f);
    w.addBody(bad);
    RigidBody zeroMass(glm::vec3(3.0f, 5.0f, 0.0f), glm::vec3(1.0f), 0.0f, false, ColliderType::BOX);
    w.addBody(zeroMass);

    w.step(1.0f / 60.0f);

    EXPECT_TRUE(hasIssueCode(w, "NAN_STATE"));
    EXPECT_TRUE(hasIssueCode(w, "INVALID_MASS"));
    EXPECT_GE(w.issueErrorCount, 2);
    EXPECT_GE(w.invalidBodyCount, 1);
}

TEST(PhysicsDiagnostics, DisabledChecks_LogNoIssues) {
    PhysicsWorld w = makeFlatWorld();
    w.diagnostics.enabled = false;
    w.addBody(makeStaticWall(0.0f));
    RigidBody fast(glm::vec3(-5.0f, 0.0f, 0.0f), glm::vec3(0.5f), 1.0f, false, ColliderType::BOX);
    fast.velocity = glm::vec3(2000.0f, 0.0f, 0.0f);
    fast.useGravity = false;
    w.addBody(fast);

    w.step(1.0f / 60.0f);

    EXPECT_TRUE(w.issueLog.empty());
    EXPECT_EQ(w.issueErrorCount, 0);
}

TEST(PhysicsDiagnostics, GlobalCcdSwitch_DisablesBodyCcd) {
    PhysicsWorld w = makeFlatWorld();
    w.enableCCD = false;
    w.addBody(makeStaticWall(0.0f));
    RigidBody fast(glm::vec3(-5.0f, 0.0f, 0.0f), glm::vec3(0.5f), 1.0f, false, ColliderType::BOX);
    fast.velocity = glm::vec3(2000.0f, 0.0f, 0.0f);
    fast.useGravity = false;
    fast.useContinuousCollisionDetection = true; // body flag on, global off
    w.addBody(fast);

    w.step(1.0f / 60.0f);

    EXPECT_EQ(w.ccdEvents, 0);
    EXPECT_TRUE(hasIssueCode(w, "TUNNELED"));
}

TEST(PhysicsDiagnostics, ReportExport_ContainsTelemetryAndIssues) {
    PhysicsWorld w = makeFlatWorld();
    w.addBody(makeStaticWall(0.0f));
    RigidBody fast(glm::vec3(-5.0f, 0.0f, 0.0f), glm::vec3(0.5f), 1.0f, false, ColliderType::BOX);
    fast.velocity = glm::vec3(2000.0f, 0.0f, 0.0f);
    fast.useGravity = false;
    w.addBody(fast);
    w.step(1.0f / 60.0f);

    const char* path = "test_physics_debug_report.tmp";
    const int lines = w.SaveDiagnosticsReport(path);
    EXPECT_GT(lines, 0);

    std::ifstream in(path);
    ASSERT_TRUE(in.is_open());
    std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::remove(path);

    EXPECT_NE(all.find("RTT-Engine Physics Debug Report"), std::string::npos);
    EXPECT_NE(all.find("[Tunneling / CCD]"), std::string::npos);
    EXPECT_NE(all.find("TUNNELED"), std::string::npos);
}
