#version 450

layout(push_constant) uniform SliceFace {
    vec4 corners[4];
    vec4 color;
} face;

layout(location = 0) out vec2 uv;

void main() {
    const int indices[6] = int[](0, 1, 2, 2, 1, 3);
    int corner = indices[gl_VertexIndex];
    uv = vec2(corner & 1, corner >> 1);
    gl_Position = vec4(face.corners[corner].xy, 0.0, 1.0);
}
