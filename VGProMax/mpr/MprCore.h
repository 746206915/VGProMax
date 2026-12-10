#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "../imaging/ScalarType.h"

namespace vg {
namespace mpr {

using ScalarType = vg::imaging::ScalarType;
using SliceBuffer = vg::imaging::SliceBuffer;

struct Vec3d { double x = 0.0, y = 0.0, z = 0.0; };

struct VolumeView {
    const void* data = nullptr;
    std::size_t byteLength = 0;
    std::size_t sizeX = 0;
    std::size_t sizeY = 0;
    std::size_t sizeZ = 0;
    ScalarType scalarType = ScalarType::UInt16;
    double spacingX = 1.0;
    double spacingY = 1.0;
    double spacingZ = 1.0;
    Vec3d center;
    Vec3d axisX{1.0, 0.0, 0.0};
    Vec3d axisY{0.0, 1.0, 0.0};
    Vec3d axisZ{0.0, 0.0, 1.0};
};

struct SlicePlane {
    Vec3d center;
    Vec3d u;
    Vec3d v;
    Vec3d normal;
};

enum class BoundaryMode {
    Constant, // Outside the voxel-center extent, return outsideValue.
    Clamp     // Clamp sample coordinates to the nearest voxel center.
};

enum class SlabProjection { Single, Maximum, Mean, Minimum };

struct SliceRequest {
    SlicePlane plane;
    std::size_t width = 0;
    std::size_t height = 0;
    double spacingU = 1.0;
    double spacingV = 1.0;
    BoundaryMode boundary = BoundaryMode::Constant;
    double outsideValue = 0.0;
    SlabProjection projection = SlabProjection::Single;
    double slabThickness = 0.0;
    std::size_t slabSamples = 1;
};

struct SliceResult {
    std::size_t width = 0;
    std::size_t height = 0;
    std::vector<float> values;
};

// Voxel coordinates are centered at (size-1)/2 along the orthonormal volume axes.
// Raw memory is native-endian, X-fastest. Default center/axes describe ordinary RAW data.
bool ValidateVolume(const VolumeView& volume, std::string* error = nullptr);
bool ValidatePlane(const SlicePlane& plane, std::string* error = nullptr);

// Pixel centers are centered on plane.center; output values are float32.
// Thick-slab samples include both endpoints and project along plane.normal.
bool ExtractSlice(const VolumeView& volume, const SliceRequest& request,
                  SliceResult* output, std::string* error = nullptr);

// Interpolation is evaluated in float. UInt16 output rounds to nearest (ties
// away from zero) then saturates to [0, 65535]; Float32 stores the computed
// float directly. UInt32/Int32 source voxels remain unchanged in the source
// buffer, but conversion to float can lose integer units above 2^24.
// The owned output is native-endian and tightly packed without row padding.
// Only UInt16 and Float32 output are supported; on failure, output is unchanged.
bool ExtractSlice(const VolumeView& volume, const SliceRequest& request,
                  ScalarType outputType, SliceBuffer* output,
                  std::string* error = nullptr);

} // namespace mpr
} // namespace vg
