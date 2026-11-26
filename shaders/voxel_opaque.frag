#version 460

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    vec4 cameraPos;
    vec4 sunDir;
    vec4 fogColor;
    vec4 fogParams;
    vec4 debugOverlay; // rgb = greedy border color, w = thickness (px)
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
    vec4 texel = texture(uBlockTextures, vec3(inUV, float(inTexLayer)));
    if ((inFlags & 1u) != 0u && texel.a < 0.5) {
        discard;
    }

    vec3 lit = texel.rgb * inShade;

    uint debugFlags = uint(ubo.fogParams.w + 0.5);
    if ((debugFlags & 1u) != 0u) {
        // Screen-space uniform-width outline around each Greedy-merged quad rectangle
        vec2 distToEdge = min(inUV, inQuadSize - inUV);
        vec2 fw         = max(fwidth(inUV), vec2(1e-4));
        float px        = max(0.6, ubo.debugOverlay.w);
        vec2 edgeFactor = 1.0 - smoothstep(fw * (px * 0.55), fw * (px * 1.35), distToEdge);
        float border    = max(edgeFactor.x, edgeFactor.y);

        // Optional subtle highlight on merged quads (> 1x1) when bit1 is set
        if ((debugFlags & 2u) != 0u) {
            float areaT = clamp(log2(inQuadSize.x * inQuadSize.y) / 8.0, 0.0, 1.0);
            vec3 heat = mix(vec3(0.25, 0.55, 1.0), vec3(1.0, 0.35, 0.15), areaT);
            lit = mix(lit, heat * inShade, 0.28);
        }

        lit = mix(lit, ubo.debugOverlay.rgb, border * 0.90);
    }

    vec3 finalRgb = mix(lit, ubo.fogColor.rgb, inFogFactor);
    outColor = vec4(finalRgb, 1.0);
}
