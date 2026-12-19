#version 450

layout(push_constant) uniform Lines {
    vec4 segments[6];
    vec4 framebuffer;
    vec4 clipRect;
} lines;

layout(location = 0) in float across;
layout(location = 0) out vec4 outColor;

void main() {
    if (any(lessThan(gl_FragCoord.xy, lines.clipRect.xy)) ||
        any(greaterThanEqual(gl_FragCoord.xy, lines.clipRect.zw)))
        discard;
    float coverage = 1.0 - smoothstep(0.65, 1.5, abs(across));
    outColor = vec4(122.0 / 255.0, 167.0 / 255.0, 216.0 / 255.0, 1.0) * coverage;
}
