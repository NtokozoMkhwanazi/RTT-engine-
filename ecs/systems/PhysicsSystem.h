#pragma once

/**
 * Integrated Physics System - Uses engine's PhysicsWorld
 *
 * Syncs ECS RigidBodyComponent with the engine PhysicsWorld and uses the
 * engine's GJK/SAT collision pipeline.
 *
 * Attach/sync rules:
 *  - Works with both archetype-created and legacy ECS components.
 *  - Static/Kinematic bodies copy the ECS transform into the engine every frame.
 *  - Dynamic bodies own their simulated transform. An external transform edit
 *    (gizmo / Details panel / code teleport) is detected and applied once.
 *  - Deleted entities or removed components release their PhysicsWorld body.
 *  - BodyHandle stores a stable body id so swap-remove compaction is safe.
 */

#include "../ECS.h"
#include "../components/Components.h"
#include "../../physicsSystem/Physics.h"
#include "../../physicsSystem/RigidBody.h"
#include <glm/glm.hpp>
#include <chrono>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace ecs {

class PhysicsSystem : public TypedSystem<TransformComponent, RigidBodyComponent> {
public:
    PhysicsSystem() = default;
    ~PhysicsSystem() = default;

    void setPhysicsWorld(PhysicsWorld* physicsWorld) { m_physicsWorld = physicsWorld; }
    PhysicsWorld* getPhysicsWorld() const { return m_physicsWorld; }

    void setGravity(const glm::vec3& gravity) {
        m_gravity = gravity;
        if (m_physicsWorld) m_physicsWorld->gravity = gravity;
    }
    glm::vec3 getGravity() const { return m_gravity; }

    void setSubsteps(int substeps) { m_substeps = substeps; }
    int getSubsteps() const { return m_substeps; }

    // Pauses stepping only. Sync still runs so new bodies attach and the last
    // simulated state is still mirrored back to the ECS components.
    void setSimulationEnabled(bool enabled) { m_simulationEnabled = enabled; }
    bool isSimulationEnabled() const { return m_simulationEnabled; }

    void init() override {
        m_filter = SystemFilter::require<TransformComponent, RigidBodyComponent>();
    }

    void update(float deltaTime) override {
        if (!m_physicsWorld) return;
        const auto start = std::chrono::high_resolution_clock::now();

        syncToEngine();
        if (m_simulationEnabled) {
            const float dt = std::min(deltaTime, 0.1f);
            m_physicsWorld->step(dt);
        }
        syncFromEngine();

        lastUpdateMs = std::chrono::duration<float, std::milli>(
                           std::chrono::high_resolution_clock::now() - start).count();
    }

    // ---- Debug / profiling telemetry ----
    int attachedBodyCount() const { return static_cast<int>(m_entityHandles.size()); }
    int lastEcsRigidBodyCount = 0;
    int lastMissingColliderCount = 0;
    int lastRemovedBodyCount = 0;
    float lastSyncToMs = 0.0f;
    float lastSyncFromMs = 0.0f;
    float lastUpdateMs = 0.0f;
    uint64_t bodiesCreatedCount = 0;
    uint64_t bodiesRemovedCount = 0;

    // Persistent body handle per entity (kept stable by BodyHandle.id).
    std::unordered_map<EntityID, BodyHandle> m_entityHandles;

    // Reverse lookup for diagnostics: ECS entity that owns a PhysicsWorld body.
    EntityID findEntityForBodyId(uint64_t bodyId) const {
        if (bodyId == 0) return INVALID_ENTITY_ID;
        for (const auto& kv : m_entityHandles) {
            if (kv.second.id == bodyId) return kv.first;
        }
        return INVALID_ENTITY_ID;
    }

    void syncToEngine() {
        if (!m_entityManager || !m_componentManager || !m_physicsWorld) return;
        const auto t0 = std::chrono::high_resolution_clock::now();

        auto removeEntityBody = [this](EntityID entityID) {
            auto it = m_entityHandles.find(entityID);
            if (it != m_entityHandles.end()) {
                m_physicsWorld->removeBody(it->second);
                m_entityHandles.erase(it);
                m_lastSync.erase(entityID);
                ++bodiesRemovedCount;
            }
        };

        std::unordered_set<EntityID> liveRigidEntities;
        int rigidCount = 0;
        int missingCollider = 0;

        forEach(*m_entityManager, *m_componentManager,
            [&](EntityID entityID, TransformComponent& transform, RigidBodyComponent& ecsRb) {
                liveRigidEntities.insert(entityID);
                ++rigidCount;

                // No collider: do not simulate. Release any body that used to exist.
                if (ecsRb.colliderType == ColliderType::NONE) {
                    ++missingCollider;
                    removeEntityBody(entityID);
                    return;
                }

                BodyHandle handle;
                auto hit = m_entityHandles.find(entityID);
                if (hit != m_entityHandles.end()) handle = hit->second;

                RigidBody* engineBody = handle.isValid() ? m_physicsWorld->getBody(handle) : nullptr;
                const bool isNewBody = (engineBody == nullptr);
                if (isNewBody) {
                    RigidBody fresh;
                    handle = m_physicsWorld->addBody(fresh);
                    m_entityHandles[entityID] = handle;
                    engineBody = m_physicsWorld->getBody(handle);
                    ++bodiesCreatedCount;
                    if (!engineBody) return;
                }

                const bool isDynamic = (ecsRb.bodyType == RigidBodyType::DYNAMIC);

                // Detect an external edit to a dynamic body's transform (editor
                // gizmo/Details/code teleport). Physics that we wrote back last
                // frame is recorded in m_lastSync and is NOT an external edit.
                bool externalTransformEdit = isNewBody;
                if (isDynamic && !isNewBody) {
                    auto sit = m_lastSync.find(entityID);
                    if (sit == m_lastSync.end() || !sit->second.valid) {
                        externalTransformEdit = true;
                    } else {
                        const float posDelta = glm::length(transform.position - sit->second.ecsPosition);
                        const float rotDot = std::abs(glm::dot(
                            glm::normalize(transform.rotation), glm::normalize(sit->second.ecsRotation)));
                        externalTransformEdit = posDelta > 1e-3f || rotDot < 0.9998f;
                    }
                }

                if (!isDynamic || externalTransformEdit) {
                    engineBody->position = transform.position;
                    engineBody->rotation = transform.rotation;
                    engineBody->prevPosition = transform.position;
                    engineBody->prevRotation = transform.rotation;
                    if (externalTransformEdit && !isNewBody) {
                        engineBody->velocity = ecsRb.linearVelocity;
                        engineBody->angularVelocity = ecsRb.angularVelocity;
                        engineBody->isSleeping = false;
                        engineBody->sleepTime = 0.0f;
                    }
                }

                // Collider dimensions: RigidBody::scale stores full extents.
                glm::vec3 colliderScale(1.0f);
                switch (ecsRb.colliderType) {
                    case ColliderType::BOX:
                        // RigidBodyComponent::boxSize is the full size in metres
                        // (same as the rendered unit primitive / model bbox).
                        // RigidBody::scale is also full extents, so no doubling.
                        colliderScale = ecsRb.boxSize; break;
                    case ColliderType::SPHERE:
                        colliderScale = glm::vec3(ecsRb.sphereRadius * 2.0f); break;
                    case ColliderType::CAPSULE:
                        colliderScale = glm::vec3(ecsRb.capsuleRadius * 2.0f,
                                                  ecsRb.capsuleHeight,
                                                  ecsRb.capsuleRadius * 2.0f); break;
                    case ColliderType::MESH:
                        colliderScale = ecsRb.boxSize; break;
                    default:
                        colliderScale = glm::vec3(1.0f); break;
                }
                engineBody->scale = transform.scale * colliderScale;

                // Rigid body properties.
                engineBody->mass = ecsRb.mass;
                engineBody->isStatic = (ecsRb.bodyType != RigidBodyType::DYNAMIC);
                engineBody->useGravity = ecsRb.useGravity;
                engineBody->restitution = ecsRb.restitution;
                engineBody->friction = ecsRb.friction;
                // RigidBodyComponent damping is authored 0..1 where 0 = none
                // and 1 = full stop. PhysicsWorld multiplies velocity by this
                // value each substep, so convert to the multiplier form.
                engineBody->linearDamping = 1.0f - glm::clamp(ecsRb.linearDamping, 0.0f, 1.0f);
                engineBody->angularDamping = 1.0f - glm::clamp(ecsRb.angularDamping, 0.0f, 1.0f);
                engineBody->buoyancyFactor = ecsRb.buoyancyFactor;
                engineBody->density = ecsRb.density;
                engineBody->staticFriction = ecsRb.staticFriction;
                engineBody->dynamicFriction = ecsRb.dynamicFriction;
                engineBody->rollingResistance = ecsRb.rollingResistance;
                engineBody->useContinuousCollisionDetection = ecsRb.useCCD;
                engineBody->layer = ecsRb.collisionLayer;
                engineBody->isModel = false;
                engineBody->isPlayer = false;

                switch (ecsRb.colliderType) {
                    case ColliderType::BOX:
                        engineBody->colliderType = ::ColliderType::BOX;
                        engineBody->size = ecsRb.boxSize;
                        break;
                    case ColliderType::SPHERE:
                        engineBody->colliderType = ::ColliderType::SPHERE;
                        engineBody->size = glm::vec3(ecsRb.sphereRadius * 2.0f);
                        break;
                    case ColliderType::CAPSULE:
                        engineBody->colliderType = ::ColliderType::CAPSULE;
                        engineBody->size = glm::vec3(ecsRb.capsuleRadius * 2.0f,
                                                     ecsRb.capsuleHeight,
                                                     ecsRb.capsuleRadius * 2.0f);
                        break;
                    case ColliderType::MESH:
                        engineBody->colliderType = ::ColliderType::MESH;
                        engineBody->size = ecsRb.boxSize;
                        break;
                    default:
                        engineBody->colliderType = ::ColliderType::BOX;
                        engineBody->size = ecsRb.boxSize;
                        break;
                }

                // Velocity / force are copied from the ECS component. syncFromEngine
                // writes the stepped velocity back, so this is a no-op for dynamic
                // bodies unless gameplay/UI explicitly changes the component.
                engineBody->velocity = ecsRb.linearVelocity;
                engineBody->angularVelocity = ecsRb.angularVelocity;
                engineBody->forceAccumulator = ecsRb.force;
                engineBody->torqueAccumulator = ecsRb.torque;
            });

        // Release bodies for deleted entities / removed RigidBodyComponent.
        lastRemovedBodyCount = 0;
        for (auto it = m_entityHandles.begin(); it != m_entityHandles.end();) {
            if (liveRigidEntities.find(it->first) == liveRigidEntities.end()) {
                m_physicsWorld->removeBody(it->second);
                m_lastSync.erase(it->first);
                it = m_entityHandles.erase(it);
                ++bodiesRemovedCount;
                ++lastRemovedBodyCount;
            } else {
                ++it;
            }
        }

        lastEcsRigidBodyCount = rigidCount;
        lastMissingColliderCount = missingCollider;
        lastSyncToMs = std::chrono::duration<float, std::milli>(
                           std::chrono::high_resolution_clock::now() - t0).count();
    }

    void syncFromEngine() {
        if (!m_entityManager || !m_componentManager || !m_physicsWorld) return;
        const auto t0 = std::chrono::high_resolution_clock::now();

        for (auto& [entityID, handle] : m_entityHandles) {
            RigidBody* engineBody = m_physicsWorld->getBody(handle);
            if (!engineBody) continue;

            auto* ecsTransform = getComponent<TransformComponent>(entityID);
            auto* ecsRb = getComponent<RigidBodyComponent>(entityID);
            if (!ecsTransform || !ecsRb) continue;

            // Static/kinematic bodies are transform-driven; copying their
            // (unchanged) engine transform back would overwrite an edit made
            // this frame. Only dynamic bodies write back.
            if (ecsRb->bodyType == RigidBodyType::DYNAMIC) {
                ecsTransform->position = engineBody->position;
                ecsTransform->rotation = engineBody->rotation;
                // The renderer/gizmo read the cached model matrix; without this
                // the simulated body moves in physics but the mesh stays at its
                // spawn transform.
                ecsTransform->markDirty();
                ecsRb->linearVelocity = engineBody->velocity;
                ecsRb->angularVelocity = engineBody->angularVelocity;
                ecsRb->isGrounded = engineBody->onGround;
                ecsRb->force = engineBody->forceAccumulator;
                ecsRb->torque = engineBody->torqueAccumulator;

                LastSyncState& ls = m_lastSync[entityID];
                ls.ecsPosition = ecsTransform->position;
                ls.ecsRotation = ecsTransform->rotation;
                ls.valid = true;
            } else {
                // Record current static/kinematic transform so an edit next
                // frame is visible to the engine copy too.
                LastSyncState& ls = m_lastSync[entityID];
                ls.ecsPosition = ecsTransform->position;
                ls.ecsRotation = ecsTransform->rotation;
                ls.valid = true;
            }
        }
        lastSyncFromMs = std::chrono::duration<float, std::milli>(
                             std::chrono::high_resolution_clock::now() - t0).count();
    }

    void applyForce(Entity entity, const glm::vec3& force) {
        if (RigidBody* body = getRigidBody(entity)) body->forceAccumulator += force;
    }

    void applyImpulse(Entity entity, const glm::vec3& impulse) {
        if (RigidBody* body = getRigidBody(entity)) {
            if (body->mass > 0.0f) body->velocity += impulse / body->mass;
        }
    }

    // Get engine body for an entity (nullptr when not attached).
    RigidBody* getRigidBody(Entity entity) {
        if (!m_physicsWorld) return nullptr;
        auto it = m_entityHandles.find(entity.id);
        return (it != m_entityHandles.end())
                   ? m_physicsWorld->getBody(it->second) : nullptr;
    }

    const RigidBody* getRigidBody(Entity entity) const {
        if (!m_physicsWorld) return nullptr;
        auto it = m_entityHandles.find(entity.id);
        return (it != m_entityHandles.end())
                   ? m_physicsWorld->getBody(it->second) : nullptr;
    }

    // Backward-compatible pointer accessor.
    RigidBody* getEngineBody(Entity entity) { return getRigidBody(entity); }

    const char* getName() const override { return "PhysicsSystem (Integrated)"; }

private:
    struct LastSyncState {
        glm::vec3 ecsPosition{0.0f};
        glm::quat ecsRotation{1.0f, 0.0f, 0.0f, 0.0f};
        bool valid = false;
    };

    PhysicsWorld* m_physicsWorld = nullptr;
    glm::vec3 m_gravity{0.0f, -9.81f, 0.0f};
    int m_substeps = 4;
    bool m_simulationEnabled = true;
    std::unordered_map<EntityID, LastSyncState> m_lastSync;
};

} // namespace ecs
