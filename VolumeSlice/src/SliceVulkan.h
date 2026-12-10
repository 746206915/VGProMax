#pragma once

#include "../include/SliceApi.h"

#include <cstddef>

namespace vg::mpr {
struct SliceRequest;
struct VolumeView;
}

namespace vg::slice_vulkan {

struct Context;

SliceStatus Create(const mpr::VolumeView& volume, Context*& context);
SliceStatus Extract(Context& context, const mpr::VolumeView& volume, const mpr::SliceRequest& request,
                    SliceSlabProjection projection, uint32_t samples, SliceScalarType outputType,
                    unsigned char* staging, std::size_t pixels) noexcept;
void Destroy(Context* context) noexcept;

} // namespace vg::slice_vulkan
