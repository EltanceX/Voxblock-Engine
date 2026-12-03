#version 460

// OIT Pass 2 (Depth-Bin Transmittance Accumulation, MC 26.3 OIT_NUMBER_OF_DEPTH_BINS = 16 analog):
// Accumulates per-fragment optical depth sigma = -ln(max(1 - alpha, 1e-4)) into 16 tight depth bins
// across 4 RGBA16F MRT targets via order-independent additive blending (ONE, ONE, ADD).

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

layout(location = 0) in vec2 inUV;
layout(location = 1) flat in uint inTexLayer;
layout(location = 2) flat in uint inFlags;
layout(location = 3) in vec3 inWorldPos;
layout(location = 4) flat in vec2 inQuadSize;

layout(location = 0) out vec4 outBins0;
layout(location = 1) out vec4 outBins1;
layout(location = 2) out vec4 outBins2;
layout(location = 3) out vec4 outBins3;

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

    float sigma = -log(max(1.0 - alpha, 1e-4));
    ivec4 bv    = ivec4(bin);

    outBins0 = vec4(equal(ivec4( 0,  1,  2,  3), bv)) * sigma;
    outBins1 = vec4(equal(ivec4( 4,  5,  6,  7), bv)) * sigma;
    outBins2 = vec4(equal(ivec4( 8,  9, 10, 11), bv)) * sigma;
    outBins3 = vec4(equal(ivec4(12, 13, 14, 15), bv)) * sigma;
}
