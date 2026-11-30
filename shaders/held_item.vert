#version 460

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in vec4 inColor;
layout(location = 4) in uint inTexLayer;
layout(location = 5) in uint inFlags;

layout(push_constant) uniform HeldItemPush {
    mat4 mvp;
    vec4 lightDirView; // xyz = normalized view-space key light dir, w = ambientStrength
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
        // Clean directional face shading in model space so top/front/side & 1px edges read crisply
        vec3 N = normalize(inNormal);
        float faceBias = 0.84;
        if (N.y > 0.5)       faceBias = 1.00;
        else if (N.y < -0.5) faceBias = 0.62;
        else if (abs(N.z) > 0.5) faceBias = 0.90;
        else                 faceBias = 0.78;

        vec3 L = normalize(pc.lightDirView.xyz);
        float ndotl = max(dot(N, L), 0.0);
        float amb   = clamp(pc.lightDirView.w, 0.25, 0.75);
        float lambert = amb + (1.0 - amb) * ndotl;
        outShade = mix(faceBias, lambert, 0.38);
    }
}
