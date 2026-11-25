#version 460

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

layout(push_constant) uniform SkyPushConstants {
    vec4 zenithColor;
    vec4 horizonColor;
    vec4 groundColor;
    vec4 params; // x = horizonSharpness, y = time
} pc;

void main() {
    // Vulkan NDC: UV.y == 0 at top of screen, 1 at bottom
    float height = 1.0 - inUV.y;
    float t = clamp(pow(height, pc.params.x), 0.0, 1.0);
    vec3 sky = mix(pc.horizonColor.rgb, pc.zenithColor.rgb, t);

    // Subtle ground tint near bottom edge
    float groundMask = smoothstep(0.18, 0.0, height);
    vec3 color = mix(sky, pc.groundColor.rgb, groundMask * 0.35);

    outColor = vec4(color, 1.0);
}
