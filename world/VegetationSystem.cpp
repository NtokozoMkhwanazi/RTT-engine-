#include "VegetationSystem.h"
#include "TerrainChunk.h"
#include <cmath>
#include <algorithm>

// Smooth 2D value noise helper for organic grove/meadow clustering
static float vegHash2D(float x, float z) {
    float h = std::sin(x * 127.1f + z * 311.7f) * 43758.5453123f;
    return h - std::floor(h);
}

static float vegValueNoise(float x, float z) {
    float ix = std::floor(x), iz = std::floor(z);
    float fx = x - ix,        fz = z - iz;
    float ux = fx * fx * (3.0f - 2.0f * fx);
    float uz = fz * fz * (3.0f - 2.0f * fz);
    float a = vegHash2D(ix, iz);
    float b = vegHash2D(ix + 1.0f, iz);
    float c = vegHash2D(ix, iz + 1.0f);
    float d = vegHash2D(ix + 1.0f, iz + 1.0f);
    return (a + (b - a) * ux) + (c - a) * uz + (a - b - c + d) * ux * uz;
}

VegetationSystem::VegetationSystem()
    : m_config()
{
}

VegetationSystem::VegetationSystem(const VegetationConfig& config)
    : m_config(config), m_rng(42)
{
}

void VegetationSystem::clear() {
    m_trees.clear();
    m_rocks.clear();
    m_pebbles.clear();
    m_plants.clear();
    m_instanceBuffersDirty = true;
}

void VegetationSystem::buildInstanceData() {
    m_treeInstances.clear();
    m_rockInstances.clear();

    // Convert trees to instance data
    for (const auto& tree : m_trees) {
        TreeInstance inst;
        inst.position = tree.position;
        inst.scale = tree.height / 10.0f;  // Scale based on height
        inst.type = tree.type;
        m_treeInstances.push_back(inst);
    }

    // Convert rocks to instance data
    for (const auto& rock : m_rocks) {
        RockInstance inst;
        inst.position = rock.position;
        inst.rotation = rock.rotation;
        inst.scale = rock.scale;
        inst.type = rock.type;
        m_rockInstances.push_back(inst);
    }

    m_instanceBuffersDirty = true;
}

void VegetationSystem::createInstanceBuffers() {
    if (m_treeInstanceVBO == 0) {
        glGenBuffers(1, &m_treeInstanceVBO);
    }
    if (m_rockInstanceVBO == 0) {
        glGenBuffers(1, &m_rockInstanceVBO);
    }
    updateInstanceBuffers();
}

void VegetationSystem::updateInstanceBuffers() {
    if (!m_instanceBuffersDirty) return;

    buildInstanceData();

    // Update tree instance buffer
    if (m_treeInstanceVBO != 0 && !m_treeInstances.empty()) {
        glBindBuffer(GL_ARRAY_BUFFER, m_treeInstanceVBO);
        glBufferData(GL_ARRAY_BUFFER, m_treeInstances.size() * sizeof(TreeInstance),
                     m_treeInstances.data(), GL_STATIC_DRAW);
    }

    // Update rock instance buffer
    if (m_rockInstanceVBO != 0 && !m_rockInstances.empty()) {
        glBindBuffer(GL_ARRAY_BUFFER, m_rockInstanceVBO);
        glBufferData(GL_ARRAY_BUFFER, m_rockInstances.size() * sizeof(RockInstance),
                     m_rockInstances.data(), GL_STATIC_DRAW);
    }

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    m_instanceBuffersDirty = false;
}

void VegetationSystem::renderTreesInstanced(GLuint treeVAO) const {
    if (m_treeInstances.empty() || m_treeInstanceVBO == 0) return;

    glBindVertexArray(treeVAO);
    glBindBuffer(GL_ARRAY_BUFFER, m_treeInstanceVBO);

    // Set up instanced attribute pointers (location 3, 4, 5 for mat4-like data)
    // Position (location 3)
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, sizeof(TreeInstance), (void*)0);
    glVertexAttribDivisor(3, 1);  // Per-instance

    // Scale and type (location 4)
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 2, GL_FLOAT, GL_FALSE, sizeof(TreeInstance),
                         (void*)(sizeof(float) * 3));
    glVertexAttribDivisor(4, 1);

    // Draw instanced
    glDrawElementsInstanced(GL_TRIANGLES, 0, GL_UNSIGNED_INT, 0, m_treeInstances.size());

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
}

void VegetationSystem::renderRocksInstanced(GLuint rockVAO) const {
    if (m_rockInstances.empty() || m_rockInstanceVBO == 0) return;

    glBindVertexArray(rockVAO);
    glBindBuffer(GL_ARRAY_BUFFER, m_rockInstanceVBO);

    // Set up instanced attribute pointers
    // Position (location 3)
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, sizeof(RockInstance), (void*)0);
    glVertexAttribDivisor(3, 1);

    // Rotation (location 4)
    glEnableVertexAttribArray(4);
    glVertexAttrib1f(4, 0.0f);  // Use rotation from instance data in shader
    glVertexAttribDivisor(4, 0);

    // Scale (location 5)
    glEnableVertexAttribArray(5);
    glVertexAttribPointer(5, 3, GL_FLOAT, GL_FALSE, sizeof(RockInstance),
                         (void*)(sizeof(float) * 4));
    glVertexAttribDivisor(5, 1);

    // Draw instanced
    glDrawElementsInstanced(GL_TRIANGLES, 0, GL_UNSIGNED_INT, 0, m_rockInstances.size());

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
}

void VegetationSystem::cleanupInstanceBuffers() {
    if (m_treeInstanceVBO != 0) {
        glDeleteBuffers(1, &m_treeInstanceVBO);
        m_treeInstanceVBO = 0;
    }
    if (m_rockInstanceVBO != 0) {
        glDeleteBuffers(1, &m_rockInstanceVBO);
        m_rockInstanceVBO = 0;
    }
}

void VegetationSystem::generateForChunk(int chunkX, int chunkY, float chunkSize,
                                         const std::vector<float>& heights, int heightmapSize) {
    if (heights.empty() && (chunkX != 0 || chunkY != 0)) {
        return;
    }

    float worldStartX = chunkX * chunkSize;
    float worldStartZ = chunkY * chunkSize;

    auto sampleH = [&](float wx, float wz) -> float {
        if (heights.empty() || heightmapSize <= 0) return 0.0f;
        return terrain::sampleHeightBilinear(heights.data(), heightmapSize, wx, wz);
    };

    auto sampleSlope = [&](float wx, float wz) -> float {
        if (heights.empty() || heightmapSize <= 0) return 0.0f;
        const float d = 1.5f;
        float hL = sampleH(wx - d, wz);
        float hR = sampleH(wx + d, wz);
        float hD = sampleH(wx, wz - d);
        float hU = sampleH(wx, wz + d);
        glm::vec3 n = glm::normalize(glm::vec3(hL - hR, 2.0f * d, hD - hU));
        return 1.0f - n.y; // 0 = flat, 1 = vertical
    };

    std::uniform_real_distribution<float> posDist(0.0f, chunkSize);
    std::uniform_real_distribution<float> heightDist(m_config.minTreeHeight, m_config.maxTreeHeight);
    std::uniform_int_distribution<int> typeDist(0, 2);
    std::uniform_real_distribution<float> scaleDist(0.5f, 2.0f);
    std::uniform_real_distribution<float> rotDist(0.0f, 360.0f);
    std::uniform_real_distribution<float> unitDist(0.0f, 1.0f);

    // 1. Trees: form natural groves via low-frequency noise, avoid steep cliffs & water
    int numTrees = std::min((int)(chunkSize * chunkSize * m_config.treeDensity), m_config.maxTreesPerChunk);
    for (int i = 0; i < numTrees; i++) {
        glm::vec3 pos;
        pos.x = worldStartX + posDist(m_rng);
        pos.z = worldStartZ + posDist(m_rng);

        float groveDensity = vegValueNoise(pos.x * 0.018f, pos.z * 0.018f);
        if (unitDist(m_rng) > groveDensity * 1.25f) continue;

        pos.y = sampleH(pos.x, pos.z);
        float slope = sampleSlope(pos.x, pos.z);

        if (heights.empty() || (pos.y > 5.5f && slope < 0.28f)) {
            Tree tree;
            tree.height = heightDist(m_rng) * (0.7f + 0.5f * groveDensity);
            tree.radius = tree.height * 0.15f;
            pos.y -= 0.25f;
            tree.position = pos;
            tree.type = typeDist(m_rng);
            m_trees.push_back(tree);
        }
    }

    // 2. Rock Outcrops
    int numRocks = std::min((int)(chunkSize * chunkSize * m_config.rockDensity), m_config.maxRocksPerChunk);
    const int rocksPerCluster = 4;
    const int numClusters = std::max(1, (numRocks + rocksPerCluster - 1) / rocksPerCluster);
    std::uniform_real_distribution<float> clusterJitter(-4.5f, 4.5f);
    int rocksPlaced = 0;

    for (int c = 0; c < numClusters && rocksPlaced < numRocks; c++) {
        glm::vec3 center;
        center.x = worldStartX + posDist(m_rng);
        center.z = worldStartZ + posDist(m_rng);
        float centerSlope = sampleSlope(center.x, center.z);
        float centerH = sampleH(center.x, center.z);

        if (!heights.empty() && centerSlope < 0.12f && centerH < 12.0f && unitDist(m_rng) > 0.25f) {
            continue;
        }

        const int here = std::min(rocksPerCluster, numRocks - rocksPlaced);
        for (int i = 0; i < here; i++) {
            float spread = (i == 0) ? 0.5f : 1.0f;
            glm::vec3 pos;
            pos.x = std::clamp(center.x + clusterJitter(m_rng) * spread, worldStartX, worldStartX + chunkSize - 0.01f);
            pos.z = std::clamp(center.z + clusterJitter(m_rng) * spread, worldStartZ, worldStartZ + chunkSize - 0.01f);
            pos.y = sampleH(pos.x, pos.z);

            float sizeMult = (i == 0) ? 1.35f : 0.65f;
            float sx = scaleDist(m_rng) * sizeMult;
            float sy = scaleDist(m_rng) * 0.65f * sizeMult;
            float sz = scaleDist(m_rng) * sizeMult;

            pos.y -= sy * 0.20f;

            Rock rock;
            rock.position = pos;
            rock.scale = glm::vec3(sx, sy, sz);
            rock.rotation = rotDist(m_rng);
            rock.type = (i == 0) ? 0 : typeDist(m_rng);
            m_rocks.push_back(rock);
            rocksPlaced++;
        }
    }

    // 3. Pebbles
    int numPebbles = std::min((int)(chunkSize * chunkSize * m_config.pebbleDensity), m_config.maxPebblesPerChunk);
    std::uniform_real_distribution<float> pebbleScaleDist(0.06f, 0.22f);
    for (int i = 0; i < numPebbles; i++) {
        glm::vec3 pos;
        pos.x = worldStartX + posDist(m_rng);
        pos.z = worldStartZ + posDist(m_rng);
        pos.y = sampleH(pos.x, pos.z);
        float slope = sampleSlope(pos.x, pos.z);

        if (heights.empty() || (pos.y > 4.5f && slope < 0.45f)) {
            const float s = pebbleScaleDist(m_rng);
            pos.y -= s * 0.1f;
            Rock rock;
            rock.position = pos;
            rock.scale = glm::vec3(s * 0.9f, s * 0.5f, s);
            rock.rotation = rotDist(m_rng);
            rock.type = 3;
            m_pebbles.push_back(rock);
        }
    }

    // 4. Grass & Ground Plants
    const int rawPlants = (int)(chunkSize * chunkSize * m_config.grassDensity);
    int numPlants = std::clamp(rawPlants, 30, 260);
    std::uniform_real_distribution<float> plantTypeDist(0.0f, 1.0f);
    std::uniform_real_distribution<float> plantScaleDist(0.65f, 1.45f);
    std::uniform_real_distribution<float> plantTintDist(0.0f, 1.0f);

    for (int i = 0; i < numPlants; i++) {
        glm::vec3 pos;
        pos.x = worldStartX + posDist(m_rng);
        pos.z = worldStartZ + posDist(m_rng);

        float meadowDensity = vegValueNoise(pos.x * 0.03f + 17.3f, pos.z * 0.03f + 9.1f);
        if (unitDist(m_rng) > meadowDensity * 1.3f) continue;

        pos.y = sampleH(pos.x, pos.z);
        float slope = sampleSlope(pos.x, pos.z);

        if (heights.empty() || (pos.y > 5.2f && slope < 0.25f)) {
            Plant plant;
            plant.position = pos - glm::vec3(0.0f, 0.03f, 0.0f);
            plant.scale = plantScaleDist(m_rng) * (0.75f + 0.45f * meadowDensity);
            plant.rotation = rotDist(m_rng);
            const float r = plantTypeDist(m_rng);
            plant.type = (r < 0.80f) ? 0 : (r < 0.93f) ? 1 : 2;
            const float t = plantTintDist(m_rng);
            if (plant.type == 0) {
                plant.tint = glm::mix(glm::vec3(0.55f, 0.95f, 0.45f),
                                      glm::vec3(0.85f, 0.78f, 0.42f), t);
            } else {
                plant.tint = glm::mix(glm::vec3(0.75f, 0.98f, 0.6f),
                                      glm::vec3(0.95f, 0.85f, 0.55f), t);
            }
            m_plants.push_back(plant);
        }
    }
}

bool VegetationSystem::isValidPosition(const glm::vec3& pos, const std::vector<float>& heights,
                                        int heightmapSize, float heightThreshold) const {
    if (heights.empty() || heightmapSize <= 0) return true;
    
    // Check slope (don't place on steep cliffs)
    float delta = 2.0f;
    float hL = 0, hR = 0, hD = 0, hU = 0;
    
    // Sample heights around position
    auto sampleHeight = [&](float x, float z) -> float {
        return terrain::sampleHeightBilinear(heights.data(), heightmapSize, x, z);
    };
    
    hL = sampleHeight(pos.x - delta, pos.z);
    hR = sampleHeight(pos.x + delta, pos.z);
    hD = sampleHeight(pos.x, pos.z - delta);
    hU = sampleHeight(pos.x, pos.z + delta);
    
    float slope = std::abs(hL - hR) + std::abs(hD - hU);
    
    // Too steep
    if (slope > heightThreshold) return false;
    
    // Not underwater
    if (pos.y < 3.0f) return false;
    
    return true;
}

glm::vec3 VegetationSystem::randomPositionInChunk(int chunkX, int chunkY, float chunkSize,
                                                   std::mt19937& rng) const {
    std::uniform_real_distribution<float> dist(0.0f, chunkSize);
    return glm::vec3(
        chunkX * chunkSize + dist(rng),
        0.0f,
        chunkY * chunkSize + dist(rng)
    );
}
