#version 450

layout(push_constant) uniform Lines {
    vec4 segments[6];
    vec4 framebuffer;
    vec4 clipRect;
} lines;

layout(location = 0) out float across;

void main() {
    const vec2 corners[6] = vec2[](
        vec2(0.0, -1.0), vec2(1.0, -1.0), vec2(0.0, 1.0),
        vec2(0.0, 1.0),  vec2(1.0, -1.0), vec2(1.0, 1.0));
    vec4 segment = lines.segments[gl_InstanceIndex];
    vec2 corner = corners[gl_VertexIndex];
    vec2 tangent = normalize(segment.zw - segment.xy);
    across = 1.5 * corner.y;
    vec2 pixel = mix(segment.xy, segment.zw, corner.x)
               + tangent * (corner.x - 0.5) + vec2(-tangent.y, tangent.x) * across;
    gl_Position = vec4(pixel * lines.framebuffer.xy - 1.0, 0.0, 1.0);
}
