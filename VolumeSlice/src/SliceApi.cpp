#include "../include/SliceApi.h"
#include "../../VGProMax/mpr/MprCore.h"
#if defined(VOLUMESLICE_HAS_CUDA)
#include "SliceCuda.h"
#endif
#if defined(VOLUMESLICE_HAS_VULKAN)
#include "SliceVulkan.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

struct SliceHandle {
    vg::mpr::VolumeView volume;
#if defined(VOLUMESLICE_HAS_CUDA)
    struct CudaUploadDeleter {
        void* context = nullptr;
        int device = -1;
        void operator()(void* allocation) const noexcept {
            vg::slice_cuda::ReleaseUpload(allocation, context, device);
        }
    };
    void* cudaContext = nullptr;
    std::unique_ptr<void, CudaUploadDeleter> cudaUpload{nullptr, CudaUploadDeleter{}};
#endif
#if defined(VOLUMESLICE_HAS_VULKAN)
    std::unique_ptr<vg::slice_vulkan::Context, decltype(&vg::slice_vulkan::Destroy)> vulkan{
        nullptr, vg::slice_vulkan::Destroy};
#endif
};

namespace {

constexpr auto kSizeMax = std::numeric_limits<std::size_t>::max();

static_assert(SLICE_SCALAR_UINT8 == static_cast<SliceScalarType>(vg::imaging::ScalarType::UInt8));
static_assert(SLICE_SCALAR_INT8 == static_cast<SliceScalarType>(vg::imaging::ScalarType::Int8));
static_assert(SLICE_SCALAR_UINT16 == static_cast<SliceScalarType>(vg::imaging::ScalarType::UInt16));
static_assert(SLICE_SCALAR_INT16 == static_cast<SliceScalarType>(vg::imaging::ScalarType::Int16));
static_assert(SLICE_SCALAR_UINT32 == static_cast<SliceScalarType>(vg::imaging::ScalarType::UInt32));
static_assert(SLICE_SCALAR_INT32 == static_cast<SliceScalarType>(vg::imaging::ScalarType::Int32));
static_assert(SLICE_SCALAR_FLOAT32 == static_cast<SliceScalarType>(vg::imaging::ScalarType::Float32));
static_assert(SLICE_SCALAR_FLOAT16 == static_cast<SliceScalarType>(vg::imaging::ScalarType::Float16));
#if defined(_WIN64)
static_assert(sizeof(SliceBackend) == 4);
static_assert(sizeof(SlicePlane) == 4);
static_assert(sizeof(SliceVec3f) == 12);
static_assert(sizeof(SliceCudaSource) == 24);
static_assert(offsetof(SliceCudaSource, byteLength) == 8);
static_assert(offsetof(SliceCudaSource, deviceOrdinal) == 16);
static_assert(sizeof(SliceSource) == 32);
static_assert(offsetof(SliceSource, cuda) == 16);
static_assert(offsetof(SliceSource, vulkan) == 24);
static_assert(sizeof(SliceCreateInfo) == 112);
static_assert(offsetof(SliceCreateInfo, sizeX) == 40);
static_assert(offsetof(SliceCreateInfo, spacing) == 52);
static_assert(sizeof(SliceRequest) == 48);
static_assert(offsetof(SliceRequest, width) == 4);
static_assert(offsetof(SliceRequest, spacing) == 12);
static_assert(offsetof(SliceRequest, rotationXDeg) == 16);
static_assert(offsetof(SliceRequest, centerOffsetX) == 28);
static_assert(offsetof(SliceRequest, projection) == 40);
static_assert(offsetof(SliceRequest, slabPixels) == 44);
static_assert(sizeof(SliceHostOutput) == 32);
#endif

bool Multiply(std::size_t left, std::size_t right, std::size_t& result) noexcept {
    if (right != 0 && left > kSizeMax / right) return false;
    result = left * right;
    return true;
}

struct AddressRange {
    std::uintptr_t first;
    std::uintptr_t last;
};

bool GetRange(const void* data, std::size_t bytes, AddressRange& range) noexcept {
    const auto start = reinterpret_cast<std::uintptr_t>(data);
    if (bytes == 0 || bytes - 1 > std::numeric_limits<std::uintptr_t>::max() - start)
        return false;
    range = {start, start + (bytes - 1)};
    return true;
}

bool Overlaps(const AddressRange& first, const AddressRange& second) noexcept {
    return first.first <= second.last && second.first <= first.last;
}

bool MapScalar(SliceScalarType type, vg::mpr::ScalarType& mapped) noexcept {
    using vg::mpr::ScalarType;
    switch (type) {
    case SLICE_SCALAR_UINT16: mapped = ScalarType::UInt16; return true;
    case SLICE_SCALAR_FLOAT32: mapped = ScalarType::Float32; return true;
    case SLICE_SCALAR_FLOAT16: mapped = ScalarType::Float16; return true;
    case SLICE_SCALAR_UINT8: mapped = ScalarType::UInt8; return true;
    case SLICE_SCALAR_INT8: mapped = ScalarType::Int8; return true;
    case SLICE_SCALAR_INT16: mapped = ScalarType::Int16; return true;
    case SLICE_SCALAR_UINT32: mapped = ScalarType::UInt32; return true;
    case SLICE_SCALAR_INT32: mapped = ScalarType::Int32; return true;
    default: return false;
    }
}

vg::mpr::Vec3d ToVector(const SliceVec3f& value) noexcept {
    return {value.x, value.y, value.z};
}

bool IsZero(const SliceVec3f& value) noexcept {
    return value.x == 0 && value.y == 0 && value.z == 0;
}

double SpacingOrDefault(double value) noexcept {
    return value == 0 ? 1.0 : value;
}

bool ValidSpacing(double value) noexcept {
    return std::isfinite(value) && value > 0;
}

struct RotationCoefficients {
    double cosine;
    double sine;
};

RotationCoefficients RotationForDegrees(double degrees) noexcept {
    const double angle = std::remainder(degrees, 360.0);
    if (angle == 0.0) return {1.0, 0.0};
    if (angle == 90.0) return {0.0, 1.0};
    if (angle == -90.0) return {0.0, -1.0};
    if (std::abs(angle) == 180.0) return {-1.0, 0.0};
    constexpr double kRadiansPerDegree = 0.01745329251994329577;
    const double radians = angle * kRadiansPerDegree;
    return {std::cos(radians), std::sin(radians)};
}

vg::mpr::Vec3d RotateWorldAxes(const vg::mpr::Vec3d& vector, RotationCoefficients aroundX,
                               RotationCoefficients aroundY, RotationCoefficients aroundZ) noexcept {
    const vg::mpr::Vec3d afterX{vector.x, aroundX.cosine * vector.y - aroundX.sine * vector.z,
                               aroundX.sine * vector.y + aroundX.cosine * vector.z};
    const vg::mpr::Vec3d afterY{aroundY.cosine * afterX.x + aroundY.sine * afterX.z, afterX.y,
                               -aroundY.sine * afterX.x + aroundY.cosine * afterX.z};
    return {aroundZ.cosine * afterY.x - aroundZ.sine * afterY.y,
            aroundZ.sine * afterY.x + aroundZ.cosine * afterY.y, afterY.z};
}

bool BasePlaneAxes(const SlicePlane& plane, vg::mpr::Vec3d& axisU, vg::mpr::Vec3d& axisV) noexcept {
    std::underlying_type_t<SlicePlane> planeCode;
    std::memcpy(&planeCode, &plane, sizeof(planeCode));
    switch (planeCode) {
    case SLICE_PLANE_XY: axisU = {1, 0, 0}; axisV = {0, 1, 0}; return true;
    case SLICE_PLANE_YZ: axisU = {0, 1, 0}; axisV = {0, 0, 1}; return true;
    case SLICE_PLANE_XZ: axisU = {1, 0, 0}; axisV = {0, 0, -1}; return true;
    default: return false;
    }
}

SliceStatus CheckBackend(const SliceBackend& backend) noexcept {
    std::underlying_type_t<SliceBackend> backendCode;
    std::memcpy(&backendCode, &backend, sizeof(backendCode));
    switch (backendCode) {
    case SLICE_BACKEND_CPU:
        return SLICE_STATUS_OK;
    case SLICE_BACKEND_CUDA:
#if defined(VOLUMESLICE_HAS_CUDA)
        return SLICE_STATUS_OK;
#else
        return SLICE_STATUS_BACKEND_UNAVAILABLE;
#endif
    case SLICE_BACKEND_VULKAN:
#if defined(VOLUMESLICE_HAS_VULKAN)
        return SLICE_STATUS_OK;
#else
        return SLICE_STATUS_BACKEND_UNAVAILABLE;
#endif
    default:
        return SLICE_STATUS_INVALID_ARGUMENT;
    }
}

SliceStatus ReadVolume(const SliceCreateInfo& info, const void* data, uint64_t byteLength,
                       vg::mpr::VolumeView& volume) {
    if (!data || !info.sizeX || !info.sizeY || !info.sizeZ ||
        !MapScalar(info.scalarType, volume.scalarType))
        return SLICE_STATUS_INVALID_ARGUMENT;
    volume.sizeX = static_cast<std::size_t>(info.sizeX);
    volume.sizeY = static_cast<std::size_t>(info.sizeY);
    volume.sizeZ = static_cast<std::size_t>(info.sizeZ);
    std::size_t planePixels = 0, totalVoxels = 0, volumeBytes = 0;
    if (!Multiply(volume.sizeX, volume.sizeY, planePixels) ||
        !Multiply(planePixels, volume.sizeZ, totalVoxels) ||
        !Multiply(totalVoxels, vg::imaging::ScalarTypeSize(volume.scalarType), volumeBytes))
        return SLICE_STATUS_SIZE_OVERFLOW;
    if (byteLength < volumeBytes) return SLICE_STATUS_BUFFER_TOO_SMALL;

    AddressRange range;
    if (!GetRange(data, volumeBytes, range)) return SLICE_STATUS_SIZE_OVERFLOW;
    volume.data = data;
    volume.byteLength = volumeBytes;
    volume.spacingX = SpacingOrDefault(info.spacing.x);
    volume.spacingY = SpacingOrDefault(info.spacing.y);
    volume.spacingZ = SpacingOrDefault(info.spacing.z);
    volume.center = ToVector(info.center);
    if (!IsZero(info.axisX) || !IsZero(info.axisY) || !IsZero(info.axisZ)) {
        volume.axisX = ToVector(info.axisX);
        volume.axisY = ToVector(info.axisY);
        volume.axisZ = ToVector(info.axisZ);
    }
    return vg::mpr::ValidateVolume(volume) ? SLICE_STATUS_OK : SLICE_STATUS_INVALID_ARGUMENT;
}

struct PreparedSliceRequest {
    vg::mpr::SliceRequest sample;
    std::uint32_t sampleCount = 1;
    SliceSlabProjection projection = SLICE_SLAB_SINGLE;
};

SliceStatus ReadRequest(const SliceRequest& request, PreparedSliceRequest& prepared) {
    if (!request.width || !request.height ||
        !std::isfinite(request.rotationXDeg) || !std::isfinite(request.rotationYDeg) ||
        !std::isfinite(request.rotationZDeg))
        return SLICE_STATUS_INVALID_ARGUMENT;
    const double spacing = SpacingOrDefault(request.spacing);
    if (!ValidSpacing(spacing)) return SLICE_STATUS_INVALID_ARGUMENT;

    auto& slice = prepared.sample;
    slice.width = static_cast<std::size_t>(request.width);
    slice.height = static_cast<std::size_t>(request.height);
    slice.spacingU = slice.spacingV = spacing;
    slice.boundary = vg::mpr::BoundaryMode::Constant;
    slice.outsideValue = 0.0;
    prepared.sampleCount = request.slabPixels ? request.slabPixels : 1;
    prepared.projection = request.projection;

    switch (request.projection) {
    case SLICE_SLAB_SINGLE:
        if (prepared.sampleCount > 1) return SLICE_STATUS_INVALID_ARGUMENT;
        break;
    case SLICE_SLAB_MAXIMUM:
    case SLICE_SLAB_MEAN:
    case SLICE_SLAB_MINIMUM:
        break;
    default: return SLICE_STATUS_INVALID_ARGUMENT;
    }

    vg::mpr::Vec3d baseU, baseV;
    if (!BasePlaneAxes(request.plane, baseU, baseV)) return SLICE_STATUS_INVALID_ARGUMENT;
    const auto aroundX = RotationForDegrees(request.rotationXDeg);
    const auto aroundY = RotationForDegrees(request.rotationYDeg);
    const auto aroundZ = RotationForDegrees(request.rotationZDeg);
    slice.plane.center = {request.centerOffsetX, request.centerOffsetY, request.centerOffsetZ};
    slice.plane.u = RotateWorldAxes(baseU, aroundX, aroundY, aroundZ);
    slice.plane.v = RotateWorldAxes(baseV, aroundX, aroundY, aroundZ);
    const auto& axisU = slice.plane.u;
    const auto& axisV = slice.plane.v;
    slice.plane.normal = {axisU.y * axisV.z - axisU.z * axisV.y,
                          axisU.z * axisV.x - axisU.x * axisV.z,
                          axisU.x * axisV.y - axisU.y * axisV.x};
    return vg::mpr::ValidatePlane(slice.plane) ? SLICE_STATUS_OK : SLICE_STATUS_INVALID_ARGUMENT;
}

struct Vec3f {
    float x, y, z;
};

Vec3f ToFloat(const vg::mpr::Vec3d& value) noexcept {
    return {static_cast<float>(value.x), static_cast<float>(value.y), static_cast<float>(value.z)};
}

float Dot(const Vec3f& left, const Vec3f& right) noexcept {
    return left.x * right.x + left.y * right.y + left.z * right.z;
}

float ReadVoxel(const vg::mpr::VolumeView& volume, std::size_t index) noexcept {
    const auto* source = static_cast<const unsigned char*>(volume.data) +
        index * vg::imaging::ScalarTypeSize(volume.scalarType);
    switch (volume.scalarType) {
    case vg::imaging::ScalarType::UInt8: {
        std::uint8_t value;
        std::memcpy(&value, source, sizeof(value));
        return static_cast<float>(value);
    }
    case vg::imaging::ScalarType::Int8: {
        std::int8_t value;
        std::memcpy(&value, source, sizeof(value));
        return static_cast<float>(value);
    }
    case vg::imaging::ScalarType::UInt16: {
        std::uint16_t value;
        std::memcpy(&value, source, sizeof(value));
        return static_cast<float>(value);
    }
    case vg::imaging::ScalarType::Int16: {
        std::int16_t value;
        std::memcpy(&value, source, sizeof(value));
        return static_cast<float>(value);
    }
    case vg::imaging::ScalarType::UInt32: {
        std::uint32_t value;
        std::memcpy(&value, source, sizeof(value));
        return static_cast<float>(value);
    }
    case vg::imaging::ScalarType::Int32: {
        std::int32_t value;
        std::memcpy(&value, source, sizeof(value));
        return static_cast<float>(value);
    }
    case vg::imaging::ScalarType::Float32: {
        float value;
        std::memcpy(&value, source, sizeof(value));
        return value;
    }
    case vg::imaging::ScalarType::Float16: {
        std::uint16_t value;
        std::memcpy(&value, source, sizeof(value));
        return vg::imaging::Float16ToFloat(value);
    }
    }
    return 0.0f;
}

float SampleFloat32(const vg::mpr::VolumeView& volume, Vec3f point, Vec3f axisX, Vec3f axisY,
                    Vec3f axisZ, Vec3f spacing, float centerX, float centerY, float centerZ) noexcept {
    const float x = Dot(point, axisX) / spacing.x + centerX;
    const float y = Dot(point, axisY) / spacing.y + centerY;
    const float z = Dot(point, axisZ) / spacing.z + centerZ;
    const float lastX = static_cast<float>(volume.sizeX - 1);
    const float lastY = static_cast<float>(volume.sizeY - 1);
    const float lastZ = static_cast<float>(volume.sizeZ - 1);
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
        x < 0.0f || y < 0.0f || z < 0.0f || x > lastX || y > lastY || z > lastZ)
        return 0.0f;

    const auto x0 = static_cast<std::size_t>(x);
    const auto y0 = static_cast<std::size_t>(y);
    const auto z0 = static_cast<std::size_t>(z);
    const auto x1 = std::min(x0 + 1, volume.sizeX - 1);
    const auto y1 = std::min(y0 + 1, volume.sizeY - 1);
    const auto z1 = std::min(z0 + 1, volume.sizeZ - 1);
    const float tx = x - static_cast<float>(x0);
    const float ty = y - static_cast<float>(y0);
    const float tz = z - static_cast<float>(z0);
    const auto sample = [&](std::size_t voxelX, std::size_t voxelY, std::size_t voxelZ) {
        return ReadVoxel(volume, (voxelZ * volume.sizeY + voxelY) * volume.sizeX + voxelX);
    };
    const float c00 = sample(x0, y0, z0) * (1.0f - tx) + sample(x1, y0, z0) * tx;
    const float c10 = sample(x0, y1, z0) * (1.0f - tx) + sample(x1, y1, z0) * tx;
    const float c01 = sample(x0, y0, z1) * (1.0f - tx) + sample(x1, y0, z1) * tx;
    const float c11 = sample(x0, y1, z1) * (1.0f - tx) + sample(x1, y1, z1) * tx;
    return (c00 * (1.0f - ty) + c10 * ty) * (1.0f - tz) +
        (c01 * (1.0f - ty) + c11 * ty) * tz;
}

bool ExtractValuesFloat32(const vg::mpr::VolumeView& volume, const PreparedSliceRequest& request,
                          std::size_t pixels, std::vector<float>& values) {
    const auto& sample = request.sample;
    const float spacingU = static_cast<float>(sample.spacingU);
    const float spacingV = static_cast<float>(sample.spacingV);
    const auto offset = ToFloat(sample.plane.center);
    const auto axisU = ToFloat(sample.plane.u);
    const auto axisV = ToFloat(sample.plane.v);
    const auto normal = ToFloat(sample.plane.normal);
    const auto volumeAxisX = ToFloat(volume.axisX);
    const auto volumeAxisY = ToFloat(volume.axisY);
    const auto volumeAxisZ = ToFloat(volume.axisZ);
    const Vec3f volumeSpacing{static_cast<float>(volume.spacingX), static_cast<float>(volume.spacingY),
        static_cast<float>(volume.spacingZ)};
    const float centerX = static_cast<float>(volume.sizeX - 1) * 0.5f;
    const float centerY = static_cast<float>(volume.sizeY - 1) * 0.5f;
    const float centerZ = static_cast<float>(volume.sizeZ - 1) * 0.5f;
    const float halfWidth = (static_cast<float>(sample.width) - 1.0f) * 0.5f;
    const float halfHeight = (static_cast<float>(sample.height) - 1.0f) * 0.5f;
    const float halfSteps = (static_cast<float>(request.sampleCount) - 1.0f) * 0.5f;
    const bool mean = request.sampleCount > 1 && request.projection == SLICE_SLAB_MEAN;
    const bool minimum = request.sampleCount > 1 && request.projection == SLICE_SLAB_MINIMUM;
    const float infinity = std::numeric_limits<float>::infinity();
    values.resize(pixels);
    for (std::size_t row = 0; row < sample.height; ++row) {
        const float dv = (static_cast<float>(row) - halfHeight) * spacingV;
        for (std::size_t col = 0; col < sample.width; ++col) {
            const float du = (static_cast<float>(col) - halfWidth) * spacingU;
            float result = minimum ? infinity : mean ? 0.0f : -infinity;
            float compensation = 0.0f;
            for (std::uint32_t layer = 0; layer < request.sampleCount; ++layer) {
                const float dn = (static_cast<float>(layer) - halfSteps) * spacingU;
                const Vec3f point{(offset.x + dn * normal.x) + du * axisU.x + dv * axisV.x,
                    (offset.y + dn * normal.y) + du * axisU.y + dv * axisV.y,
                    (offset.z + dn * normal.z) + du * axisU.z + dv * axisV.z};
                const float value = SampleFloat32(volume, point, volumeAxisX, volumeAxisY, volumeAxisZ,
                    volumeSpacing, centerX, centerY, centerZ);
                if (request.sampleCount == 1) {
                    result = value;
                } else if (mean) {
                    if (std::isfinite(value) && std::isfinite(result)) {
                        const float adjusted = value - compensation;
                        const float next = result + adjusted;
                        compensation = (next - result) - adjusted;
                        result = next;
                    } else {
                        result += value;
                        compensation = 0.0f;
                    }
                } else if (minimum) {
                    result = std::min(result, value);
                } else {
                    result = std::max(result, value);
                }
            }
            if (mean) result /= static_cast<float>(request.sampleCount);
            values[row * sample.width + col] = result;
        }
    }
    return true;
}

std::uint16_t ToUInt16(float value) noexcept {
    if (!(value > 0.0f)) return 0;
    if (value >= 65535.0f) return 65535;
    return static_cast<std::uint16_t>(std::round(value));
}

#if defined(VOLUMESLICE_HAS_CUDA) || defined(VOLUMESLICE_HAS_VULKAN)
bool IsGpuHostScalar(SliceScalarType type) noexcept {
    return type != SLICE_SCALAR_INT32 && type != SLICE_SCALAR_UINT32;
}

void CopyDeviceSlice(unsigned char* destination, std::size_t pitch, const unsigned char* pixels,
                     std::size_t rowBytes, std::size_t height) noexcept {
    for (std::size_t row = 0; row < height; ++row)
        std::memcpy(destination + row * pitch, pixels + row * rowBytes, rowBytes);
}
#endif

SliceStatus Extract(const SliceHandle& handle, const SliceRequest& request, const SliceHostOutput& output) {
    if (!output.data || (output.scalarType != SLICE_SCALAR_UINT16 && output.scalarType != SLICE_SCALAR_FLOAT32))
        return SLICE_STATUS_INVALID_ARGUMENT;
    const auto outputType = output.scalarType == SLICE_SCALAR_FLOAT32
        ? vg::mpr::ScalarType::Float32 : vg::mpr::ScalarType::UInt16;
    PreparedSliceRequest prepared;
    const auto requestStatus = ReadRequest(request, prepared);
    if (requestStatus != SLICE_STATUS_OK) return requestStatus;
    const auto& slice = prepared.sample;

    std::size_t pixels = 0, rowBytes = 0;
    if (!Multiply(slice.width, slice.height, pixels) || pixels > std::vector<float>().max_size() ||
        !Multiply(slice.width, vg::imaging::ScalarTypeSize(outputType), rowBytes) ||
        output.rowPitchBytes > kSizeMax)
        return SLICE_STATUS_SIZE_OVERFLOW;
    const auto pitch = output.rowPitchBytes ? static_cast<std::size_t>(output.rowPitchBytes) : rowBytes;
    if (pitch < rowBytes) return SLICE_STATUS_INVALID_ARGUMENT;
    std::size_t lastRowOffset = 0;
    if (!Multiply(slice.height - 1, pitch, lastRowOffset) || rowBytes > kSizeMax - lastRowOffset)
        return SLICE_STATUS_SIZE_OVERFLOW;
    const auto span = lastRowOffset + rowBytes;
    if (output.capacityBytes < span) return SLICE_STATUS_BUFFER_TOO_SMALL;

    AddressRange destination, source, requestDescriptor, outputDescriptor;
    if (!GetRange(output.data, span, destination) ||
        !GetRange(handle.volume.data, handle.volume.byteLength, source) ||
        !GetRange(&request, sizeof(SliceRequest), requestDescriptor) ||
        !GetRange(&output, sizeof(SliceHostOutput), outputDescriptor))
        return SLICE_STATUS_SIZE_OVERFLOW;
    if (Overlaps(destination, source) || Overlaps(destination, requestDescriptor) ||
        Overlaps(destination, outputDescriptor))
        return SLICE_STATUS_INVALID_ARGUMENT;

    auto* destinationBytes = static_cast<unsigned char*>(output.data);
#if defined(VOLUMESLICE_HAS_CUDA)
    if (handle.cudaContext) {
        const auto asCuda = [](const vg::mpr::Vec3d& a) {
            return vg::slice_cuda::Vec3{static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z)};
        };
        const auto& v = handle.volume;
        const vg::slice_cuda::Job job{
            handle.cudaUpload ? handle.cudaUpload.get() : v.data,
            v.sizeX, v.sizeY, v.sizeZ,
            {static_cast<float>(v.spacingX), static_cast<float>(v.spacingY), static_cast<float>(v.spacingZ)},
            asCuda(v.axisX), asCuda(v.axisY), asCuda(v.axisZ), asCuda(slice.plane.center),
            asCuda(slice.plane.u), asCuda(slice.plane.v), asCuda(slice.plane.normal),
            static_cast<float>(slice.spacingU), slice.width, slice.height, pixels, static_cast<SliceScalarType>(v.scalarType),
            output.scalarType, prepared.sampleCount, prepared.projection};
        const std::size_t bytes = rowBytes * slice.height; // checked by pitch/span above
        std::vector<unsigned char> staging(bytes);
        const auto status = vg::slice_cuda::Extract(handle.cudaContext, job, staging.data(), bytes);
        if (status != SLICE_STATUS_OK) return status;
        CopyDeviceSlice(destinationBytes, pitch, staging.data(), rowBytes, slice.height);
        return SLICE_STATUS_OK;
    }
#endif
#if defined(VOLUMESLICE_HAS_VULKAN)
    if (handle.vulkan) {
        std::vector<unsigned char> staging(rowBytes * slice.height);
        const auto status = vg::slice_vulkan::Extract(*handle.vulkan, handle.volume, slice, prepared.projection,
            prepared.sampleCount, output.scalarType, staging.data(), pixels);
        if (status != SLICE_STATUS_OK) return status;
        CopyDeviceSlice(destinationBytes, pitch, staging.data(), rowBytes, slice.height);
        return SLICE_STATUS_OK;
    }
#endif
    std::vector<float> values;
    auto centeredVolume = handle.volume;
    centeredVolume.center = {};
    if (!ExtractValuesFloat32(centeredVolume, prepared, pixels, values))
        return SLICE_STATUS_EXTRACT_FAILED;

    for (std::size_t row = 0; row < slice.height; ++row) {
        auto* destinationRow = destinationBytes + row * pitch;
        const auto* sourceRow = values.data() + row * slice.width;
        if (outputType == vg::mpr::ScalarType::Float32) {
            std::memcpy(destinationRow, sourceRow, rowBytes);
        } else {
            for (std::size_t col = 0; col < slice.width; ++col) {
                const auto pixel = ToUInt16(sourceRow[col]);
                std::memcpy(destinationRow + col * sizeof(pixel), &pixel, sizeof(pixel));
            }
        }
    }
    return SLICE_STATUS_OK;
}

} // namespace

extern "C" {

VOLUMESLICE_API SliceStatus VOLUMESLICE_CALL Slice_Create(SliceBackend backend,
    const SliceCreateInfo* info, SliceHandle** outHandle) {
    if (!outHandle) return SLICE_STATUS_INVALID_ARGUMENT;
    *outHandle = nullptr;
    if (!info) return SLICE_STATUS_INVALID_ARGUMENT;
    const auto backendStatus = CheckBackend(backend);
    if (backendStatus != SLICE_STATUS_OK) return backendStatus;
    try {
        SliceHandle candidate{};
        const auto& source = info->source;
#if defined(VOLUMESLICE_HAS_CUDA)
        const bool usesCudaUpload = backend == SLICE_BACKEND_CUDA && !source.cuda && !source.vulkan &&
            (source.host.data || source.host.byteLength);
        if (backend == SLICE_BACKEND_CUDA && !usesCudaUpload) {
            if (!vg::slice_cuda::Available()) return SLICE_STATUS_BACKEND_UNAVAILABLE;
            if (!source.cuda || source.vulkan || source.host.data || source.host.byteLength)
                return SLICE_STATUS_SOURCE_MISMATCH;
            const auto cudaSource = *source.cuda;
            const auto status = ReadVolume(*info, cudaSource.devicePointer, cudaSource.byteLength, candidate.volume);
            if (status != SLICE_STATUS_OK) return status;
            const auto scalarBytes = vg::imaging::ScalarTypeSize(candidate.volume.scalarType);
            if (reinterpret_cast<std::uintptr_t>(cudaSource.devicePointer) % scalarBytes != 0)
                return SLICE_STATUS_SOURCE_MISMATCH;
            const auto bind = vg::slice_cuda::Bind(cudaSource, candidate.cudaContext);
            if (bind != SLICE_STATUS_OK) return bind;
            *outHandle = new SliceHandle{std::move(candidate)};
            return SLICE_STATUS_OK;
        }
#endif
        if (source.cuda || source.vulkan) return SLICE_STATUS_SOURCE_MISMATCH;
#if defined(VOLUMESLICE_HAS_CUDA) || defined(VOLUMESLICE_HAS_VULKAN)
        if (backend != SLICE_BACKEND_CPU && !IsGpuHostScalar(info->scalarType))
            return SLICE_STATUS_INVALID_ARGUMENT;
#endif
        const auto volumeStatus = ReadVolume(*info, source.host.data, source.host.byteLength, candidate.volume);
        if (volumeStatus != SLICE_STATUS_OK) return volumeStatus;
#if defined(VOLUMESLICE_HAS_CUDA)
        if (usesCudaUpload) {
            void* allocation = nullptr;
            int device = -1;
            const auto status = vg::slice_cuda::Upload(candidate.volume.data, candidate.volume.byteLength,
                allocation, candidate.cudaContext, device);
            if (status != SLICE_STATUS_OK) return status;
            candidate.cudaUpload.get_deleter() = {candidate.cudaContext, device};
            candidate.cudaUpload.reset(allocation);
        }
#endif
#if defined(VOLUMESLICE_HAS_VULKAN)
        if (backend == SLICE_BACKEND_VULKAN) {
            vg::slice_vulkan::Context* context = nullptr;
            const auto status = vg::slice_vulkan::Create(candidate.volume, context);
            if (status != SLICE_STATUS_OK) return status;
            candidate.vulkan.reset(context);
        }
#endif
        *outHandle = new SliceHandle{std::move(candidate)};
        return SLICE_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SLICE_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SLICE_STATUS_INTERNAL_ERROR;
    }
}

VOLUMESLICE_API SliceStatus VOLUMESLICE_CALL Slice_ExtractToHost(const SliceHandle* handle,
    const SliceRequest* request, const SliceHostOutput* output) {
    if (!handle || !request || !output) return SLICE_STATUS_INVALID_ARGUMENT;
    try {
        return Extract(*handle, *request, *output);
    } catch (const std::bad_alloc&) {
        return SLICE_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SLICE_STATUS_INTERNAL_ERROR;
    }
}

VOLUMESLICE_API const char* VOLUMESLICE_CALL Slice_StatusString(SliceStatus status) {
    switch (status) {
    case SLICE_STATUS_OK: return "Success";
    case SLICE_STATUS_INVALID_ARGUMENT: return "Invalid argument";
    case SLICE_STATUS_BACKEND_UNAVAILABLE: return "Backend unavailable";
    case SLICE_STATUS_SOURCE_MISMATCH: return "Backend and source do not match";
    case SLICE_STATUS_SIZE_OVERFLOW: return "Size or address overflow";
    case SLICE_STATUS_BUFFER_TOO_SMALL: return "Buffer too small";
    case SLICE_STATUS_OUT_OF_MEMORY: return "Out of memory";
    case SLICE_STATUS_EXTRACT_FAILED: return "Slice extraction failed";
    case SLICE_STATUS_INTERNAL_ERROR: return "Internal error";
    default: return "Unknown slice status";
    }
}

VOLUMESLICE_API void VOLUMESLICE_CALL Slice_Destroy(SliceHandle* handle) {
    delete handle;
}

} // extern "C"
