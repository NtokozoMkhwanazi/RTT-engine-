#version 430 core

layout (location = 0) in vec3  aPos;
layout (location = 1) in vec3  aNormal;
layout (location = 2) in vec2  aTex;
layout (location = 3) in vec3  aTangent;
layout (location = 4) in vec3  aBitangent;
layout (location = 5) in ivec4 aBoneIDs;
layout (location = 6) in vec4  aWeights;

// Instanced model matrix (set via glVertexAttribDivisor) - locations 7-10.
// Used by instanced draws (world objects) only; Mesh::Draw (characters) sets
// uDisableInstancing=1 so the uniform `model` is used instead and the VAO's
// missing instance attributes are never read (attributes stay disabled in
// that VAO, so no GL_INVALID_OPERATION on strict drivers).
layout (location = 7) in vec4 instanceModelRow0;
layout (location = 8) in vec4 instanceModelRow1;
layout (location = 9) in vec4 instanceModelRow2;
layout (location = 10) in vec4 instanceModelRow3;
layout (location = 11) in vec4 instanceColor;

out vec2 TexCoords;
out vec3 FragPos;
out vec3 Normal;
out vec3 vTangent;
out vec3 vBitangent;
out float DebugInfo;  // Debug output
out vec4 InstanceColor;
out float vLocalY;

// Wind sway (per-plant animation). uWindStrength > 0 enables; characters and
// other non-vegetation draws leave it at the default 0, so they never move.
uniform float uWindStrength = 0.0;
uniform float uTime = 0.0;
uniform vec3 uWindDir = vec3(1.0, 0.0, 0.2);

uniform sampler2D boneTex;
uniform mat4 view;
uniform mat4 projection;
uniform mat4 model;  // Single model matrix (used when instancing disabled)
uniform int uPaletteSize;
uniform int uDisableSkinning;  // Set to 1 to disable skinning (debug)
uniform int uDisableInstancing; // Set to 1 to disable instancing (debug)

// Bone matrix buffer (UBO) - faster than texture-based skinning
uniform int uBoneBufferEnabled;  // 1 = use UBO, 0 = use bone texture
layout(std140, binding = 3) uniform BoneMatricesUBO {
    mat4 boneMatricesUBO[256];
};

mat4 GetBone(int boneID)
{
    // SAFETY: invalid bone → identity
    if (boneID < 0)
        return mat4(1.0);

    // Use UBO if enabled (faster path)
    if (uBoneBufferEnabled == 1) {
        if (boneID < uPaletteSize && boneID < 256)
            return boneMatricesUBO[boneID];
        return mat4(1.0);
    }

    // Fall back to bone texture
    if (boneID >= uPaletteSize)
        return mat4(1.0);

    int x = boneID * 4;

    return mat4(
        texelFetch(boneTex, ivec2(x + 0, 0), 0),
        texelFetch(boneTex, ivec2(x + 1, 0), 0),
        texelFetch(boneTex, ivec2(x + 2, 0), 0),
        texelFetch(boneTex, ivec2(x + 3, 0), 0)
    );
}

void main()
{
    TexCoords = aTex;

    // Build model matrix from instance attributes (or use uniform if instancing disabled)
    mat4 mdl = model;
    if (uDisableInstancing == 0) {
        mdl = mat4(
            instanceModelRow0,
            instanceModelRow1,
            instanceModelRow2,
            instanceModelRow3
        );
    }

    // ---------- NORMALIZE WEIGHTS ----------
    float sum = aWeights.x + aWeights.y + aWeights.z + aWeights.w;
    vec4 weights = (sum > 0.0) ? (aWeights / sum) : vec4(0.0);

    // ---------- BUILD SKIN MATRIX ----------
    mat4 skin = mat4(0.0);
    bool validSkin = false;

    if (uDisableSkinning == 0)  // Only do skinning if not disabled
    {
        for (int i = 0; i < 4; ++i)
        {
            int boneID = aBoneIDs[i];
            float w = weights[i];

            if (boneID >= 0 && boneID < uPaletteSize && w > 0.0)
            {
                skin += GetBone(boneID) * w;
                validSkin = true;
            }
        }
    }

    // Store debug info: 1.0 = valid skin, 0.0 = fallback
    DebugInfo = validSkin ? 1.0 : 0.0;

    // ---------- FALLBACK (CRITICAL FIX) ----------
    if (!validSkin)
        skin = mat4(1.0);

    // ---------- TRANSFORMS ----------
    vec4 localPos = vec4(aPos, 1.0);

    // Apply skinning to the local position (transforms to model space)
    vec4 skinnedPos = skin * localPos;

    // Local height above the model's base (for root-locked wind bending + contact AO).
    vLocalY = max(skinnedPos.y, 0.0);

    // Transform skinned position from model space to world space
    vec4 worldPos = mdl * skinnedPos;

    // Per-instance tint. When instancing is disabled (characters via
    // Mesh::Draw) attribute 11 is not enabled in the VAO and reads back the
    // default (0,0,0,1) - so force white there or everything turns black.
    InstanceColor = (uDisableInstancing == 1) ? vec4(1.0) : instanceColor;

    // Wind sway: bend the top of the plant more than its base (amplitude
    // scales with local height above ground). The spatial phase comes from
    // the world XZ so neighboring plants sway out of step. Only runs when
    // uWindStrength > 0 (world-vegetation draws); rocks/trees set 0.
    if (uWindStrength > 0.0) {
        float bend = vLocalY * vLocalY; // quadratic bend: roots stay planted, tips flex
        float gust = 0.65 + 0.35 * sin(uTime * 1.1 + worldPos.x * 0.04 + worldPos.z * 0.03);
        float flutter = sin(uTime * 3.2 + worldPos.x * 0.35 + worldPos.z * 0.35);
        float sway = flutter * bend * uWindStrength * gust;
        worldPos.x += uWindDir.x * sway;
        worldPos.z += uWindDir.z * sway;
        // Slight downward dip when bent sideways so grass blades preserve arc length
        worldPos.y -= abs(sway) * 0.15;
    }

    FragPos = worldPos.xyz;

    // Transform normals using the skin matrix and model matrix
    mat3 normalMat = transpose(inverse(mat3(mdl) * mat3(skin)));
    Normal = normalize(normalMat * aNormal);
    vTangent   = normalize(normalMat * aTangent);
    vBitangent = normalize(normalMat * aBitangent);

    // FINAL POSITION - transform world position by view/projection
    gl_Position = projection * view * worldPos;
}

