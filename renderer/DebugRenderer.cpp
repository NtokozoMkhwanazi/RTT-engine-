#include "DebugRenderer.h"
#include <iostream>
#include <cmath>
#include <algorithm>

// ============================================================================
// Shader Sources
// ============================================================================

static const char* debugVertexShader = R"(
#version 330 core
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec3 aColor;

out vec3 vColor;

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProjection;

void main() {
    vColor = aColor;
    gl_Position = uProjection * uView * uModel * vec4(aPos, 1.0);
}
)";

static const char* debugFragmentShader = R"(
#version 330 core
in vec3 vColor;
out vec4 fragColor;

void main() {
    fragColor = vec4(vColor, 1.0);
}
)";

// ============================================================================
// Global Instance
// ============================================================================

DebugRenderer g_debugRenderer;

// ============================================================================
// DebugRenderer Implementation
// ============================================================================

DebugRenderer::DebugRenderer() {}

DebugRenderer::~DebugRenderer() {
    shutdown();
}

bool DebugRenderer::initialize() {
    if (m_initialized) return true;

    createShaderProgram();
    
    // Create VAO and VBO
    glGenVertexArrays(1, &m_VAO);
    glGenBuffers(1, &m_VBO);
    
    glBindVertexArray(m_VAO);
    glBindBuffer(GL_ARRAY_BUFFER, m_VBO);
    
    // Position attribute
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)0);
    glEnableVertexAttribArray(0);
    
    // Color attribute
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)offsetof(Vertex, color));
    glEnableVertexAttribArray(1);
    
    glBindVertexArray(0);
    
    m_initialized = true;
    std::cout << "[DebugRenderer] Initialized\n";
    
    return true;
}

void DebugRenderer::shutdown() {
    if (m_VAO != 0) glDeleteVertexArrays(1, &m_VAO);
    if (m_VBO != 0) glDeleteBuffers(1, &m_VBO);
    if (m_shaderProgram != 0) glDeleteProgram(m_shaderProgram);
    
    m_initialized = false;
}

void DebugRenderer::createShaderProgram() {
    // Compile vertex shader
    GLuint vertexShader = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(vertexShader, 1, &debugVertexShader, nullptr);
    glCompileShader(vertexShader);
    
    // Check for compilation errors
    GLint success;
    glGetShaderiv(vertexShader, GL_COMPILE_STATUS, &success);
    if (!success) {
        char infoLog[512];
        glGetShaderInfoLog(vertexShader, 512, nullptr, infoLog);
        std::cerr << "[DebugRenderer] Vertex shader compilation failed: " << infoLog << "\n";
        return;
    }
    
    // Compile fragment shader
    GLuint fragmentShader = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(fragmentShader, 1, &debugFragmentShader, nullptr);
    glCompileShader(fragmentShader);
    
    glGetShaderiv(fragmentShader, GL_COMPILE_STATUS, &success);
    if (!success) {
        char infoLog[512];
        glGetShaderInfoLog(fragmentShader, 512, nullptr, infoLog);
        std::cerr << "[DebugRenderer] Fragment shader compilation failed: " << infoLog << "\n";
        return;
    }
    
    // Link program
    m_shaderProgram = glCreateProgram();
    glAttachShader(m_shaderProgram, vertexShader);
    glAttachShader(m_shaderProgram, fragmentShader);
    glLinkProgram(m_shaderProgram);
    
    glGetProgramiv(m_shaderProgram, GL_LINK_STATUS, &success);
    if (!success) {
        char infoLog[512];
        glGetProgramInfoLog(m_shaderProgram, 512, nullptr, infoLog);
        std::cerr << "[DebugRenderer] Shader program linking failed: " << infoLog << "\n";
        return;
    }
    
    glDeleteShader(vertexShader);
    glDeleteShader(fragmentShader);
}

void DebugRenderer::beginFrame(const glm::mat4& view, const glm::mat4& projection) {
    if (!m_initialized) return;
    
    m_viewMatrix = view;
    m_projectionMatrix = projection;
    m_vertices.clear();
    m_inFrame = true;
}

void DebugRenderer::endFrame() {
    if (!m_initialized || !m_inFrame) return;
    
    if (m_vertices.empty()) {
        m_inFrame = false;
        return;
    }
    
    // Upload vertices
    uploadVertices();
    
    // Draw
    glUseProgram(m_shaderProgram);
    
    GLint viewLoc = glGetUniformLocation(m_shaderProgram, "uView");
    GLint projLoc = glGetUniformLocation(m_shaderProgram, "uProjection");
    GLint modelLoc = glGetUniformLocation(m_shaderProgram, "uModel");
    
    glUniformMatrix4fv(viewLoc, 1, GL_FALSE, &m_viewMatrix[0][0]);
    glUniformMatrix4fv(projLoc, 1, GL_FALSE, &m_projectionMatrix[0][0]);
    
    glm::mat4 model = glm::mat4(1.0f);
    glUniformMatrix4fv(modelLoc, 1, GL_FALSE, &model[0][0]);
    
    glBindVertexArray(m_VAO);
    glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(m_vertices.size()));
    glBindVertexArray(0);
    
    glUseProgram(0);
    
    m_vertices.clear();
    m_inFrame = false;
}

void DebugRenderer::uploadVertices() {
    glBindBuffer(GL_ARRAY_BUFFER, m_VBO);
    glBufferData(GL_ARRAY_BUFFER, m_vertices.size() * sizeof(Vertex), 
                 m_vertices.data(), GL_DYNAMIC_DRAW);
}

void DebugRenderer::drawGrid(const glm::vec3& center, float size, int divisions, const glm::vec3& color) {
    if (!m_inFrame) return;
    
    float halfSize = size * 0.5f;
    float step = size / static_cast<float>(divisions);
    
    // Draw lines along X axis
    for (int i = 0; i <= divisions; i++) {
        float z = center.z - halfSize + i * step;
        
        // Color based on position (darker for major lines)
        glm::vec3 lineColor = (i % 5 == 0) ? color : color * 0.5f;
        
        m_vertices.push_back({{center.x - halfSize, center.y, z}, lineColor});
        m_vertices.push_back({{center.x + halfSize, center.y, z}, lineColor});
    }
    
    // Draw lines along Z axis
    for (int i = 0; i <= divisions; i++) {
        float x = center.x - halfSize + i * step;
        
        glm::vec3 lineColor = (i % 5 == 0) ? color : color * 0.5f;
        
        m_vertices.push_back({{x, center.y, center.z - halfSize}, lineColor});
        m_vertices.push_back({{x, center.y, center.z + halfSize}, lineColor});
    }
}

void DebugRenderer::drawBox(const glm::vec3& position, const glm::vec3& size, const glm::vec3& color, bool wireframe) {
    if (!m_inFrame) return;
    
    glm::vec3 halfSize = size * 0.5f;
    glm::vec3 min = position - halfSize;
    glm::vec3 max = position + halfSize;
    
    // 12 edges of the box
    // Bottom face
    m_vertices.push_back({{min.x, min.y, min.z}, color});
    m_vertices.push_back({{max.x, min.y, min.z}, color});
    
    m_vertices.push_back({{max.x, min.y, min.z}, color});
    m_vertices.push_back({{max.x, min.y, max.z}, color});
    
    m_vertices.push_back({{max.x, min.y, max.z}, color});
    m_vertices.push_back({{min.x, min.y, max.z}, color});
    
    m_vertices.push_back({{min.x, min.y, max.z}, color});
    m_vertices.push_back({{min.x, min.y, min.z}, color});
    
    // Top face
    m_vertices.push_back({{min.x, max.y, min.z}, color});
    m_vertices.push_back({{max.x, max.y, min.z}, color});
    
    m_vertices.push_back({{max.x, max.y, min.z}, color});
    m_vertices.push_back({{max.x, max.y, max.z}, color});
    
    m_vertices.push_back({{max.x, max.y, max.z}, color});
    m_vertices.push_back({{min.x, max.y, max.z}, color});
    
    m_vertices.push_back({{min.x, max.y, max.z}, color});
    m_vertices.push_back({{min.x, max.y, min.z}, color});
    
    // Vertical edges
    m_vertices.push_back({{min.x, min.y, min.z}, color});
    m_vertices.push_back({{min.x, max.y, min.z}, color});
    
    m_vertices.push_back({{max.x, min.y, min.z}, color});
    m_vertices.push_back({{max.x, max.y, min.z}, color});
    
    m_vertices.push_back({{max.x, min.y, max.z}, color});
    m_vertices.push_back({{max.x, max.y, max.z}, color});
    
    m_vertices.push_back({{min.x, min.y, max.z}, color});
    m_vertices.push_back({{min.x, max.y, max.z}, color});
}

void DebugRenderer::drawAxes(float size) {
    if (!m_inFrame) return;
    
    // X axis - red
    m_vertices.push_back({{0.0f, 0.0f, 0.0f}, glm::vec3(1.0f, 0.0f, 0.0f)});
    m_vertices.push_back({{size, 0.0f, 0.0f}, glm::vec3(1.0f, 0.0f, 0.0f)});
    
    // Y axis - green
    m_vertices.push_back({{0.0f, 0.0f, 0.0f}, glm::vec3(0.0f, 1.0f, 0.0f)});
    m_vertices.push_back({{0.0f, size, 0.0f}, glm::vec3(0.0f, 1.0f, 0.0f)});
    
    // Z axis - blue
    m_vertices.push_back({{0.0f, 0.0f, 0.0f}, glm::vec3(0.0f, 0.0f, 1.0f)});
    m_vertices.push_back({{0.0f, 0.0f, size}, glm::vec3(0.0f, 0.0f, 1.0f)});
}

void DebugRenderer::drawPoint(const glm::vec3& position, const glm::vec3& color, float size) {
    if (!m_inFrame) return;
    
    // Draw a small box around the point
    drawBox(position, glm::vec3(size), color);
}

void DebugRenderer::drawLine(const glm::vec3& start, const glm::vec3& end, const glm::vec3& color) {
    if (!m_inFrame) return;
    
    m_vertices.push_back({start, color});
    m_vertices.push_back({end, color});
}

void DebugRenderer::drawLineThick(const glm::vec3& start, const glm::vec3& end, const glm::vec3& color, float radius) {
    if (!m_inFrame) return;
    glm::vec3 d = end - start;
    const float len = glm::length(d);
    if (len < 1e-6f) return;
    d /= len;
    const glm::vec3 ref = (std::abs(d.y) < 0.9f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 u = glm::normalize(glm::cross(d, ref)) * radius;
    const glm::vec3 v = glm::normalize(glm::cross(d, u)) * radius;
    drawLine(start, end, color);
    drawLine(start + u, end + u, color);
    drawLine(start - u, end - u, color);
    drawLine(start + v, end + v, color);
    drawLine(start - v, end - v, color);
}

void DebugRenderer::drawArrow(const glm::vec3& start, const glm::vec3& end, const glm::vec3& color, float headSize) {
    if (!m_inFrame) return;
    drawLine(start, end, color);
    glm::vec3 d = end - start;
    const float len = glm::length(d);
    if (len < 1e-5f) return;
    d /= len;
    const float hs = std::min(headSize, len * 0.45f);
    const glm::vec3 ref = (std::abs(d.y) < 0.9f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 u = glm::normalize(glm::cross(d, ref)) * hs * 0.5f;
    const glm::vec3 v = glm::normalize(glm::cross(d, u)) * hs * 0.5f;
    const glm::vec3 base = end - d * hs;
    drawLine(end, base + u, color);
    drawLine(end, base - u, color);
    drawLine(end, base + v, color);
    drawLine(end, base - v, color);
}

void DebugRenderer::drawCircleXZ(const glm::vec3& center, float radius, const glm::vec3& color) {
    if (!m_inFrame) return;
    const int segments = 32;
    const float step = (2.0f * glm::pi<float>()) / static_cast<float>(segments);
    for (int i = 0; i < segments; ++i) {
        float a0 = step * static_cast<float>(i);
        float a1 = step * static_cast<float>(i + 1);
        glm::vec3 p0(center.x + radius * cosf(a0), center.y, center.z + radius * sinf(a0));
        glm::vec3 p1(center.x + radius * cosf(a1), center.y, center.z + radius * sinf(a1));
        m_vertices.push_back({p0, color});
        m_vertices.push_back({p1, color});
    }
}

void DebugRenderer::drawSphereWire(const glm::vec3& center, float radius, const glm::vec3& color, int segments) {
    if (!m_inFrame || radius <= 1e-5f) return;
    if (segments < 6) segments = 6;
    const float step = (2.0f * glm::pi<float>()) / static_cast<float>(segments);
    for (int i = 0; i < segments; ++i) {
        const float a0 = step * static_cast<float>(i);
        const float a1 = step * static_cast<float>(i + 1);
        const float c0 = cosf(a0), s0 = sinf(a0);
        const float c1 = cosf(a1), s1 = sinf(a1);
        // XY circle, XZ circle, YZ circle.
        m_vertices.push_back({{center.x + radius * c0, center.y + radius * s0, center.z}, color});
        m_vertices.push_back({{center.x + radius * c1, center.y + radius * s1, center.z}, color});
        m_vertices.push_back({{center.x + radius * c0, center.y, center.z + radius * s0}, color});
        m_vertices.push_back({{center.x + radius * c1, center.y, center.z + radius * s1}, color});
        m_vertices.push_back({{center.x, center.y + radius * c0, center.z + radius * s0}, color});
        m_vertices.push_back({{center.x, center.y + radius * c1, center.z + radius * s1}, color});
    }
}

void DebugRenderer::drawCapsuleWire(const glm::vec3& center, float radius, float segmentHeight,
                                    const glm::vec3& color, int segments) {
    if (!m_inFrame || radius <= 1e-5f) return;
    if (segments < 6) segments = 6;
    const float half = (segmentHeight > 0.0f ? segmentHeight : 0.0f) * 0.5f;
    const glm::vec3 top(center.x, center.y + half, center.z);
    const glm::vec3 bot(center.x, center.y - half, center.z);
    const float step = (2.0f * glm::pi<float>()) / static_cast<float>(segments);
    for (int i = 0; i < segments; ++i) {
        const float a0 = step * static_cast<float>(i);
        const float a1 = step * static_cast<float>(i + 1);
        const float c0 = cosf(a0), s0 = sinf(a0);
        const float c1 = cosf(a1), s1 = sinf(a1);
        // End rings.
        m_vertices.push_back({{top.x + radius * c0, top.y, top.z + radius * s0}, color});
        m_vertices.push_back({{top.x + radius * c1, top.y, top.z + radius * s1}, color});
        m_vertices.push_back({{bot.x + radius * c0, bot.y, bot.z + radius * s0}, color});
        m_vertices.push_back({{bot.x + radius * c1, bot.y, bot.z + radius * s1}, color});
        // Vertical side lines.
        m_vertices.push_back({{center.x + radius * c0, bot.y, center.z + radius * s0}, color});
        m_vertices.push_back({{center.x + radius * c0, top.y, center.z + radius * s0}, color});
    }
    // Hemispherical end caps in the XY and YZ planes (semicircles 0..PI).
    const int arcSegs = (segments + 1) / 2;
    const float arcStep = glm::pi<float>() / static_cast<float>(arcSegs);
    for (int i = 0; i < arcSegs; ++i) {
        const float a0 = arcStep * static_cast<float>(i);
        const float a1 = arcStep * static_cast<float>(i + 1);
        const float c0 = cosf(a0), s0 = sinf(a0);
        const float c1 = cosf(a1), s1 = sinf(a1);
        // XY plane: top dome bulges up, bottom dome bulges down.
        m_vertices.push_back({{top.x + radius * c0, top.y + radius * s0, top.z}, color});
        m_vertices.push_back({{top.x + radius * c1, top.y + radius * s1, top.z}, color});
        m_vertices.push_back({{bot.x + radius * c0, bot.y - radius * s0, bot.z}, color});
        m_vertices.push_back({{bot.x + radius * c1, bot.y - radius * s1, bot.z}, color});
        // YZ plane.
        m_vertices.push_back({{top.x, top.y + radius * s0, top.z + radius * c0}, color});
        m_vertices.push_back({{top.x, top.y + radius * s1, top.z + radius * c1}, color});
        m_vertices.push_back({{bot.x, bot.y - radius * s0, bot.z + radius * c0}, color});
        m_vertices.push_back({{bot.x, bot.y - radius * s1, bot.z + radius * c1}, color});
    }
}
