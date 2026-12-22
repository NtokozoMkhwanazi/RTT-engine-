#version 430 core

layout(location=0) in vec3 vWorldPos;
layout(location=1) in vec3 vWorldNormal;
layout(location=2) in vec2 vWorldUV;
layout(location=3) in vec3 vViewDir;
layout(location=4) in float vSkirtDrop;
layout(location=5) in float vWorldCurvature;

out vec4 FragColor;

uniform sampler2D uHeightMap;

uniform sampler2D uAlbedoLayers[4];
uniform sampler2D uNormalLayers[4];
uniform sampler2D uRoughLayers[4];
uniform sampler2D uAOLayers[4];
uniform sampler2D uHeightLayers[4];

uniform vec4  uLayerHeight;
uniform vec4  uLayerBlendWidth;
uniform vec4  uLayerSlope;
uniform float uLayerSharpness;
uniform vec3  uLayerTint[4];
uniform float uLayerRough[4];
uniform float uLayerMetal[4];
uniform float uLayerAo[4];
uniform float uNormalStrength;
uniform float uTexScale;

uniform sampler2D uSplatMap;
uniform float     uUseSplatMap;

uniform mat4  uView;
uniform vec3  uLightDir;
uniform vec3  uSunColor;
uniform float uSunIntensity;
uniform vec3  uViewPos;
uniform float uWaterLevel;

uniform float uParallaxScale;
uniform float uHeightScale;
uniform vec2  uHeightMapSize;

uniform sampler2DArray uShadowMapArray;
uniform float uCascadeSplits[3];
uniform mat4  uLightSpaceMatrix[3];
uniform float uShadowEnabled;

uniform vec3  uFogColorHorizon;
uniform vec3  uFogColorZenith;
uniform float uFogNear;
uniform float uFogFar;
uniform float uFogHeight;
uniform float uFogHeightFalloff;
uniform float uFogMaxOpacity;
uniform float uFogEnabled;

uniform vec3  uGroundBounce;
uniform vec3  uSkyTint;
uniform float uAmbientStrength;
uniform float uDetailNormalStrength;
uniform float uSkyLightStrength;

const float PI      = 3.14159265359;
const float FLT_EPS = 1e-4;

// ----------------------------------------------------------------------------
// Anti-tiling dual-scale rotated UV helpers (eliminates the 8m grid pattern)
// ----------------------------------------------------------------------------
vec2 rotateMacroUV(vec2 uv) {
    // Rotate by ~37 deg and scale by 0.27 so macro variation never aligns with the 8m grid
    return mat2(0.7986, -0.6018, 0.6018, 0.7986) * (uv * 0.27) + vec2(0.37, 0.19);
}

float computeMacroMask(vec2 worldXZ) {
    vec2 p = worldXZ * 0.035;
    float wave = sin(p.x + sin(p.y * 1.37)) * cos(p.y + cos(p.x * 1.73));
    return smoothstep(-0.6, 0.6, wave);
}

// ----------------------------------------------------------------------------
// POM height helpers
// ----------------------------------------------------------------------------
float layerHeight(sampler2D tex, vec2 uv, vec2 uvDx, vec2 uvDy) {
    return clamp(textureGrad(tex, uv, uvDx, uvDy).r, 0.0, 1.0);
}

float blendedLayerHeight(vec4 w, vec2 uv, vec2 uvDx, vec2 uvDy) {
    return w.x * layerHeight(uHeightLayers[0], uv, uvDx, uvDy)
         + w.y * layerHeight(uHeightLayers[1], uv, uvDx, uvDy)
         + w.z * layerHeight(uHeightLayers[2], uv, uvDx, uvDy)
         + w.w * layerHeight(uHeightLayers[3], uv, uvDx, uvDy);
}

// ----------------------------------------------------------------------------
// Cook-Torrance BRDF
// ----------------------------------------------------------------------------
float DistributionGGX(vec3 N, vec3 H, float rough) {
    float a  = rough * rough;
    float a2 = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    d = max(d, FLT_EPS);
    return max(a2, FLT_EPS) / (PI * d * d);
}

float GeometrySchlick(float NdotV, float rough) {
    float r  = rough + 1.0;
    float k  = (r * r) / 8.0;
    return NdotV / max(NdotV * (1.0 - k) + k, FLT_EPS);
}

float GeometrySmith(vec3 N, vec3 V, vec3 L, float rough) {
    return GeometrySchlick(max(dot(N, V), 0.0), rough) *
           GeometrySchlick(max(dot(N, L), 0.0), rough);
}

vec3 fresnelSchlick(float cosTheta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// ----------------------------------------------------------------------------
// CSM Shadows
// ----------------------------------------------------------------------------
float SampleCascadePCF(int cascadeIndex, float depth, vec2 baseUV) {
    vec2 texelSize = 1.0 / vec2(textureSize(uShadowMapArray, 0).xy);
    float shadow = 0.0;
    for (int x = -1; x <= 1; ++x) {
        for (int y = -1; y <= 1; ++y) {
            float pcfDepth = texture(uShadowMapArray,
                vec3(baseUV + vec2(x, y) * texelSize, float(cascadeIndex))).r;
            shadow += depth > pcfDepth ? 1.0 : 0.0;
        }
    }
    return shadow / 9.0;
}

float CascadeShadow(int cascadeIndex, vec3 fragPosWorld, vec3 N, float NdotL) {
    vec4 ls = uLightSpaceMatrix[cascadeIndex] * vec4(fragPosWorld, 1.0);
    vec3 pc = ls.xyz / ls.w;
    pc = pc * 0.5 + 0.5;

    if (pc.z > 1.0 || pc.z < 0.0 ||
        pc.x < 0.0 || pc.x > 1.0 || pc.y < 0.0 || pc.y > 1.0) {
        return 0.0;
    }

    float bias = max(0.0016 + 0.0022 * (1.0 - NdotL), 0.0006);
    return SampleCascadePCF(cascadeIndex, pc.z - bias, pc.xy);
}

float ShadowCalculationCSM(vec3 fragPosWorld, vec3 N, vec3 L) {
    float fragDepth = -(uView * vec4(fragPosWorld, 1.0)).z;

    int cascadeIndex = 2;
    for (int i = 0; i < 3; ++i) {
        if (fragDepth < uCascadeSplits[i]) {
            cascadeIndex = i;
            break;
        }
    }

    float NdotL = max(dot(N, L), 0.0);
    float shadow = CascadeShadow(cascadeIndex, fragPosWorld, N, NdotL);

    if (cascadeIndex < 2) {
        float nearSplit = (cascadeIndex == 0) ? 0.0 : uCascadeSplits[cascadeIndex - 1];
        float span      = max(uCascadeSplits[cascadeIndex] - nearSplit, 1e-3);
        float blend     = smoothstep(uCascadeSplits[cascadeIndex] - span * 0.15,
                                     uCascadeSplits[cascadeIndex], fragDepth);
        if (blend > 0.0) {
            float nextShadow = CascadeShadow(cascadeIndex + 1, fragPosWorld, N, NdotL);
            shadow = mix(shadow, nextShadow, blend);
        }
    }
    return clamp(shadow, 0.0, 1.0);
}

// ----------------------------------------------------------------------------
// Splat Weighting
// ----------------------------------------------------------------------------
vec4 computeSplatWeights(float height, float slope, vec2 worldUV) {
    vec4 hw = 1.0 - abs(height - uLayerHeight) / max(uLayerBlendWidth, 0.01);
    hw = max(hw, 0.0);
    hw = pow(hw, vec4(uLayerSharpness));

    vec4 sw = mix(vec4(1.0 - slope), vec4(slope), uLayerSlope);
    vec4 w  = hw * sw;

    if (uUseSplatMap > 0.5) {
        w *= texture(uSplatMap, worldUV).rgba;
    }

    float s = w.x + w.y + w.z + w.w;
    if (s < FLT_EPS) return vec4(0.25);
    return w / s;
}

// ----------------------------------------------------------------------------
// True 3-Axis Triplanar + Rotated Macro Anti-Tiling Samplers
// Fixes both the 8m grid pattern and Y-axis cliff stretching on all wall faces.
// ----------------------------------------------------------------------------
vec3 sampleAlbedoTri(sampler2D tex, vec2 uvX, vec2 uvY, vec2 uvZ, vec3 triBlend, float macroMask) {
    vec3 cX = mix(texture(tex, uvX).rgb, texture(tex, rotateMacroUV(uvX)).rgb, macroMask);
    vec3 cY = mix(texture(tex, uvY).rgb, texture(tex, rotateMacroUV(uvY)).rgb, macroMask);
    vec3 cZ = mix(texture(tex, uvZ).rgb, texture(tex, rotateMacroUV(uvZ)).rgb, macroMask);
    return cX * triBlend.x + cY * triBlend.y + cZ * triBlend.z;
}

vec3 sampleNormalTri(sampler2D tex, vec2 uvX, vec2 uvY, vec2 uvZ, vec3 triBlend, float macroMask) {
    vec3 nX = mix(texture(tex, uvX).rgb, texture(tex, rotateMacroUV(uvX)).rgb, macroMask) * 2.0 - 1.0;
    vec3 nY = mix(texture(tex, uvY).rgb, texture(tex, rotateMacroUV(uvY)).rgb, macroMask) * 2.0 - 1.0;
    vec3 nZ = mix(texture(tex, uvZ).rgb, texture(tex, rotateMacroUV(uvZ)).rgb, macroMask) * 2.0 - 1.0;
    return normalize(nX * triBlend.x + nY * triBlend.y + nZ * triBlend.z);
}

float sampleRTri(sampler2D tex, vec2 uvX, vec2 uvY, vec2 uvZ, vec3 triBlend, float macroMask) {
    float rX = mix(texture(tex, uvX).r, texture(tex, rotateMacroUV(uvX)).r, macroMask);
    float rY = mix(texture(tex, uvY).r, texture(tex, rotateMacroUV(uvY)).r, macroMask);
    float rZ = mix(texture(tex, uvZ).r, texture(tex, rotateMacroUV(uvZ)).r, macroMask);
    return rX * triBlend.x + rY * triBlend.y + rZ * triBlend.z;
}

vec3 composeNormal(vec3 detailTangent, vec3 geomNormal, float strength) {
    if (strength < FLT_EPS) return normalize(geomNormal);
    vec3 N = normalize(geomNormal);
    vec3 T = abs(N.y) < 0.99 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 0.0, 1.0);
    vec3 B = normalize(cross(N, T));
    T = normalize(cross(B, N));
    mat3 TBN = mat3(T, B, N);
    return normalize(N + TBN * detailTangent * strength);
}

vec3 heightFog(vec3 color, vec3 worldPos, vec3 viewPos, vec3 viewDir) {
    float dist = distance(worldPos, viewPos);
    float heightFactor = exp(-max(0.0, worldPos.y - uFogHeight) * uFogHeightFalloff);
    float distFactor = smoothstep(uFogNear, uFogFar, dist);
    float fogFactor = 1.0 - exp(-heightFactor * distFactor);
    fogFactor = clamp(fogFactor, 0.0, uFogMaxOpacity);

    float up = clamp(viewDir.y, 0.0, 1.0);
    vec3 fogTint = mix(uFogColorHorizon, uFogColorZenith, up);
    return mix(color, fogTint, fogFactor);
}

vec2 CalculateTerrainPOM(vec2 detailUV, vec3 viewDirWorld, vec4 splatWeights, float parallaxScale) {
    if (parallaxScale <= 0.0) return detailUV;

    vec3 viewDir = normalize(viewDirWorld);
    float viewY  = abs(viewDir.y);

    float distanceFade = 1.0 - smoothstep(40.0, 140.0, length(vViewDir));
    if (distanceFade <= 0.001) return detailUV;

    float safeViewY = max(viewY, 0.25);
    vec2  tangent   = viewDir.xz / safeViewY;
    float tanLen    = length(tangent);
    if (tanLen > 3.0) tangent *= 3.0 / tanLen;

    float scale = parallaxScale * distanceFade;
    vec2  uvDx  = dFdx(detailUV);
    vec2  uvDy  = dFdy(detailUV);

    float numLayers  = mix(24.0, 10.0, smoothstep(0.0, 0.35, viewY));
    float layerDepth = 1.0 / numLayers;
    vec2  deltaUV    = tangent * (scale / numLayers);
vec2  currentUV = detailUV;
float H         = blendedLayerHeight(splatWeights, currentUV, uvDx, uvDy);
float surfaceD  = 1.0 - H;
if (surfaceD <= layerDepth) return detailUV;
float depth    = 0.0;
int   steps    = 0;
int   maxSteps = int(numLayers);
while (depth < surfaceD && steps < maxSteps) {
currentUV -= deltaUV;
depth     += layerDepth;
H          = blendedLayerHeight(splatWeights, currentUV, uvDx, uvDy);
surfaceD   = 1.0 - H;
steps++;
}
if (steps >= maxSteps) return detailUV;
vec2  prevUV      = currentUV + deltaUV;
float prevH       = blendedLayerHeight(splatWeights, prevUV, uvDx, uvDy);
float prevDepth   = 1.0 - prevH;
float afterDepth  = surfaceD - depth;
float beforeDepth = prevDepth - (depth - layerDepth);
float denom       = afterDepth - beforeDepth;
float weight      = (abs(denom) > 1e-4) ? clamp(afterDepth / denom, 0.0, 1.0) : 0.0;
vec2 displacedUV = mix(currentUV, prevUV, weight);
vec2 delta       = displacedUV - detailUV;
float maxOffset  = max(scale * 1.5, 1e-5);
float deltaLen   = length(delta);
if (deltaLen > maxOffset) delta *= maxOffset / deltaLen;
return detailUV + delta;
}
void main() {
if (uWaterLevel > 0.001) {
float immersionDepth = uWaterLevel - vWorldPos.y;
if (immersionDepth > 12.0) {
vec3 V = normalize(vViewDir);
if (V.y < -0.05) discard;
}
}
float height = vWorldPos.y;
vec3  Ngeom  = normalize(vWorldNormal);
float slope  = 1.0 - Ngeom.y;
// 3-Axis Triplanar Weights (sharpness exponent 4.0)
vec3 triBlend = pow(abs(Ngeom), vec3(4.0));
triBlend /= max(triBlend.x + triBlend.y + triBlend.z, FLT_EPS);
float invScale = 1.0 / max(uTexScale, FLT_EPS);
vec2 uvX = vWorldPos.zy * invScale; // X-facing cliff walls
vec2 uvY = vWorldUV;                 // Ground plane (XZ)
vec2 uvZ = vWorldPos.xy * invScale; // Z-facing cliff walls
vec4 w = computeSplatWeights(height, slope, uvY);
if (uParallaxScale > 0.0) {
uvY = CalculateTerrainPOM(uvY, vViewDir, w, uParallaxScale);
}
float macroMask = computeMacroMask(vWorldPos.xz);
vec3  albedo  = vec3(0.0);
vec3  detailN = vec3(0.0);
float rough   = 0.0;
float ao      = 0.0;
float metal   = 0.0;
// Layer 0
albedo  += sampleAlbedoTri(uAlbedoLayers[0], uvX, uvY, uvZ, triBlend, macroMask) * uLayerTint[0] * w.x;
detailN += sampleNormalTri(uNormalLayers[0], uvX, uvY, uvZ, triBlend, macroMask) * w.x;
rough   += sampleRTri(uRoughLayers[0], uvX, uvY, uvZ, triBlend, macroMask) * w.x;
ao      += sampleRTri(uAOLayers[0], uvX, uvY, uvZ, triBlend, macroMask) * w.x;
metal   += uLayerMetal[0] * w.x;
// Layer 1
albedo  += sampleAlbedoTri(uAlbedoLayers[1], uvX, uvY, uvZ, triBlend, macroMask) * uLayerTint[1] * w.y;
detailN += sampleNormalTri(uNormalLayers[1], uvX, uvY, uvZ, triBlend, macroMask) * w.y;
rough   += sampleRTri(uRoughLayers[1], uvX, uvY, uvZ, triBlend, macroMask) * w.y;
ao      += sampleRTri(uAOLayers[1], uvX, uvY, uvZ, triBlend, macroMask) * w.y;
metal   += uLayerMetal[1] * w.y;
// Layer 2
albedo  += sampleAlbedoTri(uAlbedoLayers[2], uvX, uvY, uvZ, triBlend, macroMask) * uLayerTint[2] * w.z;
detailN += sampleNormalTri(uNormalLayers[2], uvX, uvY, uvZ, triBlend, macroMask) * w.z;
rough   += sampleRTri(uRoughLayers[2], uvX, uvY, uvZ, triBlend, macroMask) * w.z;
ao      += sampleRTri(uAOLayers[2], uvX, uvY, uvZ, triBlend, macroMask) * w.z;
metal   += uLayerMetal[2] * w.z;
// Layer 3
albedo  += sampleAlbedoTri(uAlbedoLayers[3], uvX, uvY, uvZ, triBlend, macroMask) * uLayerTint[3] * w.w;
detailN += sampleNormalTri(uNormalLayers[3], uvX, uvY, uvZ, triBlend, macroMask) * w.w;
rough   += sampleRTri(uRoughLayers[3], uvX, uvY, uvZ, triBlend, macroMask) * w.w;
ao      += sampleRTri(uAOLayers[3], uvX, uvY, uvZ, triBlend, macroMask) * w.w;
metal   += uLayerMetal[3] * w.w;
// Micro-detail normal octave (rotated to prevent regular grid alignment)
vec2 duv = mat2(0.866, -0.5, 0.5, 0.866) * (uvY * 2.3) + vec2(0.13, 0.71);
float domW = max(w.x, max(w.y, max(w.z, w.w)));
vec3 nDetail = vec3(0.0, 0.0, 1.0);
if      (w.x == domW) nDetail = texture(uNormalLayers[0], duv).rgb * 2.0 - 1.0;
else if (w.y == domW) nDetail = texture(uNormalLayers[1], duv).rgb * 2.0 - 1.0;
else if (w.z == domW) nDetail = texture(uNormalLayers[2], duv).rgb * 2.0 - 1.0;
else                  nDetail = texture(uNormalLayers[3], duv).rgb * 2.0 - 1.0;
detailN += nDetail * uDetailNormalStrength;
vec3 N = composeNormal(detailN, Ngeom, uNormalStrength);
vec3 L = normalize(-uLightDir);
vec3 V = normalize(vViewDir);
vec3 H = normalize(L + V);
float NdotL = max(dot(N, L), 0.0);
float NdotV = max(dot(N, V), 1e-4);
rough = clamp(rough, 0.06, 1.0);
vec3  F0 = mix(vec3(0.04), albedo, metal);
float D  = DistributionGGX(N, H, rough);
float G  = GeometrySmith(N, V, L, rough);
vec3  F  = fresnelSchlick(max(dot(H, V), 0.0), F0);
vec3 specular = (D * G * F) / max(4.0 * NdotV * NdotL, 1e-4);
specular *= NdotL;
vec3 kS = F;
vec3 kD = (1.0 - kS) * (1.0 - metal);
float cavity = clamp(0.7 + 0.3 * N.y + vWorldCurvature * 0.25, 0.35, 1.0);
float shadow = (uShadowEnabled > 0.5) ? ShadowCalculationCSM(vWorldPos, N, L) : 0.0;
float visibility = 1.0 - shadow;
vec3 sunRadiance = uSunColor * uSunIntensity;
vec3 Lo = (kD * albedo / PI + specular) * sunRadiance
* (NdotL * visibility * ao * cavity);
float upFactor = N.y * 0.5 + 0.5;
vec3 irradiance = mix(uGroundBounce, uSkyTint, upFactor) *
(uAmbientStrength + (1.0 - uAmbientStrength) * cavity * ao);
float shade = 1.0 - NdotL;
float curvatureMod = clamp(1.0 + vWorldCurvature * 0.5, 0.5, 1.5);
irradiance += vec3(0.60, 0.52, 0.42) * shade * uSkyLightStrength * curvatureMod;
irradiance = max(irradiance, vec3(0.03));
vec3 ambient = irradiance * albedo + irradiance * F0 * 0.15;
vec3 color = ambient + Lo;
if (uFogEnabled > 0.5) {
color = heightFog(color, vWorldPos, uViewPos, V);
}
FragColor = vec4(color, 1.0);
}
