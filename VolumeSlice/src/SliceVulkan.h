#pragma once

#include "../include/SliceApi.h"

#include <cstddef>

namespace vg::slice_vulkan {

struct Job {
    const float* volume;
    std::size_t sizeX, sizeY, sizeZ;
    double voxelSpacingX, voxelSpacingY, voxelSpacingZ;
    double axisXX, axisXY, axisXZ;
    double axisYX, axisYY, axisYZ;
    double axisZX, axisZY, axisZZ;
    double offsetX, offsetY, offsetZ;
    double uX, uY, uZ;
    double vX, vY, vZ;
    double normalX, normalY, normalZ;
    double spacing;
    std::size_t width, height, pixels;
    SliceScalarType outputType;
    std::uint32_t samples;
    SliceSlabProjection projection;
};

bool Available() noexcept;
SliceStatus Create(const float* floatVolume, std::size_t voxelCount, void** state) noexcept;
SliceStatus Extract(void* state, const Job& job, void* staging, std::size_t rowBytes) noexcept;
void Destroy(void* state) noexcept;

} // namespace vg::slice_vulkan
