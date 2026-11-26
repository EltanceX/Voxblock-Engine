#version 460

layout(push_constant) uniform SelectionBoxPush {
    mat4 viewProj;
    vec4 boxMin;
    vec4 boxMax;
    vec4 color;
} pc;

layout(location = 0) out vec4 outColor;

// 12 edges of an axis-aligned cube (24 vertices, LINE_LIST, no vertex buffer needed)
const int EDGE_CORNERS[24] = int[24](
    0, 1,  1, 3,  3, 2,  2, 0, // Bottom face (y = min)
    4, 5,  5, 7,  7, 6,  6, 4, // Top face    (y = max)
    0, 4,  1, 5,  2, 6,  3, 7  // Vertical pillars
);

void main() {
    int c = EDGE_CORNERS[gl_VertexIndex];
    vec3 p = vec3(
        ((c & 1) != 0) ? pc.boxMax.x : pc.boxMin.x,
        ((c & 4) != 0) ? pc.boxMax.y : pc.boxMin.y,
        ((c & 2) != 0) ? pc.boxMax.z : pc.boxMin.z
    );
    gl_Position = pc.viewProj * vec4(p, 1.0);
    outColor    = pc.color;
}
