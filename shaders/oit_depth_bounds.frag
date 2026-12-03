#version 460

// OIT Pass 1 (Depth Bounds, MC 26.3 OIT_DEPTH_BOUNDS analog):
// Records per-pixel tight logarithmic view-depth bounds (-zMin, +zMax) via hardware VK_BLEND_OP_MAX.

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    vec4 cameraPos;
    vec4 sunDir;
    vec4 fogColor;
    vec4 fogParams;
    vec4 debugOverlay;
} ubo;

layout(set = 0, binding = 1) uniform sampler2DArray uBlockTextures;

layout(location = 0) in vec2 inUV;
layout(location = 1) flat in uint inTexLayer;
layout(location = 2) flat in uint inFlags;
layout(location = 3) in vec3 inWorldPos;
layout(location = 4) flat in vec2 inQuadSize;

layout(location = 0) out vec2 outDepthBounds;

void main() {
    vec2 uv = inUV;
    if ((inFlags & 2u) != 0u) {
        float t = ubo.cameraPos.w;
        uv += vec2(sin(inWorldPos.z * 1.4 + t * 1.8), cos(inWorldPos.x * 1.4 + t * 1.5)) * 0.03;
    }

    float alpha = texture(uBlockTextures, vec3(uv, float(inTexLayer))).a;

    uint debugFlags = uint(ubo.fogParams.w + 0.5);
    if ((debugFlags & 1u) != 0u) {
        vec2 distToEdge = min(inUV, inQuadSize - inUV);
        vec2 fw         = max(fwidth(inUV), vec2(1e-4));
        float px        = max(0.6, ubo.debugOverlay.w);
        vec2 edgeFactor = 1.0 - smoothstep(fw * (px * 0.55), fw * (px * 1.35), distToEdge);
        float border    = max(edgeFactor.x, edgeFactor.y);
        alpha = max(alpha, border * 0.95);
    }

    if (alpha < 0.004) {
        discard;
    }

    // Logarithmic view-space depth gives fine near-field resolution even when distant water lies behind glass.
    float linearZ  = 1.0 / max(gl_FragCoord.w, 1e-6);
    float depthKey = log2(max(linearZ, 0.0625));
    outDepthBounds = vec2(-depthKey, depthKey);
}
