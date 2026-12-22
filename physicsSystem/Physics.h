#pragma once

#include "RigidBody.h"
#include "Floor.h"
//include "Manifolds.h"
#include "TOI.h"

#include <vector>
#include <memory>
#include <unordered_map>
#include <functional>
#include <string>
#include <cstdint>
#include <glm/glm.hpp>

static constexpr float PENETRATION_SLOP = 0.001f;
static constexpr int POSITION_CORRECTION_PASSES = 6;
static constexpr float DEFAULT_FRICTION = 0.5f;
static constexpr float MAX_SUBSTEP_DT = 0.016f; // ~60Hz

// Body handle - index into contiguous body array plus a stable id so the
// handle stays valid after removeBody() swap-removes another body.
struct BodyHandle {
    int index = -1;
    uint64_t id = 0;
    bool isValid() const { return index >= 0; }
};

// Collision shape helpers
struct OBB {
    glm::vec3 c;        // center
    glm::vec3 half;     // half extents
    glm::vec3 axis[3];  // local axes (normalized)
};

struct Sphere {
    glm::vec3 center;
    float radius;
};

struct Capsule {
    glm::vec3 center;
    float radius;
    float height;
    glm::vec3 axis;  // orientation axis
};

// Fluid simulation properties
struct FluidVolume {
    glm::vec3 minBounds{-50.0f, -5.0f, -50.0f};
    glm::vec3 maxBounds{50.0f, 5.0f, 50.0f};
    glm::vec3 flowDirection{0.0f};
    float density{1.0f};          // Density of the fluid (relative to water)
    float viscosity{1.0f};        // Current speed along flowDirection (m/s)
    float dragCoefficient{0.5f};  // Drag coefficient for objects in fluid
    float buoyancyFactor{1.0f};   // Factor affecting buoyancy force
};

struct FootLock {
    bool locked = false;
    glm::vec3 worldPos{0.0f};
    float weight = 0.0f;
};

// Collision detection results
struct CollisionResult {
    bool collided = false;
    glm::vec3 normal = glm::vec3(0.0f);
    float penetration = 0.0f;
    glm::vec3 contactPoint = glm::vec3(0.0f);
};

// ---- Physics visual debug profiler records (filled every step) ----
// One record per body/body contact. Used by the viewport debug overlay to
// show contact points, penetration depth, impact/bounce speed and solver
// impulse. Purely diagnostic; the simulation does not read it back.
struct ContactDebugInfo {
    int a = -1, b = -1;
    uint64_t aId = 0, bId = 0;
    glm::vec3 point{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    float penetration = 0.0f;
    float normalImpulse = 0.0f;
    float impactSpeed = 0.0f;   // relative speed into the surface (m/s)
    float bounceSpeed = 0.0f;   // separating speed after the response (m/s)
    float restitution = 0.0f;
    float bias = 0.0f;          // PGS penetration bias velocity
    int iterations = 0;         // solver passes used for this contact
};

// One record per dynamic body: distance to the effective ground (floor or
// terrain) plus any impact/bounce seen during the step.
struct GroundDebugInfo {
    int body = -1;
    uint64_t bodyId = 0;
    glm::vec3 point{0.0f};      // ground point below the body
    float bottomY = 0.0f;       // body bottom Y
    float groundY = 0.0f;       // effective ground Y
    float penetration = 0.0f;   // > 0 when the body is inside the ground
    float clearance = 0.0f;     // > 0 when the body is above the ground
    float impactSpeed = 0.0f;
    float bounceSpeed = 0.0f;
    bool terrain = false;       // terrain heightfield (not the flat floor)
    bool touched = false;       // contact happened during this step
};

// Per-body fluid interaction record (submerged fraction + forces).
struct FluidDebugInfo {
    int body = -1;
    uint64_t bodyId = 0;
    float submerged = 0.0f;     // 0..1 fraction of the body AABB in fluid
    glm::vec3 buoyancy{0.0f};
    glm::vec3 drag{0.0f};
    glm::vec3 currentVel{0.0f};
    int volumeIndex = -1;
};

// ---- Physics self-diagnostics (artist-facing warnings and errors) ----
// The world checks its own state every step (bad transforms, deep
// penetration, tunneling, solver convergence, step budget) and records an
// issue for each problem. Artists read these in the Physics panel and see
// markers in the viewport; nothing here changes the simulation.
enum class PhysicsIssueSeverity { Info = 0, Warning = 1, Error = 2 };

struct PhysicsIssue {
    PhysicsIssueSeverity severity = PhysicsIssueSeverity::Info;
    std::string code;          // stable id, e.g. "TUNNELED", "DEEP_PENETRATION"
    std::string message;       // plain description for the artist
    int body = -1;             // body index this step (-1 if world-level)
    uint64_t bodyId = 0;
    uint64_t otherId = 0;      // second body for contact issues (0 if none)
    glm::vec3 position{0.0f};  // world location of the problem
    float value = 0.0f;        // measured value (depth, speed, ms ...)
    float limit = 0.0f;        // threshold that was exceeded
    uint64_t stepIndex = 0;    // physics step that produced the issue
};

// Movement record for one fast body in one substep. Used by the viewport
// overlay to draw the travel path and show whether it tunneled.
struct TunnelingDebugInfo {
    int body = -1;
    uint64_t bodyId = 0;
    uint64_t otherId = 0;
    glm::vec3 from{0.0f};      // position at the start of the substep
    glm::vec3 to{0.0f};        // position after integration (or after CCD)
    float travel = 0.0f;       // distance moved in the substep (m)
    float limit = 0.0f;        // fast-body threshold (m)
    bool ccdEnabled = false;
    bool crossed = false;      // travel path crossed a static collider
};

// Tuning for the built-in checks. Defaults are safe for a 1 m world scale.
struct PhysicsDiagnosticsConfig {
    bool enabled = true;
    float warningPenetration = 0.05f;      // m
    float errorPenetration = 0.25f;        // m
    float warningSpeed = 25.0f;            // m/s
    float errorSpeed = 100.0f;             // m/s
    float tunnelingFraction = 0.5f;        // travel > fraction * smallest extent
    float solverResidualWarning = 0.5f;    // m/s closing speed left after PGS
    float maxStepWarningMs = 4.0f;
    float maxStepErrorMs = 8.0f;
    int maxIssuesPerStep = 128;
};

// Physics world
class PhysicsWorld {
public:
    // Contiguous body storage (eliminates shared_ptr overhead)
    std::vector<RigidBody> bodies;

    // Floor / ground plane for collision
    Floor floor;

    // Heightfield callback: terrain(x,z) -> ground Y (meters). Wired in
    // WorldManager::initialize() from WorldManager::getHeightAt (terrain only).
    // Do not wire it to a getter that queries PhysicsWorld, or it recurses.
    // When null, the flat physics floor at floor.position.y is used.
    std::function<float(float, float)> terrainHeightFn;

    glm::vec3 gravity = glm::vec3(0.0f, -9.82f, 0.0f);

    // --- Performance stats (for profiler UI) ---
    float stepTimeMs = 0.0f;       // Last physics step duration (ms)
    float avgStepTimeMs = 0.0f;    // Rolling average (ms)
    float maxStepTimeMs = 0.0f;    // Worst step since reset
    float integrateTimeMs = 0.0f;  // Last step: integration + ground snap (ms)
    float floorTimeMs = 0.0f;      // Last step: floor/terrain contacts (ms)
    float constraintTimeMs = 0.0f; // Last step: joints/constraints (ms)
    float broadphaseTimeMs = 0.0f; // Last step: broadphase (ms)
    float narrowphaseTimeMs = 0.0f;// Last step: narrowphase + contact response (ms)
    float sleepTimeMs = 0.0f;      // Last step: islands + sleeping (ms)
    int broadphasePairs = 0;       // Potential pairs tested this step
    int narrowphaseTests = 0;      // Narrowphase collision tests this step
    int contactCount = 0;          // Contact manifolds this step
    int solverIterationCount = 8;  // Velocity + position solver iterations
    bool debugDrawEnabled = false; // Toggle debug wireframe rendering
    bool enableCCD = true;         // Global CCD switch (body CCD must also be on)
    int substepCount = 0;          // Adaptive substeps used this step
    int activeBodyCount = 0;       // Awake dynamic bodies
    int sleepingBodyCount = 0;     // Sleeping dynamic bodies
    int dynamicBodyCount = 0;
    int staticBodyCount = 0;
    float maxBodySpeed = 0.0f;     // Fastest body speed this step (m/s)
    float maxPenetration = 0.0f;   // Deepest contact penetration this step (m)
    // ---- Visual debug profiler telemetry (read by the editor overlay/UI) ----
    std::vector<ContactDebugInfo> debugContacts;
    std::vector<GroundDebugInfo>  debugGround;
    std::vector<FluidDebugInfo>   debugFluid;
    int   solverIterationsExecuted = 0; // PGS passes run this step (0 = legacy)
    int   solverContactsSolved = 0;     // contacts handled by PGS this step
    float solverMaxImpulse = 0.0f;      // largest contact normal impulse
    float solverTotalImpulse = 0.0f;    // sum of contact normal impulses
    float solverMaxBias = 0.0f;         // largest penetration bias velocity
    float solverResidual = 0.0f;        // max remaining closing speed after solve
    float maxImpactSpeed = 0.0f;        // fastest impact into any contact/ground
    float maxBounceSpeed = 0.0f;        // fastest bounce away from a contact
    int   bounceEventCount = 0;         // contacts/ground hits with bounce > 0.05 m/s
    uint64_t totalBodiesAdded = 0;
    uint64_t totalBodiesRemoved = 0;

    // ---- Self-diagnostics telemetry (filled every step) ----
    PhysicsDiagnosticsConfig diagnostics;
    std::vector<PhysicsIssue> debugIssues;      // issues found this step
    std::vector<PhysicsIssue> issueLog;         // persistent issues (last 256, deduped)
    std::vector<TunnelingDebugInfo> debugTunnels; // fast bodies that moved far this step
    int issueWarningCount = 0;                  // this step
    int issueErrorCount = 0;                    // this step
    uint64_t diagnosticsTotalErrors = 0;        // since world creation/reset
    uint64_t diagnosticsTotalWarnings = 0;
    uint64_t issueLogVersion = 0;               // bumps when a new log entry is added
    int layerFilteredPairs = 0;                 // pairs skipped by the layer matrix
    int tunnelSuspectCount = 0;                 // bodies that moved > tunnelingFraction * min extent
    int tunnelEventCount = 0;                   // non-CCD bodies that crossed a static collider
    int ccdChecks = 0;                          // fast CCD bodies swept this step
    int ccdEvents = 0;                          // CCD sweeps that stopped a crossing
    int invalidBodyCount = 0;                   // NaN/Inf bodies this step
    float maxTravelPerBody = 0.0f;              // largest substep travel (m)
    uint64_t diagnosticsSteps = 0;              // increments every step()
    void clearIssueLog() { issueLog.clear(); debugIssues.clear(); diagnosticsTotalErrors = 0; diagnosticsTotalWarnings = 0; }

    // Rolling per-step history for plots and CSV export.
    static constexpr int kProfileHistory = 180;
    float histStepMs[kProfileHistory]{};
    float histSolverMs[kProfileHistory]{};
    float histBroadphaseMs[kProfileHistory]{};
    float histNarrowphaseMs[kProfileHistory]{};
    float histContacts[kProfileHistory]{};
    float histPairs[kProfileHistory]{};
    float histNarrowphase[kProfileHistory]{};
    float histMaxPenetration[kProfileHistory]{};
    float histMaxSpeed[kProfileHistory]{};
    float histIssueCount[kProfileHistory]{};
    int profileHistHead = 0;
    int profileHistCount = 0;

    struct BenchmarkResult {
        int iterations = 0;
        int bodyCount = 0;
        float totalMs = 0.0f;
        float avgStepMs = 0.0f;
        float maxStepMs = 0.0f;
        float avgBroadphaseMs = 0.0f;
        float avgNarrowphaseMs = 0.0f;
        float avgSolverMs = 0.0f;
        int contactsLast = 0;
        int pairsLast = 0;
    };
    // Runs a deterministic physics stress benchmark on a private copy of the
    // current bodies (or a synthetic stack when the world is empty). Does not
    // modify the live world.
    BenchmarkResult runBenchmark(int iterations = 200) const;
    // Write the rolling step history as CSV (for external reports).
    int SaveProfileCSV(const std::string& path, int lastSamples = 180) const;
    // Write a plain-text debug report: telemetry, thresholds, bodies and the
    // warning/error log. Used for bug reports from artists.
    int SaveDiagnosticsReport(const std::string& path, size_t maxIssues = 200) const;

    // verify.txt Module 2: symmetric layer collision matrix. collisionMask[a][b]
    // is true when a body on layer `a` is allowed to generate contacts with a
    // body on layer `b`. Defaults to "all collide"; use setCollisionMask() to
    // build filtering rules (e.g. gameplay vs. level-structure volumes).
    bool collisionMask[32][32];

    // Rigid body `layer` values are bitmasks (LAYER_STATIC = 1<<0,
    // LAYER_DYNAMIC = 1<<1, ...). The matrix is indexed by bit position, so
    // map a mask to its bit index before the lookup.
    static int collisionLayerIndex(int layerMask) {
        unsigned v = static_cast<unsigned>(layerMask);
        if (v == 0u) return 0;
        int idx = 0;
        while ((v & 1u) == 0u && idx < 31) { v >>= 1; ++idx; }
        return idx;
    }

    // Returns true when bodies on layers a/b are allowed to collide.
    // Accepts collision layer bitmasks (e.g. LAYER_STATIC / LAYER_DYNAMIC).
    bool shouldLayersCollide(int layerA, int layerB) const {
        return collisionMask[collisionLayerIndex(layerA)][collisionLayerIndex(layerB)];
    }

    // Height above the effective ground at (x,z). When a terrainHeightFn is set,
    // returns max(flat-floor-y, terrainHeightFn(x,z)); otherwise returns flat-floor-y.
    float getEffectiveGroundHeightAt(float x, float z) const {
        float flatHeight = floor.position.y;
        if (terrainHeightFn) {
            float h = terrainHeightFn(x, z);
            return h > flatHeight ? h : flatHeight;
        }
        return flatHeight;
    }

    // Set whether two layers collide. Symmetric — sets both [a][b] and [b][a].
    // Accepts collision layer bitmasks (e.g. LAYER_STATIC / LAYER_DYNAMIC).
    void setCollisionMask(int layerA, int layerB, bool collide) {
        int a = collisionLayerIndex(layerA);
        int b = collisionLayerIndex(layerB);
        collisionMask[a][b] = collide;
        collisionMask[b][a] = collide;
    }

    PhysicsWorld();
    ~PhysicsWorld() = default;

    // New handle-based API (fast, no shared_ptr overhead)
    BodyHandle addBody(RigidBody body);
    void removeBody(BodyHandle handle);
    RigidBody* getBody(BodyHandle handle);
    const RigidBody* getBody(BodyHandle handle) const;
    void clear();

    // Legacy shared_ptr API (compatibility wrapper)
    void addBody(const std::shared_ptr<RigidBody>& body);
    void removeBody(const std::shared_ptr<RigidBody>& body);

    bool raycastDown(
        const glm::vec3& origin,
        float maxDist,
        glm::vec3& hitPoint,
        glm::vec3& hitNormal
    );
    
    // Raycasting with more options
    bool raycast(
        const glm::vec3& origin,
        const glm::vec3& direction,
        float maxDist,
        glm::vec3& hitPoint,
        glm::vec3& hitNormal,
        std::shared_ptr<RigidBody>& hitBody
    );
    
    // Constraint system
    // [[deprecated]] — register joints through the new velocity-constraint API
    // below (PhysicsWorld::addHingeConstraint / `useVelocityConstraints`) instead.
    // The legacy `Constraint*` pipeline is retained for backwards compatibility
    // but is position-based and ignores angular velocity.
    [[deprecated("use PhysicsWorld::addHingeConstraint with useVelocityConstraints=true instead")]]
    void addConstraint(class Constraint* constraint);
    void clearConstraints();

    // ----------------------------------------------------------------------
    // Velocity-level joint pipeline (replaces the deprecated Constraint*).
    // Opt-in: set `useVelocityConstraints = true`, register hinges, and the
    // 5-DOF block mass-matrix hinge solver runs inside step() instead of the
    // legacy position-based pass.
    // ----------------------------------------------------------------------
    bool useVelocityConstraints = false;

    void addHingeConstraint(BodyHandle a, BodyHandle b,
                            const glm::vec3& pivotWorld,
                            const glm::vec3& hingeAxisWorld,
                            float stiffness = 1.0f);

    // Query functions
    std::vector<BodyHandle> getBodiesInAABB(const glm::vec3& min, const glm::vec3& max) const;
    BodyHandle getBodyAtPoint(const glm::vec3& point, float radius = 0.1f) const;

    // forUI.txt physics Block 4: public read accessor for the (private) island
    // groups, so the World Settings panel can display the live sleep-island count.
    int sleepIslandCount() const { return static_cast<int>(sleepIslands.size()); }

    // Fluid simulation functions
    void addFluidVolume(const struct FluidVolume& fluid);
    // forUI.txt physics Block 2: public accessor for the (private) fluid-volume
    // matrix so the World Settings panel can live-edit each FluidVolume.
    std::vector<FluidVolume>& getFluidVolumes() { return fluidVolumes; }
    const std::vector<FluidVolume>& getFluidVolumes() const { return fluidVolumes; }
    bool isInFluid(const glm::vec3& point, struct FluidVolume& outFluid) const;
    
    // Advanced collision response
    void resolveContactAdvanced(int a, int b,
                               const glm::vec3& normal,
                               float penetration,
                               const glm::vec3& contactPoint,
                               float subdt);

    // Debug draw rendering - renders wireframe visualization when debugDrawEnabled is true
    void renderDebugDraw() const;

    void step(float dt);

    // ---------------------------------------------------------------------
    // Character-vs-world-object collision (play-mode character capsule vs the
    // static bodies registered for boulders/rocks/trees/etc). The character
    // is NOT a body in the world - the caller moves it, then asks the world
    // to resolve its capsule against every static collider: the feet position
    // is pushed out of any overlap and the velocity component heading INTO
    // the surface is zeroed, so the character slides along / stops at rocks
    // instead of walking through them. totalHeight is the full capsule height
    // (cylinder + end caps); radius is the cap radius.
    bool resolveCharacterCapsule(glm::vec3& feetPos, float radius, float totalHeight,
                                 glm::vec3& velocity);

    // Highest static-body top surface at (x, z) - lets the character stand ON
    // boulders/rocks the same way it stands on terrain (the caller takes
    // max(terrain, this)). Returns -inf when no static body covers the point.
    float getStaticSurfaceHeightAt(float x, float z) const;

    // ------------------------------------------------------------------
    // Character ground snap via the NEW velocity-constraint plane solver
    // (vel::PlaneConstraint / vel::ConstraintSolver). `surfaceY` is the
    // heightmap-aware ground height supplied by the caller (max of the terrain
    // heightmap + static object/tree tops via WorldManager::getSurfaceHeightAt)
    // - PhysicsWorld itself only knows the flat physics floor, so passing the
    // authoritative surface in here avoids sinking a character perched on a
    // real heightmap down to y=0.
    //
    //  - grounded character: settle the feet ON `surfaceY` (this pulls a
    //    spawn/level placement that "sits high above the terrain" back onto
    //    the ground) and kill downward velocity into it;
    //  - airborne character: only act at actual contact (landing), so a
    //    jumper high above the surface is NOT yanked down.
    // Shared by BOTH editors (Vulkan + OpenGL) and test.cpp.
    // ------------------------------------------------------------------
    bool snapCharacterToGround(glm::vec3& feetPos, float radius,
                               float totalHeight, glm::vec3& velocity,
                               float surfaceY, bool grounded = true);

    // Spatial hash grid controls
    void setSpatialCellSize(float size) { spatialCellSize = size; spatialGridDirty = true; }
    void markBroadphaseDirty() { spatialGridDirty = true; }

    // Sleeping system controls
    void setSleepThreshold(float vel, float angVel) { sleepVelocityThreshold = vel; sleepAngularVelocityThreshold = angVel; }
    void setSleepTimeThreshold(float time) { sleepTimeRequired = time; }
    void wakeAll();
    size_t constraintCount() const { return constraints.size(); }
    size_t hingeConstraintCount() const { return m_hingeJoints.size(); }
    void resetProfileHistory() { profileHistHead = 0; profileHistCount = 0; maxStepTimeMs = 0.0f; }

private:
    // Unique id generator for BodyHandle validation.
    uint64_t nextBodyId = 1;
    int findBodyIndex(const BodyHandle& handle) const;

    // 3D Spatial Hash Grid for broadphase collision detection
    struct SpatialHashCell {
        std::vector<int> bodyIndices; // indices into bodies array
    };

    // Prime-based 3D hash (well-distributed, avoids grid aliasing)
    static uint64_t HashCell(int x, int y, int z) {
        const uint64_t p1 = 73856093;
        const uint64_t p2 = 19349663;
        const uint64_t p3 = 83492791;
        return (static_cast<uint64_t>(x) * p1) ^ (static_cast<uint64_t>(y) * p2) ^ (static_cast<uint64_t>(z) * p3);
    }

    float spatialCellSize = 2.0f;
    bool spatialGridDirty = true;
    std::unordered_map<uint64_t, SpatialHashCell> spatialGrid;
    std::vector<std::pair<uint64_t, int>> spatialGridEntries; // cache for fast iteration

    // Bodies whose AABB spans more than kMaxCellsPerBody grid cells are NOT
    // rasterized into the grid (a 75 m tree over 2 m cells touches ~55k cells)
    // and are instead paired against every other body directly. Without this a
    // handful of large props floods the broadphase with hundreds of thousands
    // of duplicate pairs every frame.
    static constexpr long long kMaxCellsPerBody = 512;
    std::vector<int> broadphaseLargeBodies;

    // Adds a diagnostic issue to the step list + persistent log (deduped).
    void pushIssue(PhysicsIssueSeverity severity, const std::string& code,
                   const std::string& message, int body, uint64_t bodyId,
                   const glm::vec3& position, float value, float limit,
                   uint64_t otherId = 0);

    // Broadphase
    void getPotentialPairs(std::vector<std::pair<int,int>>& outPairs);
    void rebuildSpatialGrid();

    // Shape-specific collision detection (uses indices)
    CollisionResult checkCollision(int a, int b) const;
    CollisionResult checkSphereVsSphere(const Sphere& a, const Sphere& b) const;
    CollisionResult checkBoxVsSphere(const OBB& box, const Sphere& sphere) const;
    CollisionResult checkBoxVsBox(const OBB& a, const OBB& b) const;
    CollisionResult checkCapsuleVsCapsule(const Capsule& a, const Capsule& b) const;
    CollisionResult checkCapsuleVsSphere(const Capsule& cap, const Sphere& sph) const;
    CollisionResult checkCapsuleVsBox(const Capsule& cap, const OBB& box) const;

    // GJK/EPA collision for convex meshes and arbitrary shapes
    CollisionResult checkGJKCollision(int a, int b) const;
    bool extractMeshVertices(int bodyIdx, std::vector<glm::vec3>& outVertices, glm::mat4& outTransform) const;

    // CCD helpers
    OBB buildOBBFromIndex(int idx) const;
    Sphere buildSphereFromIndex(int idx) const;
    Capsule buildCapsuleFromIndex(int idx) const;
    
    bool obbOverlapAndPenetration(const OBB& A, const OBB& B, float& outPen, glm::vec3& outNormal) const;
    bool sweptOBBvsOBB(const OBB& a0, const glm::vec3& moveA,
                       const OBB& b0, const glm::vec3& moveB,
                       float& outTOI, glm::vec3& outNormal, float& outPenetration,
                       int maxIter = 12, float eps = 1e-4f) const;

    // Ground check
    bool isGrounded(int bodyIdx, float probeDistance = 0.03f);

    // Substep
    int computeAdaptiveSubsteps(float dt) const;
    
    // Constraints
    std::vector<class Constraint*> constraints;

    // Hinges registered for the opt-in velocity-constraint pass
    // (m_hingeJoints are consumed by vel::ConstraintSolver inside step()).
    struct HingeJointSpec {
        int idxA = -1, idxB = -1;
        glm::vec3 pivotWorld{0.0f};
        glm::vec3 axisWorld{0.0f, 0.0f, 1.0f};
        float stiffness = 1.0f;
    };
    std::vector<HingeJointSpec> m_hingeJoints;
    
    // Fluid simulation
    std::vector<FluidVolume> fluidVolumes;

    // Island-based sleeping
    float sleepVelocityThreshold = 0.01f;      // Linear velocity threshold (m/s)
    float sleepAngularVelocityThreshold = 0.01f; // Angular velocity threshold (rad/s)
    float sleepTimeRequired = 1.0f;             // Time in seconds before body can sleep
    std::vector<std::vector<int>> sleepIslands;  // Groups of connected bodies
    std::vector<int> islandRoot;                // Union-find for island assignment
    std::vector<int> islandRank;

    void buildIslands(const std::vector<std::pair<int,int>>& pairs);
    void updateSleeping(float subdt);
    void wakeBody(int index);
    void wakeIsland(int islandIndex);
    int findIsland(int i);
    void unionIslands(int i, int j);
};

#include "Constraint.h"

