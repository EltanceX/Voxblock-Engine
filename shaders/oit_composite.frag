#version 460

// OIT Pass 4 (Fullscreen Composite, MC 26.3 core/oit_composite.fsh analog):
// Composites energy-conserving normalized translucent foreground over opaque background
// directly onto the swapchain image via hardware premultiplied alpha blending (ONE, ONE_MINUS_SRC_ALPHA).

layout(set = 0, binding = 0) uniform sampler2D uOitTransBins0;
layout(set = 0, binding = 1) uniform sampler2D uOitTransBins1;
layout(set = 0, binding = 2) uniform sampler2D uOitTransBins2;
layout(set = 0, binding = 3) uniform sampler2D uOitTransBins3;
layout(set = 0, binding = 4) uniform sampler2D uOitColorAccum;

layout(location = 0) out vec4 outColor;

void main() {
    ivec2 px    = ivec2(gl_FragCoord.xy);
    vec4  accum = texelFetch(uOitColorAccum, px, 0);
    if (accum.a <= 1e-5) {
        discard;
    }

    vec4 b0 = texelFetch(uOitTransBins0, px, 0);
    vec4 b1 = texelFetch(uOitTransBins1, px, 0);
    vec4 b2 = texelFetch(uOitTransBins2, px, 0);
    vec4 b3 = texelFetch(uOitTransBins3, px, 0);

    float totalAbsorb = dot(b0 + b1 + b2 + b3, vec4(1.0));
    float totalTrans  = exp(-totalAbsorb);
    float exactCov    = clamp(1.0 - totalTrans, 0.0, 1.0);
    vec3  fgPremul    = accum.rgb * (exactCov / max(accum.a, 1e-5));

    // Hardware blend (ONE, ONE_MINUS_SRC_ALPHA) computes: fgPremul + dst * (1 - exactCov) = fgPremul + dst * totalTrans
    outColor = vec4(fgPremul, exactCov);
}
