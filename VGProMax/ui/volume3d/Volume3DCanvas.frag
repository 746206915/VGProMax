#version 450

layout(set = 0, binding = 0) uniform sampler3D voxels;
layout(push_constant) uniform Camera {
    vec4 axisX;
    vec4 axisY;
    vec4 axisZ;
    vec4 projection;
    vec4 window; // low, span, enabled for raw CUDA Float32 values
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
    vec3 voxelRate = direction * inverseExtent * vec3(textureSize(voxels, 0));
    int steps = int(clamp(ceil((exit - entry) * length(voxelRate)), 1.0, 512.0));
    float stepLength = (exit - entry) / float(steps);
    float density = (10.0 * stepLength) / camera.projection.w;
    float brightness = 0.0;
    float transmittance = 1.0;
    for (int step = 0; step < steps; ++step) {
        float distance = entry + (float(step) + 0.5) * stepLength;
        vec3 uvw = (origin + distance * direction) * inverseExtent + 0.5;
        float value = textureLod(voxels, uvw, 0.0).r;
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
