#version 460

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in vec4 inColor;
layout(location = 4) in uint inTexLayer;
layout(location = 5) in uint inFlags;

layout(push_constant) uniform HeldItemPush {
    mat4 mvp;
    vec4 light0Model; // xyz = normalized key light in model space, w = ambientFloor
    vec4 light1Model; // xyz = normalized fill light in model space, w = reserved
} pc;

layout(location = 0) out vec2 outUV;
layout(location = 1) out vec4 outColor;
layout(location = 2) flat out uint outTexLayer;
layout(location = 3) flat out uint outFlags;
layout(location = 4) out float outShade;

void main() {
    gl_Position = pc.mvp * vec4(inPos, 1.0);
    outUV       = inUV;
    outColor    = inColor;
    outTexLayer = inTexLayer;
    outFlags    = inFlags;

    if ((inFlags & 2u) != 0u) {
        // Fullbright emissive held item (Glowstone, Lava, Torch)
        outShade = 1.0;
    } else {
        // Minecraft-style 4-level directional face shade (+Y=1.00, +/-Z=0.80, +/-X=0.58, -Y=0.48)
        // combined with Minecraft's two-light diffuse (light.glsl) in perceptual sRGB space,
        // then converted to linear (pow 2.2) so our VK_FORMAT_B8G8R8A8_SRGB swapchain reproduces
        // Minecraft's crisp high-contrast 3D cube & 1px extruded edge shadows.
        vec3 N = normalize(inNormal);
        float faceShade = 0.80;
        if (N.y > 0.5)            faceShade = 1.00;
        else if (N.y < -0.5)      faceShade = 0.48;
        else if (abs(N.z) > 0.5)  faceShade = 0.80;
        else                      faceShade = 0.58;

        float ndotl0   = max(dot(N, normalize(pc.light0Model.xyz)), 0.0);
        float ndotl1   = max(dot(N, normalize(pc.light1Model.xyz)), 0.0);
        float twoLight = min(1.0, ndotl0 * 0.52 + ndotl1 * 0.34 + pc.light0Model.w);

        float srgbShade = clamp(faceShade * mix(0.84, 1.06, twoLight), 0.32, 1.00);
        outShade = pow(srgbShade, 2.2);
    }
}
