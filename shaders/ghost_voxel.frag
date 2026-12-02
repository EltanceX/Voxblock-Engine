#version 460

layout(set = 0, binding = 1) uniform sampler2DArray uBlockTextures;

layout(push_constant) uniform GhostVoxelPush {
    vec4 originAndAlpha; // xyz = world origin offset, w = opacity
    vec4 tintAndTime;    // rgb = holographic tint color, w = elapsed time
} pc;

layout(location = 0) in vec2 inUV;
layout(location = 1) flat in uint inTexLayer;
layout(location = 2) flat in uint inFlags;
layout(location = 3) in float inShade;
layout(location = 4) in vec3 inWorldPos;

layout(location = 0) out vec4 outColor;

void main() {
    vec4 texel = texture(uBlockTextures, vec3(inUV, float(inTexLayer)));
    if ((inFlags & 1u) != 0u && texel.a < 0.5) {
        discard;
    }

    vec3 lit = texel.rgb * inShade;

    // Subtle animated vertical holographic scan-band + crisp block-border edge highlight
    float scan = 0.5 + 0.5 * sin(inWorldPos.y * 2.6 - pc.tintAndTime.w * 3.0);
    vec2  edge = min(fract(inUV), 1.0 - fract(inUV));
    float rim  = 1.0 - smoothstep(0.015, 0.055, min(edge.x, edge.y));

    vec3 holoRgb = mix(lit, pc.tintAndTime.rgb * (0.65 + 0.35 * inShade), 0.24 + 0.08 * scan);
    holoRgb      = mix(holoRgb, pc.tintAndTime.rgb * 1.15, rim * 0.28);

    float alpha = clamp(pc.originAndAlpha.w * texel.a, 0.12, 0.95);
    outColor    = vec4(holoRgb, alpha);
}
