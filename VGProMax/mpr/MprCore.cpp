#include "MprCore.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

namespace vg {
namespace mpr {
namespace {

constexpr double kBasisTolerance = 1e-6;

bool Fail(std::string* error, const char* message) {
    if (error) *error = message;
    return false;
}

bool Finite(double x) { return std::isfinite(x); }
bool Finite(const Vec3d& v) { return Finite(v.x) && Finite(v.y) && Finite(v.z); }
double Dot(const Vec3d& a, const Vec3d& b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
Vec3d Cross(const Vec3d& a, const Vec3d& b) {
    return {a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x};
}

bool Mul(std::size_t a, std::size_t b, std::size_t* out) {
    if (b && a > std::numeric_limits<std::size_t>::max() / b) return false;
    *out = a * b;
    return true;
}

std::size_t ScalarBytes(ScalarType type) {
    return vg::imaging::ScalarTypeSize(type);
}

float Read(const VolumeView& volume, std::size_t index) {
    const auto* p = static_cast<const unsigned char*>(volume.data) + index * ScalarBytes(volume.scalarType);
    switch (volume.scalarType) {
    case ScalarType::UInt8: { std::uint8_t v; std::memcpy(&v,p,sizeof(v)); return static_cast<float>(v); }
    case ScalarType::Int8: { std::int8_t v; std::memcpy(&v,p,sizeof(v)); return static_cast<float>(v); }
    case ScalarType::UInt16: { std::uint16_t v; std::memcpy(&v,p,sizeof(v)); return static_cast<float>(v); }
    case ScalarType::Int16: { std::int16_t v; std::memcpy(&v,p,sizeof(v)); return static_cast<float>(v); }
    case ScalarType::UInt32: { std::uint32_t v; std::memcpy(&v,p,sizeof(v)); return static_cast<float>(v); }
    case ScalarType::Int32: { std::int32_t v; std::memcpy(&v,p,sizeof(v)); return static_cast<float>(v); }
    case ScalarType::Float32: { float v; std::memcpy(&v,p,sizeof(v)); return v; }
    case ScalarType::Float16: {
        std::uint16_t v;
        std::memcpy(&v, p, sizeof(v));
        return vg::imaging::Float16ToFloat(v);
    }
    }
    assert(false && "validated volume has an unsupported scalar type");
    return 0.0f; // Keep a defined fallback for release builds and compilers.
}

float Sample(const VolumeView& volume, double x, double y, double z,
             BoundaryMode boundary, float outside) {
    const double mx = static_cast<double>(volume.sizeX - 1);
    const double my = static_cast<double>(volume.sizeY - 1);
    const double mz = static_cast<double>(volume.sizeZ - 1);
    if (boundary == BoundaryMode::Constant &&
        (x < 0 || y < 0 || z < 0 || x > mx || y > my || z > mz)) return outside;
    x = std::max(0.0, std::min(x, mx));
    y = std::max(0.0, std::min(y, my));
    z = std::max(0.0, std::min(z, mz));
    const std::size_t x0 = static_cast<std::size_t>(std::floor(x));
    const std::size_t y0 = static_cast<std::size_t>(std::floor(y));
    const std::size_t z0 = static_cast<std::size_t>(std::floor(z));
    const std::size_t x1 = std::min(x0 + 1, volume.sizeX - 1);
    const std::size_t y1 = std::min(y0 + 1, volume.sizeY - 1);
    const std::size_t z1 = std::min(z0 + 1, volume.sizeZ - 1);
    // Source samples and interpolation arithmetic intentionally use float. The
    // source bytes are decoded without narrowing before the float conversion.
    const float tx = static_cast<float>(x-x0);
    const float ty = static_cast<float>(y-y0);
    const float tz = static_cast<float>(z-z0);
    const std::size_t stride = volume.sizeX * volume.sizeY;
    const auto at = [&](std::size_t a, std::size_t b, std::size_t c) {
        return Read(volume, c*stride + b*volume.sizeX + a);
    };
    const float c00 = at(x0,y0,z0)*(1.0f-tx) + at(x1,y0,z0)*tx;
    const float c10 = at(x0,y1,z0)*(1.0f-tx) + at(x1,y1,z0)*tx;
    const float c01 = at(x0,y0,z1)*(1.0f-tx) + at(x1,y0,z1)*tx;
    const float c11 = at(x0,y1,z1)*(1.0f-tx) + at(x1,y1,z1)*tx;
    return (c00*(1.0f-ty)+c10*ty)*(1.0f-tz) + (c01*(1.0f-ty)+c11*ty)*tz;
}

} // namespace

bool ValidateVolume(const VolumeView& volume, std::string* error) {
    if (!volume.data) return Fail(error, "Volume data pointer is null.");
    if (!volume.sizeX || !volume.sizeY || !volume.sizeZ)
        return Fail(error, "Volume dimensions must be positive.");
    if (!Finite(volume.spacingX) || !Finite(volume.spacingY) || !Finite(volume.spacingZ) ||
        volume.spacingX <= 0 || volume.spacingY <= 0 || volume.spacingZ <= 0)
        return Fail(error, "Voxel spacing must be finite and positive.");
    if (!Finite(volume.center) || !Finite(volume.axisX) || !Finite(volume.axisY) || !Finite(volume.axisZ))
        return Fail(error, "Volume geometry must be finite.");
    if (std::abs(Dot(volume.axisX,volume.axisX)-1) > kBasisTolerance ||
        std::abs(Dot(volume.axisY,volume.axisY)-1) > kBasisTolerance ||
        std::abs(Dot(volume.axisZ,volume.axisZ)-1) > kBasisTolerance ||
        std::abs(Dot(volume.axisX,volume.axisY)) > kBasisTolerance ||
        std::abs(Dot(volume.axisX,volume.axisZ)) > kBasisTolerance ||
        std::abs(Dot(volume.axisY,volume.axisZ)) > kBasisTolerance)
        return Fail(error, "Volume axes must be orthonormal.");
    const Vec3d volumeNormal = Cross(volume.axisX, volume.axisY);
    if (std::abs(volumeNormal.x-volume.axisZ.x) > kBasisTolerance ||
        std::abs(volumeNormal.y-volume.axisZ.y) > kBasisTolerance ||
        std::abs(volumeNormal.z-volume.axisZ.z) > kBasisTolerance)
        return Fail(error, "Volume axes must form a right-handed basis.");
    const std::size_t scalarBytes = ScalarBytes(volume.scalarType);
    if (!scalarBytes) return Fail(error, "Unsupported scalar type.");
    std::size_t xy, voxels, bytes;
    if (!Mul(volume.sizeX, volume.sizeY, &xy) || !Mul(xy, volume.sizeZ, &voxels) ||
        !Mul(voxels, scalarBytes, &bytes))
        return Fail(error, "Volume dimensions overflow addressable size.");
    if (volume.byteLength < bytes)
        return Fail(error, "Volume buffer is smaller than its dimensions require.");
    if (error) error->clear();
    return true;
}

bool ValidatePlane(const SlicePlane& p, std::string* error) {
    if (!Finite(p.center) || !Finite(p.u) || !Finite(p.v) || !Finite(p.normal))
        return Fail(error, "Plane vectors must be finite.");
    if (std::abs(Dot(p.u,p.u)-1) > kBasisTolerance ||
        std::abs(Dot(p.v,p.v)-1) > kBasisTolerance ||
        std::abs(Dot(p.normal,p.normal)-1) > kBasisTolerance ||
        std::abs(Dot(p.u,p.v)) > kBasisTolerance ||
        std::abs(Dot(p.u,p.normal)) > kBasisTolerance ||
        std::abs(Dot(p.v,p.normal)) > kBasisTolerance)
        return Fail(error, "Plane basis must be orthonormal.");
    const Vec3d cross = Cross(p.u, p.v);
    if (std::abs(cross.x-p.normal.x) > kBasisTolerance ||
        std::abs(cross.y-p.normal.y) > kBasisTolerance ||
        std::abs(cross.z-p.normal.z) > kBasisTolerance)
        return Fail(error, "Plane normal must equal cross(u, v).");
    if (error) error->clear();
    return true;
}

bool ExtractSlice(const VolumeView& volume, const SliceRequest& request,
                  SliceResult* output, std::string* error) {
    if (!output) return Fail(error, "Output pointer is null.");
    if (!ValidateVolume(volume, error) || !ValidatePlane(request.plane, error)) return false;
    if (!request.width || !request.height) return Fail(error, "Slice dimensions must be positive.");
    if (!Finite(request.spacingU) || !Finite(request.spacingV) || request.spacingU <= 0 || request.spacingV <= 0)
        return Fail(error, "Slice spacing must be finite and positive.");
    if (!Finite(request.outsideValue) || !Finite(request.slabThickness) || request.slabThickness < 0)
        return Fail(error, "Outside value and slab thickness must be finite; thickness cannot be negative.");
    if (request.boundary != BoundaryMode::Constant && request.boundary != BoundaryMode::Clamp)
        return Fail(error, "Unsupported boundary mode.");
    if (request.projection != SlabProjection::Single && request.projection != SlabProjection::Maximum &&
        request.projection != SlabProjection::Mean && request.projection != SlabProjection::Minimum)
        return Fail(error, "Unsupported slab projection.");
    if (request.projection == SlabProjection::Single && (request.slabThickness != 0 || request.slabSamples != 1))
        return Fail(error, "Single projection requires zero thickness and one sample.");
    if (request.projection != SlabProjection::Single && !request.slabSamples)
        return Fail(error, "Thick-slab sampling requires at least one sample.");

    std::size_t pixels;
    if (!Mul(request.width, request.height, &pixels) || pixels > std::vector<float>().max_size())
        return Fail(error, "Slice dimensions overflow addressable size.");
    const double extentU = (static_cast<double>(request.width)-1)*0.5*request.spacingU;
    const double extentV = (static_cast<double>(request.height)-1)*0.5*request.spacingV;
    if (!Finite(extentU) || !Finite(extentV)) return Fail(error, "Slice physical extent overflows.");

    SliceResult result;
    result.width = request.width;
    result.height = request.height;
    try { result.values.resize(pixels); }
    catch (const std::bad_alloc&) { return Fail(error, "Unable to allocate slice output."); }
    catch (const std::length_error&) { return Fail(error, "Slice output is too large."); }

    const double cx = (static_cast<double>(volume.sizeX)-1)*0.5;
    const double cy = (static_cast<double>(volume.sizeY)-1)*0.5;
    const double cz = (static_cast<double>(volume.sizeZ)-1)*0.5;
    const Vec3d slabNormalVolumeAxes{Dot(request.plane.normal, volume.axisX),
                                   Dot(request.plane.normal, volume.axisY),
                                   Dot(request.plane.normal, volume.axisZ)};
    const float outside = static_cast<float>(request.outsideValue);
    for (std::size_t row=0; row<request.height; ++row) {
        const double dv = (static_cast<double>(row)-(static_cast<double>(request.height)-1)*0.5)*request.spacingV;
        for (std::size_t col=0; col<request.width; ++col) {
            const double du = (static_cast<double>(col)-(static_cast<double>(request.width)-1)*0.5)*request.spacingU;
            const Vec3d p = {request.plane.center.x + du*request.plane.u.x + dv*request.plane.v.x,
                             request.plane.center.y + du*request.plane.u.y + dv*request.plane.v.y,
                             request.plane.center.z + du*request.plane.u.z + dv*request.plane.v.z};
            const Vec3d relative = {p.x-volume.center.x, p.y-volume.center.y, p.z-volume.center.z};
            const double x = Dot(relative, volume.axisX)/volume.spacingX + cx;
            const double y = Dot(relative, volume.axisY)/volume.spacingY + cy;
            const double z = Dot(relative, volume.axisZ)/volume.spacingZ + cz;
            if (!Finite(x) || !Finite(y) || !Finite(z))
                return Fail(error, "Slice sample coordinates overflow.");
            float value;
            if (request.projection == SlabProjection::Single) {
                value = Sample(volume, x, y, z, request.boundary, outside);
            } else {
                double sum = 0;
                float maximum = -std::numeric_limits<float>::infinity();
                float minimum = std::numeric_limits<float>::infinity();
                for (std::size_t i=0; i<request.slabSamples; ++i) {
                    const double t = request.slabSamples == 1 ? 0.0 :
                        static_cast<double>(i)/(request.slabSamples-1)-0.5;
                    const double d = t*request.slabThickness;
                    if (!Finite(d)) return Fail(error, "Slab sample coordinates overflow.");
                    const double sx = x+d*slabNormalVolumeAxes.x/volume.spacingX;
                    const double sy = y+d*slabNormalVolumeAxes.y/volume.spacingY;
                    const double sz = z+d*slabNormalVolumeAxes.z/volume.spacingZ;
                    if (!Finite(sx) || !Finite(sy) || !Finite(sz))
                        return Fail(error, "Slab sample coordinates overflow.");
                    const float s = Sample(volume, sx, sy, sz, request.boundary, outside);
                    if (request.projection == SlabProjection::Maximum) maximum = std::max(maximum, s);
                    else if (request.projection == SlabProjection::Minimum) minimum = std::min(minimum, s);
                    else sum += s;
                }
                value = request.projection == SlabProjection::Maximum
                    ? maximum : request.projection == SlabProjection::Minimum
                        ? minimum : static_cast<float>(sum/request.slabSamples);
            }
            result.values[row*request.width+col] = value;
        }
    }
    *output = std::move(result);
    if (error) error->clear();
    return true;
}

bool ExtractSlice(const VolumeView& volume, const SliceRequest& request,
                  ScalarType outputType, SliceBuffer* output,
                  std::string* error) {
    if (!output) return Fail(error, "Output pointer is null.");
    if (!vg::imaging::IsSliceBufferScalarType(outputType))
        return Fail(error, "Slice output type must be UInt16 or Float32.");

    SliceResult values;
    if (!ExtractSlice(volume, request, &values, error)) return false;
    SliceBuffer result;
    if (!result.Reset(values.width, values.height, outputType))
        return Fail(error, "Unable to allocate slice output buffer.");

    const std::size_t count = values.values.size();
    if (outputType == ScalarType::Float32) {
        std::memcpy(result.data(), values.values.data(), count * sizeof(float));
    } else {
        for (std::size_t i = 0; i < count; ++i) {
            const float value = values.values[i];
            std::uint16_t pixel;
            if (std::isnan(value)) {
                pixel = 0;
            } else if (value <= 0.0f) {
                pixel = 0;
            } else if (value >= 65535.0f) {
                pixel = 65535;
            } else {
                pixel = static_cast<std::uint16_t>(std::round(value));
            }
            std::memcpy(result.data() + i * sizeof(pixel), &pixel, sizeof(pixel));
        }
    }
    *output = std::move(result);
    if (error) error->clear();
    return true;
}

} // namespace mpr
} // namespace vg
