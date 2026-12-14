#include "IterativeReconApi.h"
#include "IterativeCudaABI.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr double kPi = std::numbers::pi_v<double>;

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, double value) { return {a.x * value, a.y * value, a.z * value}; }
double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double length(Vec3 value) { return std::sqrt(dot(value, value)); }

Vec3 rotate(Vec3 value, Vec3 axis, double angle) {
    const double cosine = std::cos(angle);
    const double sine = std::sin(angle);
    return value * cosine + cross(axis, value) * sine +
           axis * (dot(axis, value) * (1.0 - cosine));
}

Vec3 rotateXyz(Vec3 value, double x, double y, double z) {
    value = rotate(value, {1.0, 0.0, 0.0}, x);
    value = rotate(value, {0.0, 1.0, 0.0}, y);
    return rotate(value, {0.0, 0.0, 1.0}, z);
}

bool checkedProduct(size_t a, size_t b, size_t* result) {
    if (a && b > std::numeric_limits<size_t>::max() / a) return false;
    *result = a * b;
    return true;
}

void requireFinite(const ReconParam& param) {
    const float values[] = {
        param.StartAngle, param.AngleExtent, param.SDD, param.SOD,
        param.DetectorOffsetV, param.DetectorOffsetH, param.AxisRotateX,
        param.AxisRotateY, param.AxisOffsetH, param.PxSize, param.PySize,
        param.RxStep, param.RyStep, param.RzStep, param.VoxelxOffset,
        param.VoxelyOffset, param.VoxelzOffset, param.VoxelxRotate,
        param.VoxelyRotate, param.VoxelzRotate
    };
    for (float value : values) {
        if (!std::isfinite(value)) throw std::invalid_argument("non-finite geometry parameter");
    }
}

struct Geometry {
    const ReconParam& param;
    IterCudaGeometry device{};
    std::vector<IterCudaFrame> frames;

    explicit Geometry(const ReconParam& p) : param(p) {
        requireFinite(p);
        if (p.ImageWidth < 2 || p.ImageHeight < 2 ||
            p.ImageWidth != p.ImageFullWidth || p.ImageHeight != p.ImageFullHeight ||
            !p.ImageQuantity || !p.Rxn || !p.Ryn || !p.Rzn ||
            p.RotateDirection < 0 || p.RotateDirection > 1 ||
            (p.DataType != RECON_DATA_FLOAT32 && p.DataType != RECON_DATA_UINT16)) {
            throw std::invalid_argument("invalid dimensions, rotation direction, or output type");
        }
        if (!(p.SDD > p.SOD && p.SOD > 0.0f && p.AngleExtent > 0.0f &&
              p.PxSize > 0.0f && p.PySize > 0.0f && p.RxStep > 0.0f &&
              p.RyStep > 0.0f && p.RzStep > 0.0f &&
              std::abs(p.AxisOffsetH) < p.SOD)) {
            throw std::invalid_argument("invalid source distances, offsets, or pixel and voxel steps");
        }

        device.detectorWidth = p.ImageWidth;
        device.detectorHeight = p.ImageHeight;
        device.frameCount = p.ImageQuantity;
        device.volumeWidth = p.Rxn;
        device.volumeHeight = p.Ryn;
        device.volumeDepth = p.Rzn;
        if (!checkedProduct(p.ImageWidth, p.ImageHeight, &device.detectorPixels) ||
            !checkedProduct(device.detectorPixels, p.ImageQuantity, &device.rayCount) ||
            !checkedProduct(p.Rxn, p.Ryn, &device.planeVoxels) ||
            !checkedProduct(device.planeVoxels, p.Rzn, &device.voxelCount) ||
            device.voxelCount > std::numeric_limits<size_t>::max() / sizeof(float) ||
            device.rayCount > std::numeric_limits<size_t>::max() / sizeof(float)) {
            throw std::invalid_argument("reconstruction dimensions overflow addressable storage");
        }
        if (p.Rxn > INT_MAX || p.Ryn > INT_MAX || p.Rzn > INT_MAX)
            throw std::invalid_argument("volume dimensions exceed CUDA voxel-index limits");
        const size_t rayBlocks = (device.rayCount + 127) / 128;
        const size_t voxelBlocks = (device.voxelCount + 127) / 128;
        if (rayBlocks > 2147483647u || voxelBlocks > 2147483647u) {
            throw std::invalid_argument("reconstruction dimensions exceed CUDA launch limits");
        }

        const double voxelSpacing[] = {p.RxStep, p.RyStep, p.RzStep};
        const unsigned int voxelCount[] = {p.Rxn, p.Ryn, p.Rzn};
        for (unsigned int axis = 0; axis < 3; ++axis) {
            device.voxelSpacing[axis] = static_cast<float>(voxelSpacing[axis]);
            device.volumeExtent[axis] = static_cast<float>(voxelSpacing[axis] * voxelCount[axis]);
            if (!std::isfinite(device.voxelSpacing[axis]) || !std::isfinite(device.volumeExtent[axis]))
                throw std::invalid_argument("volume extent exceeds Float32 range");
        }

        const double beamDepth = std::sqrt(double(p.SOD) * p.SOD -
                                           double(p.AxisOffsetH) * p.AxisOffsetH);
        const Vec3 pivot{p.AxisOffsetH, 0.0, 0.0};
        const Vec3 source{0.0, -beamDepth, 0.0};
        const double radians = kPi / 180.0;
        Vec3 axis = rotateXyz({0.0, 0.0, 1.0}, p.AxisRotateX * radians,
                              p.AxisRotateY * radians, 0.0);
        axis = axis * (1.0 / length(axis));
        if (!(axis.z > 1e-4)) throw std::invalid_argument("rotation axis must point toward nominal +Z");

        const Vec3 foot = pivot + axis * dot(source - pivot, axis);
        const Vec3 centralRay = foot - source;
        if (!(centralRay.y > 1e-4)) throw std::invalid_argument("central ray cannot intersect detector");
        const Vec3 piercing = source + centralRay * (double(p.SDD) / centralRay.y);
        const Vec3 detectorCenter = piercing + Vec3{p.DetectorOffsetH, 0.0, p.DetectorOffsetV};

        const Vec3 gridCenter = pivot + Vec3{p.VoxelxOffset, p.VoxelyOffset, p.VoxelzOffset};
        const double ax = p.AxisRotateX * radians;
        const double ay = p.AxisRotateY * radians;
        const double rx = p.VoxelxRotate * radians;
        const double ry = p.VoxelyRotate * radians;
        const double rz = p.VoxelzRotate * radians;
        const std::array<Vec3, 3> gridAxes = {
            rotateXyz(rotateXyz({1.0, 0.0, 0.0}, ax, ay, 0.0), rx, ry, rz),
            rotateXyz(rotateXyz({0.0, 1.0, 0.0}, ax, ay, 0.0), rx, ry, rz),
            rotateXyz(axis, rx, ry, rz)
        };

        frames.resize(p.ImageQuantity);
        const double unsignedStep = p.AngleExtent * radians / p.ImageQuantity;
        const double angleStep = p.RotateDirection == 1 ? unsignedStep : -unsignedStep;
        for (unsigned int frameIndex = 0; frameIndex < p.ImageQuantity; ++frameIndex) {
            const double angle = p.StartAngle * radians + frameIndex * angleStep;
            const auto toGrid = [&](Vec3 world) {
                const Vec3 local = rotate(world - pivot, axis, -angle) + pivot - gridCenter;
                return Vec3{dot(local, gridAxes[0]), dot(local, gridAxes[1]), dot(local, gridAxes[2])};
            };
            auto& frame = frames[frameIndex];
            const Vec3 localSource = toGrid(source);
            const Vec3 localDetector = toGrid(detectorCenter);
            const Vec3 localColumnStep = toGrid(detectorCenter + Vec3{-p.PxSize, 0.0, 0.0}) - localDetector;
            const Vec3 localRowStep = toGrid(detectorCenter + Vec3{0.0, 0.0, -p.PySize}) - localDetector;
            const Vec3 values[] = {localSource, localDetector, localColumnStep, localRowStep};
            float* targets[] = {frame.source, frame.detectorCenter,
                                frame.detectorColumnStep, frame.detectorRowStep};
            for (unsigned int vectorIndex = 0; vectorIndex < 4; ++vectorIndex) {
                const double coordinates[] = {values[vectorIndex].x, values[vectorIndex].y,
                                               values[vectorIndex].z};
                for (unsigned int axisIndex = 0; axisIndex < 3; ++axisIndex) {
                    if (!std::isfinite(coordinates[axisIndex]) ||
                        std::abs(coordinates[axisIndex]) > std::numeric_limits<float>::max())
                        throw std::invalid_argument("iterative geometry exceeds Float32 range");
                    targets[vectorIndex][axisIndex] = static_cast<float>(coordinates[axisIndex]);
                }
            }
        }
    }
};

void copyLightImage(const ReconParam& param, std::vector<uint16_t>& copy) {
    if (!param.lightImage) return;
    size_t pixelCount = 0;
    if (!checkedProduct(param.ImageWidth, param.ImageHeight, &pixelCount))
        throw std::invalid_argument("light-image dimensions overflow");
    copy.assign(param.lightImage, param.lightImage + pixelCount);
}

} // namespace

struct IterReconContext {
    ReconParam param{};
    IterReconOptions options{};
    Geometry geometry;
    std::vector<uint16_t> lightImage;
    std::mutex runMutex;
    std::atomic<bool> cancelled{false};
    std::atomic<float> progress{0.0f};
    std::string error;
    std::vector<float> output;
    std::vector<uint16_t> uint16Output;
    std::string outputWindow;
    void* sharedOutput = nullptr;
    size_t sharedOutputBytes = 0;
    bool completed = false;

    IterReconContext(const ReconParam& input, const IterReconOptions& settings)
        : param(input), options(settings), geometry(param) {
        copyLightImage(input, lightImage);
        param.lightImage = lightImage.empty() ? nullptr : lightImage.data();
    }
};

namespace {
thread_local std::string createError;

IterReconResult fail(IterReconContext& context, IterReconResult result, const char* message) {
    context.error = message;
    return result;
}

} // namespace

extern "C" {

IterReconResult ITER_RECON_CALL IterRecon_Create(const ReconParam* param,
    const IterReconOptions* options, IterReconHandle* outHandle) {
    createError.clear();
    if (outHandle) *outHandle = nullptr;
    if (!param || !options || !outHandle) {
        createError = "param, options, and outHandle are required";
        return ITER_RECON_INVALID_ARGUMENT;
    }
    if (options->algorithm < ITER_RECON_ALGORITHM_SIRT ||
        options->algorithm > ITER_RECON_ALGORITHM_CGLS) {
        createError = "unknown iterative reconstruction algorithm";
        return ITER_RECON_UNSUPPORTED_ALGORITHM;
    }
    if (!options->iterations || !std::isfinite(options->relaxation) ||
        !(options->relaxation > 0.0f && options->relaxation <= 2.0f) ||
        (options->algorithm == ITER_RECON_ALGORITHM_OS_SART &&
         (!options->subsetCount || options->subsetCount > param->ImageQuantity)) ||
        (options->algorithm == ITER_RECON_ALGORITHM_CGLS && options->relaxation != 1.0f)) {
        createError = "invalid iteration count, relaxation factor, or ordered-subset count";
        return ITER_RECON_INVALID_ARGUMENT;
    }
#if !defined(ITERRECON_HAS_CUDA)
    createError = "this IterativeRecon build has CUDA support disabled";
    return ITER_RECON_BACKEND_UNAVAILABLE;
#endif
    try {
        auto context = std::make_unique<IterReconContext>(*param, *options);
#if defined(ITERRECON_HAS_CUDA)
        char deviceName[256]{};
        char message[512]{};
        const int probe = IterCuda_Probe(param->deviceId, deviceName, sizeof(deviceName),
                                         message, sizeof(message));
        if (probe != ITER_CUDA_SUCCESS) {
            createError = message[0] ? message : "requested CUDA device is unavailable";
            return probe == ITER_CUDA_BACKEND_UNAVAILABLE
                ? ITER_RECON_BACKEND_UNAVAILABLE : ITER_RECON_CUDA_ERROR;
        }
#endif
        *outHandle = context.release();
        return ITER_RECON_SUCCESS;
    } catch (const std::invalid_argument& error) {
        createError = error.what();
        return ITER_RECON_INVALID_ARGUMENT;
    } catch (const std::bad_alloc&) {
        createError = "allocation failed while creating iterative reconstruction context";
        return ITER_RECON_OUT_OF_MEMORY;
    } catch (const std::exception& error) {
        createError = error.what();
        return ITER_RECON_INTERNAL_ERROR;
    } catch (...) {
        createError = "unknown context creation failure";
        return ITER_RECON_INTERNAL_ERROR;
    }
}

IterReconResult ITER_RECON_CALL IterRecon_ProbeCuda(int deviceId, char* deviceName, size_t nameCapacity) {
    createError.clear();
    if ((deviceName == nullptr) != (nameCapacity == 0)) return ITER_RECON_INVALID_ARGUMENT;
    if (deviceName && nameCapacity) deviceName[0] = '\0';
#if defined(ITERRECON_HAS_CUDA)
    char message[512]{};
    const int result = IterCuda_Probe(deviceId, deviceName, nameCapacity, message, sizeof(message));
    if (result == ITER_CUDA_SUCCESS) return ITER_RECON_SUCCESS;
    createError = message[0] ? message : "CUDA backend probe failed";
    if (result == ITER_CUDA_BUFFER_TOO_SMALL) return ITER_RECON_BUFFER_TOO_SMALL;
    return result == ITER_CUDA_BACKEND_UNAVAILABLE
        ? ITER_RECON_BACKEND_UNAVAILABLE : ITER_RECON_CUDA_ERROR;
#else
    (void)deviceId;
    createError = "IterativeRecon was built without CUDA support";
    return ITER_RECON_BACKEND_UNAVAILABLE;
#endif
}

IterReconResult ITER_RECON_CALL IterRecon_RequireSharedOutput(IterReconHandle handle,
    void* devicePointer, size_t byteLength) {
    if (!handle || !devicePointer) return ITER_RECON_INVALID_ARGUMENT;
    std::unique_lock<std::mutex> lock(handle->runMutex, std::try_to_lock);
    if (!lock.owns_lock()) return ITER_RECON_BUSY;
    if (handle->completed || handle->sharedOutput)
        return fail(*handle, ITER_RECON_INVALID_ARGUMENT,
                    "shared output must be bound once before the first run");
    const size_t bytesPerVoxel = handle->param.DataType == RECON_DATA_UINT16
        ? sizeof(uint16_t) : sizeof(float);
    const size_t voxelCount = handle->geometry.device.voxelCount;
    if (byteLength != voxelCount * bytesPerVoxel ||
        reinterpret_cast<std::uintptr_t>(devicePointer) % bytesPerVoxel != 0)
        return fail(*handle, ITER_RECON_INVALID_ARGUMENT,
                    "shared output size or alignment does not match the volume");
#if defined(ITERRECON_HAS_CUDA)
    char message[512]{};
    const int validation = IterCuda_ValidateSharedOutput(handle->param.deviceId, devicePointer,
        byteLength, handle->param.DataType, message, sizeof(message));
    if (validation != ITER_CUDA_SUCCESS)
        return fail(*handle, validation == ITER_CUDA_OUT_OF_MEMORY ? ITER_RECON_OUT_OF_MEMORY :
            validation == ITER_CUDA_BACKEND_UNAVAILABLE ? ITER_RECON_BACKEND_UNAVAILABLE : ITER_RECON_CUDA_ERROR,
            message[0] ? message : "shared output is not accessible on the requested CUDA device");
#else
    return fail(*handle, ITER_RECON_BACKEND_UNAVAILABLE,
                "IterativeRecon was built without CUDA support");
#endif
    handle->sharedOutput = devicePointer;
    handle->sharedOutputBytes = byteLength;
    handle->error.clear();
    return ITER_RECON_SUCCESS;
}

IterReconResult ITER_RECON_CALL IterRecon_Run(IterReconHandle handle, const uint16_t* projections) {
    if (!handle) return ITER_RECON_INVALID_ARGUMENT;
    std::unique_lock<std::mutex> lock(handle->runMutex, std::try_to_lock);
    if (!lock.owns_lock()) return ITER_RECON_BUSY;
    handle->error.clear();
    handle->completed = false;
    std::vector<uint16_t>().swap(handle->uint16Output);
    handle->outputWindow.clear();
    handle->progress.store(0.0f, std::memory_order_relaxed);
    handle->cancelled.store(false, std::memory_order_relaxed);
    std::vector<float>().swap(handle->output);
    if (!projections) return fail(*handle, ITER_RECON_INVALID_ARGUMENT, "projections is null");

    try {
        if (!handle->sharedOutput)
            handle->output.resize(handle->geometry.device.voxelCount);
#if defined(ITERRECON_HAS_CUDA)
        char message[512]{};
        float outputWindow[2]{};
        const int result = IterCuda_Run(handle->param.deviceId, &handle->geometry.device,
            handle->geometry.frames.data(), projections, handle->param.lightImage,
            static_cast<int>(handle->options.algorithm), handle->options.iterations,
            handle->options.subsetCount, handle->options.relaxation,
            &handle->cancelled, &handle->progress,
            handle->sharedOutput ? nullptr : handle->output.data(), handle->sharedOutput,
            handle->param.DataType, outputWindow, message, sizeof(message));
        if (result == ITER_CUDA_CANCELLED) {
            std::vector<float>().swap(handle->output);
            return fail(*handle, ITER_RECON_CANCELLED, message[0] ? message : "reconstruction was cancelled");
        }
        if (result == ITER_CUDA_BACKEND_UNAVAILABLE) {
            std::vector<float>().swap(handle->output);
            return fail(*handle, ITER_RECON_BACKEND_UNAVAILABLE,
                        message[0] ? message : "requested CUDA device is unavailable");
        }
        if (result == ITER_CUDA_OUT_OF_MEMORY) {
            std::vector<float>().swap(handle->output);
            return fail(*handle, ITER_RECON_OUT_OF_MEMORY,
                        message[0] ? message : "insufficient CUDA memory for iterative reconstruction");
        }
        if (result != 0) {
            std::vector<float>().swap(handle->output);
            return fail(*handle, ITER_RECON_CUDA_ERROR,
                        message[0] ? message : "CUDA iterative reconstruction failed");
        }
        handle->completed = true;
        handle->outputWindow.clear();
        if (handle->sharedOutput && handle->param.DataType == RECON_DATA_UINT16)
            handle->outputWindow = "UInt16 automatic window [" + std::to_string(outputWindow[0]) + ", " +
                                   std::to_string(outputWindow[1]) + "]";
        handle->error = handle->outputWindow;
        return ITER_RECON_SUCCESS;
#else
        return fail(*handle, ITER_RECON_BACKEND_UNAVAILABLE,
                    "IterativeRecon was built without CUDA support");
#endif
    } catch (const std::bad_alloc&) {
        std::vector<float>().swap(handle->output);
        return fail(*handle, ITER_RECON_OUT_OF_MEMORY, "allocation failed during iterative reconstruction");
    } catch (const std::exception& error) {
        std::vector<float>().swap(handle->output);
        return fail(*handle, ITER_RECON_INTERNAL_ERROR, error.what());
    } catch (...) {
        std::vector<float>().swap(handle->output);
        return fail(*handle, ITER_RECON_INTERNAL_ERROR, "unknown iterative reconstruction failure");
    }
}

IterReconResult ITER_RECON_CALL IterRecon_CopyOutput(IterReconHandle handle, float* output,
    size_t elementCount) {
    if (!handle || !output) return ITER_RECON_INVALID_ARGUMENT;
    std::unique_lock<std::mutex> lock(handle->runMutex, std::try_to_lock);
    if (!lock.owns_lock()) return ITER_RECON_BUSY;
    if (!handle->completed) return fail(*handle, ITER_RECON_INVALID_ARGUMENT, "completed output is unavailable");
    if (handle->sharedOutput)
        return fail(*handle, ITER_RECON_INVALID_ARGUMENT, "shared output is stored in the bound external allocation");
    if (elementCount != handle->geometry.device.voxelCount)
        return fail(*handle, ITER_RECON_INVALID_ARGUMENT, "output element count does not match volume dimensions");
    std::copy(handle->output.begin(), handle->output.end(), output);
    handle->error.clear();
    return ITER_RECON_SUCCESS;
}

IterReconResult ITER_RECON_CALL IterRecon_CopyOutputUInt16(IterReconHandle handle, uint16_t* output,
    size_t elementCount) {
    if (!handle || !output) return ITER_RECON_INVALID_ARGUMENT;
    std::unique_lock<std::mutex> lock(handle->runMutex, std::try_to_lock);
    if (!lock.owns_lock()) return ITER_RECON_BUSY;
    if (!handle->completed) return fail(*handle, ITER_RECON_INVALID_ARGUMENT, "completed output is unavailable");
    if (handle->sharedOutput)
        return fail(*handle, ITER_RECON_INVALID_ARGUMENT, "shared output is stored in the bound external allocation");
    const size_t voxelCount = handle->geometry.device.voxelCount;
    if (elementCount != voxelCount)
        return fail(*handle, ITER_RECON_INVALID_ARGUMENT, "output element count does not match volume dimensions");

    try {
        if (handle->uint16Output.empty()) {
            constexpr size_t sampleLimit = size_t{1} << 20;
            const size_t stride = 1 + (voxelCount - 1) / sampleLimit;
            std::vector<float> samples;
            samples.reserve(std::min(voxelCount, sampleLimit));
            for (size_t index = 0; index < voxelCount; index += stride) {
                const float value = handle->output[index];
                if (std::isfinite(value)) samples.push_back(value);
            }

            float low = 0.0f;
            float high = 1.0f;
            if (!samples.empty()) {
                const auto [minimum, maximum] = std::minmax_element(samples.begin(), samples.end());
                const float sampleMinimum = *minimum;
                const float sampleMaximum = *maximum;
                const size_t percentileIndex = size_t(0.999 * double(samples.size() - 1) + 0.5);
                std::nth_element(samples.begin(), samples.begin() + percentileIndex, samples.end());
                const float upper = std::min(samples[percentileIndex], sampleMaximum);
                if (!(upper > 0.0f)) low = sampleMinimum;
                high = upper;
                if (!(high > low)) high = low + 1.0f;
            }

            handle->uint16Output.resize(voxelCount);
            const double span = double(high) - low;
            for (size_t index = 0; index < voxelCount; ++index) {
                const float value = handle->output[index];
                if (!std::isfinite(value)) {
                    handle->uint16Output[index] = 0;
                    continue;
                }
                double normalized = span > 0.0 ? (double(value) - low) / span : 0.0;
                if (!(normalized > 0.0)) normalized = 0.0;
                if (normalized > 1.0) normalized = 1.0;
                handle->uint16Output[index] = static_cast<uint16_t>(normalized * 65535.0 + 0.5);
            }
            handle->outputWindow = "UInt16 automatic window [" + std::to_string(low) + ", " +
                                   std::to_string(high) + "]";
        }

        std::copy(handle->uint16Output.begin(), handle->uint16Output.end(), output);
        handle->error = handle->outputWindow;
        return ITER_RECON_SUCCESS;
    } catch (const std::bad_alloc&) {
        std::vector<uint16_t>().swap(handle->uint16Output);
        handle->outputWindow.clear();
        return fail(*handle, ITER_RECON_OUT_OF_MEMORY, "allocation failed while converting output to UInt16");
    } catch (const std::exception& error) {
        std::vector<uint16_t>().swap(handle->uint16Output);
        handle->outputWindow.clear();
        return fail(*handle, ITER_RECON_INTERNAL_ERROR, error.what());
    } catch (...) {
        std::vector<uint16_t>().swap(handle->uint16Output);
        handle->outputWindow.clear();
        return fail(*handle, ITER_RECON_INTERNAL_ERROR, "unknown UInt16 output conversion failure");
    }
}

IterReconResult ITER_RECON_CALL IterRecon_GetOutput(IterReconHandle handle, const float** output) {
    if (!output) return ITER_RECON_INVALID_ARGUMENT;
    *output = nullptr;
    if (!handle) return ITER_RECON_INVALID_ARGUMENT;
    std::unique_lock<std::mutex> lock(handle->runMutex, std::try_to_lock);
    if (!lock.owns_lock()) return ITER_RECON_BUSY;
    if (!handle->completed) return fail(*handle, ITER_RECON_INVALID_ARGUMENT, "completed output is unavailable");
    if (handle->sharedOutput)
        return fail(*handle, ITER_RECON_INVALID_ARGUMENT, "shared output is stored in the bound external allocation");
    *output = handle->output.data();
    handle->error.clear();
    return ITER_RECON_SUCCESS;
}

float ITER_RECON_CALL IterRecon_GetProgress(IterReconHandle handle) {
    return handle ? handle->progress.load(std::memory_order_relaxed) : 0.0f;
}

void ITER_RECON_CALL IterRecon_Cancel(IterReconHandle handle) {
    if (handle) handle->cancelled.store(true, std::memory_order_relaxed);
}

const char* ITER_RECON_CALL IterRecon_GetLastError(IterReconHandle handle) {
    return handle ? handle->error.c_str() : createError.c_str();
}

void ITER_RECON_CALL IterRecon_Destroy(IterReconHandle handle) {
    delete handle;
}

} // extern "C"
