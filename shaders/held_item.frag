#version 460

layout(set = 0, binding = 1) uniform sampler2DArray uBlockTextures;

layout(location = 0) in vec2 inUV;
layout(location = 1) in vec4 inColor;
layout(location = 2) flat in uint inTexLayer;
layout(location = 3) flat in uint inFlags;
layout(location = 4) in float inShade;

layout(location = 0) out vec4 outColor;

void main() {
    vec4 baseColor = inColor;
    if (inTexLayer != 0xFFFFFFFFu) {
        vec4 texel = texture(uBlockTextures, vec3(inUV, float(inTexLayer)));
        if ((inFlags & 1u) != 0u && texel.a < 0.5) {
            discard;
        }
        baseColor = texel * inColor;
    }
    outColor = vec4(baseColor.rgb * inShade, baseColor.a);
}
