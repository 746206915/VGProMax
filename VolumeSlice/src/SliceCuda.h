#pragma once

#include "../include/SliceApi.h"

#include <cstddef>

namespace vg::slice_cuda {

struct Vec3 {
    double x, y, z;
};

struct Job {
    const void* volume;
    std::size_t sizeX, sizeY, sizeZ;
    Vec3 voxelSpacing, axisX, axisY, axisZ;
    Vec3 offset, u, v, normal;
    double spacing;
    std::size_t width, height, pixels;
    SliceScalarType inputType, outputType;
    uint32_t samples;
    SliceSlabProjection projection;
};

bool Available() noexcept;
SliceStatus Bind(const SliceCudaSource& source, void*& context) noexcept;
SliceStatus Upload(const void* host, std::size_t bytes, void*& allocation, void*& context, int& device) noexcept;
void ReleaseUpload(void* allocation, void* context, int device) noexcept;
// staging is private Host storage; the public destination is committed only
// after the kernel, 2D transfer and synchronization all succeed.
SliceStatus Extract(void* context, const Job& job, void* staging, std::size_t byteCount) noexcept;

} // namespace vg::slice_cuda
