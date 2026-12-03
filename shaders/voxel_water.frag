#version 460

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
layout(location = 3) in float inShade;
layout(location = 4) in float inFogFactor;
layout(location = 5) in vec3 inWorldPos;
layout(location = 6) flat in vec2 inQuadSize;

layout(location = 0) out vec4 outColor;

void main() {
    vec2  uv      = inUV;
    float shimmer = 1.0;
    if ((inFlags & 2u) != 0u) {
        // Animated water ripple & shimmer (skipped for stationary translucent blocks like Ice & Stained Glass)
        float t = ubo.cameraPos.w;
        uv     += vec2(sin(inWorldPos.z * 1.4 + t * 1.8), cos(inWorldPos.x * 1.4 + t * 1.5)) * 0.03;
        shimmer = 0.94 + 0.06 * sin(inWorldPos.x * 2.1 + inWorldPos.z * 1.7 + t * 2.4);
    }
    vec4  texel = texture(uBlockTextures, vec3(uv, float(inTexLayer)));
    vec3  lit   = texel.rgb * inShade * shimmer;
    float alpha = texel.a;

    uint debugFlags = uint(ubo.fogParams.w + 0.5);
    if ((debugFlags & 1u) != 0u) {
        vec2 distToEdge = min(inUV, inQuadSize - inUV);
        vec2 fw         = max(fwidth(inUV), vec2(1e-4));
        float px        = max(0.6, ubo.debugOverlay.w);
        vec2 edgeFactor = 1.0 - smoothstep(fw * (px * 0.55), fw * (px * 1.35), distToEdge);
        float border    = max(edgeFactor.x, edgeFactor.y);
        lit   = mix(lit, ubo.debugOverlay.rgb, border * 0.90);
        alpha = max(alpha, border * 0.95);
    }

    if (alpha < 0.004) {
        discard;
    }

    vec3 finalRgb = mix(lit, ubo.fogColor.rgb, inFogFactor);
    outColor = vec4(finalRgb, alpha);
}
