#version 460

layout(location = 0) in uint inWord0;
layout(location = 1) in uint inWord1;

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    vec4 cameraPos;    // xyz = world pos, w = elapsed time
    vec4 sunDir;       // xyz = normalized sun dir, w = ambientStrength
    vec4 fogColor;     // rgb = fog color, w = fogStart
    vec4 fogParams;    // x = fogEnd, y = aoStrength, z = enableFog (0/1), w = debugFlags (bit0: greedyBorders, bit1: quadTint)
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
layout(location = 3) out float outShade;
layout(location = 4) out float outFogFactor;
layout(location = 5) out vec3 outWorldPos;
layout(location = 6) flat out vec2 outQuadSize;

const vec3 NORMALS[6] = vec3[6](
    vec3( 1.0,  0.0,  0.0),
    vec3(-1.0,  0.0,  0.0),
    vec3( 0.0,  1.0,  0.0),
    vec3( 0.0, -1.0,  0.0),
    vec3( 0.0,  0.0,  1.0),
    vec3( 0.0,  0.0, -1.0)
);

const float FACE_SHADE[6] = float[6](0.82, 0.78, 1.00, 0.56, 0.88, 0.84);
const float AO_CURVE[4]   = float[4](0.46, 0.68, 0.85, 1.00);

// 0=BL, 1=BR, 2=TR, 3=TL (Vulkan texture V=0 is image top)
const vec2 CORNER_UV[4] = vec2[4](
    vec2(0.0, 1.0),
    vec2(1.0, 1.0),
    vec2(1.0, 0.0),
    vec2(0.0, 0.0)
);

void main() {
    float lx = float(bitfieldExtract(inWord0,  0, 6));
    float ly = float(bitfieldExtract(inWord0,  6, 6));
    float lz = float(bitfieldExtract(inWord0, 12, 6));
    uint faceDir  = bitfieldExtract(inWord0, 18, 3);
    uint aoLevel  = bitfieldExtract(inWord0, 21, 2);
    uint uvCorner = bitfieldExtract(inWord0, 23, 2);

    outTexLayer = bitfieldExtract(inWord1,  0, 12);
    outFlags    = bitfieldExtract(inWord1, 12, 4);
    float quadW = float(max(1u, bitfieldExtract(inWord1, 16, 6)));
    float quadH = float(max(1u, bitfieldExtract(inWord1, 22, 6)));

    ivec3 chunkOrigin = chunks[gl_BaseInstance].chunkOrigin.xyz;
    vec3  worldPos    = vec3(chunkOrigin) + vec3(lx, ly, lz);
    outWorldPos   = worldPos;
    gl_Position   = ubo.viewProj * vec4(worldPos, 1.0);

    outQuadSize = vec2(quadW, quadH);
    outUV       = CORNER_UV[uvCorner] * outQuadSize;

    if ((outFlags & 4u) != 0u) {
        // Fullbright emissive blocks (lava, glowstone, torch)
        outShade = 1.0;
    } else {
        vec3 N = NORMALS[faceDir];
        float ndotl = max(dot(N, normalize(ubo.sunDir.xyz)), 0.0);
        float lambert = ubo.sunDir.w + (1.0 - ubo.sunDir.w) * ndotl;
        float dirLight = mix(FACE_SHADE[faceDir], lambert, 0.55);
        float ao = mix(1.0, AO_CURVE[aoLevel], ubo.fogParams.y);
        outShade = dirLight * ao;
    }

    float dist = length(worldPos - ubo.cameraPos.xyz);
    float fogT = clamp((dist - ubo.fogColor.w) / max(1.0, ubo.fogParams.x - ubo.fogColor.w), 0.0, 1.0);
    outFogFactor = fogT * fogT * ubo.fogParams.z;
}
