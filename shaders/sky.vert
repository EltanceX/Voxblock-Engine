#version 460

layout(location = 0) out vec2 outUV;

// Full-screen triangle without vertex buffer
void main() {
    vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    outUV = pos;
    gl_Position = vec4(pos * 2.0 - 1.0, 1.0, 1.0);
}
