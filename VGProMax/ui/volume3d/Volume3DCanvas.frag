#version 450

#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer VolumeData {
    uint values[];
};
layout(push_constant) uniform Camera {
    vec4 axisX;
    vec4 axisY;
    vec4 axisZ;
    vec4 projection;
    vec4 window; // low, span, enabled for raw CUDA Float32 values
    vec4 center;
    uvec4 volumeInfo; // dimensions and 1 for packed UInt16, otherwise Float32
    uvec2 volumeAddress;
} camera;

layout(location = 0) in vec2 screen;
layout(location = 0) out vec4 outColor;

bool intersectSlab(float origin, float direction, float halfExtent,
                   inout float entry, inout float exit)
{
    if (abs(direction) < 1e-7)
        return abs(origin) <= halfExtent;

    float first = (-halfExtent - origin) / direction;
    float second = (halfExtent - origin) / direction;
    entry = max(entry, min(first, second));
    exit = min(exit, max(first, second));
    return exit > entry;
}

float voxelValue(uvec3 position)
{
    uint index = (position.z * camera.volumeInfo.y + position.y) * camera.volumeInfo.x + position.x;
    VolumeData volumeData = VolumeData(camera.volumeAddress);
    if (camera.volumeInfo.w != 0u) {
        uint packed = volumeData.values[index >> 1u];
        uint value = (index & 1u) == 0u ? packed & 0xffffu : packed >> 16u;
        return float(value) / 65535.0;
    }
    return uintBitsToFloat(volumeData.values[index]);
}

float sampleVolume(vec3 uvw)
{
    ivec3 dimensions = ivec3(camera.volumeInfo.xyz);
    vec3 position = uvw * vec3(dimensions) - 0.5;
    ivec3 first = ivec3(floor(position));
    ivec3 second = first + ivec3(1);
    vec3 fraction = fract(position);
    ivec3 maximum = dimensions - ivec3(1);
    uvec3 x0 = uvec3(clamp(first.x, 0, maximum.x), clamp(first.y, 0, maximum.y),
                     clamp(first.z, 0, maximum.z));
    uvec3 x1 = uvec3(clamp(second.x, 0, maximum.x), clamp(second.y, 0, maximum.y),
                     clamp(second.z, 0, maximum.z));

    float c000 = voxelValue(uvec3(x0.x, x0.y, x0.z));
    float c100 = voxelValue(uvec3(x1.x, x0.y, x0.z));
    float c010 = voxelValue(uvec3(x0.x, x1.y, x0.z));
    float c110 = voxelValue(uvec3(x1.x, x1.y, x0.z));
    float c001 = voxelValue(uvec3(x0.x, x0.y, x1.z));
    float c101 = voxelValue(uvec3(x1.x, x0.y, x1.z));
    float c011 = voxelValue(uvec3(x0.x, x1.y, x1.z));
    float c111 = voxelValue(uvec3(x1.x, x1.y, x1.z));
    float lower = mix(mix(c000, c100, fraction.x), mix(c010, c110, fraction.x), fraction.y);
    float upper = mix(mix(c001, c101, fraction.x), mix(c011, c111, fraction.x), fraction.y);
    return mix(lower, upper, fraction.z);
}

float sampleVolumeNearest(vec3 uvw)
{
    ivec3 dimensions = ivec3(camera.volumeInfo.xyz);
    ivec3 maximum = dimensions - ivec3(1);
    uvec3 position = uvec3(clamp(ivec3(floor(uvw * vec3(dimensions))), ivec3(0), maximum));
    return voxelValue(position);
}

void main()
{
    vec3 worldOrigin = vec3(screen * camera.projection.xy, camera.projection.z);
    vec3 origin = vec3(dot(worldOrigin, camera.axisX.xyz),
                       dot(worldOrigin, camera.axisY.xyz),
                       dot(worldOrigin, camera.axisZ.xyz));
    vec3 direction = -vec3(camera.axisX.z, camera.axisY.z, camera.axisZ.z);
    vec3 halfExtent = vec3(camera.axisX.w, camera.axisY.w, camera.axisZ.w);
    float entry = 0.0;
    float exit = 2.0 * camera.projection.z;
    if (!intersectSlab(origin.x, direction.x, halfExtent.x, entry, exit) ||
        !intersectSlab(origin.y, direction.y, halfExtent.y, entry, exit) ||
        !intersectSlab(origin.z, direction.z, halfExtent.z, entry, exit))
        discard;

    vec3 inverseExtent = 0.5 / halfExtent;
    vec3 voxelRate = direction * inverseExtent * vec3(camera.volumeInfo.xyz);
    float fullResolutionSteps = ceil((exit - entry) * length(voxelRate));
    float quality = camera.window.w > 0.0 ? clamp(camera.window.w, 0.125, 1.0) : 0.5;
    float maximumSteps = quality >= 0.99 ? 512.0 : 96.0;
    int steps = int(clamp(ceil(fullResolutionSteps * quality), 1.0, maximumSteps));
    float stepLength = (exit - entry) / float(steps);
    float density = (10.0 * stepLength) / camera.projection.w;
    float brightness = 0.0;
    float transmittance = 1.0;
    for (int step = 0; step < steps; ++step) {
        float distance = entry + (float(step) + 0.5) * stepLength;
        vec3 uvw = (origin + distance * direction) * inverseExtent + 0.5;
        float value = quality <= 0.125 ? sampleVolumeNearest(uvw) : sampleVolume(uvw);
        if (camera.window.z != 0.0) {
            value = (isnan(value) || isinf(value)) ? 0.0
                : clamp((value - camera.window.x) / camera.window.y, 0.0, 1.0);
        }
        float opacity = 1.0 - exp(-density * value);
        brightness += transmittance * opacity * value;
        transmittance *= 1.0 - opacity;
        if (transmittance < 0.005)
            break;
    }
    outColor = vec4(vec3(brightness), 1.0 - transmittance);
}
