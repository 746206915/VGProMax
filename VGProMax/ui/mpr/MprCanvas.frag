#version 450

layout(binding = 0) uniform sampler2D imageSampler;
layout(location = 0) out vec4 fragColor;

layout(push_constant) uniform SliceView {
    vec4 windowLevel; // center, width, source scale, nearest flag
    vec4 uv;          // source UV at (0,0), and source UV per framebuffer X pixel
    vec4 uvStepY;     // source UV per framebuffer Y pixel in xy
    vec4 firstLine;   // framebuffer unit normal, intercept, enabled
    vec4 secondLine;
    vec4 firstColor;
    vec4 secondColor;
    vec4 endpointWindow;
} view;

float lineCoverage(vec2 pixel, vec4 line) {
    float distancePx = abs(dot(pixel, line.xy) + line.z);
    return line.w * (1.0 - smoothstep(0.55, 1.1, distancePx));
}

float liftSmall(float value) {
    uint bits = floatBitsToUint(value);
    uint magnitude = bits & 0x7fffffffu;
    if (magnitude < 0x00800000u) {
        float lifted = float(magnitude) * exp2(-85.0);
        return (bits >> 31) == 0u ? lifted : -lifted;
    }
    return clamp(value, -exp2(60.0), exp2(60.0)) * exp2(64.0);
}

float tinyLinear(vec2 sourceUv, float hardwareResult) {
    vec4 taps = textureGather(imageSampler, sourceUv, 0);
    uvec4 magnitudes = floatBitsToUint(taps) & 0x7fffffffu;
    if (all(greaterThanEqual(magnitudes, uvec4(0x00800000u))) ||
        any(greaterThan(magnitudes, uvec4(floatBitsToUint(exp2(60.0))))))
        return hardwareResult;
    vec2 weight = fract(sourceUv * vec2(textureSize(imageSampler, 0)) - 0.5);
    precise float interpolated = mix(mix(liftSmall(taps.w), liftSmall(taps.z), weight.x),
                                     mix(liftSmall(taps.x), liftSmall(taps.y), weight.x), weight.y);
    return interpolated;
}

float endpointGray(float value, vec2 sourceUv) {
    float scaled = view.endpointWindow.z > 1.0 ? liftSmall(value) : value * view.endpointWindow.z;
    if (view.endpointWindow.w != 0.0) scaled = tinyLinear(sourceUv, scaled);
    scaled = clamp(scaled, view.endpointWindow.x, view.endpointWindow.y);
    precise float windowed = (scaled - view.endpointWindow.x) / (view.endpointWindow.y - view.endpointWindow.x);
    return windowed;
}

void main() {
    vec2 pixel = gl_FragCoord.xy;
    vec2 sourceUv = view.uv.xy + pixel.x * view.uv.zw + pixel.y * view.uvStepY.xy;
    if (any(lessThan(sourceUv, vec2(0.0))) || any(greaterThanEqual(sourceUv, vec2(1.0))))
        discard;
    float value;
    ivec2 size = textureSize(imageSampler, 0);
    if (view.windowLevel.w > 0.5) {
        ivec2 texel = clamp(ivec2(sourceUv * vec2(size)), ivec2(0), size - ivec2(1));
        value = texelFetch(imageSampler, texel, 0).r;
    } else {
        float lod = 0.0;
        if (view.endpointWindow.w == 0.0) {
            vec2 fsize = vec2(size);
            float rho = max(length(view.uv.zw * fsize), length(view.uvStepY.xy * fsize));
            lod = max(0.0, log2(max(rho, 1.0)));
        }
        value = textureLod(imageSampler, sourceUv, lod).r;
    }
    if (view.windowLevel.z != 1.0)
        value *= view.windowLevel.z;
    if (isnan(value) || isinf(value))
        value = 0.0;
    precise float windowed;
    if (view.endpointWindow.z != 0.0)
        windowed = endpointGray(value, sourceUv);
    else
        windowed = (value - view.windowLevel.x) / view.windowLevel.y + 0.5;
    float gray = clamp(windowed, 0.0, 1.0);
    // Opaque line cores retain the assigned plane colors at any window level.
    // Only the antialiased edges blend with the underlying slice.
    vec3 result = mix(vec3(gray), view.firstColor.rgb, lineCoverage(pixel, view.firstLine));
    result = mix(result, view.secondColor.rgb, lineCoverage(pixel, view.secondLine));
    fragColor = vec4(result, 1.0);
}
