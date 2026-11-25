#version 460

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    vec4 cameraPos;
    vec4 sunDir;
    vec4 fogColor;
    vec4 fogParams;
} ubo;

layout(set = 0, binding = 1) uniform sampler2DArray uBlockTextures;

layout(location = 0) in vec2 inUV;
layout(location = 1) flat in uint inTexLayer;
layout(location = 2) flat in uint inFlags;
layout(location = 3) in float inShade;
layout(location = 4) in float inFogFactor;
layout(location = 5) in vec3 inWorldPos;

layout(location = 0) out vec4 outColor;

void main() {
    vec4 texel = texture(uBlockTextures, vec3(inUV, float(inTexLayer)));
    if ((inFlags & 1u) != 0u && texel.a < 0.5) {
        discard;
    }

    vec3 lit = texel.rgb * inShade;
    vec3 finalRgb = mix(lit, ubo.fogColor.rgb, inFogFactor);
    outColor = vec4(finalRgb, 1.0);
}
