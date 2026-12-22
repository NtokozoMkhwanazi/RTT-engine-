#version 430 core
layout(vertices = 3) out;

layout(location=0) in vec3 vWorldPos[];
layout(location=1) in vec3 vWorldNormal[];
layout(location=2) in vec2 vWorldUV[];
layout(location=3) in vec3 vViewDir[];
layout(location=4) in float vSkirtDrop[];
layout(location=5) in float vWorldCurvature[];

layout(location=0) out vec3 tcWorldPos[];
layout(location=1) out vec3 tcWorldNormal[];
layout(location=2) out vec2 tcWorldUV[];
layout(location=3) out vec3 tcViewDir[];
layout(location=4) out float tcSkirtDrop[];
layout(location=5) out float tcWorldCurvature[];

uniform vec3 uViewPos;
uniform mat4 uView;
uniform mat4 uProjection;
uniform float uTessFactorOuter; // e.g. 32.0
uniform float uTessFactorInner; // e.g. 32.0
uniform float uTessFadeDist;    // e.g. 60.0
uniform float uWaterLevel;

void main() {
    tcWorldPos[gl_InvocationID]       = vWorldPos[gl_InvocationID];
    tcWorldNormal[gl_InvocationID]    = vWorldNormal[gl_InvocationID];
    tcWorldUV[gl_InvocationID]        = vWorldUV[gl_InvocationID];
    tcViewDir[gl_InvocationID]        = vViewDir[gl_InvocationID];
    tcSkirtDrop[gl_InvocationID]      = vSkirtDrop[gl_InvocationID];
    tcWorldCurvature[gl_InvocationID] = vWorldCurvature[gl_InvocationID];

    if (gl_InvocationID == 0) {
        // 1. Back-face culling (keep generous margin for displaced cliff peaks)
        vec3 edge1 = vWorldPos[1] - vWorldPos[0];
        vec3 edge2 = vWorldPos[2] - vWorldPos[0];
        vec3 patchNormal = normalize(cross(edge1, edge2));
        vec3 patchCenter = (vWorldPos[0] + vWorldPos[1] + vWorldPos[2]) / 3.0;
        vec3 viewDir = normalize(uViewPos - patchCenter);
        if (dot(patchNormal, viewDir) < -0.35) {
            gl_TessLevelOuter[0] = 1.0;
            gl_TessLevelOuter[1] = 1.0;
            gl_TessLevelOuter[2] = 1.0;
            gl_TessLevelInner[0] = 1.0;
            return;
        }

        // 2. Underwater patch collapse
        if (vWorldPos[0].y < (uWaterLevel - 2.0) &&
            vWorldPos[1].y < (uWaterLevel - 2.0) &&
            vWorldPos[2].y < (uWaterLevel - 2.0)) {
            gl_TessLevelOuter[0] = 1.0;
            gl_TessLevelOuter[1] = 1.0;
            gl_TessLevelOuter[2] = 1.0;
            gl_TessLevelInner[0] = 1.0;
            return;
        }

        // 3. Screen-space projected edge-length tessellation
        // Note: In OpenGL triangles, Outer[0] is opposite vertex 0 (edge 1-2),
        // Outer[1] is opposite vertex 1 (edge 2-0), Outer[2] is opposite vertex 2 (edge 0-1).
        vec3 v0 = (uView * vec4(vWorldPos[0], 1.0)).xyz;
        vec3 v1 = (uView * vec4(vWorldPos[1], 1.0)).xyz;
        vec3 v2 = (uView * vec4(vWorldPos[2], 1.0)).xyz;

        float fy = uProjection[1][1];
        float viewportHeight = 1080.0;
        float projScale = fy * (viewportHeight * 0.5);

        float dist12 = max(length((v1 + v2) * 0.5), 0.5);
        float dist20 = max(length((v2 + v0) * 0.5), 0.5);
        float dist01 = max(length((v0 + v1) * 0.5), 0.5);

        float pxEdge12 = (distance(v1, v2) * projScale) / dist12;
        float pxEdge20 = (distance(v2, v0) * projScale) / dist20;
        float pxEdge01 = (distance(v0, v1) * projScale) / dist01;

        float maxOuter = max(uTessFactorOuter, 1.0);
        float maxInner = max(uTessFactorInner, 1.0);
        float pixelsPerTri = 8.0; // Target ~8 pixels per subdivided triangle edge

        float t0 = clamp(pxEdge12 / pixelsPerTri, 1.0, maxOuter);
        float t1 = clamp(pxEdge20 / pixelsPerTri, 1.0, maxOuter);
        float t2 = clamp(pxEdge01 / pixelsPerTri, 1.0, maxOuter);

        gl_TessLevelOuter[0] = t0;
        gl_TessLevelOuter[1] = t1;
        gl_TessLevelOuter[2] = t2;
        gl_TessLevelInner[0] = clamp((t0 + t1 + t2) / 3.0, 1.0, maxInner);
    }
}
