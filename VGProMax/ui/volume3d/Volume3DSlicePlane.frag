#version 450

layout(push_constant) uniform SliceFace {
    vec4 corners[4];
    vec4 color;
} face;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

void main() {
    vec2 distancePx = min(uv, 1.0 - uv) / max(fwidth(uv), vec2(1e-6));
    float edge = 1.0 - smoothstep(0.65, 1.65, min(distancePx.x, distancePx.y));
    float alpha = mix(0.12, 0.9, edge);
    outColor = vec4(face.color.rgb * alpha, alpha);
}
