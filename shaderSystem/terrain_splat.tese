#version 430 core
layout(triangles, ccw, fractional_even_spacing) in;

layout(location=0) in vec3 tcWorldPos[];
layout(location=1) in vec3 tcWorldNormal[];
layout(location=2) in vec2 tcWorldUV[];
layout(location=3) in vec3 tcViewDir[];
layout(location=4) in float tcSkirtDrop[];
layout(location=5) in float tcWorldCurvature[];

layout(location=0) out vec3 vWorldPos;
layout(location=1) out vec3 vWorldNormal;
layout(location=2) out vec2 vWorldUV;
layout(location=3) out vec3 vViewDir;
layout(location=4) out float vSkirtDrop;
layout(location=5) out float vWorldCurvature;

uniform mat4 uView;
uniform mat4 uProjection;
uniform vec3 uViewPos;
uniform sampler2D uHeightMap;
uniform vec2 uHeightMapSize;
uniform float uTexScale;
uniform float uHeightScale;

vec2 toHeightUV(vec2 worldXZ) {
    return (worldXZ + 0.5) / uHeightMapSize;
}

float sampleBaseHeight(vec2 worldXZ) {
    return texture(uHeightMap, toHeightUV(worldXZ)).r;
}

// Smooth 2D value noise (avoids high-frequency sin() static spikes)
float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float smoothNoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// Smooth ridged fBm for geological rock strata & natural ground undulation
float ridgedFbm(vec2 p) {
    float sum = 0.0;
    float amp = 0.5;
    float freq = 1.0;
    mat2 rot = mat2(0.8, -0.6, 0.6, 0.8);
    for (int i = 0; i < 3; ++i) {
        float n = 1.0 - abs(smoothNoise(p * freq) * 2.0 - 1.0);
        sum += (n * n) * amp;
        p = rot * p;
        freq *= 2.07;
        amp *= 0.48;
    }
    return sum;
}

// Combined height function (heightmap + slope-aware micro-relief)
// Kept coherent so normal stencil and displacement match 1:1.
float evalDetailedHeight(vec2 worldXZ, float distFade) {
    float baseH = sampleBaseHeight(worldXZ);
    if (distFade <= 0.001) return baseH;

    // Estimate macro slope from heightmap
    const float ks = 0.5;
    float dx = (sampleBaseHeight(worldXZ + vec2(ks, 0.0)) - sampleBaseHeight(worldXZ - vec2(ks, 0.0))) / (2.0 * ks);
    float dz = (sampleBaseHeight(worldXZ + vec2(0.0, ks)) - sampleBaseHeight(worldXZ - vec2(0.0, ks))) / (2.0 * ks);
    float slope = 1.0 - normalize(vec3(-dx, 1.0, -dz)).y;

    // Gentle undulation on flat ground (~2cm, safe for foot IK) + stronger crags on cliffs (~14cm)
    float detailAmp = mix(0.02, 0.14, smoothstep(0.15, 0.55, slope));
    float relief = (ridgedFbm(worldXZ * 0.45) - 0.45) * detailAmp * distFade;
    return baseH + relief;
}

void main() {
    vec2 worldXZ = gl_TessCoord.x * tcWorldPos[0].xz
                 + gl_TessCoord.y * tcWorldPos[1].xz
                 + gl_TessCoord.z * tcWorldPos[2].xz;

    float skirtDrop = gl_TessCoord.x * tcSkirtDrop[0]
                    + gl_TessCoord.y * tcSkirtDrop[1]
                    + gl_TessCoord.z * tcSkirtDrop[2];

    float camDist  = distance(uViewPos.xz, worldXZ);
    float distFade = 1.0 - smoothstep(20.0, 75.0, camDist);

    // Sample center + 4 neighbors for tight normal and curvature
    const float k = 0.25;
    float hC = evalDetailedHeight(worldXZ, distFade);
    float hL = evalDetailedHeight(worldXZ + vec2(-k, 0.0), distFade);
    float hR = evalDetailedHeight(worldXZ + vec2(+k, 0.0), distFade);
    float hD = evalDetailedHeight(worldXZ + vec2(0.0, -k), distFade);
    float hU = evalDetailedHeight(worldXZ + vec2(0.0, +k), distFade);

    float dhdx = (hR - hL) / (2.0 * k);
    float dhdz = (hU - hD) / (2.0 * k);

    vec3 worldPos = vec3(worldXZ.x, hC + skirtDrop, worldXZ.y);

    vWorldPos       = worldPos;
    vWorldNormal    = normalize(vec3(-dhdx, 1.0, -dhdz));
    vWorldUV        = worldXZ / max(uTexScale, 1e-4);
    vViewDir        = uViewPos - worldPos;
    vSkirtDrop      = skirtDrop;
    vWorldCurvature = clamp((hC - 0.25 * (hL + hR + hD + hU)) * 4.0, -1.0, 1.0);

    gl_Position = uProjection * uView * vec4(worldPos, 1.0);
}
