#version 460

// OIT Pass 3 (Color Accumulation, MC 26.3 OIT_ACCUMULATE + MC-310757 self-absorption exclusion):
// Evaluates front transmittance T(z) strictly ahead of this fragment from the 16 depth bins,
// excludes self-absorption within the matching bin, and additively accumulates (rgb * w, w).

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    vec4 cameraPos;
    vec4 sunDir;
    vec4 fogColor;
    vec4 fogParams;
    vec4 debugOverlay;
} ubo;

layout(set = 0, binding = 1) uniform sampler2DArray uBlockTextures;

layout(set = 1, binding = 0) uniform sampler2D uOitDepthBounds;
layout(set = 1, binding = 1) uniform sampler2D uOitTransBins0;
layout(set = 1, binding = 2) uniform sampler2D uOitTransBins1;
layout(set = 1, binding = 3) uniform sampler2D uOitTransBins2;
layout(set = 1, binding = 4) uniform sampler2D uOitTransBins3;

layout(location = 0) in vec2 inUV;
layout(location = 1) flat in uint inTexLayer;
layout(location = 2) flat in uint inFlags;
layout(location = 3) in float inShade;
layout(location = 4) in float inFogFactor;
layout(location = 5) in vec3 inWorldPos;
layout(location = 6) flat in vec2 inQuadSize;

layout(location = 0) out vec4 outAccum;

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

    ivec2 px     = ivec2(gl_FragCoord.xy);
    vec2  bounds = texelFetch(uOitDepthBounds, px, 0).rg;
    float zMin   = -bounds.x;
    float zMax   = bounds.y;
    float span   = zMax - zMin;

    float linearZ  = 1.0 / max(gl_FragCoord.w, 1e-6);
    float depthKey = log2(max(linearZ, 0.0625));
    float u        = (span > 1e-5) ? clamp((depthKey - zMin) / span, 0.0, 1.0) : 0.0;
    float pos      = min(u * 16.0, 15.9999);
    int   bin      = clamp(int(floor(pos)), 0, 15);

    vec4 b0 = texelFetch(uOitTransBins0, px, 0);
    vec4 b1 = texelFetch(uOitTransBins1, px, 0);
    vec4 b2 = texelFetch(uOitTransBins2, px, 0);
    vec4 b3 = texelFetch(uOitTransBins3, px, 0);

    ivec4 bv = ivec4(bin);
    float absorbBefore =
        dot(b0, vec4(lessThan(ivec4( 0,  1,  2,  3), bv))) +
        dot(b1, vec4(lessThan(ivec4( 4,  5,  6,  7), bv))) +
        dot(b2, vec4(lessThan(ivec4( 8,  9, 10, 11), bv))) +
        dot(b3, vec4(lessThan(ivec4(12, 13, 14, 15), bv)));

    float sameBinTotal =
        dot(b0, vec4(equal(ivec4( 0,  1,  2,  3), bv))) +
        dot(b1, vec4(equal(ivec4( 4,  5,  6,  7), bv))) +
        dot(b2, vec4(equal(ivec4( 8,  9, 10, 11), bv))) +
        dot(b3, vec4(equal(ivec4(12, 13, 14, 15), bv)));

    float sigma          = -log(max(1.0 - alpha, 1e-4));
    float otherInSameBin = max(sameBinTotal - sigma, 0.0);
    float localFrac      = (span > 1e-5) ? clamp(pos - float(bin), 0.0, 1.0) : 0.5;
    float frontTrans     = exp(-(absorbBefore + otherInSameBin * localFrac));

    vec3  finalRgb = mix(lit, ubo.fogColor.rgb, inFogFactor);
    float weight   = alpha * frontTrans;
    outAccum       = vec4(finalRgb * weight, weight);
}
