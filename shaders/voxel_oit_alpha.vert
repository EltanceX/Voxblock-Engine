#version 460

// Lightweight alpha-only vertex shader for OIT Pass 1 (Depth Bounds) & Pass 2 (Transmittance Bins).
// Uses invariant gl_Position identical to voxel.vert so rasterization and gl_FragCoord.w match bit-for-bit.
invariant gl_Position;

layout(location = 0) in uint inWord0;
layout(location = 1) in uint inWord1;
layout(location = 2) in uint inWord2;
layout(location = 3) in uint inWord3;

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    vec4 cameraPos;    // xyz = world pos, w = elapsed time
    vec4 sunDir;       // xyz = normalized sun dir, w = ambientStrength
    vec4 fogColor;     // rgb = fog color, w = fogStart
    vec4 fogParams;    // x = fogEnd, y = aoStrength, z = enableFog (0/1), w = debugFlags
    vec4 debugOverlay; // rgb = greedy border color, w = border thickness (px)
} ubo;

struct ChunkGpuMeta {
    ivec4 chunkOrigin;
    vec4  aabbMin;
    vec4  aabbMax;
    uint  opaqueVertOff;
    uint  opaqueIndexCnt;
    uint  waterVertOff;
    uint  waterIndexCnt;
};

layout(std430, set = 0, binding = 2) readonly buffer ChunkMetaBuf {
    ChunkGpuMeta chunks[];
};

layout(location = 0) out vec2 outUV;
layout(location = 1) flat out uint outTexLayer;
layout(location = 2) flat out uint outFlags;
layout(location = 3) out vec3 outWorldPos;
layout(location = 4) flat out vec2 outQuadSize;

void main() {
    float lx = (float(bitfieldExtract(inWord0,  0, 16)) - 64.0) / 64.0;
    float ly = (float(bitfieldExtract(inWord0, 16, 16)) - 64.0) / 64.0;
    float lz = (float(bitfieldExtract(inWord1,  0, 16)) - 64.0) / 64.0;

    outFlags = bitfieldExtract(inWord1, 21, 4);

    float u = float(bitfieldExtract(inWord2,  0, 16)) / 256.0;
    float v = float(bitfieldExtract(inWord2, 16, 16)) / 256.0;

    outTexLayer = bitfieldExtract(inWord3,  0, 12);
    float quadW = float(max(1u, bitfieldExtract(inWord3, 12, 6)));
    float quadH = float(max(1u, bitfieldExtract(inWord3, 18, 6)));

    ivec3 chunkOrigin = chunks[gl_BaseInstance].chunkOrigin.xyz;
    vec3  worldPos    = vec3(chunkOrigin) + vec3(lx, ly, lz);
    outWorldPos   = worldPos;
    gl_Position   = ubo.viewProj * vec4(worldPos, 1.0);

    outQuadSize = vec2(quadW, quadH);
    outUV       = vec2(u, v);
}
