#version 450

layout(location = 0) out vec2 screen;
layout(push_constant) uniform Camera {
    layout(offset = 48) vec4 projection;
    layout(offset = 80) vec4 center;
} camera;

void main()
{
    const vec2 positions[3] = vec2[3](
        vec2(-1.0, -1.0),
        vec2( 3.0, -1.0),
        vec2(-1.0,  3.0));
    vec2 position = positions[gl_VertexIndex];
    screen = vec2(position.x, -position.y) - camera.center.xy / camera.projection.xy;
    gl_Position = vec4(position, 0.0, 1.0);
}
