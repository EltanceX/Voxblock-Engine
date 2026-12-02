#version 460

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in uint inTexLayer;
layout(location = 4) in uint inFlags;

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    vec4 cameraPos;    // xyz = world pos, w = elapsed time
    vec4 sunDir;       // xyz = normalized sun dir, w = ambientStrength
    vec4 fogColor;
    vec4 fogParams;
    vec4 debugOverlay;
} ubo;

layout(push_constant) uniform GhostVoxelPush {
    vec4 originAndAlpha; // xyz = world origin offset, w = opacity
    vec4 tintAndTime;    // rgb = holographic tint color, w = elapsed time
} pc;

layout(location = 0) out vec2 outUV;
layout(location = 1) flat out uint outTexLayer;
layout(location = 2) flat out uint outFlags;
layout(location = 3) out float outShade;
layout(location = 4) out vec3 outWorldPos;

void main() {
    // Tiny outward normal bias prevents Z-fighting when ghost voxels overlap existing terrain faces
    vec3 worldPos = pc.originAndAlpha.xyz + inPos + inNormal * 0.005;
    gl_Position   = ubo.viewProj * vec4(worldPos, 1.0);

    outUV       = inUV;
    outTexLayer = inTexLayer;
    outFlags    = inFlags;
    outWorldPos = worldPos;

    if ((inFlags & 2u) != 0u) {
        outShade = 1.0;
    } else {
        vec3 N = normalize(inNormal);
        float faceBias = 0.80;
        if (N.y > 0.5)            faceBias = 1.00;
        else if (N.y < -0.5)      faceBias = 0.56;
        else if (abs(N.z) > 0.5)  faceBias = 0.86;
        else                      faceBias = 0.72;

        float ndotl   = max(dot(N, normalize(ubo.sunDir.xyz)), 0.0);
        float lambert = 0.48 + 0.52 * ndotl;
        outShade = mix(faceBias, lambert, 0.35);
    }
}
