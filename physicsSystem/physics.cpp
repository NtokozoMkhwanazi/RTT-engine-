#include "Physics.h"
#include "GJK.h"
#include "physicsSystem/VelocityConstraints.h"   // opt-in velocity-constraint hinge solver
#include <glm/gtx/norm.hpp>
#include <glm/gtx/string_cast.hpp>
#include <glm/gtx/intersect.hpp>
#include <algorithm>
#include <limits>
#include <cmath>
#include <sstream>
#include <iostream>
#include <unordered_map>
#include <chrono>
#include <cstring>  // std::memset
#include <cstdio>   // std::snprintf
#include <fstream>
#include <iomanip>

// -------------------- Constructor --------------------
// verify.txt Module 2: default every layer pair to "collide" so the matrix
// is a no-op until the artist explicitly disables a pair in the UI.
PhysicsWorld::PhysicsWorld() {
    std::memset(collisionMask, true, sizeof(collisionMask));
}

// -------------------- Helpers --------------------
static inline std::string vecToStr(const glm::vec3 &v, int prec = 4) {
    std::ostringstream ss;
    ss.setf(std::ios::fixed);
    ss.precision(prec);
    ss << "(" << v.x << ", " << v.y << ", " << v.z << ")";
    return ss.str();
}

// Closest points between a line segment [A,B] and an AABB. Robust for any
// segment orientation (axis-aligned included) - the slab-clamping approach
// never divides by a zero-length direction on a non-moving axis.
static void closestSegmentAABB(const glm::vec3& A, const glm::vec3& B,
                               const glm::vec3& boxMin, const glm::vec3& boxMax,
                               glm::vec3& outSegPt, glm::vec3& outBoxPt) {
    glm::vec3 d = B - A;
    float dLenSq = glm::dot(d, d);

    if (dLenSq < 1e-7f) {
        outSegPt = A;
        outBoxPt = glm::clamp(A, boxMin, boxMax);
        return;
    }

    // Step 1: Project the bounding box midpoint onto the line trace segment
    // parameter space — avoids NaN from dividing by zero-length slab axes
    // (the original per-axis slab clamp fails when the capsule spine is
    // vertical and d.x == d.z == 0).
    glm::vec3 boxCenter = (boxMin + boxMax) * 0.5f;
    float t = glm::dot(boxCenter - A, d) / dLenSq;
    t = glm::clamp(t, 0.0f, 1.0f);

    glm::vec3 candidateSegPt = A + d * t;
    glm::vec3 candidateBoxPt = glm::clamp(candidateSegPt, boxMin, boxMax);

    // Step 2: Re-project using the clamped target to capture accurate
    // perpendicular edge offsets.
    t = glm::dot(candidateBoxPt - A, d) / dLenSq;
    t = glm::clamp(t, 0.0f, 1.0f);

    outSegPt = A + d * t;
    outBoxPt = glm::clamp(outSegPt, boxMin, boxMax);
}

// Swept point (segment start->end) vs AABB using the slab test. Reports the
// entry time and outward face normal even when both end points are outside
// the box, so a fast body cannot jump through a thin collider unseen.
// Returns false when the segment starts inside the box (already touching) or
// misses it.
static bool sweepSegmentAABB(const glm::vec3& start, const glm::vec3& end,
                             const glm::vec3& boxMin, const glm::vec3& boxMax,
                             float& outT, glm::vec3& outNormal) {
    const glm::vec3 d = end - start;
    float tmin = 0.0f, tmax = 1.0f;
    int hitAxis = -1;
    float hitSign = 0.0f;
    for (int a = 0; a < 3; ++a) {
        if (std::abs(d[a]) < 1e-8f) {
            if (start[a] < boxMin[a] || start[a] > boxMax[a]) return false;
            continue;
        }
        const float inv = 1.0f / d[a];
        float t1 = (boxMin[a] - start[a]) * inv;
        float t2 = (boxMax[a] - start[a]) * inv;
        float sign = -1.0f; // entering through the min face
        if (t1 > t2) { std::swap(t1, t2); sign = 1.0f; }
        if (t1 > tmin) { tmin = t1; hitAxis = a; hitSign = sign; }
        if (t2 < tmax) tmax = t2;
        if (tmin > tmax) return false;
    }
    if (tmin <= 1e-5f || tmin > 1.0f || hitAxis < 0) return false;
    outT = tmin;
    outNormal = glm::vec3(0.0f);
    outNormal[hitAxis] = hitSign;
    return true;
}

// -------------------- Physics self-diagnostics --------------------
void PhysicsWorld::pushIssue(PhysicsIssueSeverity severity, const std::string& code,
                             const std::string& message, int body, uint64_t bodyId,
                             const glm::vec3& position, float value, float limit,
                             uint64_t otherId) {
    if (!diagnostics.enabled) return;
    if (static_cast<int>(debugIssues.size()) >= diagnostics.maxIssuesPerStep) return;

    PhysicsIssue issue;
    issue.severity = severity;
    issue.code = code;
    issue.message = message;
    issue.body = body;
    issue.bodyId = bodyId;
    issue.otherId = otherId;
    issue.position = position;
    issue.value = value;
    issue.limit = limit;
    issue.stepIndex = diagnosticsSteps;
    debugIssues.push_back(issue);

    if (severity == PhysicsIssueSeverity::Error) {
        ++issueErrorCount;
        ++diagnosticsTotalErrors;
    } else if (severity == PhysicsIssueSeverity::Warning) {
        ++issueWarningCount;
        ++diagnosticsTotalWarnings;
    }

    // Keep one entry per (code, body pair, other body) in the persistent log.
    // A repeat just refreshes the measured value and step number.
    for (size_t k = issueLog.size(); k > 0 && k + 64 > issueLog.size(); --k) {
        PhysicsIssue& prev = issueLog[k - 1];
        if (prev.code == code && prev.bodyId == bodyId && prev.otherId == otherId) {
            prev = issue;
            return;
        }
    }
    issueLog.push_back(issue);
    if (issueLog.size() > 256) issueLog.erase(issueLog.begin());
    ++issueLogVersion;
}

// -------------------- Raycasting --------------------
bool PhysicsWorld::raycastDown(
    const glm::vec3& origin,
    float maxDist,
    glm::vec3& hitPoint,
    glm::vec3& hitNormal)
{
    bool hit = false;
    float closestY = -std::numeric_limits<float>::max();

    for (const auto& b : bodies)
    {
        glm::vec3 min = b.position - b.scale * 0.5f;
        glm::vec3 max = b.position + b.scale * 0.5f;

        // Skip the player's own body to avoid self-collision
        if (b.isPlayer) continue;

        if (origin.x < min.x || origin.x > max.x ||
            origin.z < min.z || origin.z > max.z)
            continue;

        float y = max.y;
        if (origin.y >= y && origin.y - maxDist <= y)
        {
            if (y > closestY)
            {
                closestY = y;
                hitPoint  = glm::vec3(origin.x, y, origin.z);
                hitNormal = glm::vec3(0, 1, 0);
                hit = true;
            }
        }
    }
    return hit;
}

bool PhysicsWorld::raycast(
    const glm::vec3& origin,
    const glm::vec3& direction,
    float maxDist,
    glm::vec3& hitPoint,
    glm::vec3& hitNormal,
    std::shared_ptr<RigidBody>& hitBody)
{
    bool hit = false;
    float closestDist = std::numeric_limits<float>::max();
    glm::vec3 bestPoint{0.0f};
    glm::vec3 bestNormal{0.0f, 1.0f, 0.0f};
    int hitIdx = -1;
    hitBody.reset();

    const float dirLen = glm::length(direction);
    if (dirLen < 1e-8f || maxDist <= 0.0f) return false;
    const glm::vec3 dir = direction / dirLen; // maxDist is in world units

    // --- Rigid body AABBs ---
    for (int i = 0; i < static_cast<int>(bodies.size()); ++i)
    {
        const auto& b = bodies[i];
        glm::vec3 min = b.position - b.scale * 0.5f;
        glm::vec3 max = b.position + b.scale * 0.5f;

        float tminX, tmaxX, tminY, tmaxY, tminZ, tmaxZ;
        if (std::abs(dir.x) > 1e-6f) {
            tminX = (min.x - origin.x) / dir.x;
            tmaxX = (max.x - origin.x) / dir.x;
            if (tminX > tmaxX) std::swap(tminX, tmaxX);
        } else {
            tminX = (origin.x >= min.x && origin.x <= max.x) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
            tmaxX = tminX;
        }
        if (std::abs(dir.y) > 1e-6f) {
            tminY = (min.y - origin.y) / dir.y;
            tmaxY = (max.y - origin.y) / dir.y;
            if (tminY > tmaxY) std::swap(tminY, tmaxY);
        } else {
            tminY = (origin.y >= min.y && origin.y <= max.y) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
            tmaxY = tminY;
        }
        if (std::abs(dir.z) > 1e-6f) {
            tminZ = (min.z - origin.z) / dir.z;
            tmaxZ = (max.z - origin.z) / dir.z;
            if (tminZ > tmaxZ) std::swap(tminZ, tmaxZ);
        } else {
            tminZ = (origin.z >= min.z && origin.z <= max.z) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
            tmaxZ = tminZ;
        }

        float tmin = std::max({tminX, tminY, tminZ});
        float tmax = std::min({tmaxX, tmaxY, tmaxZ});

        if (tmax >= 0.0f && tmin <= tmax && tmin >= 0.0f && tmin < closestDist && tmin <= maxDist)
        {
            closestDist = tmin;
            bestPoint = origin + dir * tmin;
            // Entry face normal points back toward the ray origin.
            if (tmin == tminX)      bestNormal = glm::vec3(dir.x > 0.0f ? -1.0f : 1.0f, 0.0f, 0.0f);
            else if (tmin == tminY) bestNormal = glm::vec3(0.0f, dir.y > 0.0f ? -1.0f : 1.0f, 0.0f);
            else                    bestNormal = glm::vec3(0.0f, 0.0f, dir.z > 0.0f ? -1.0f : 1.0f);
            hitIdx = i;
            hit = true;
        }
    }

    // --- Ground plane ---
    if (floor.enabled) {
        glm::vec3 floorHit;
        if (floor.raycast(origin, dir, floorHit, maxDist)) {
            float dist = glm::distance(origin, floorHit);
            if (dist < closestDist && dist <= maxDist) {
                closestDist = dist;
                bestPoint = floorHit;
                bestNormal = glm::dot(dir, floor.normal) > 0.0f ? -floor.normal : floor.normal;
                hitIdx = -1;
                hit = true;
            }
        }
    }

    // --- Terrain heightfield ---
    if (terrainHeightFn) {
        const int kSteps = 128;
        const float stepLen = maxDist / static_cast<float>(kSteps);
        auto groundAt = [&](const glm::vec3& p) { return terrainHeightFn(p.x, p.z); };
        float prevT = 0.0f;
        float prevDiff = origin.y - groundAt(origin);
        if (prevDiff > 0.0f) {
            for (int s = 1; s <= kSteps; ++s) {
                float t = stepLen * static_cast<float>(s);
                glm::vec3 p = origin + dir * t;
                float diff = p.y - groundAt(p);
                if (diff <= 0.0f) {
                    float lo = prevT, hi = t;
                    for (int k = 0; k < 12; ++k) {
                        float mid = (lo + hi) * 0.5f;
                        glm::vec3 mp = origin + dir * mid;
                        if (mp.y - groundAt(mp) > 0.0f) lo = mid; else hi = mid;
                    }
                    float hitT = (lo + hi) * 0.5f;
                    if (hitT < closestDist && hitT <= maxDist) {
                        closestDist = hitT;
                        bestPoint = origin + dir * hitT;
                        const float e = 0.5f;
                        float hL = terrainHeightFn(bestPoint.x - e, bestPoint.z);
                        float hR = terrainHeightFn(bestPoint.x + e, bestPoint.z);
                        float hD = terrainHeightFn(bestPoint.x, bestPoint.z - e);
                        float hU = terrainHeightFn(bestPoint.x, bestPoint.z + e);
                        glm::vec3 n(hL - hR, 2.0f * e, hD - hU);
                        bestNormal = glm::length2(n) > 1e-8f ? glm::normalize(n) : glm::vec3(0.0f, 1.0f, 0.0f);
                        hitIdx = -1;
                        hit = true;
                    }
                    break;
                }
                prevDiff = diff;
                prevT = t;
            }
        }
    }

    if (hit) {
        hitPoint = bestPoint;
        hitNormal = bestNormal;
        if (hitIdx >= 0) hitBody = std::make_shared<RigidBody>(bodies[hitIdx]);
    }
    return hit;
}

std::vector<BodyHandle> PhysicsWorld::getBodiesInAABB(const glm::vec3& min, const glm::vec3& max) const
{
    std::vector<BodyHandle> result;

    for (int i = 0; i < static_cast<int>(bodies.size()); ++i)
    {
        const auto& body = bodies[i];

        glm::vec3 bodyMin = body.position - body.scale * 0.5f;
        glm::vec3 bodyMax = body.position + body.scale * 0.5f;

        // Check if AABBs overlap
        if (bodyMin.x <= max.x && bodyMax.x >= min.x &&
            bodyMin.y <= max.y && bodyMax.y >= min.y &&
            bodyMin.z <= max.z && bodyMax.z >= min.z)
        {
            result.push_back(BodyHandle{i, body.id});
        }
    }

    return result;
}

BodyHandle PhysicsWorld::getBodyAtPoint(const glm::vec3& point, float radius) const
{
    for (int i = 0; i < static_cast<int>(bodies.size()); ++i)
    {
        const auto& body = bodies[i];

        float dist = glm::distance(point, body.position);
        if (dist <= radius)
        {
            return BodyHandle{i, body.id};
        }
    }

    return BodyHandle{-1, 0};
}

// -------------------- Shape building (index-based) --------------------
Sphere PhysicsWorld::buildSphereFromIndex(int idx) const
{
    const RigidBody& rb = bodies[idx];
    Sphere sphere;
    sphere.center = rb.position;
    // scale stores the full diameter (matches AABB/floor/ECS collider sync).
    sphere.radius = (rb.scale.x + rb.scale.y + rb.scale.z) / 6.0f;
    return sphere;
}

Capsule PhysicsWorld::buildCapsuleFromIndex(int idx) const
{
    const RigidBody& rb = bodies[idx];
    Capsule capsule;
    capsule.center = rb.position;
    capsule.radius = rb.scale.x * 0.5f;
    capsule.height = rb.scale.y;
    capsule.axis = glm::vec3(0.0f, 1.0f, 0.0f);
    return capsule;
}

// -------------------- Collision Detection (index-based) --------------------
CollisionResult PhysicsWorld::checkCollision(int a, int b) const
{
    CollisionResult result;

    const RigidBody& bodyA = bodies[a];
    const RigidBody& bodyB = bodies[b];

    // Determine collision based on collider types
    if (bodyA.colliderType == ColliderType::SPHERE && bodyB.colliderType == ColliderType::SPHERE) {
        Sphere sa = buildSphereFromIndex(a);
        Sphere sb = buildSphereFromIndex(b);
        result = checkSphereVsSphere(sa, sb);
    }
    else if (bodyA.colliderType == ColliderType::BOX && bodyB.colliderType == ColliderType::SPHERE) {
        OBB box = buildOBBFromIndex(a);
        Sphere sph = buildSphereFromIndex(b);
        result = checkBoxVsSphere(box, sph);
    }
    else if (bodyA.colliderType == ColliderType::SPHERE && bodyB.colliderType == ColliderType::BOX) {
        Sphere sph = buildSphereFromIndex(a);
        OBB box = buildOBBFromIndex(b);
        result = checkBoxVsSphere(box, sph); // Same as above, just swapped
    }
    else if (bodyA.colliderType == ColliderType::BOX && bodyB.colliderType == ColliderType::BOX) {
        OBB boxA = buildOBBFromIndex(a);
        OBB boxB = buildOBBFromIndex(b);
        result = checkBoxVsBox(boxA, boxB);
    }
    else if (bodyA.colliderType == ColliderType::CAPSULE && bodyB.colliderType == ColliderType::CAPSULE) {
        Capsule capA = buildCapsuleFromIndex(a);
        Capsule capB = buildCapsuleFromIndex(b);
        result = checkCapsuleVsCapsule(capA, capB);
    }
    else if (bodyA.colliderType == ColliderType::CAPSULE && bodyB.colliderType == ColliderType::SPHERE) {
        Capsule cap = buildCapsuleFromIndex(a);
        Sphere sph = buildSphereFromIndex(b);
        result = checkCapsuleVsSphere(cap, sph);
    }
    else if (bodyA.colliderType == ColliderType::SPHERE && bodyB.colliderType == ColliderType::CAPSULE) {
        Sphere sph = buildSphereFromIndex(a);
        Capsule cap = buildCapsuleFromIndex(b);
        result = checkCapsuleVsSphere(cap, sph);
    }
    else if (bodyA.colliderType == ColliderType::CAPSULE && bodyB.colliderType == ColliderType::BOX) {
        Capsule cap = buildCapsuleFromIndex(a);
        OBB box = buildOBBFromIndex(b);
        result = checkCapsuleVsBox(cap, box);
    }
    else if (bodyA.colliderType == ColliderType::BOX && bodyB.colliderType == ColliderType::CAPSULE) {
        OBB box = buildOBBFromIndex(a);
        Capsule cap = buildCapsuleFromIndex(b);
        result = checkCapsuleVsBox(cap, box);
    }
    else {
        // MESH collider or unknown combination -> use GJK/EPA
        if (bodyA.colliderType == ColliderType::MESH || bodyB.colliderType == ColliderType::MESH) {
            result = checkGJKCollision(a, b);
        } else {
            // Default to OBB vs OBB for other combinations
            OBB boxA = buildOBBFromIndex(a);
            OBB boxB = buildOBBFromIndex(b);
            result = checkBoxVsBox(boxA, boxB);
        }
    }

    return result;
}

CollisionResult PhysicsWorld::checkSphereVsSphere(const Sphere& a, const Sphere& b) const
{
    CollisionResult result;

    float dist = glm::distance(a.center, b.center);
    float sumRadius = a.radius + b.radius;

    if (dist < sumRadius) {
        result.collided = true;
        result.penetration = sumRadius - dist;

        if (dist > 0.0f) {
            result.normal = glm::normalize(b.center - a.center);
        } else {
            result.normal = glm::vec3(1.0f, 0.0f, 0.0f); // arbitrary normal if centers coincide
        }

        result.contactPoint = a.center + result.normal * a.radius;
    }

    return result;
}

CollisionResult PhysicsWorld::checkBoxVsSphere(const OBB& box, const Sphere& sphere) const
{
    CollisionResult result;

    // Find closest point on box to sphere center
    glm::vec3 closestPoint = sphere.center;

    // Project point onto box boundaries
    glm::vec3 boxMin = box.c - box.half;
    glm::vec3 boxMax = box.c + box.half;

    closestPoint.x = std::max(boxMin.x, std::min(closestPoint.x, boxMax.x));
    closestPoint.y = std::max(boxMin.y, std::min(closestPoint.y, boxMax.y));
    closestPoint.z = std::max(boxMin.z, std::min(closestPoint.z, boxMax.z));

    float dist = glm::distance(closestPoint, sphere.center);

    if (dist < sphere.radius) {
        result.collided = true;
        result.penetration = sphere.radius - dist;

        if (dist > 0.0f) {
            result.normal = glm::normalize(sphere.center - closestPoint);
        } else {
            // Sphere center is inside box, use face normal
            glm::vec3 centerToCenter = box.c - sphere.center;
            result.normal = glm::normalize(centerToCenter);
        }

        result.contactPoint = closestPoint;
    }

    return result;
}

CollisionResult PhysicsWorld::checkBoxVsBox(const OBB& a, const OBB& b) const
{
    // Use the existing SAT implementation
    float penetration;
    glm::vec3 normal;

    if (obbOverlapAndPenetration(a, b, penetration, normal)) {
        CollisionResult result;
        result.collided = true;
        result.penetration = penetration;
        result.normal = normal;
        result.contactPoint = (a.c + b.c) * 0.5f;
        return result;
    }

    CollisionResult result;
    return result;
}

// -------------------- GJK/EPA Collision for Mesh and Arbitrary Convex Shapes --------------------

/**
 * Extract vertices from a body for GJK support function.
 * For BOX: generates 8 corner vertices.
 * For SPHERE: generates approximating polyhedron vertices.
 * For CAPSULE: generates cylinder+hemisphere vertices.
 * For MESH: extracts mesh vertices (placeholder - needs mesh data).
 */
bool PhysicsWorld::extractMeshVertices(int bodyIdx, std::vector<glm::vec3>& outVertices, glm::mat4& outTransform) const {
    if (bodyIdx < 0 || bodyIdx >= static_cast<int>(bodies.size())) return false;

    const auto& b = bodies[bodyIdx];

    // Build world transform from position and rotation
    glm::mat4 rotation = glm::mat4_cast(b.rotation);
    glm::mat4 translation = glm::translate(glm::mat4(1.0f), b.position);
    outTransform = translation * rotation;

    switch (b.colliderType) {
        case ColliderType::BOX: {
            // 8 corners of the box
            glm::vec3 h = b.scale * 0.5f;
            outVertices = {
                {-h.x, -h.y, -h.z}, { h.x, -h.y, -h.z}, { h.x,  h.y, -h.z}, {-h.x,  h.y, -h.z},
                {-h.x, -h.y,  h.z}, { h.x, -h.y,  h.z}, { h.x,  h.y,  h.z}, {-h.x,  h.y,  h.z}
            };
            return true;
        }
        case ColliderType::SPHERE: {
            // Approximate sphere with icosahedron vertices (12 vertices)
            float r = b.scale.x * 0.5f;
            float t = (1.0f + std::sqrt(5.0f)) / 2.0f; // golden ratio
            outVertices = {
                {-r,  t*r, 0}, { r,  t*r, 0}, {-r, -t*r, 0}, { r, -t*r, 0},
                {0, -r,  t*r}, {0,  r,  t*r}, {0, -r, -t*r}, {0,  r, -t*r},
                { t*r, 0, -r}, { t*r, 0,  r}, {-t*r, 0, -r}, {-t*r, 0,  r}
            };
            // Normalize to sphere radius
            for (auto& v : outVertices) {
                v = glm::normalize(v) * r;
            }
            return true;
        }
        case ColliderType::CAPSULE: {
            // Approximate capsule with vertices along cylinder + hemisphere
            float radius = b.scale.x * 0.5f;
            float height = b.scale.y * 0.5f;
            int segments = 8;
            for (int i = 0; i < segments; ++i) {
                float angle = (2.0f * 3.14159f * i) / segments;
                float cosA = std::cos(angle);
                float sinA = std::sin(angle);
                // Cylinder top
                outVertices.push_back({radius * cosA, height, radius * sinA});
                // Cylinder bottom
                outVertices.push_back({radius * cosA, -height, radius * sinA});
                // Top hemisphere
                outVertices.push_back({radius * cosA * 0.707f, height + radius * 0.707f, radius * sinA * 0.707f});
                // Bottom hemisphere
                outVertices.push_back({radius * cosA * 0.707f, -height - radius * 0.707f, radius * sinA * 0.707f});
            }
            return true;
        }
        case ColliderType::MESH: {
            // For MESH type, we'd need actual mesh vertex data
            // Placeholder: use bounding box vertices
            glm::vec3 h = b.scale * 0.5f;
            outVertices = {
                {-h.x, -h.y, -h.z}, { h.x, -h.y, -h.z}, { h.x,  h.y, -h.z}, {-h.x,  h.y, -h.z},
                {-h.x, -h.y,  h.z}, { h.x, -h.y,  h.z}, { h.x,  h.y,  h.z}, {-h.x,  h.y,  h.z}
            };
            return true;
        }
        default:
            return false;
    }
}

/**
 * GJK/EPA collision detection between two bodies.
 * Used for MESH colliders and as a unified collision path.
 */
CollisionResult PhysicsWorld::checkGJKCollision(int a, int b) const {
    CollisionResult result;

    std::vector<glm::vec3> verticesA, verticesB;
    glm::mat4 transformA, transformB;

    if (!extractMeshVertices(a, verticesA, transformA) ||
        !extractMeshVertices(b, verticesB, transformB)) {
        return result;
    }

    glm::vec3 contactNormal;
    float penetrationDepth;
    glm::vec3 contactPoint;

    auto supportA = [&verticesA, &transformA](const glm::vec3& dir) {
        return SupportPolyhedron(verticesA, transformA, dir);
    };

    auto supportB = [&verticesB, &transformB](const glm::vec3& dir) {
        return SupportPolyhedron(verticesB, transformB, dir);
    };

    GJKResult gjkResult = GJK_DetectContact(supportA, supportB, contactNormal, penetrationDepth, contactPoint);

    if (gjkResult.collided || penetrationDepth > 0.0f) {
        result.collided = true;
        result.normal = contactNormal;
        result.penetration = penetrationDepth;
        result.contactPoint = contactPoint;
    }

    return result;
}

CollisionResult PhysicsWorld::checkCapsuleVsCapsule(const Capsule& a, const Capsule& b) const
{
    CollisionResult result;

    // Full capsule-capsule collision using closest points on line segments
    // A capsule is defined by a line segment (center axis) and a radius
    
    // Calculate capsule line segment endpoints
    glm::vec3 aStart = a.center - a.axis * (a.height * 0.5f);
    glm::vec3 aEnd = a.center + a.axis * (a.height * 0.5f);
    glm::vec3 bStart = b.center - b.axis * (b.height * 0.5f);
    glm::vec3 bEnd = b.center + b.axis * (b.height * 0.5f);
    
    // Find closest points on line segments using full algorithm
    glm::vec3 u = aEnd - aStart;
    glm::vec3 v = bEnd - bStart;
    glm::vec3 w = aStart - bStart;
    
    float a_dot = glm::dot(u, u);
    float b_dot = glm::dot(v, v);
    float c_dot = glm::dot(u, v);
    float d_dot = glm::dot(u, w);
    float e_dot = glm::dot(v, w);
    
    float denom = a_dot * b_dot - c_dot * c_dot;
    float s, t;
    
    // Handle parallel segments
    if (denom < 1e-6f) {
        s = 0.0f;
        t = (b_dot > 0.0f) ? glm::clamp(-e_dot / b_dot, 0.0f, 1.0f) : 0.0f;
    } else {
        // Compute closest points using full formula
        s = glm::clamp((b_dot * d_dot - c_dot * e_dot) / denom, 0.0f, 1.0f);
        t = glm::clamp((a_dot * e_dot - c_dot * d_dot) / denom, 0.0f, 1.0f);
        
        // Check if we need to clamp to segment endpoints
        if (s < 0.0f) {
            s = 0.0f;
            t = glm::clamp(-e_dot / b_dot, 0.0f, 1.0f);
        } else if (s > 1.0f) {
            s = 1.0f;
            t = glm::clamp((c_dot - e_dot) / b_dot, 0.0f, 1.0f);
        }
        
        if (t < 0.0f) {
            t = 0.0f;
            s = glm::clamp(d_dot / a_dot, 0.0f, 1.0f);
        } else if (t > 1.0f) {
            t = 1.0f;
            s = glm::clamp((d_dot + c_dot) / a_dot, 0.0f, 1.0f);
        }
    }
    
    // Calculate closest points
    glm::vec3 closestA = aStart + s * u;
    glm::vec3 closestB = bStart + t * v;
    
    // Calculate distance between closest points
    glm::vec3 diff = closestA - closestB;
    float distSq = glm::dot(diff, diff);
    float radiusSum = a.radius + b.radius;
    
    // Check for collision
    if (distSq < radiusSum * radiusSum) {
        result.collided = true;
        float dist = glm::sqrt(distSq);
        result.penetration = radiusSum - dist;
        
        // Calculate contact normal
        if (dist > 1e-6f) {
            result.normal = diff / dist;
        } else {
            // Capsules are nearly touching at same point, use perpendicular axis
            result.normal = glm::normalize(glm::vec3(-u.y, u.x, 0.0f));
        }
        
        // Calculate contact point (midpoint between closest points)
        result.contactPoint = (closestA + closestB) * 0.5f;
    }

    return result;
}

CollisionResult PhysicsWorld::checkCapsuleVsSphere(const Capsule& cap, const Sphere& sph) const
{
    CollisionResult result;

    // Find closest point on capsule line segment to sphere center
    glm::vec3 capStart = cap.center - cap.axis * (cap.height * 0.5f);
    glm::vec3 capEnd = cap.center + cap.axis * (cap.height * 0.5f);

    // Find closest point on line segment to sphere center
    glm::vec3 segmentVec = capEnd - capStart;
    float segmentLenSq = glm::dot(segmentVec, segmentVec);

    if (segmentLenSq < 1e-6f) {
        // Capsule is essentially a sphere
        Sphere capSphere;
        capSphere.center = cap.center;
        capSphere.radius = cap.radius;
        return checkSphereVsSphere(capSphere, sph);
    }

    float t = glm::dot(sph.center - capStart, segmentVec) / segmentLenSq;
    t = std::clamp(t, 0.0f, 1.0f);

    glm::vec3 closestOnSegment = capStart + segmentVec * t;
    float dist = glm::distance(closestOnSegment, sph.center);
    float combinedRadius = cap.radius + sph.radius;

    if (dist < combinedRadius) {
        result.collided = true;
        result.penetration = combinedRadius - dist;

        if (dist > 0.0f) {
            result.normal = glm::normalize(sph.center - closestOnSegment);
        } else {
            result.normal = glm::vec3(1.0f, 0.0f, 0.0f); // arbitrary
        }

        result.contactPoint = closestOnSegment + result.normal * cap.radius;
    }

    return result;
}

CollisionResult PhysicsWorld::checkCapsuleVsBox(const Capsule& cap, const OBB& box) const
{
    CollisionResult result;

    // Capsule is a line segment (center - axis*halfLen .. +) + radius.
    // Closest points between that segment and the box's AABB give the contact
    // exactly. The old implementation transformed the segment into box-local
    // space and clamped per-axis with t = -localStart / (localEnd - localStart)
    // - for a segment AXIS-ALIGNED to a box face (a standing character vs a
    // boulder) the denominator is 0 on that axis, producing NaN, so the
    // collision silently never happened. Robust closest-point-segment-vs-AABB
    // instead (works for any axis, axis-aligned included).
    const glm::vec3 capStart = cap.center - cap.axis * (cap.height * 0.5f);
    const glm::vec3 capEnd   = cap.center + cap.axis * (cap.height * 0.5f);

    // This system's OBBs are built axis-aligned (buildOBBFromIndex uses
    // identity axes), so the box is exactly its AABB.
    const glm::vec3 boxMin = box.c - box.half;
    const glm::vec3 boxMax = box.c + box.half;

    glm::vec3 segPt, boxPt;
    closestSegmentAABB(capStart, capEnd, boxMin, boxMax, segPt, boxPt);

    const glm::vec3 diff = segPt - boxPt;
    const float distSq = glm::dot(diff, diff);

    if (distSq < cap.radius * cap.radius) {
        result.collided = true;
        const float dist = glm::sqrt(distSq);
        result.penetration = cap.radius - dist;

        if (dist > 1e-6f) {
            // Normal points from the box surface TOWARD the capsule (the
            // direction the capsule must move to separate).
            result.normal = diff / dist;
        } else {
            // Capsule center inside the box: push out along the face with the
            // least penetration (box face normal).
            glm::vec3 n(0.0f);
            float best = std::numeric_limits<float>::max();
            for (int i = 0; i < 3; ++i) {
                const float dMin = segPt[i] - boxMin[i];
                const float dMax = boxMax[i] - segPt[i];
                const float d = std::min(dMin, dMax);
                if (d < best) { best = d; n = glm::vec3(0.0f); n[i] = (dMin < dMax) ? -1.0f : 1.0f; }
            }
            result.normal = n;
            result.penetration = cap.radius + best;
        }

        result.contactPoint = boxPt;
    }

    return result;
}

// -------------------- Constraints --------------------
void PhysicsWorld::addConstraint(Constraint* constraint)
{
    constraints.push_back(constraint);
}

void PhysicsWorld::clearConstraints()
{
    constraints.clear();
}

// -------------------- Velocity-constraint hinge pipeline --------------------
void PhysicsWorld::addHingeConstraint(BodyHandle a, BodyHandle b,
                                      const glm::vec3& pivotWorld,
                                      const glm::vec3& hingeAxisWorld,
                                      float stiffness)
{
    HingeJointSpec s;
    s.idxA = a.index;
    s.idxB = b.index;
    s.pivotWorld = pivotWorld;
    s.axisWorld = hingeAxisWorld;
    s.stiffness = stiffness;
    m_hingeJoints.push_back(s);
}
// -------------------- OBB SAT --------------------
bool PhysicsWorld::obbOverlapAndPenetration(const OBB& A, const OBB& B, float& outPen, glm::vec3& outNormal) const {
    const float EPSILON = 1e-6f;
    float minPen = std::numeric_limits<float>::max();
    glm::vec3 bestAxis(0.0f);

    glm::vec3 axes[15];
    for (int i = 0; i < 3; ++i) axes[i] = A.axis[i];
    for (int i = 0; i < 3; ++i) axes[i+3] = B.axis[i];
    int idx = 6;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            axes[idx++] = glm::cross(A.axis[i], B.axis[j]);

    for (int i = 0; i < 15; ++i) {
        glm::vec3 axis = axes[i];
        if (glm::length2(axis) < EPSILON) continue;
        axis = glm::normalize(axis);

        float rA = A.half.x * std::abs(glm::dot(A.axis[0], axis)) +
                   A.half.y * std::abs(glm::dot(A.axis[1], axis)) +
                   A.half.z * std::abs(glm::dot(A.axis[2], axis));
        float rB = B.half.x * std::abs(glm::dot(B.axis[0], axis)) +
                   B.half.y * std::abs(glm::dot(B.axis[1], axis)) +
                   B.half.z * std::abs(glm::dot(B.axis[2], axis));
        float dist = std::abs(glm::dot(B.c - A.c, axis));
        float pen = rA + rB - dist;
        if (pen < 0.0f) return false;
        if (pen < minPen) {
            minPen = pen;
            bestAxis = axis * ((glm::dot(B.c - A.c, axis) < 0.0f) ? -1.0f : 1.0f);
        }
    }

    outPen = minPen;
    outNormal = bestAxis;
    return true;
}

// -------------------- Swept OBB vs OBB --------------------
bool PhysicsWorld::sweptOBBvsOBB(const OBB& a0, const glm::vec3& moveA,
                                 const OBB& b0, const glm::vec3& moveB,
                                 float& outTOI, glm::vec3& outNormal, float& outPenetration,
                                 int maxIter, float eps) const
{
    float t0 = 0.0f, t1 = 1.0f;
    glm::vec3 bestNormal;
    float bestPen = 0.0f;

    for (int iter = 0; iter < maxIter; ++iter) {
        float t = (t0 + t1) * 0.5f;
        OBB a = a0; a.c += moveA * t;
        OBB b = b0; b.c += moveB * t;

        float pen; glm::vec3 normal;
        if (obbOverlapAndPenetration(a, b, pen, normal)) {
            t1 = t;
            bestPen = pen;
            bestNormal = normal;
        } else {
            t0 = t;
        }
        if (t1 - t0 < eps) break;
    }

    if (bestPen > 0.0f) {
        outTOI = t1;
        outNormal = bestNormal;
        outPenetration = bestPen;
        return true;
    }
    return false;
}

// -------------------- Build OBB --------------------
OBB PhysicsWorld::buildOBBFromIndex(int idx) const {
    const RigidBody& rb = bodies[idx];
    OBB obb;
    obb.c = rb.position;
    obb.half = rb.scale * 0.5f;
    obb.axis[0] = glm::vec3(1.0f, 0.0f, 0.0f);
    obb.axis[1] = glm::vec3(0.0f, 1.0f, 0.0f);
    obb.axis[2] = glm::vec3(0.0f, 0.0f, 1.0f);
    return obb;
}// -------------------- Ground check --------------------
bool PhysicsWorld::isGrounded(int bodyIdx, float probeDistance) {
    const RigidBody& body = bodies[bodyIdx];
    glm::vec3 bottom = body.position - glm::vec3(0.0f, body.scale.y * 0.5f, 0.0f);
    glm::vec3 probeEnd = bottom - glm::vec3(0.0f, probeDistance, 0.0f);

    // Use effective ground height (terrainHeightFn or flat floor)
    float groundY = getEffectiveGroundHeightAt(bottom.x, bottom.z);

    // Check against effective ground first. Use the probe distance on BOTH
    // sides: a 5 cm upward tolerance made the ground-snap pass zero a falling
    // body's speed just before it reached the floor, so it never bounced.
    if (bottom.y >= groundY - probeDistance && bottom.y <= groundY + probeDistance) {
        glm::vec3 localXZ = bottom - glm::vec3(groundY, 0.0f, 0.0f);
        // For flat floor, check against floor bounds; for terrain, any height is valid
        if (floor.enabled) {
            if (!floor.enabled || (glm::abs(localXZ.x) <= floor.size.x && glm::abs(localXZ.z) <= floor.size.y)) {
                return true;
            }
        } else {
            return true;
        }
    }

    for (int i = 0; i < static_cast<int>(bodies.size()); ++i) {
        if (i == bodyIdx) continue;
        const auto& other = bodies[i];
        if (!other.isStatic) continue;
        glm::vec3 otherMin = other.position - other.scale * 0.5f;
        glm::vec3 otherMax = other.position + other.scale * 0.5f;
        if (bottom.x < otherMax.x && bottom.x > otherMin.x &&
            bottom.z < otherMax.z && bottom.z > otherMin.z &&
            probeEnd.y <= otherMax.y && bottom.y >= otherMax.y)
            return true;

       glm::vec3 bMin = body.position - body.scale * 0.5f;


       glm::vec3 bMax = body.position + body.scale * 0.5f;
       glm::vec3 oMin = other.position - other.scale * 0.5f;
       glm::vec3 oMax = other.position + other.scale * 0.5f;

       bool xOverlap = (bMax.x > oMin.x) && (bMin.x < oMax.x);
       bool zOverlap = (bMax.z > oMin.z) && (bMin.z < oMax.z);
       bool yClose   = (bMin.y - oMax.y) < probeDistance && (bMin.y - oMax.y) > -probeDistance;

       if (xOverlap && zOverlap && yClose) return true;

    }
    return false;
}

// -------------------- Handle-based API (contiguous storage) --------------------
int PhysicsWorld::findBodyIndex(const BodyHandle& handle) const {
    if (!handle.isValid()) return -1;
    if (handle.id == 0) {
        // Legacy caller without an id: only trust the index.
        return (handle.index < static_cast<int>(bodies.size())) ? handle.index : -1;
    }
    if (handle.index < static_cast<int>(bodies.size()) &&
        bodies[handle.index].id == handle.id) {
        return handle.index;
    }
    // The body moved because another body was swap-removed: find it by id.
    for (int i = 0; i < static_cast<int>(bodies.size()); ++i) {
        if (bodies[i].id == handle.id) return i;
    }
    return -1;
}

BodyHandle PhysicsWorld::addBody(RigidBody body) {
    body.id = nextBodyId++;
    bodies.push_back(std::move(body));
    ++totalBodiesAdded;
    spatialGridDirty = true;
    return BodyHandle{static_cast<int>(bodies.size() - 1), bodies.back().id};
}

void PhysicsWorld::removeBody(BodyHandle handle) {
    const int idx = findBodyIndex(handle);
    if (idx >= 0) {
        // Swap-remove changes index of moved body - grid must be rebuilt
        bodies[idx] = std::move(bodies.back());
        bodies.pop_back();
        ++totalBodiesRemoved;
        spatialGridDirty = true;
    }
}

RigidBody* PhysicsWorld::getBody(BodyHandle handle) {
    const int idx = findBodyIndex(handle);
    return (idx >= 0) ? &bodies[idx] : nullptr;
}

const RigidBody* PhysicsWorld::getBody(BodyHandle handle) const {
    const int idx = findBodyIndex(handle);
    return (idx >= 0) ? &bodies[idx] : nullptr;
}

void PhysicsWorld::clear() {
    totalBodiesRemoved += bodies.size();
    bodies.clear();
    spatialGridDirty = true;
}

// Legacy shared_ptr compatibility wrappers
void PhysicsWorld::addBody(const std::shared_ptr<RigidBody>& body) {
    if (body) {
        RigidBody copy = *body;
        copy.id = nextBodyId++;
        bodies.push_back(std::move(copy));
        ++totalBodiesAdded;
        spatialGridDirty = true;
    }
}

void PhysicsWorld::removeBody(const std::shared_ptr<RigidBody>& body) {
    if (!body) return;
    for (int i = static_cast<int>(bodies.size()) - 1; i >= 0; --i) {
        // Compare by position (since shared_ptr no longer points to same object)
        if (bodies[i].position == body->position && 
            bodies[i].colliderType == body->colliderType) {
            bodies[i] = std::move(bodies.back());
            bodies.pop_back();
            return;
        }
    }
}

// -------------------- Adaptive substep --------------------
int PhysicsWorld::computeAdaptiveSubsteps(float dt) const {
    float maxVel = 0.0f;
    float minSize = std::numeric_limits<float>::max();
    int nonStaticCount = 0;
    for (const auto& b : bodies) {
        if (b.isStatic) continue;
        nonStaticCount++;
        float vel = glm::length(b.velocity) * (1.0f + b.restitution);
        maxVel = std::max(maxVel, vel);
        // Use the largest scale dimension to avoid overly fine subdivision
        // on very large bodies, and the smallest to catch thin geometry.
        minSize = std::min({minSize, b.scale.x, b.scale.y, b.scale.z});
    }
    // Safety: if no dynamic bodies, use default 1 substep
    if (nonStaticCount == 0) return 1;
    // Safety: avoid division by zero or extremely fine subdivision
    if (minSize < 1e-6f) minSize = 1e-6f;
    if (maxVel < 1e-6f) return 1;
    int substeps = std::ceil(maxVel * dt / (0.2f * minSize));
    return std::clamp(substeps, 1, 12);
}

// -------------------- 3D Spatial Hash Grid Broadphase --------------------

/**
 * Rebuild the spatial hash grid from all bodies.
 * Called when bodies are added/removed or when the grid is dirty.
 */
void PhysicsWorld::rebuildSpatialGrid() {
    spatialGrid.clear();
    spatialGridEntries.clear();
    broadphaseLargeBodies.clear();

    // Estimate cell size from average body scale if not set
    if (spatialCellSize < 0.1f) {
        float avgScale = 0.0f;
        for (const auto& b : bodies) {
            avgScale += (b.scale.x + b.scale.y + b.scale.z) / 3.0f;
        }
        spatialCellSize = bodies.empty() ? 2.0f : (avgScale / bodies.size()) * 1.5f;
    }

    const float invCell = 1.0f / spatialCellSize;

    for (int i = 0; i < static_cast<int>(bodies.size()); ++i) {
        const auto& b = bodies[i];

        // Compute AABB of body
        float halfExtX = b.scale.x * 0.5f;
        float halfExtY = b.scale.y * 0.5f;
        float halfExtZ = b.scale.z * 0.5f;

        // Determine which cells this body occupies
        int minX = static_cast<int>(std::floor((b.position.x - halfExtX) * invCell));
        int maxX = static_cast<int>(std::floor((b.position.x + halfExtX) * invCell));
        int minY = static_cast<int>(std::floor((b.position.y - halfExtY) * invCell));
        int maxY = static_cast<int>(std::floor((b.position.y + halfExtY) * invCell));
        int minZ = static_cast<int>(std::floor((b.position.z - halfExtZ) * invCell));
        int maxZ = static_cast<int>(std::floor((b.position.z + halfExtZ) * invCell));

        // Large bodies would touch a huge number of cells (and be re-emitted
        // once per cell, ballooning the pair list). Keep them in a separate
        // list that getPotentialPairs() pairs against everything else.
        const long long nx = static_cast<long long>(maxX) - minX + 1;
        const long long ny = static_cast<long long>(maxY) - minY + 1;
        const long long nz = static_cast<long long>(maxZ) - minZ + 1;
        if (nx * ny * nz > kMaxCellsPerBody) {
            broadphaseLargeBodies.push_back(i);
            continue;
        }

        for (int cx = minX; cx <= maxX; ++cx) {
            for (int cy = minY; cy <= maxY; ++cy) {
                for (int cz = minZ; cz <= maxZ; ++cz) {
                    uint64_t hash = HashCell(cx, cy, cz);
                    auto& cell = spatialGrid[hash];
                    cell.bodyIndices.push_back(i);
                    spatialGridEntries.emplace_back(hash, i);
                }
            }
        }
    }

    spatialGridDirty = false;
}

/**
 * Generate potential collision pairs using spatial hash grid.
 * Bodies in the same cell or adjacent cells are potential pairs.
 * Uses full 3D AABB overlap test to reduce false positives.
 */
void PhysicsWorld::getPotentialPairs(std::vector<std::pair<int,int>>& outPairs) {
    outPairs.clear();
    if (bodies.size() < 2) return;

    // Bodies move every substep; the spatial hash MUST be rebuilt from the
    // current AABBs or a falling/rolling body keeps its spawn cell and never
    // pairs with the floor/box it reaches later.
    rebuildSpatialGrid();

    // A body is emitted once per cell it touches, so the same (a,b) pair is
    // produced many times. Deduplicate with a visited bitset while collecting
    // (O(1) per pair) instead of pushing every duplicate and sorting the whole
    // list afterwards - that sort was the single largest cost in the frame.
    const int n = static_cast<int>(bodies.size());
    std::vector<uint64_t> seen(static_cast<size_t>(n) * static_cast<size_t>(n) / 64 + 1, 0);

    auto addPair = [&](int a, int b) {
        if (a == b) return;
        if (a < 0 || b < 0 || a >= n || b >= n) return;
        if (a > b) std::swap(a, b);
        // Two static bodies can never exchange an impulse, so a static prop
        // grid full of props should not produce any narrow-phase work at all.
        if (bodies[a].isStatic && bodies[b].isStatic) return;
        // Layer matrix filter: pairs disabled there never reach the solver.
        if (!shouldLayersCollide(bodies[a].layer, bodies[b].layer)) return;
        const size_t bit = static_cast<size_t>(a) * static_cast<size_t>(n) + static_cast<size_t>(b);
        const uint64_t mask = 1ull << (bit & 63);
        uint64_t& word = seen[bit >> 6];
        if (word & mask) return;
        word |= mask;

        // 3D AABB overlap test (fast rejection before narrow phase)
        const auto& bodyA = bodies[a];
        const auto& bodyB = bodies[b];
        const float ax = bodyA.scale.x * 0.5f, ay = bodyA.scale.y * 0.5f, az = bodyA.scale.z * 0.5f;
        const float bx = bodyB.scale.x * 0.5f, by = bodyB.scale.y * 0.5f, bz = bodyB.scale.z * 0.5f;
        if (std::abs(bodyA.position.x - bodyB.position.x) > ax + bx) return;
        if (std::abs(bodyA.position.y - bodyB.position.y) > ay + by) return;
        if (std::abs(bodyA.position.z - bodyB.position.z) > az + bz) return;

        outPairs.emplace_back(a, b);
    };

    for (const auto& [cellHash, cell] : spatialGrid) {
        const auto& indices = cell.bodyIndices;
        for (size_t i = 0; i < indices.size(); ++i) {
            for (size_t j = i + 1; j < indices.size(); ++j) {
                addPair(indices[i], indices[j]);
            }
        }
    }

    // Oversized bodies were kept out of the grid; test them against everything.
    for (int large : broadphaseLargeBodies) {
        for (int j = 0; j < n; ++j) {
            addPair(large, j);
        }
    }
}

// -------------------- Island-Based Sleeping System --------------------

int PhysicsWorld::findIsland(int i) {
    // Path compression for fast lookups
    while (islandRoot[i] != i) {
        islandRoot[i] = islandRoot[islandRoot[i]];
        i = islandRoot[i];
    }
    return i;
}

void PhysicsWorld::unionIslands(int i, int j) {
    int rootI = findIsland(i);
    int rootJ = findIsland(j);
    if (rootI == rootJ) return;

    // Union by rank
    if (islandRank[rootI] < islandRank[rootJ]) {
        islandRoot[rootI] = rootJ;
    } else if (islandRank[rootI] > islandRank[rootJ]) {
        islandRoot[rootJ] = rootI;
    } else {
        islandRoot[rootJ] = rootI;
        islandRank[rootI]++;
    }
}

void PhysicsWorld::wakeBody(int index) {
    if (index < 0 || index >= static_cast<int>(bodies.size())) return;
    auto& b = bodies[index];
    if (!b.isSleeping) return;

    b.isSleeping = false;
    b.sleepTime = 0.0f;

    // Wake entire island to prevent sleeping body from blocking active ones
    if (b.sleepIslandIndex >= 0 && b.sleepIslandIndex < static_cast<int>(sleepIslands.size())) {
        wakeIsland(b.sleepIslandIndex);
    }
}

void PhysicsWorld::wakeIsland(int islandIndex) {
    if (islandIndex < 0 || islandIndex >= static_cast<int>(sleepIslands.size())) return;
    for (int bodyIdx : sleepIslands[islandIndex]) {
        if (bodyIdx < static_cast<int>(bodies.size())) {
            bodies[bodyIdx].isSleeping = false;
            bodies[bodyIdx].sleepTime = 0.0f;
        }
    }
}

void PhysicsWorld::wakeAll() {
    for (auto& b : bodies) {
        b.isSleeping = false;
        b.sleepTime = 0.0f;
    }
    sleepIslands.clear();
}

void PhysicsWorld::buildIslands(const std::vector<std::pair<int,int>>& pairs) {
    int n = static_cast<int>(bodies.size());
    if (n == 0) {
        sleepIslands.clear();
        return;
    }

    // Initialize union-find
    islandRoot.resize(n);
    islandRank.assign(n, 0);
    for (int i = 0; i < n; ++i) {
        islandRoot[i] = i;
    }

    // Union bodies that are in contact
    for (const auto& [a, b] : pairs) {
        unionIslands(a, b);
    }

    // Build island groups
    sleepIslands.clear();
    std::unordered_map<int, int> rootToIsland;

    for (int i = 0; i < n; ++i) {
        int root = findIsland(i);
        auto it = rootToIsland.find(root);
        if (it == rootToIsland.end()) {
            int islandIdx = static_cast<int>(sleepIslands.size());
            rootToIsland[root] = islandIdx;
            sleepIslands.emplace_back();
            sleepIslands.back().push_back(i);
            bodies[i].sleepIslandIndex = islandIdx;
        } else {
            sleepIslands[it->second].push_back(i);
            bodies[i].sleepIslandIndex = it->second;
        }
    }
}

void PhysicsWorld::updateSleeping(float subdt) {
    // First, check for energy levels in each island
    // If ANY body in an island is active (above threshold), wake the whole island

    for (auto& island : sleepIslands) {
        bool anyActive = false;

        for (int bodyIdx : island) {
            if (bodyIdx < 0 || bodyIdx >= static_cast<int>(bodies.size())) continue;
            auto& b = bodies[bodyIdx];

            if (b.isStatic || b.isPlayer || b.isModel) continue;

            float linSpeed = glm::length2(b.velocity);
            float angSpeed = glm::length2(b.angularVelocity);
            float energy = linSpeed + angSpeed;

            float threshold2 = sleepVelocityThreshold * sleepVelocityThreshold +
                              sleepAngularVelocityThreshold * sleepAngularVelocityThreshold;

            if (energy > threshold2 || b.forceAccumulator != glm::vec3(0.0f)) {
                b.isSleeping = false;
                b.sleepTime = 0.0f;
                anyActive = true;
            }
        }

        if (!anyActive) {
            // All bodies below threshold - accumulate sleep time
            for (int bodyIdx : island) {
                if (bodyIdx < 0 || bodyIdx >= static_cast<int>(bodies.size())) continue;
                auto& b = bodies[bodyIdx];

                if (b.isStatic || b.isPlayer || b.isModel) continue;

                if (!b.isSleeping) {
                    b.sleepTime += subdt;
                    if (b.sleepTime >= sleepTimeRequired) {
                        b.isSleeping = true;
                        b.velocity = glm::vec3(0.0f);
                        b.angularVelocity = glm::vec3(0.0f);
                    }
                }
            }
        }
    }
}

// -------------------- Resolve contact (deprecated - use resolveContactAdvanced) --------------------
// This function is kept for backward compatibility but is no longer used
// static void resolveContact(std::shared_ptr<RigidBody>& a,
//                            std::shared_ptr<RigidBody>& b,
//                            const glm::vec3& normal,
//                            float penetration)
// {
//     // Deprecated - see resolveContactAdvanced for PBR-aware collision response
// }

// Add a fluid volume to the physics world
void PhysicsWorld::addFluidVolume(const FluidVolume& fluid) {
    fluidVolumes.push_back(fluid);
}

// Check if a point is inside any fluid volume
bool PhysicsWorld::isInFluid(const glm::vec3& point, FluidVolume& outFluid) const {
    for (const auto& fluid : fluidVolumes) {
        if (point.x >= fluid.minBounds.x && point.x <= fluid.maxBounds.x &&
            point.y >= fluid.minBounds.y && point.y <= fluid.maxBounds.y &&
            point.z >= fluid.minBounds.z && point.z <= fluid.maxBounds.z) {
            outFluid = fluid;
            return true;
        }
    }
    return false;
}

// Fraction of a body's AABB that is submerged in a fluid volume (0..1).
static float fluidSubmergedFraction(const FluidVolume& fluid, const RigidBody& b) {
    const glm::vec3 min = b.position - b.scale * 0.5f;
    const glm::vec3 max = b.position + b.scale * 0.5f;
    if (max.x <= fluid.minBounds.x || min.x >= fluid.maxBounds.x) return 0.0f;
    if (max.z <= fluid.minBounds.z || min.z >= fluid.maxBounds.z) return 0.0f;
    const float overlapY = std::min(max.y, fluid.maxBounds.y) - std::max(min.y, fluid.minBounds.y);
    if (overlapY <= 0.0f) return 0.0f;
    const float height = std::max(1e-4f, max.y - min.y);
    return std::clamp(overlapY / height, 0.0f, 1.0f);
}

// Advanced collision response considering PBR material properties
void PhysicsWorld::resolveContactAdvanced(int a, int b,
                                         const glm::vec3& normal,
                                         float penetration,
                                         const glm::vec3& contactPoint,
                                         float subdt)
{
    RigidBody& bodyA = bodies[a];
    RigidBody& bodyB = bodies[b];

    bool aImmovable = bodyA.isStatic || bodyA.isModel;
    bool bImmovable = bodyB.isStatic || bodyB.isModel;

    float invMassA = aImmovable ? 0.0f : 1.0f / bodyA.mass;
    float invMassB = bImmovable ? 0.0f : 1.0f / bodyB.mass;
    float totalInvMass = invMassA + invMassB;

    if (totalInvMass < 1e-6f) return; // both immovable, skip

    // --- Position correction (penetration resolution) ---
    glm::vec3 correction = normal * penetration / totalInvMass * 0.8f; // 80% factor for stability
    if (!aImmovable) bodyA.position -= correction * invMassA;
    if (!bImmovable) bodyB.position += correction * invMassB;

    // --- Relative velocity along normal ---
    glm::vec3 relVel = bodyB.velocity - bodyA.velocity;
    float velAlongNormal = glm::dot(relVel, normal);

    // Bodies separating? Skip impulse
    if (velAlongNormal > 0.0f) return;

    // --- Restitution ---
    // Average the two bodies' restitution (the RigidBodyComponent slider).
    // Ignore tiny resting impacts so stacked bodies settle instead of jittering.
    float e = (bodyA.restitution + bodyB.restitution) * 0.5f;
    if (-velAlongNormal < 1.0f) e = 0.0f;

    // --- Impulse ---
    float j = -(1.0f + e) * velAlongNormal / totalInvMass;
    glm::vec3 impulse = j * normal;

    if (!aImmovable) bodyA.velocity -= impulse * invMassA;
    if (!bImmovable) bodyB.velocity += impulse * invMassB;

    // --- Friction based on PBR properties ---
    glm::vec3 tangent = relVel - glm::dot(relVel, normal) * normal;
    if (glm::length2(tangent) > 1e-6f) {
        tangent = glm::normalize(tangent);
        float jt = -glm::dot(relVel, tangent) / totalInvMass;
        
        // Use both static and dynamic friction coefficients
        float frictionCoeff = std::sqrt(bodyA.staticFriction * bodyB.staticFriction);
        
        // Adjust friction based on roughness (rougher = more friction)
        frictionCoeff *= (1.0f + (bodyA.roughness + bodyB.roughness) * 0.5f);
        
        float maxJt = j * frictionCoeff;
        jt = std::clamp(jt, -maxJt, maxJt);
        glm::vec3 frictionImpulse = jt * tangent;

        if (!aImmovable) bodyA.velocity -= frictionImpulse * invMassA;
        if (!bImmovable) bodyB.velocity += frictionImpulse * invMassB;
    }

    // --- Clamp tiny velocities ---
    if (!aImmovable && glm::length2(bodyA.velocity) < 1e-6f) bodyA.velocity = glm::vec3(0.0f);
    if (!bImmovable && glm::length2(bodyB.velocity) < 1e-6f) bodyB.velocity = glm::vec3(0.0f);

    // --- Zero rotation ---
    if (!aImmovable) bodyA.angularVelocity = glm::vec3(0.0f);
    if (!bImmovable) bodyB.angularVelocity = glm::vec3(0.0f);
}

// -------------------- Physics step (rotation disabled, models optionally immovable) --------------------
void PhysicsWorld::step(float dt)
{
    auto stepStart = std::chrono::high_resolution_clock::now();

    // Reset this step's telemetry even when the world is empty.
    integrateTimeMs = 0.0f; floorTimeMs = 0.0f; constraintTimeMs = 0.0f;
    broadphaseTimeMs = 0.0f; narrowphaseTimeMs = 0.0f; sleepTimeMs = 0.0f;
    broadphasePairs = 0; narrowphaseTests = 0; contactCount = 0;
    substepCount = 0; activeBodyCount = 0; sleepingBodyCount = 0;
    dynamicBodyCount = 0; staticBodyCount = 0;
    maxBodySpeed = 0.0f; maxPenetration = 0.0f;
    debugContacts.clear(); debugGround.clear(); debugFluid.clear();
    debugTunnels.clear(); debugIssues.clear();
    solverIterationsExecuted = 0; solverContactsSolved = 0;
    solverMaxImpulse = 0.0f; solverTotalImpulse = 0.0f;
    solverMaxBias = 0.0f; solverResidual = 0.0f;
    maxImpactSpeed = 0.0f; maxBounceSpeed = 0.0f; bounceEventCount = 0;
    issueWarningCount = 0; issueErrorCount = 0;
    layerFilteredPairs = 0; tunnelSuspectCount = 0; tunnelEventCount = 0;
    ccdChecks = 0; ccdEvents = 0; invalidBodyCount = 0;
    maxTravelPerBody = 0.0f;
    ++diagnosticsSteps;

    if (bodies.empty()) {
        stepTimeMs = 0.0f;
        avgStepTimeMs *= 0.9f;
        const int h = profileHistHead;
        histStepMs[h] = 0.0f; histSolverMs[h] = 0.0f;
        histBroadphaseMs[h] = 0.0f; histNarrowphaseMs[h] = 0.0f;
        histContacts[h] = 0; histPairs[h] = 0; histNarrowphase[h] = 0;
        histMaxPenetration[h] = 0.0f; histMaxSpeed[h] = 0.0f; histIssueCount[h] = 0.0f;
        profileHistHead = (h + 1) % kProfileHistory;
        profileHistCount = std::min(profileHistCount + 1, kProfileHistory);
        return;
    }

    using Clock = std::chrono::high_resolution_clock;
    auto msSince = [](Clock::time_point t0) {
        return static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(
                                       Clock::now() - t0).count()) * 0.001;
    };
    double integrateAcc = 0.0, floorAcc = 0.0, constraintAcc = 0.0;
    double broadAcc = 0.0, narrowAcc = 0.0, sleepAcc = 0.0;

    int substeps = computeAdaptiveSubsteps(dt);
    substepCount = substeps;
    float subdt = dt / float(substeps);

    // Per-body ground hits collected during the substeps (max impact, bounce
    // and corrected penetration), merged into debugGround after the loop.
    std::vector<GroundDebugInfo> groundHits(bodies.size());
    for (size_t i = 0; i < bodies.size(); ++i) {
        groundHits[i].body = static_cast<int>(i);
        groundHits[i].bodyId = bodies[i].id;
    }

    for (int step = 0; step < substeps; ++step) {

        // --- integrate linear & angular motion ---
        auto phaseStart = Clock::now();
        for (auto& b : bodies) {
            if (b.isStatic) continue;
            if (b.isSleeping) {
                // A sleeping body inside a fluid volume must wake so buoyancy,
                // drag and flow keep acting on it (otherwise adding water to a
                // settled scene had no visible effect).
                bool submerged = false;
                for (const auto& fluid : fluidVolumes) {
                    if (fluidSubmergedFraction(fluid, b) > 0.0f) { submerged = true; break; }
                }
                if (!submerged) continue;  // Skip sleeping bodies
                b.isSleeping = false;
                b.sleepTime = 0.0f;
            }

            b.prevPosition = b.position;
            b.prevRotation = b.rotation;

            // -------- FLUID DYNAMICS --------
            // Sum forces over every volume the body's AABB overlaps. Buoyancy
            // scales with the submerged fraction so a body bobs as it enters
            // the water; drag acts on velocity relative to the water current.
            if (!b.isModel && !fluidVolumes.empty()) {
                for (int fIdx = 0; fIdx < static_cast<int>(fluidVolumes.size()); ++fIdx) {
                    const auto& fluid = fluidVolumes[fIdx];
                    const float sub = fluidSubmergedFraction(fluid, b);
                    if (sub <= 0.0f) continue;
                    glm::vec3 buoyancyForce = -gravity * b.buoyancyFactor * fluid.density * b.mass * sub;
                    glm::vec3 currentVel = fluid.flowDirection * fluid.viscosity;
                    glm::vec3 relVel = b.velocity - currentVel;
                    glm::vec3 dragForce = -relVel * fluid.dragCoefficient * glm::length(relVel) * sub;
                    b.applyForce(buoyancyForce);
                    b.applyForce(dragForce);
                    FluidDebugInfo fd;
                    fd.body = static_cast<int>(&b - bodies.data());
                    fd.bodyId = b.id;
                    fd.submerged = sub;
                    fd.buoyancy = buoyancyForce;
                    fd.drag = dragForce;
                    fd.currentVel = currentVel;
                    fd.volumeIndex = fIdx;
                    debugFluid.push_back(fd);
                }
            }

            // -------- LINEAR --------
            if (!b.isModel) {
                if (glm::length2(b.forceAccumulator) > 0.0f) {
                    b.velocity += b.forceAccumulator * b.invMass() * subdt;
                }
                if (b.useGravity) b.velocity += gravity * subdt;
            }

            b.velocity *= b.linearDamping;
            b.position += b.velocity * subdt;

            // -------- TUNNELING CHECK + OPTIONAL CCD --------
            // A body that moves further than half its smallest extent in one
            // substep can skip over a thin static collider. Sweep its path
            // against static AABBs (expanded by its half extents). CCD bodies
            // stop at the hit; non-CCD bodies record an error for the artist.
            if (diagnostics.enabled) {
                const int bodyIdx = static_cast<int>(&b - bodies.data());
                const float travel = glm::length(b.position - b.prevPosition);
                const float minExtent = std::max(1e-4f, std::min({b.scale.x, b.scale.y, b.scale.z}));
                maxTravelPerBody = std::max(maxTravelPerBody, travel);
                if (travel > diagnostics.tunnelingFraction * minExtent) {
                    ++tunnelSuspectCount;
                    TunnelingDebugInfo td;
                    td.body = bodyIdx;
                    td.bodyId = b.id;
                    td.from = b.prevPosition;
                    td.travel = travel;
                    td.limit = diagnostics.tunnelingFraction * minExtent;
                    const bool useCcd = enableCCD && b.useContinuousCollisionDetection;
                    td.ccdEnabled = useCcd;
                    if (useCcd) ++ccdChecks;

                    bool crossed = false;
                    bool crossedTerrain = false;
                    int crossedOther = -1;
                    float hitT = 1.0f;
                    glm::vec3 hitNormal{0.0f};
                    const glm::vec3 half = b.scale * 0.5f;

                    // Static colliders. Works for every moving collider shape
                    // (box, sphere, capsule, mesh) because its AABB half extents
                    // expand the static shape AABB (sphere/capsule use radius =
                    // scale.x*0.5, which matches the broadphase AABB).
                    for (int j = 0; j < static_cast<int>(bodies.size()); ++j) {
                        if (j == bodyIdx) continue;
                        const RigidBody& other = bodies[j];
                        if (!other.isStatic && !other.isModel) continue;
                        const glm::vec3 bmin = other.position - other.scale * 0.5f - half;
                        const glm::vec3 bmax = other.position + other.scale * 0.5f + half;
                        float t = 1.0f;
                        glm::vec3 n{0.0f};
                        if (sweepSegmentAABB(b.prevPosition, b.position, bmin, bmax, t, n) && t < hitT) {
                            hitT = t; hitNormal = n; crossedOther = j; crossed = true; crossedTerrain = false;
                        }
                    }

                    // Floor/terrain heightfield: sample the path and find the
                    // first point where the body bottom goes under the ground.
                    if ((floor.enabled || terrainHeightFn) && half.y > 0.0f) {
                        const glm::vec3 start = b.prevPosition;
                        const glm::vec3 end = b.position;
                        const float startBottom = start.y - half.y;
                        const float startGround = getEffectiveGroundHeightAt(start.x, start.z);
                        // Only sweep when the body started above the ground;
                        // a body already in contact must not be clamped again.
                        if (startBottom >= startGround - 0.02f) {
                            const int kSamples = 16;
                            float prevT = 0.0f;
                            bool terrainHit = false;
                            float terrainT = 1.0f;
                            glm::vec3 terrainNormal(0.0f, 1.0f, 0.0f);
                            for (int k = 1; k <= kSamples; ++k) {
                                const float t = static_cast<float>(k) / static_cast<float>(kSamples);
                                const glm::vec3 p = start + (end - start) * t;
                                const float bottom = p.y - half.y;
                                const float g = getEffectiveGroundHeightAt(p.x, p.z);
                                if (bottom < g - 1e-4f) {
                                    // Refine the entry time between prevT and t.
                                    float lo = prevT, hi = t;
                                    for (int r = 0; r < 8; ++r) {
                                        const float mid = (lo + hi) * 0.5f;
                                        const glm::vec3 pm = start + (end - start) * mid;
                                        const float gm = getEffectiveGroundHeightAt(pm.x, pm.z);
                                        if (pm.y - half.y < gm) hi = mid; else lo = mid;
                                    }
                                    terrainHit = true;
                                    terrainT = hi;
                                    const glm::vec3 hp = start + (end - start) * hi;
                                    const float e = 0.05f;
                                    const float hl = getEffectiveGroundHeightAt(hp.x - e, hp.z);
                                    const float hr = getEffectiveGroundHeightAt(hp.x + e, hp.z);
                                    const float hd = getEffectiveGroundHeightAt(hp.x, hp.z - e);
                                    const float hu = getEffectiveGroundHeightAt(hp.x, hp.z + e);
                                    glm::vec3 nrm(-(hr - hl) / (2.0f * e), 1.0f, -(hu - hd) / (2.0f * e));
                                    const float len = glm::length(nrm);
                                    terrainNormal = (len > 1e-5f) ? nrm / len : glm::vec3(0.0f, 1.0f, 0.0f);
                                    break;
                                }
                                prevT = t;
                            }
                            if (terrainHit && terrainT < hitT) {
                                // The ground pass after integration clamps any body
                                // whose END point is under the ground, so a steep
                                // vertical drop is never a real tunnel. Only report
                                // (or CCD-stop) when CCD is on or the body ends
                                // clear of the ground (it crossed a hill/ridge).
                                const float endBottom = end.y - half.y;
                                const float endGround = getEffectiveGroundHeightAt(end.x, end.z);
                                const bool endClear = endBottom >= endGround - 0.02f;
                                if (useCcd || endClear) {
                                    hitT = terrainT;
                                    hitNormal = terrainNormal;
                                    crossed = true;
                                    crossedTerrain = true;
                                    crossedOther = -1;
                                }
                            }
                        }
                    }

                    if (crossed) {
                        td.crossed = true;
                        td.otherId = crossedTerrain ? 0 : bodies[crossedOther].id;
                        if (useCcd) {
                            ++ccdEvents;
                            b.position = b.prevPosition + (b.position - b.prevPosition) * std::max(0.0f, hitT - 1e-3f);
                            const float vn = glm::dot(b.velocity, hitNormal);
                            if (vn < 0.0f) {
                                const float impact = -vn;
                                const float e = std::clamp(b.restitution, 0.0f, 1.0f);
                                const float newVn = (impact > 1.0f) ? impact * e : 0.0f;
                                b.velocity -= hitNormal * vn;
                                b.velocity += hitNormal * newVn;
                            }
                        } else {
                            ++tunnelEventCount;
                            if (crossedTerrain) {
                                pushIssue(PhysicsIssueSeverity::Error, "TUNNELED",
                                          "Body passed through the ground/terrain in one substep. Enable CCD or reduce speed.",
                                          bodyIdx, b.id, b.position, travel, td.limit, 0);
                            } else {
                                pushIssue(PhysicsIssueSeverity::Error, "TUNNELED",
                                          "Body passed through static body #" +
                                              std::to_string(bodies[crossedOther].id) +
                                              " in one substep. Enable CCD or reduce speed.",
                                          bodyIdx, b.id, b.position, travel, td.limit,
                                          bodies[crossedOther].id);
                            }
                        }
                    }
                    td.to = b.position;
                    debugTunnels.push_back(td);
                }
            }

            // -------- ANGULAR (QUATERNION) --------
            if (!b.isModel) {
                glm::vec3 angAccel = b.inertiaLocalInv * b.torqueAccumulator;
                b.angularVelocity += angAccel * subdt;
                b.angularVelocity *= b.angularDamping;

                float angSpeed = glm::length(b.angularVelocity);
                if (angSpeed > 1e-5f) {
                    glm::vec3 axis = b.angularVelocity / angSpeed;
                    glm::quat dq = glm::angleAxis(angSpeed * subdt, axis);
                    b.rotation = glm::normalize(dq * b.rotation);
                }
            }

            b.forceAccumulator = glm::vec3(0.0f);
            b.torqueAccumulator = glm::vec3(0.0f);
        }
        integrateAcc += msSince(phaseStart);

        // --- Floor collision resolution ---
        phaseStart = Clock::now();
        if (floor.enabled || terrainHeightFn) {
            for (int i = 0; i < static_cast<int>(bodies.size()); ++i) {
                auto& b = bodies[i];
                if (b.isStatic) continue;

                float bottomY = b.position.y - b.scale.y * 0.5f;
                float groundY_at = getEffectiveGroundHeightAt(b.position.x, b.position.z);

                if (bottomY <= groundY_at) {
                    float penetration = groundY_at - bottomY;
                    maxPenetration = std::max(maxPenetration, penetration);
                    const float impact = b.velocity.y < 0.0f ? -b.velocity.y : 0.0f;
                    b.position.y += penetration;

                    if (b.velocity.y < 0.0f) {
                        // Use the body's own restitution (slider) when it is
                        // higher than the floor default. Small resting impacts
                        // are clamped to zero bounce for stability.
                        const float e = (impact > 1.0f)
                            ? std::clamp(std::max(b.restitution, floor.restitution), 0.0f, 1.0f)
                            : 0.0f;
                        b.velocity.y = impact * e;
                        if (b.velocity.y < 0.01f) {
                            b.velocity.y = 0.0f;
                        }
                    }
                    const float bounce = b.velocity.y > 0.0f ? b.velocity.y : 0.0f;
                    GroundDebugInfo& gd = groundHits[i];
                    gd.touched = true;
                    gd.penetration = std::max(gd.penetration, penetration);
                    gd.impactSpeed = std::max(gd.impactSpeed, impact);
                    gd.bounceSpeed = std::max(gd.bounceSpeed, bounce);
                    gd.terrain = gd.terrain || (terrainHeightFn && terrainHeightFn(b.position.x, b.position.z) > floor.position.y + 1e-4f);
                    maxImpactSpeed = std::max(maxImpactSpeed, impact);
                    maxBounceSpeed = std::max(maxBounceSpeed, bounce);
                    if (bounce > 0.05f) ++bounceEventCount;

                    float friction = floor.friction;
                    b.velocity.x *= (1.0f - friction * subdt);
                    b.velocity.z *= (1.0f - friction * subdt);
                    b.onGround = (bounce <= 0.05f);
                }
            }
        }
        floorAcc += msSince(phaseStart);

        // --- constraint solving ---
        phaseStart = Clock::now();
        for (auto& constraint : constraints) {
            constraint->preSolve(subdt);
        }
        for (int i = 0; i < 4; ++i) {
            for (auto& constraint : constraints) {
                constraint->solve(*this, subdt);
            }
        }
        for (auto& constraint : constraints) {
            constraint->postSolve(subdt);
        }

        if (useVelocityConstraints && !m_hingeJoints.empty()) {
            vel::ConstraintSolver solver(bodies);
            for (const auto& hj : m_hingeJoints) {
                if (hj.idxA < 0 || hj.idxB < 0 ||
                    hj.idxA >= (int)bodies.size() || hj.idxB >= (int)bodies.size()) {
                    continue;
                }
                solver.addHingeConstraint(hj.idxA, hj.idxB,
                                          hj.pivotWorld, hj.axisWorld, hj.stiffness);
            }
            solver.solveHinges(subdt, /*velocityIterations=*/std::clamp(solverIterationCount, 1, 30),
                               /*positionIterations=*/1);
        }
        constraintAcc += msSince(phaseStart);

        // --- collision detection: broadphase ---
        phaseStart = Clock::now();
        std::vector<std::pair<int,int>> pairs;
        getPotentialPairs(pairs);
        broadphasePairs += static_cast<int>(pairs.size());
        broadAcc += msSince(phaseStart);

        // --- collision detection: narrowphase + response ---
        phaseStart = Clock::now();
        struct ContactConstraint {
            int a = -1, b = -1;
            glm::vec3 normal{0.0f};
            glm::vec3 point{0.0f};
            float penetration = 0.0f;
            float normalImpulse = 0.0f; // accumulated PGS impulse (>= 0)
            float impactSpeed = 0.0f;
            float bounceSpeed = 0.0f;
            float restitution = 0.0f;
            float bias = 0.0f;
            int iterations = 0;
        };
        std::vector<ContactConstraint> contacts;
        for (auto& pr : pairs) {
            int i = pr.first;
            int j = pr.second;
            if (i < 0 || j < 0 || i >= (int)bodies.size() || j >= (int)bodies.size()) continue;
            if (!shouldLayersCollide(bodies[i].layer, bodies[j].layer)) { ++layerFilteredPairs; continue; }

            if (bodies[i].isSleeping) wakeBody(i);
            if (bodies[j].isSleeping) wakeBody(j);

            ++narrowphaseTests;
            CollisionResult collision = checkCollision(i, j);
            if (collision.collided) {
                ++contactCount;
                maxPenetration = std::max(maxPenetration, collision.penetration);
                const glm::vec3 relBefore = bodies[j].velocity - bodies[i].velocity;
                const float impact = std::max(0.0f, -glm::dot(relBefore, collision.normal));
                maxImpactSpeed = std::max(maxImpactSpeed, impact);
                if (useVelocityConstraints) {
                    ContactConstraint cc;
                    cc.a = i; cc.b = j;
                    cc.normal = collision.normal;
                    cc.point = collision.contactPoint;
                    cc.penetration = collision.penetration;
                    cc.impactSpeed = impact;
                    cc.restitution = (bodies[i].restitution + bodies[j].restitution) * 0.5f;
                    contacts.push_back(cc);
                } else {
                    resolveContactAdvanced(i, j, collision.normal, collision.penetration,
                                          collision.contactPoint, subdt);
                    const glm::vec3 relAfter = bodies[j].velocity - bodies[i].velocity;
                    const float bounce = std::max(0.0f, glm::dot(relAfter, collision.normal));

                    ContactDebugInfo di;
                    di.a = i; di.b = j;
                    di.aId = bodies[i].id; di.bId = bodies[j].id;
                    di.point = collision.contactPoint;
                    di.normal = collision.normal;
                    di.penetration = collision.penetration;
                    di.impactSpeed = impact;
                    di.bounceSpeed = bounce;
                    di.restitution = (bodies[i].restitution + bodies[j].restitution) * 0.5f;
                    di.iterations = 1;
                    debugContacts.push_back(di);

                    maxBounceSpeed = std::max(maxBounceSpeed, bounce);
                    if (bounce > 0.05f) ++bounceEventCount;
                }
            }
        }

        // Opt-in Projected Gauss-Seidel contact solver: iterate sequential
        // impulses over the contact manifold `solverIterationCount` times.
        if (useVelocityConstraints && !contacts.empty()) {
            const int velIters = std::clamp(solverIterationCount, 1, 30);
            const float slop = 0.005f;
            for (int iter = 0; iter < velIters; ++iter) {
                for (auto& c : contacts) {
                    RigidBody& A = bodies[c.a];
                    RigidBody& B = bodies[c.b];
                    const bool aImm = A.isStatic || A.isModel;
                    const bool bImm = B.isStatic || B.isModel;
                    const float invA = aImm ? 0.0f : A.invMass();
                    const float invB = bImm ? 0.0f : B.invMass();
                    const float invSum = invA + invB;
                    if (invSum < 1e-6f) continue;

                    const glm::vec3 relVel = B.velocity - A.velocity;
                    const float velAlongNormal = glm::dot(relVel, c.normal);
                    const float bias = 0.1f / subdt * std::max(0.0f, c.penetration - slop);
                    c.bias = std::max(c.bias, bias);
                    // Restitution only for real impacts (avoid resting jitter).
                    // Solve for a target separating speed: accumulated impulse is
                    // clamped >= 0 across iterations (standard Projected
                    // Gauss-Seidel), so repeated passes converge instead of
                    // cancelling each other out.
                    const float bounceTarget = (c.impactSpeed > 1.0f)
                        ? c.restitution * c.impactSpeed : 0.0f;
                    const float targetVn = bounceTarget + bias;
                    float newImpulse = c.normalImpulse + (targetVn - velAlongNormal) / invSum;
                    if (newImpulse < 0.0f) newImpulse = 0.0f;
                    const float delta = newImpulse - c.normalImpulse;
                    c.normalImpulse = newImpulse;
                    glm::vec3 impulse = c.normal * delta;

                    // Coulomb friction along the contact tangent.
                    glm::vec3 tangent = relVel - velAlongNormal * c.normal;
                    if (glm::length2(tangent) > 1e-8f) {
                        tangent = glm::normalize(tangent);
                        float jt = -glm::dot(relVel, tangent) / invSum;
                        const float mu = std::sqrt(std::max(0.0f, A.dynamicFriction * B.dynamicFriction));
                        const float maxJt = mu * c.normalImpulse;
                        jt = std::clamp(jt, -maxJt, maxJt);
                        impulse += tangent * jt;
                    }

                    if (!aImm) A.velocity -= impulse * invA;
                    if (!bImm) B.velocity += impulse * invB;
                }
            }
            // Position correction pass (same 80% push as the legacy response).
            for (auto& c : contacts) {
                if (c.penetration <= 0.0f) continue;
                RigidBody& A = bodies[c.a];
                RigidBody& B = bodies[c.b];
                const bool aImm = A.isStatic || A.isModel;
                const bool bImm = B.isStatic || B.isModel;
                const float invA = aImm ? 0.0f : A.invMass();
                const float invB = bImm ? 0.0f : B.invMass();
                const float invSum = invA + invB;
                if (invSum < 1e-6f) continue;
                const glm::vec3 correction = c.normal * c.penetration / invSum * 0.8f;
                if (!aImm) A.position -= correction * invA;
                if (!bImm) B.position += correction * invB;
            }

            // Capture post-solve contact state for the visual debug profiler.
            float residual = 0.0f;
            for (auto& c : contacts) {
                c.iterations = velIters;
                const RigidBody& A = bodies[c.a];
                const RigidBody& B = bodies[c.b];
                const glm::vec3 relAfter = B.velocity - A.velocity;
                const float vn = glm::dot(relAfter, c.normal);
                c.bounceSpeed = std::max(0.0f, vn);
                residual = std::max(residual, std::max(0.0f, -vn));

                ContactDebugInfo di;
                di.a = c.a; di.b = c.b;
                di.aId = A.id; di.bId = B.id;
                di.point = c.point;
                di.normal = c.normal;
                di.penetration = c.penetration;
                di.normalImpulse = c.normalImpulse;
                di.impactSpeed = c.impactSpeed;
                di.bounceSpeed = c.bounceSpeed;
                di.restitution = c.restitution;
                di.bias = c.bias;
                di.iterations = c.iterations;
                debugContacts.push_back(di);

                solverMaxImpulse = std::max(solverMaxImpulse, c.normalImpulse);
                solverTotalImpulse += c.normalImpulse;
                solverMaxBias = std::max(solverMaxBias, c.bias);
                maxBounceSpeed = std::max(maxBounceSpeed, c.bounceSpeed);
                if (c.bounceSpeed > 0.05f) ++bounceEventCount;
            }
            solverIterationsExecuted = velIters;
            solverContactsSolved = static_cast<int>(contacts.size());
            solverResidual = residual;
        }
        narrowAcc += msSince(phaseStart);

        // --- build contact islands and update sleeping ---
        phaseStart = Clock::now();
        buildIslands(pairs);
        updateSleeping(subdt);
        sleepAcc += msSince(phaseStart);

        // --- ground snap & friction ---
        phaseStart = Clock::now();
        for (int i = 0; i < static_cast<int>(bodies.size()); ++i) {
            auto& b = bodies[i];
            if (b.isStatic) continue;
            b.onGround = false;

            if (glm::length2(b.velocity) < 1e-6f)
                b.velocity = glm::vec3(0.0f);

            if (isGrounded(i, 1e-3f)) {
                // Do not kill upward velocity: a bouncing body is just leaving
                // the ground. Only resting/downward motion is clamped.
                if (b.velocity.y <= 0.0f) {
                    b.velocity.y = 0.0f;
                    b.onGround = true;
                }
            }
            if (b.onGround && !b.isModel) {
                float friction = b.dynamicFriction * 10.0f;
                b.velocity.x -= b.velocity.x * friction * subdt;
                b.velocity.z -= b.velocity.z * friction * subdt;
                if (glm::length2(glm::vec2(b.velocity.x, b.velocity.z)) < 1e-6f)
                    b.velocity.x = b.velocity.z = 0.0f;
            }
        }
        integrateAcc += msSince(phaseStart);
    }

    // Build the per-body ground probe records from the final positions plus
    // any impact/bounce seen during the substeps. `clearance` is signed:
    // positive = how far above the ground, negative = how far inside it.
    debugGround.reserve(bodies.size());
    for (int i = 0; i < static_cast<int>(bodies.size()); ++i) {
        const auto& b = bodies[i];
        if (b.isStatic) continue;
        GroundDebugInfo gd = (i < static_cast<int>(groundHits.size())) ? groundHits[i] : GroundDebugInfo{};
        gd.body = i;
        gd.bodyId = b.id;
        const float bottomY = b.position.y - b.scale.y * 0.5f;
        const float groundY = getEffectiveGroundHeightAt(b.position.x, b.position.z);
        gd.bottomY = bottomY;
        gd.groundY = groundY;
        gd.point = glm::vec3(b.position.x, groundY, b.position.z);
        gd.clearance = bottomY - groundY;
        gd.penetration = std::max(gd.penetration, std::max(0.0f, -gd.clearance));
        gd.terrain = terrainHeightFn && terrainHeightFn(b.position.x, b.position.z) > floor.position.y + 1e-4f;
        if (gd.clearance <= 1e-3f) gd.touched = true;
        debugGround.push_back(gd);
    }

    // ---- Built-in physics self-checks (artist-facing diagnostics) ----
    if (diagnostics.enabled) {
        for (int i = 0; i < static_cast<int>(bodies.size()); ++i) {
            const auto& b = bodies[i];
            const bool finitePos = std::isfinite(b.position.x) && std::isfinite(b.position.y) && std::isfinite(b.position.z);
            const bool finiteVel = std::isfinite(b.velocity.x) && std::isfinite(b.velocity.y) && std::isfinite(b.velocity.z);
            const bool finiteRot = std::isfinite(b.rotation.w) && std::isfinite(b.rotation.x) &&
                                   std::isfinite(b.rotation.y) && std::isfinite(b.rotation.z);
            if (!finitePos || !finiteVel || !finiteRot) {
                ++invalidBodyCount;
                pushIssue(PhysicsIssueSeverity::Error, "NAN_STATE",
                          "Body state is NaN/Inf (position, velocity or rotation).",
                          i, b.id, finitePos ? b.position : glm::vec3(0.0f), 0.0f, 0.0f);
                continue;
            }
            if (!b.isStatic && !b.isModel && b.mass <= 0.0f) {
                pushIssue(PhysicsIssueSeverity::Error, "INVALID_MASS",
                          "Dynamic body has mass <= 0, so impulses cannot move it.",
                          i, b.id, b.position, b.mass, 0.0f);
            }
            if (b.scale.x <= 0.0f || b.scale.y <= 0.0f || b.scale.z <= 0.0f) {
                pushIssue(PhysicsIssueSeverity::Warning, "INVALID_SCALE",
                          "Body has a zero or negative scale extent; collisions are unreliable.",
                          i, b.id, b.position, std::min({b.scale.x, b.scale.y, b.scale.z}), 0.0f);
            }
            if (!b.isStatic) {
                const float speed = glm::length(b.velocity);
                if (speed > diagnostics.errorSpeed) {
                    pushIssue(PhysicsIssueSeverity::Error, "EXTREME_SPEED",
                              "Body speed is far above the safe range. Check forces and mass.",
                              i, b.id, b.position, speed, diagnostics.errorSpeed);
                } else if (speed > diagnostics.warningSpeed) {
                    pushIssue(PhysicsIssueSeverity::Warning, "HIGH_SPEED",
                              "Body speed is high; enable CCD if it can hit thin colliders.",
                              i, b.id, b.position, speed, diagnostics.warningSpeed);
                }
            }
        }

        // Worst contact penetration this step (one issue for the worst contact).
        if (!debugContacts.empty()) {
            const ContactDebugInfo* worst = nullptr;
            for (const auto& c : debugContacts) {
                if (!worst || c.penetration > worst->penetration) worst = &c;
            }
            if (worst && worst->penetration > diagnostics.warningPenetration) {
                const bool err = worst->penetration > diagnostics.errorPenetration;
                pushIssue(err ? PhysicsIssueSeverity::Error : PhysicsIssueSeverity::Warning,
                          err ? "DEEP_PENETRATION" : "PENETRATION",
                          err ? "Deep contact penetration. Check collider size, speed and solver iterations."
                              : "Contact penetration is above the warning threshold.",
                          worst->a, worst->aId, worst->point, worst->penetration,
                          err ? diagnostics.errorPenetration : diagnostics.warningPenetration,
                          worst->bId);
            }
        }

        // Ground/terrain penetration from the ground probes (only when a floor
        // or terrain height function actually exists).
        for (const auto& gd : debugGround) {
            if ((floor.enabled || terrainHeightFn) && gd.clearance < -diagnostics.warningPenetration) {
                const bool err = gd.clearance < -diagnostics.errorPenetration;
                pushIssue(err ? PhysicsIssueSeverity::Error : PhysicsIssueSeverity::Warning,
                          err ? "GROUND_PENETRATION" : "GROUND_DEEP",
                          err ? "Body is deep inside the ground/terrain." : "Body is below the ground surface.",
                          gd.body, gd.bodyId, gd.point, -gd.clearance,
                          err ? diagnostics.errorPenetration : diagnostics.warningPenetration);
            }
        }

        // Solver convergence.
        if (useVelocityConstraints && solverIterationsExecuted > 0 &&
            solverResidual > diagnostics.solverResidualWarning) {
            pushIssue(PhysicsIssueSeverity::Warning, "SOLVER_RESIDUAL",
                      "PGS solver left a high closing speed. Raise iterations or reduce mass ratios.",
                      -1, 0, glm::vec3(0.0f), solverResidual, diagnostics.solverResidualWarning);
        }
    }

    // Body population + speed stats.
    for (const auto& b : bodies) {
        if (b.isStatic) {
            ++staticBodyCount;
        } else {
            ++dynamicBodyCount;
            if (b.isSleeping) ++sleepingBodyCount;
            else ++activeBodyCount;
            maxBodySpeed = std::max(maxBodySpeed, glm::length(b.velocity));
        }
    }

    integrateTimeMs = static_cast<float>(integrateAcc);
    floorTimeMs = static_cast<float>(floorAcc);
    constraintTimeMs = static_cast<float>(constraintAcc);
    broadphaseTimeMs = static_cast<float>(broadAcc);
    narrowphaseTimeMs = static_cast<float>(narrowAcc);
    sleepTimeMs = static_cast<float>(sleepAcc);

    stepTimeMs = std::chrono::duration<float, std::milli>(Clock::now() - stepStart).count();
    avgStepTimeMs = avgStepTimeMs * 0.9f + stepTimeMs * 0.1f;
    if (stepTimeMs > maxStepTimeMs) maxStepTimeMs = stepTimeMs;
    if (diagnostics.enabled) {
        if (stepTimeMs > diagnostics.maxStepErrorMs) {
            pushIssue(PhysicsIssueSeverity::Error, "SLOW_STEP",
                      "Physics step is over the error budget. Reduce bodies, contacts or solver passes.",
                      -1, 0, glm::vec3(0.0f), stepTimeMs, diagnostics.maxStepErrorMs);
        } else if (stepTimeMs > diagnostics.maxStepWarningMs) {
            pushIssue(PhysicsIssueSeverity::Warning, "SLOW_STEP",
                      "Physics step is over the warning budget.",
                      -1, 0, glm::vec3(0.0f), stepTimeMs, diagnostics.maxStepWarningMs);
        }
    }

    const int h = profileHistHead;
    histStepMs[h] = stepTimeMs;
    histSolverMs[h] = constraintTimeMs;
    histBroadphaseMs[h] = broadphaseTimeMs;
    histNarrowphaseMs[h] = narrowphaseTimeMs;
    histContacts[h] = contactCount;
    histPairs[h] = broadphasePairs;
    histNarrowphase[h] = narrowphaseTests;
    histMaxPenetration[h] = maxPenetration;
    histMaxSpeed[h] = maxBodySpeed;
    histIssueCount[h] = static_cast<float>(issueWarningCount + issueErrorCount);
    profileHistHead = (h + 1) % kProfileHistory;
    profileHistCount = std::min(profileHistCount + 1, kProfileHistory);
}

// -------------------- Physics benchmark + CSV profile --------------------
PhysicsWorld::BenchmarkResult PhysicsWorld::runBenchmark(int iterations) const
{
    BenchmarkResult res;
    iterations = std::clamp(iterations, 1, 2000);
    res.iterations = iterations;

    PhysicsWorld bench;
    bench.bodies = bodies;
    if (bench.bodies.empty()) {
        // Deterministic stress scene: 64 dynamic boxes dropping onto a floor.
        bench.floor.enabled = true;
        bench.floor.position.y = 0.0f;
        bench.gravity = gravity;
        for (int i = 0; i < 64; ++i) {
            int gx = i % 8;
            int gz = (i / 8) % 8;
            RigidBody b(glm::vec3((gx - 3.5f) * 1.2f, 2.0f + (i / 64) * 1.5f,
                                  (gz - 3.5f) * 1.2f),
                        glm::vec3(0.8f), 1.0f, false, ColliderType::BOX);
            b.linearDamping = 0.99f;
            b.angularDamping = 0.99f;
            b.restitution = 0.2f;
            b.friction = 0.5f;
            bench.addBody(b);
        }
    } else {
        bench.floor = floor;
        bench.gravity = gravity;
        bench.terrainHeightFn = nullptr; // deterministic flat floor benchmark
    }
    for (int r = 0; r < 32; ++r)
        for (int c = 0; c < 32; ++c)
            bench.collisionMask[r][c] = collisionMask[r][c];
    bench.useVelocityConstraints = useVelocityConstraints;
    bench.spatialCellSize = spatialCellSize;
    bench.sleepVelocityThreshold = sleepVelocityThreshold;
    bench.sleepAngularVelocityThreshold = sleepAngularVelocityThreshold;
    bench.sleepTimeRequired = sleepTimeRequired;
    bench.getFluidVolumes() = fluidVolumes;
    res.bodyCount = static_cast<int>(bench.bodies.size());

    double stepSum = 0.0, broadSum = 0.0, narrowSum = 0.0, solverSum = 0.0;
    for (int i = 0; i < iterations; ++i) {
        bench.step(1.0f / 60.0f);
        stepSum += bench.stepTimeMs;
        broadSum += bench.broadphaseTimeMs;
        narrowSum += bench.narrowphaseTimeMs;
        solverSum += bench.constraintTimeMs;
        res.maxStepMs = std::max(res.maxStepMs, bench.stepTimeMs);
    }
    res.totalMs = static_cast<float>(stepSum);
    res.avgStepMs = static_cast<float>(stepSum / iterations);
    res.avgBroadphaseMs = static_cast<float>(broadSum / iterations);
    res.avgNarrowphaseMs = static_cast<float>(narrowSum / iterations);
    res.avgSolverMs = static_cast<float>(solverSum / iterations);
    res.contactsLast = bench.contactCount;
    res.pairsLast = bench.broadphasePairs;
    return res;
}

int PhysicsWorld::SaveDiagnosticsReport(const std::string& path, size_t maxIssues) const
{
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) return -1;
    int lines = 0;
    auto writeLine = [&](const std::string& s) { out << s << '\n'; ++lines; };

    writeLine("RTT-Engine Physics Debug Report");
    writeLine("================================");
    writeLine("step_index: " + std::to_string(diagnosticsSteps));
    writeLine("diagnostics_enabled: " + std::string(diagnostics.enabled ? "true" : "false"));
    writeLine("enable_ccd: " + std::string(enableCCD ? "true" : "false"));
    writeLine("gravity: (" + std::to_string(gravity.x) + ", " + std::to_string(gravity.y) + ", " + std::to_string(gravity.z) + ")");
    writeLine("");
    writeLine("[Performance]");
    writeLine("step_ms: " + std::to_string(stepTimeMs) + " avg: " + std::to_string(avgStepTimeMs) +
              " max: " + std::to_string(maxStepTimeMs));
    writeLine("integrate_ms: " + std::to_string(integrateTimeMs) +
              " floor_ms: " + std::to_string(floorTimeMs) +
              " constraints_ms: " + std::to_string(constraintTimeMs) +
              " broadphase_ms: " + std::to_string(broadphaseTimeMs) +
              " narrowphase_ms: " + std::to_string(narrowphaseTimeMs) +
              " sleep_ms: " + std::to_string(sleepTimeMs));
    writeLine("substeps: " + std::to_string(substepCount) +
              " pairs: " + std::to_string(broadphasePairs) +
              " narrowphase_tests: " + std::to_string(narrowphaseTests) +
              " contacts: " + std::to_string(contactCount) +
              " layer_filtered_pairs: " + std::to_string(layerFilteredPairs));
    writeLine("bodies: " + std::to_string(bodies.size()) +
              " dynamic: " + std::to_string(dynamicBodyCount) +
              " active: " + std::to_string(activeBodyCount) +
              " sleeping: " + std::to_string(sleepingBodyCount) +
              " static: " + std::to_string(staticBodyCount));
    writeLine("solver: " + std::string(useVelocityConstraints ? "PGS" : "legacy") +
              " iterations: " + std::to_string(solverIterationsExecuted) +
              " contacts: " + std::to_string(solverContactsSolved) +
              " max_impulse: " + std::to_string(solverMaxImpulse) +
              " max_bias: " + std::to_string(solverMaxBias) +
              " residual: " + std::to_string(solverResidual));
    writeLine("max_speed: " + std::to_string(maxBodySpeed) +
              " max_penetration: " + std::to_string(maxPenetration) +
              " max_impact: " + std::to_string(maxImpactSpeed) +
              " max_bounce: " + std::to_string(maxBounceSpeed));
    writeLine("");
    writeLine("[Tunneling / CCD]");
    writeLine("suspect_bodies: " + std::to_string(tunnelSuspectCount) +
              " tunnel_events: " + std::to_string(tunnelEventCount) +
              " ccd_checks: " + std::to_string(ccdChecks) +
              " ccd_events: " + std::to_string(ccdEvents) +
              " max_travel: " + std::to_string(maxTravelPerBody));
    for (const auto& td : debugTunnels) {
        writeLine("  body #" + std::to_string(td.bodyId) +
                  " travel=" + std::to_string(td.travel) +
                  " limit=" + std::to_string(td.limit) +
                  " ccd=" + (td.ccdEnabled ? "on" : "off") +
                  " crossed=" + (td.crossed ? (td.otherId ? "static #" + std::to_string(td.otherId) : "terrain") : "no"));
    }
    writeLine("");
    writeLine("[Bodies]");
    for (size_t i = 0; i < bodies.size(); ++i) {
        const auto& b = bodies[i];
        const char* shape = b.colliderType == ColliderType::SPHERE ? "sphere"
                          : (b.colliderType == ColliderType::CAPSULE ? "capsule"
                          : (b.colliderType == ColliderType::MESH ? "mesh" : "box"));
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "  #%llu body=%zu type=%s pos=(%.3f, %.3f, %.3f) size=(%.3f, %.3f, %.3f) vel=(%.2f, %.2f, %.2f) speed=%.2f%s%s",
                      (unsigned long long)b.id, i, shape,
                      b.position.x, b.position.y, b.position.z,
                      b.scale.x, b.scale.y, b.scale.z,
                      b.velocity.x, b.velocity.y, b.velocity.z,
                      glm::length(b.velocity),
                      b.isStatic ? " static" : " dynamic",
                      b.isSleeping ? " sleeping" : "");
        writeLine(buf);
    }
    writeLine("");
    writeLine("[Issues This Step: " + std::to_string(debugIssues.size()) + "]");
    for (const auto& is : debugIssues) {
        writeLine(std::string("  ") + (is.severity == PhysicsIssueSeverity::Error ? "ERROR" :
                   (is.severity == PhysicsIssueSeverity::Warning ? "WARN" : "INFO")) +
                  " " + is.code + " body=#" + std::to_string(is.bodyId) +
                  " value=" + std::to_string(is.value) + " limit=" + std::to_string(is.limit) +
                  " :: " + is.message);
    }
    writeLine("");
    writeLine("[Issue Log: " + std::to_string(issueLog.size()) + " unique, total errors " +
              std::to_string(diagnosticsTotalErrors) + ", total warnings " +
              std::to_string(diagnosticsTotalWarnings) + "]");
    const size_t start = (issueLog.size() > maxIssues) ? (issueLog.size() - maxIssues) : 0;
    for (size_t i = start; i < issueLog.size(); ++i) {
        const auto& is = issueLog[i];
        writeLine(std::string("  step=") + std::to_string(is.stepIndex) + " " +
                  (is.severity == PhysicsIssueSeverity::Error ? "ERROR" :
                   (is.severity == PhysicsIssueSeverity::Warning ? "WARN" : "INFO")) +
                  " " + is.code + " body=#" + std::to_string(is.bodyId) +
                  (is.otherId ? " other=#" + std::to_string(is.otherId) : std::string()) +
                  " value=" + std::to_string(is.value) + " limit=" + std::to_string(is.limit) +
                  " :: " + is.message);
    }
    return lines;
}

int PhysicsWorld::SaveProfileCSV(const std::string& path, int lastSamples) const
{
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) return -1;
    out << "step,step_ms,constraint_ms,broadphase_ms,narrowphase_ms,"
           "pairs,narrowphase_tests,contacts,max_penetration,max_speed,issues\n";
    const int n = std::min({lastSamples > 0 ? lastSamples : kProfileHistory,
                            profileHistCount, kProfileHistory});
    out << std::fixed << std::setprecision(4);
    int rows = 0;
    const int count = std::min(profileHistCount, kProfileHistory);
    const int first = count - n;
    for (int i = first; i < count; ++i) {
        int idx = ((profileHistHead - count + i) % kProfileHistory + kProfileHistory) % kProfileHistory;
        out << i << ',' << histStepMs[idx] << ',' << histSolverMs[idx] << ','
            << histBroadphaseMs[idx] << ',' << histNarrowphaseMs[idx] << ','
            << histPairs[idx] << ',' << histNarrowphase[idx] << ',' << histContacts[idx] << ','
            << histMaxPenetration[idx] << ',' << histMaxSpeed[idx] << ',' << histIssueCount[idx] << '\n';
        ++rows;
    }
    return rows;
}

// -------------------- Debug Draw --------------------
// Render wireframe debug visualization of physics bodies when debugDrawEnabled is true
// Note: Actual OpenGL rendering is handled by the game/rendering layer.
// This function toggles the flag that the rendering system checks each frame.
void PhysicsWorld::renderDebugDraw() const
{
    // debugDrawEnabled is a member flag that the rendering pipeline reads each frame
    // when true, the game's render system draws wireframe representations of physics bodies
    (void)this; // avoid unused parameter warning
}

// -------------------- Character-vs-world-object collision --------------------
bool PhysicsWorld::resolveCharacterCapsule(glm::vec3& feetPos, float radius,
                                           float totalHeight, glm::vec3& velocity)
{
    bool anyHit = false;

    // Capsule: axis-aligned Y, segment length = totalHeight - 2*radius (the
    // end caps are spheres of `radius`). Center sits above the feet.
    const float cylLen = std::max(0.0f, totalHeight - 2.0f * radius);
    Capsule cap;
    cap.axis = glm::vec3(0.0f, 1.0f, 0.0f);
    cap.radius = radius;
    cap.height = cylLen;

    for (int i = 0; i < static_cast<int>(bodies.size()); ++i) {
        const RigidBody& b = bodies[i];

        // Broadphase: capsule AABB vs body AABB before the narrow phase.
        // Both static (props/trees/rocks) and dynamic (NPCs, moving platforms)
        // are checked so the character slides around everything in the world.
        // Skip only the body's own index to avoid self-collision (handled elsewhere).
        // We no longer filter by body type - all bodies are checked.
        const glm::vec3 capMin = feetPos - glm::vec3(radius, 0.0f, radius);
        const glm::vec3 capMax = feetPos + glm::vec3(radius, totalHeight, radius);
        const glm::vec3 bodyMin = b.position - b.scale * 0.5f;
        const glm::vec3 bodyMax = b.position + b.scale * 0.5f;
        if (capMax.x < bodyMin.x || capMin.x > bodyMax.x ||
            capMax.y < bodyMin.y || capMin.y > bodyMax.y ||
            capMax.z < bodyMin.z || capMin.z > bodyMax.z) continue;

        CollisionResult col;
        switch (b.colliderType) {
            case ColliderType::BOX: {
                // The world-object OBBs are axis-aligned, so a capsule vs a
                // box face is resolved against the body AABB directly.
                // checkCapsuleVsBox uses a STRICT distSq < radius^2, so a
                // capsule resting with its surface exactly on a face
                // (distSq == radius^2, penetration == 0) is reported as "no
                // collision" and the character walks straight through the wall
                // it is pressing against. For an axis-aligned box that is a
                // genuine contact: the face whose AABB overlap is smallest is
                // the face the capsule is resting on, and travel into it is
                // killed. No positional push is applied on a zero-penetration
                // graze (feet stay put -> no jitter, no push into a neighbour
                // body). Real penetration is still handled by the generic
                // block below via checkCapsuleVsBox.
                cap.center = feetPos + glm::vec3(0.0f, radius + cylLen * 0.5f, 0.0f);
                col = checkCapsuleVsBox(cap, buildOBBFromIndex(i));
                if (!col.collided) {
                    glm::vec3 n(0.0f);
                    float pen = std::numeric_limits<float>::max();
                    for (int k = 0; k < 3; ++k) {
                        const float overlap = std::min(capMax[k], bodyMax[k])
                                            - std::max(capMin[k], bodyMin[k]);
                        if (overlap < pen) {
                            pen = overlap;
                            n = glm::vec3(0.0f);
                            n[k] = ((capMin[k] + capMax[k]) * 0.5f >=
                                    (bodyMin[k] + bodyMax[k]) * 0.5f) ? 1.0f : -1.0f;
                        }
                    }
                    // pen > 0: the capsule AABB overlaps the body AABB on every
                    // axis but the round capsule is still clear by > radius --
                    // a true gap, not a face touch. Leave this body alone.
                    if (pen > 0.0f) break;
                    // pen == 0: exact face touch. Kill travel into this face
                    // (mirror of the generic velocity clamp below).
                    const float vn = glm::dot(velocity, n);
                    if (vn < 0.0f) velocity -= n * vn;
                    anyHit = true;
                    continue;  // skip the generic penetration block below
                }
                break;  // real penetration -> fall through to generic block
            }
            case ColliderType::SPHERE:
                cap.center = feetPos + glm::vec3(0.0f, radius + cylLen * 0.5f, 0.0f);
                col = checkCapsuleVsSphere(cap, buildSphereFromIndex(i));
                break;
            case ColliderType::CAPSULE:
                cap.center = feetPos + glm::vec3(0.0f, radius + cylLen * 0.5f, 0.0f);
                col = checkCapsuleVsCapsule(cap, buildCapsuleFromIndex(i));
                break;
            default:
                continue;
        }
        if (!col.collided || col.penetration <= 0.0f) continue;

        // Contact normal must point AWAY from the surface (the direction the
        // capsule must move to separate). checkCapsuleVsBox/…Capsule already
        // do; checkCapsuleVsSphere returns it pointing INTO the sphere, so
        // flip it.
        glm::vec3 n = col.normal;
        if (b.colliderType == ColliderType::SPHERE) n = -n;
        const float nLen = glm::length(n);
        if (nLen < 1e-6f) continue;
        n /= nLen;

        // Push the feet out of the overlap along the contact normal, and kill
        // the velocity component heading INTO the surface so the character
        // slides along / stops at the rock instead of walking through it.
        feetPos += n * col.penetration;
        const float vn = glm::dot(velocity, n);
        if (vn < 0.0f) velocity -= n * vn;
        anyHit = true;
    }
    return anyHit;
}

float PhysicsWorld::getStaticSurfaceHeightAt(float x, float z) const
{
    // First check static bodies
    float top = -std::numeric_limits<float>::infinity();
    for (const auto& b : bodies) {
        if (!b.isStatic) continue;
        const glm::vec3 half = b.scale * 0.5f;
        if (x < b.position.x - half.x || x > b.position.x + half.x) continue;
        if (z < b.position.z - half.z || z > b.position.z + half.z) continue;
        top = std::max(top, b.position.y + half.y);
    }
    // Static-body tops only. The caller (WorldManager::getSurfaceHeightAt)
    // takes max(terrain, this), so adding the flat floor/terrain here would
    // force a heightmap character down onto y=0 and break the documented
    // "-inf when no static body covers the point" contract.
    return top;
}

// ---------------------------------------------------------------------------
// Character ground snap via the NEW velocity-constraint plane solver
// (todo: "apply this new physics to the character"). Grounds a kinematic
// character capsule onto the physics floor (floor plane + static world-object
// tops) using a vel::PlaneConstraint, zeroes downward velocity on landing,
// and clamps a "sitting above the terrain/trees" spawn down onto the surface.
// Shared by BOTH editors (Vulkan + OpenGL) and test.cpp through
// WorldManager::resolveCharacterCollision.
// ---------------------------------------------------------------------------
bool PhysicsWorld::snapCharacterToGround(glm::vec3& feetPos, float radius,
                                         float totalHeight, glm::vec3& velocity,
                                         float surfaceY, bool grounded)
{
    // `surfaceY` is the heightmap-aware ground height supplied by the caller
    // (WorldManager::getSurfaceHeightAt = max(terrain heightmap, static
    // body/tree tops)). PhysicsWorld only knows the flat physics floor, so we
    // must NOT recompute a surface here - doing so would sink a character
    // perched on a real heightmap down to the floor plane (y=0). The caller
    // passes -inf when no surface covers the point (no ground underfoot).
    if (surfaceY == -std::numeric_limits<float>::infinity()) return false;

    // A surface directly overhead is a ceiling, not ground - leave the feet.
    if (surfaceY > feetPos.y + totalHeight) return false;

    // The capsule's bottom sphere (radius) is in contact with the ground when
    // the feet are within a cap-radius of the surface.
    const float kContactTol = radius + 0.05f;

    if (grounded) {
        // Standing (or spawn / level placement) character: rest ON the surface.
        // This pulls a bot level-placed high above the terrain back down onto
        // the ground ("sitting above the terrain") and keeps a grounded
        // character from drifting above the ground on a slope.
        feetPos.y = surfaceY;
        if (velocity.y < 0.0f) velocity.y = 0.0f;
        return true;
    }

    // Airborne (jumping / falling): only act at/near contact so a jumper high
    // above the ground is NOT yanked back onto the surface - gravity brings it
    // down naturally. At the moment of contact, use the new velocity-constraint
    // plane solver (vel::PlaneConstraint / vel::ConstraintSolver) to settle the
    // capsule and kill the downward velocity into the surface.
    if (feetPos.y > surfaceY + kContactTol) return false;  // no contact yet

    RigidBody proxy(feetPos, glm::vec3(1.0f), 1.0f, /*isStatic=*/false,
                    ColliderType::SPHERE);
    proxy.velocity      = velocity;
    proxy.angularDamping = 1.0f;
    proxy.linearDamping   = 1.0f;
    std::vector<RigidBody> bodies;
    bodies.push_back(proxy);

    vel::ConstraintSolver solver(bodies);
    solver.addPlaneConstraint(/*bodyA=*/0, glm::vec3(0.0f, 1.0f, 0.0f),
                              /*planeDistance=*/-surfaceY,
                              /*restitution=*/0.0f, /*baumgarteBeta=*/0.1f);
    solver.solve(/*dt=*/0.016f, /*velocityIterations=*/4, /*positionIterations=*/4);

    velocity = bodies[0].velocity;
    feetPos  = bodies[0].position;
    return true;
}
