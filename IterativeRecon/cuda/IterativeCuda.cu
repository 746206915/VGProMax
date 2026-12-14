#include "../core/IterativeCudaABI.h"

#include <cuda_runtime.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {
constexpr unsigned int kBlockSize = 128;
constexpr float kDirectionEpsilon = 1e-8f;
constexpr int kMinimumComputeCapability = 750;

struct DeviceFrame {
    float source[3];
    float detectorCenter[3];
    float detectorColumnStep[3];
    float detectorRowStep[3];
};

struct DeviceGeometry {
    unsigned int detectorWidth;
    unsigned int detectorHeight;
    unsigned int frameCount;
    unsigned int volumeWidth;
    unsigned int volumeHeight;
    unsigned int volumeDepth;
    size_t detectorPixels;
    size_t rayCount;
    size_t planeVoxels;
    size_t voxelCount;
    float voxelSpacing[3];
    float volumeExtent[3];
};

struct DeviceRay {
    float origin[3];
    float direction[3];
    float length;
};

__device__ DeviceRay makeRay(size_t localRayIndex, unsigned int firstFrame,
                             const DeviceGeometry& geometry, const DeviceFrame* frames,
                             const unsigned int* batchFrameIndices) {
    const size_t localFrameIndex = localRayIndex / geometry.detectorPixels;
    const size_t frameIndex = batchFrameIndices
        ? batchFrameIndices[localFrameIndex] : firstFrame + localFrameIndex;
    const size_t pixelIndex = localRayIndex % geometry.detectorPixels;
    const unsigned int column = static_cast<unsigned int>(pixelIndex % geometry.detectorWidth);
    const unsigned int row = static_cast<unsigned int>(pixelIndex / geometry.detectorWidth);
    const float columnOffset = static_cast<float>(column) - (geometry.detectorWidth - 1) * 0.5f;
    const float rowOffset = static_cast<float>(row) - (geometry.detectorHeight - 1) * 0.5f;
    const DeviceFrame frame = frames[frameIndex];

    float direction[3];
    float squaredLength = 0.0f;
    for (unsigned int axis = 0; axis < 3; ++axis) {
        direction[axis] = frame.detectorCenter[axis] - frame.source[axis] +
                          columnOffset * frame.detectorColumnStep[axis] +
                          rowOffset * frame.detectorRowStep[axis];
        squaredLength += direction[axis] * direction[axis];
    }
    const float rayLength = sqrtf(squaredLength);
    const float inverseLength = 1.0f / rayLength;
    DeviceRay result{};
    for (unsigned int axis = 0; axis < 3; ++axis) {
        result.origin[axis] = frame.source[axis];
        result.direction[axis] = direction[axis] * inverseLength;
    }
    result.length = rayLength;
    return result;
}

template<class Visitor>
__device__ void visitVoxels(const DeviceRay& ray, const DeviceGeometry& geometry,
                            Visitor visitor) {
    float enter = 0.0f;
    float leave = ray.length;
    float tMaximum[3];
    float tDelta[3];
    int index[3];
    int step[3];
    const unsigned int counts[3] = {
        geometry.volumeWidth, geometry.volumeHeight, geometry.volumeDepth
    };

    for (unsigned int axis = 0; axis < 3; ++axis) {
        const float low = -geometry.volumeExtent[axis] * 0.5f;
        const float high = -low;
        const float origin = ray.origin[axis];
        const float direction = ray.direction[axis];
        if (fabsf(direction) <= kDirectionEpsilon) {
            if (origin < low || origin > high) return;
            index[axis] = min(max(static_cast<int>(floorf((origin - low) / geometry.voxelSpacing[axis])),
                                  0), static_cast<int>(counts[axis]) - 1);
            tMaximum[axis] = __int_as_float(0x7f800000);
            tDelta[axis] = __int_as_float(0x7f800000);
            step[axis] = 0;
        } else {
            const float first = (low - origin) / direction;
            const float second = (high - origin) / direction;
            enter = fmaxf(enter, fminf(first, second));
            leave = fminf(leave, fmaxf(first, second));
        }
    }
    if (!(leave > enter)) return;

    const float initialT = nextafterf(enter, leave);
    for (unsigned int axis = 0; axis < 3; ++axis) {
        const float direction = ray.direction[axis];
        if (fabsf(direction) <= kDirectionEpsilon) continue;
        const float low = -geometry.volumeExtent[axis] * 0.5f;
        const float position = ray.origin[axis] + direction * initialT;
        index[axis] = min(max(static_cast<int>(floorf((position - low) / geometry.voxelSpacing[axis])),
                              0), static_cast<int>(counts[axis]) - 1);
        step[axis] = direction > 0.0f ? 1 : -1;
        const int boundaryIndex = index[axis] + (direction > 0.0f ? 1 : 0);
        const float boundary = low + boundaryIndex * geometry.voxelSpacing[axis];
        tMaximum[axis] = (boundary - ray.origin[axis]) / direction;
        tDelta[axis] = geometry.voxelSpacing[axis] / fabsf(direction);
        while (tMaximum[axis] <= enter) tMaximum[axis] += tDelta[axis];
    }

    float current = enter;
    while (current < leave && index[0] >= 0 && index[1] >= 0 && index[2] >= 0 &&
           index[0] < static_cast<int>(geometry.volumeWidth) &&
           index[1] < static_cast<int>(geometry.volumeHeight) &&
           index[2] < static_cast<int>(geometry.volumeDepth)) {
        const float next = fminf(leave, fminf(tMaximum[0], fminf(tMaximum[1], tMaximum[2])));
        if (next > current) {
            const size_t voxel = static_cast<size_t>(index[2]) * geometry.planeVoxels +
                                 static_cast<size_t>(index[1]) * geometry.volumeWidth +
                                 static_cast<size_t>(index[0]);
            visitor(voxel, next - current);
        }
        if (next >= leave) break;

        const float tolerance = fmaxf(1.0f, fabsf(next)) * 1e-6f;
        for (unsigned int axis = 0; axis < 3; ++axis) {
            if (tMaximum[axis] <= next + tolerance) {
                index[axis] += step[axis];
                tMaximum[axis] += tDelta[axis];
            }
        }
        current = next;
    }
}

__global__ void preprocess(const uint16_t* raw, const uint16_t* light,
                           float* measured, size_t count, size_t detectorPixels) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index >= count) return;
    const size_t lightIndex = index % detectorPixels;
    const unsigned int incident = light ? max(1u, static_cast<unsigned int>(light[lightIndex])) : 65535u;
    const unsigned int transmitted = min(incident, max(1u, static_cast<unsigned int>(raw[index])));
    measured[index] = -logf(static_cast<float>(transmitted) / static_cast<float>(incident));
}

__global__ void initializeLight(uint16_t* light, size_t count) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index < count) light[index] = 65535;
}

__global__ void zeroValues(float* values, size_t count) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index < count) values[index] = 0.0f;
}

__global__ void copyValues(const float* source, float* destination, size_t count) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index < count) destination[index] = source[index];
}

__global__ void copyOutput(const float* source, float* destination, size_t count) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index < count) destination[index] = source[index];
}

__global__ void sampleOutput(const float* source, float* samples, size_t count,
                             size_t stride, size_t sampleCount) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index < sampleCount) samples[index] = source[index * stride];
}

__global__ void convertOutputUInt16(const float* source, uint16_t* destination,
                                    size_t count, float low, float high) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index >= count) return;
    const float value = source[index];
    if (!isfinite(value)) {
        destination[index] = 0;
        return;
    }
    double normalized = high > low ? (double(value) - low) / (double(high) - low) : 0.0;
    if (!(normalized > 0.0)) normalized = 0.0;
    if (normalized > 1.0) normalized = 1.0;
    destination[index] = static_cast<uint16_t>(normalized * 65535.0 + 0.5);
}

__global__ void accumulateColumnSums(const DeviceGeometry geometry, const DeviceFrame* frames,
                                     unsigned int firstFrame, const unsigned int* batchFrameIndices,
                                     size_t batchRayCount, float* columnSums) {
    const size_t rayIndex = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (rayIndex >= batchRayCount) return;
    const DeviceRay ray = makeRay(rayIndex, firstFrame, geometry, frames, batchFrameIndices);
    visitVoxels(ray, geometry, [&](size_t voxel, float distance) {
        atomicAdd(columnSums + voxel, distance);
    });
}

__global__ void accumulateColumnSumsOnly(const DeviceGeometry geometry, const DeviceFrame* frames,
                                         unsigned int firstFrame, const unsigned int* batchFrameIndices,
                                         size_t batchRayCount, float* columnSums) {
    const size_t rayIndex = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (rayIndex >= batchRayCount) return;
    const DeviceRay ray = makeRay(rayIndex, firstFrame, geometry, frames, batchFrameIndices);
    visitVoxels(ray, geometry, [&](size_t voxel, float distance) {
        atomicAdd(columnSums + voxel, distance);
    });
}

__global__ void forwardProject(const DeviceGeometry geometry, const DeviceFrame* frames,
                               unsigned int firstFrame, const unsigned int* batchFrameIndices,
                               size_t batchRayCount, const float* volume, float* projected) {
    const size_t rayIndex = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (rayIndex >= batchRayCount) return;
    const DeviceRay ray = makeRay(rayIndex, firstFrame, geometry, frames, batchFrameIndices);
    float estimate = 0.0f;
    visitVoxels(ray, geometry, [&](size_t voxel, float distance) {
        estimate += volume[voxel] * distance;
    });
    projected[rayIndex] = estimate;
}

__global__ void formNormalizedResidual(const DeviceGeometry geometry, const DeviceFrame* frames,
                                       unsigned int firstFrame, const unsigned int* batchFrameIndices,
                                       size_t batchRayCount,
                                       const float* volume, const float* measured, float* residual) {
    const size_t rayIndex = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (rayIndex >= batchRayCount) return;
    const DeviceRay ray = makeRay(rayIndex, firstFrame, geometry, frames, batchFrameIndices);
    float estimate = 0.0f;
    float rowSum = 0.0f;
    visitVoxels(ray, geometry, [&](size_t voxel, float distance) {
        estimate += volume[voxel] * distance;
        rowSum += distance;
    });
    residual[rayIndex] = rowSum > 0.0f
        ? (measured[rayIndex] - estimate) / rowSum : 0.0f;
}

__global__ void formResidual(const float* measured, const float* projected,
                             float* residual, size_t count) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index < count) residual[index] = measured[index] - projected[index];
}

__global__ void backProject(const DeviceGeometry geometry, const DeviceFrame* frames,
                            unsigned int firstFrame, const unsigned int* batchFrameIndices,
                            size_t batchRayCount,
                            const float* residual, float* correction) {
    const size_t rayIndex = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (rayIndex >= batchRayCount) return;
    const float value = residual[rayIndex];
    if (value == 0.0f) return;
    const DeviceRay ray = makeRay(rayIndex, firstFrame, geometry, frames, batchFrameIndices);
    visitVoxels(ray, geometry, [&](size_t voxel, float distance) {
        atomicAdd(correction + voxel, distance * value);
    });
}

__global__ void reduceDotProduct(const float* first, const float* second,
                                size_t count, float* partialSums) {
    __shared__ float partial[kBlockSize];
    const unsigned int localIndex = threadIdx.x;
    const size_t index = size_t(blockIdx.x) * blockDim.x + localIndex;
    partial[localIndex] = index < count ? first[index] * second[index] : 0.0f;
    __syncthreads();
    for (unsigned int stride = blockDim.x / 2; stride; stride >>= 1) {
        if (localIndex < stride) partial[localIndex] += partial[localIndex + stride];
        __syncthreads();
    }
    if (localIndex == 0) partialSums[blockIdx.x] = partial[0];
}

__global__ void addValues(float* destination, const float* source, size_t count) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index < count) destination[index] += source[index];
}

__global__ void initializeCglsDirection(float* direction, const float* gradient, size_t count) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index < count) direction[index] = gradient[index];
}

__global__ void updateCglsEstimate(float* estimate, const float* direction,
                                   size_t count, float alpha) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index < count) estimate[index] += alpha * direction[index];
}

__global__ void updateCglsDirection(float* direction, const float* gradient,
                                    size_t count, float beta) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index < count) direction[index] = gradient[index] + beta * direction[index];
}

__global__ void updateVolume(float* volume, const float* correction,
                             const float* columnSums, size_t voxelCount, float relaxation) {
    const size_t index = size_t(blockIdx.x) * blockDim.x + threadIdx.x;
    if (index >= voxelCount) return;
    if (columnSums[index] > 0.0f)
        volume[index] += relaxation * correction[index] / columnSums[index];
}

struct DeviceMemory {
    void* pointer = nullptr;
    bool owns = true;
    DeviceMemory() = default;
    DeviceMemory(const DeviceMemory&) = delete;
    DeviceMemory& operator=(const DeviceMemory&) = delete;
    ~DeviceMemory() { if (pointer && owns) cudaFree(pointer); }

    template<class T>
    T* as() const { return static_cast<T*>(pointer); }
};

void writeMessage(char* message, size_t capacity, const std::string& text) {
    if (!message || !capacity) return;
    const size_t count = std::min(capacity - 1, text.size());
    std::memcpy(message, text.data(), count);
    message[count] = '\0';
}

int reportCuda(char* message, size_t capacity, cudaError_t error, const char* operation) {
    if (error == cudaSuccess) return 0;
    writeMessage(message, capacity, std::string(operation) + ": " + cudaGetErrorString(error));
    return 1;
}

DeviceGeometry toDeviceGeometry(const IterCudaGeometry& geometry) {
    DeviceGeometry result{};
    result.detectorWidth = geometry.detectorWidth;
    result.detectorHeight = geometry.detectorHeight;
    result.frameCount = geometry.frameCount;
    result.volumeWidth = geometry.volumeWidth;
    result.volumeHeight = geometry.volumeHeight;
    result.volumeDepth = geometry.volumeDepth;
    result.detectorPixels = geometry.detectorPixels;
    result.rayCount = geometry.rayCount;
    result.planeVoxels = geometry.planeVoxels;
    result.voxelCount = geometry.voxelCount;
    for (unsigned int axis = 0; axis < 3; ++axis) {
        result.voxelSpacing[axis] = geometry.voxelSpacing[axis];
        result.volumeExtent[axis] = geometry.volumeExtent[axis];
    }
    return result;
}

} // namespace

int IterCuda_ValidateSharedOutput(int deviceId, void* sharedOutput, size_t byteLength,
                                 int outputType, char* message, size_t messageCapacity) {
    if (message && messageCapacity) message[0] = '\0';
    if (!sharedOutput || !byteLength ||
        (outputType != ITER_CUDA_OUTPUT_FLOAT32 && outputType != ITER_CUDA_OUTPUT_UINT16)) {
        writeMessage(message, messageCapacity, "invalid shared iterative output arguments");
        return ITER_CUDA_FAILURE;
    }
    const cudaError_t selected = cudaSetDevice(deviceId);
    if (selected != cudaSuccess) {
        reportCuda(message, messageCapacity, selected, "select CUDA device for shared output");
        return selected == cudaErrorNoDevice || selected == cudaErrorInvalidDevice
            ? ITER_CUDA_BACKEND_UNAVAILABLE : ITER_CUDA_FAILURE;
    }
    const auto firstAddress = reinterpret_cast<uintptr_t>(sharedOutput);
    if (firstAddress > UINTPTR_MAX - (byteLength - 1)) {
        writeMessage(message, messageCapacity, "shared output range overflows addressable memory");
        return ITER_CUDA_FAILURE;
    }
    const auto lastAddress = firstAddress + byteLength - 1;
    cudaPointerAttributes firstAttributes{};
    cudaPointerAttributes lastAttributes{};
    cudaError_t firstQuery = cudaPointerGetAttributes(&firstAttributes, sharedOutput);
    cudaError_t lastQuery = cudaPointerGetAttributes(&lastAttributes, reinterpret_cast<void*>(lastAddress));
    const bool isDeviceRange = firstQuery == cudaSuccess && lastQuery == cudaSuccess &&
        firstAttributes.type == cudaMemoryTypeDevice && lastAttributes.type == cudaMemoryTypeDevice &&
        firstAttributes.device == deviceId && lastAttributes.device == deviceId;
    const bool isHostRange = firstQuery == cudaSuccess && lastQuery == cudaSuccess &&
        firstAttributes.type == cudaMemoryTypeHost && lastAttributes.type == cudaMemoryTypeHost;
    if (isDeviceRange || isHostRange) return ITER_CUDA_SUCCESS;
    if (firstQuery != cudaSuccess || lastQuery != cudaSuccess) cudaGetLastError();
    writeMessage(message, messageCapacity,
        "shared output must be CUDA device memory on the requested device or an identity-mapped host allocation");
    return ITER_CUDA_FAILURE;
}

int IterCuda_Run(int deviceId, const IterCudaGeometry* geometry, const IterCudaFrame* frames,
                 const uint16_t* projections, const uint16_t* lightImage,
                 int algorithm, unsigned int iterations, unsigned int subsetCount,
                 float relaxation,
                 const std::atomic<bool>* cancelled, std::atomic<float>* progress,
                 float* output, void* sharedOutput, int outputType,
                 float* outputWindow, char* message, size_t messageCapacity) {
    if (message && messageCapacity) message[0] = '\0';
    if (!geometry || !frames || !projections || !iterations ||
        (algorithm == ITER_CUDA_ALGORITHM_OS_SART && !subsetCount) ||
        !cancelled || !progress || (!output && !sharedOutput) ||
        (sharedOutput && outputType != ITER_CUDA_OUTPUT_FLOAT32 &&
         outputType != ITER_CUDA_OUTPUT_UINT16) ||
        (sharedOutput && outputType == ITER_CUDA_OUTPUT_UINT16 && !outputWindow)) {
        writeMessage(message, messageCapacity, "invalid CUDA reconstruction arguments");
        return 1;
    }
    const cudaError_t selected = cudaSetDevice(deviceId);
    if (selected != cudaSuccess) {
        reportCuda(message, messageCapacity, selected, "select CUDA device");
        return selected == cudaErrorNoDevice || selected == cudaErrorInvalidDevice
            ? 3 : 1;
    }

    DeviceMemory raw, light, measured, columnSums, residual, correction, volume, deviceFrames;
    DeviceMemory direction, gradient, projected, dotPartials, projectionDotPartials;
    const auto failCuda = [&](cudaError_t error, const char* operation) {
        return reportCuda(message, messageCapacity, error, operation);
    };
    const DeviceGeometry deviceGeometry = toDeviceGeometry(*geometry);
    const size_t volumeBytes = geometry->voxelCount * sizeof(float);
    const size_t frameBytes = geometry->frameCount * sizeof(DeviceFrame);
    const bool usesCgls = algorithm == ITER_CUDA_ALGORITHM_CGLS;
    if (algorithm < ITER_CUDA_ALGORITHM_SIRT || algorithm > ITER_CUDA_ALGORITHM_CGLS ||
        (algorithm == ITER_CUDA_ALGORITHM_OS_SART && subsetCount > geometry->frameCount)) {
        writeMessage(message, messageCapacity, "invalid iterative algorithm or subset count");
        return ITER_CUDA_FAILURE;
    }
    constexpr unsigned int maximumBatchFrames = 8;
    const unsigned int batchFrames = std::min(geometry->frameCount, maximumBatchFrames);
    if (geometry->detectorPixels > std::numeric_limits<size_t>::max() / geometry->frameCount ||
        geometry->detectorPixels > std::numeric_limits<size_t>::max() / batchFrames) {
        writeMessage(message, messageCapacity, "CUDA projection-batch size overflows addressable storage");
        return ITER_CUDA_OUT_OF_MEMORY;
    }
    const size_t batchPixels = geometry->detectorPixels * batchFrames;
    const bool sharedFloat32Output = sharedOutput && outputType == ITER_CUDA_OUTPUT_FLOAT32;
    const size_t volumeArrayCount = usesCgls ? (sharedFloat32Output ? 4 : 5)
        : (sharedFloat32Output ? 2 : 3);
    if (geometry->voxelCount > std::numeric_limits<size_t>::max() / (sizeof(float) * volumeArrayCount) ||
        geometry->detectorPixels > std::numeric_limits<size_t>::max() / sizeof(uint16_t) ||
        batchPixels > std::numeric_limits<size_t>::max() /
            (sizeof(uint16_t) + sizeof(float) * 3)) {
        writeMessage(message, messageCapacity, "CUDA working-buffer size overflows addressable storage");
        return ITER_CUDA_OUT_OF_MEMORY;
    }
    const size_t voxelWorkingBytes = geometry->voxelCount * sizeof(float) * volumeArrayCount;
    const size_t detectorWorkingBytes = geometry->detectorPixels * sizeof(uint16_t) +
        batchPixels * (sizeof(uint16_t) + sizeof(float) * (usesCgls ? 3 : 2));
    if (frameBytes > std::numeric_limits<size_t>::max() - voxelWorkingBytes ||
        detectorWorkingBytes > std::numeric_limits<size_t>::max() - voxelWorkingBytes - frameBytes) {
        writeMessage(message, messageCapacity, "CUDA working-buffer size overflows addressable storage");
        return ITER_CUDA_OUT_OF_MEMORY;
    }
    const size_t voxelReductionBlocks = (geometry->voxelCount + kBlockSize - 1) / kBlockSize;
    const size_t batchReductionBlocks = (batchPixels + kBlockSize - 1) / kBlockSize;
    const size_t reductionBlocks = std::max(voxelReductionBlocks, batchReductionBlocks);
    const size_t subsetIndexBytes = algorithm == ITER_CUDA_ALGORITHM_OS_SART
        ? batchFrames * sizeof(unsigned int) : 0;
    if (usesCgls && reductionBlocks > std::numeric_limits<size_t>::max() / (sizeof(float) * 2)) {
        writeMessage(message, messageCapacity, "CGLS reduction workspace size overflows addressable storage");
        return ITER_CUDA_OUT_OF_MEMORY;
    }
    const size_t reductionBytes = usesCgls ? reductionBlocks * sizeof(float) * 2 : 0;
    if (subsetIndexBytes > std::numeric_limits<size_t>::max() - reductionBytes ||
        reductionBytes + subsetIndexBytes >
            std::numeric_limits<size_t>::max() - voxelWorkingBytes - frameBytes - detectorWorkingBytes) {
        writeMessage(message, messageCapacity, "CUDA working-buffer size overflows addressable storage");
        return ITER_CUDA_OUT_OF_MEMORY;
    }
    const size_t requiredBytes = voxelWorkingBytes + frameBytes + detectorWorkingBytes +
                                 reductionBytes + subsetIndexBytes;
    size_t availableBytes = 0;
    size_t totalBytes = 0;
    if (cudaMemGetInfo(&availableBytes, &totalBytes) != cudaSuccess) {
        const cudaError_t error = cudaGetLastError();
        reportCuda(message, messageCapacity, error, "query CUDA memory availability");
        return ITER_CUDA_FAILURE;
    }
    if (requiredBytes > availableBytes) {
        writeMessage(message, messageCapacity, "insufficient CUDA memory for the SIRT volume and working buffers");
        return ITER_CUDA_OUT_OF_MEMORY;
    }
    const size_t batchRayCount = batchPixels;
    const size_t rawBytes = batchPixels * sizeof(uint16_t);
    const size_t measuredBytes = batchPixels * sizeof(float);
    const size_t lightBytes = geometry->detectorPixels * sizeof(uint16_t);

    const auto allocateCuda = [&](auto& allocation, size_t bytes, const char* name) {
        const cudaError_t error = cudaMalloc(&allocation.pointer, bytes);
        if (error == cudaErrorMemoryAllocation) {
            writeMessage(message, messageCapacity, std::string("CUDA memory allocation failed for ") + name);
            return ITER_CUDA_OUT_OF_MEMORY;
        }
        return failCuda(error, name) ? ITER_CUDA_FAILURE : ITER_CUDA_SUCCESS;
    };
    int allocationResult = allocateCuda(raw, rawBytes, "projection batch");
    if (allocationResult == ITER_CUDA_SUCCESS)
        allocationResult = allocateCuda(light, lightBytes, "light image");
    if (allocationResult == ITER_CUDA_SUCCESS)
        allocationResult = allocateCuda(measured, measuredBytes, "line integrals");
    if (allocationResult == ITER_CUDA_SUCCESS)
        allocationResult = allocateCuda(columnSums, geometry->voxelCount * sizeof(float), "voxel normalization");
    if (allocationResult == ITER_CUDA_SUCCESS)
        allocationResult = allocateCuda(residual, measuredBytes, "residuals");
    if (allocationResult == ITER_CUDA_SUCCESS)
        allocationResult = allocateCuda(correction, geometry->voxelCount * sizeof(float), "corrections");
    if (allocationResult == ITER_CUDA_SUCCESS) {
        if (sharedFloat32Output) {
            volume.pointer = sharedOutput;
            volume.owns = false;
        } else {
            allocationResult = allocateCuda(volume, geometry->voxelCount * sizeof(float), "volume");
        }
    }
    if (allocationResult == ITER_CUDA_SUCCESS && usesCgls)
        allocationResult = allocateCuda(direction, volumeBytes, "CGLS search direction");
    if (allocationResult == ITER_CUDA_SUCCESS && usesCgls)
        allocationResult = allocateCuda(gradient, volumeBytes, "CGLS gradient");
    if (allocationResult == ITER_CUDA_SUCCESS && usesCgls)
        allocationResult = allocateCuda(projected, measuredBytes, "CGLS forward projection");
    const size_t maximumReductionBlocks = reductionBlocks;
    if (allocationResult == ITER_CUDA_SUCCESS && usesCgls)
        allocationResult = allocateCuda(dotPartials, maximumReductionBlocks * sizeof(float), "CGLS reduction workspace");
    if (allocationResult == ITER_CUDA_SUCCESS && usesCgls)
        allocationResult = allocateCuda(projectionDotPartials, maximumReductionBlocks * sizeof(float),
                                        "CGLS projection reduction workspace");
    if (allocationResult == ITER_CUDA_SUCCESS)
        allocationResult = allocateCuda(deviceFrames, geometry->frameCount * sizeof(DeviceFrame), "frame geometry");
    if (allocationResult != ITER_CUDA_SUCCESS) return allocationResult;

    if (failCuda(cudaMemcpy(deviceFrames.as<DeviceFrame>(), frames, frameBytes, cudaMemcpyHostToDevice),
                 "copy frame geometry to CUDA")) return 1;

    const unsigned int rayGrid = static_cast<unsigned int>((batchRayCount + kBlockSize - 1) / kBlockSize);
    const unsigned int detectorGrid = static_cast<unsigned int>((geometry->detectorPixels + kBlockSize - 1) / kBlockSize);
    const unsigned int volumeGrid = static_cast<unsigned int>((geometry->voxelCount + kBlockSize - 1) / kBlockSize);
    if (lightImage) {
        if (failCuda(cudaMemcpy(light.as<uint16_t>(), lightImage, lightBytes, cudaMemcpyHostToDevice),
                     "copy light image to CUDA")) return 1;
    } else {
        initializeLight<<<detectorGrid, kBlockSize>>>(light.as<uint16_t>(), geometry->detectorPixels);
        if (failCuda(cudaGetLastError(), "initialize CUDA light image")) return 1;
    }
    const size_t pixelsPerFrame = geometry->detectorPixels;
    const size_t bytesPerFrame = pixelsPerFrame * sizeof(uint16_t);
    std::vector<uint16_t> orderedProjectionBatch(batchPixels);
    const auto preprocessBatch = [&](unsigned int firstFrame, unsigned int frameCount,
                                     const std::vector<unsigned int>* frameOrder = nullptr) {
        const size_t count = pixelsPerFrame * frameCount;
        const uint16_t* hostFrame = nullptr;
        if (frameOrder) {
            for (unsigned int localFrame = 0; localFrame < frameCount; ++localFrame) {
                const auto* source = projections + size_t((*frameOrder)[firstFrame + localFrame]) * pixelsPerFrame;
                std::copy_n(source, pixelsPerFrame,
                            orderedProjectionBatch.data() + size_t(localFrame) * pixelsPerFrame);
            }
            hostFrame = orderedProjectionBatch.data();
        } else {
            hostFrame = projections + size_t(firstFrame) * pixelsPerFrame;
        }
        if (failCuda(cudaMemcpy(raw.as<uint16_t>(), hostFrame, bytesPerFrame * frameCount,
                                cudaMemcpyHostToDevice), "copy projection batch to CUDA")) return 1;
        preprocess<<<rayGrid, kBlockSize>>>(raw.as<uint16_t>(), light.as<uint16_t>(),
            measured.as<float>(), count, geometry->detectorPixels);
        return failCuda(cudaGetLastError(), "launch projection preprocessing");
    };
    DeviceMemory deviceBatchFrameIndices;
    if (algorithm == ITER_CUDA_ALGORITHM_OS_SART) {
        allocationResult = allocateCuda(deviceBatchFrameIndices, batchFrames * sizeof(unsigned int),
                                        "ordered-subset frame indices");
        if (allocationResult != ITER_CUDA_SUCCESS) return allocationResult;
    }
    const auto uploadBatchFrameOrder = [&](const std::vector<unsigned int>& order,
                                           unsigned int firstFrame, unsigned int frameCount) {
        if (algorithm != ITER_CUDA_ALGORITHM_OS_SART) return true;
        const cudaError_t copied = cudaMemcpy(deviceBatchFrameIndices.as<unsigned int>(),
            order.data() + firstFrame, frameCount * sizeof(unsigned int), cudaMemcpyHostToDevice);
        return !failCuda(copied, "copy ordered-subset frame indices");
    };
    if (cancelled->load(std::memory_order_relaxed)) {
        writeMessage(message, messageCapacity, "reconstruction was cancelled");
        return ITER_CUDA_CANCELLED;
    }

    zeroValues<<<volumeGrid, kBlockSize>>>(volume.as<float>(), geometry->voxelCount);
    if (failCuda(cudaGetLastError(), "initialize CUDA volume")) return 1;

    std::vector<float> reductionPartials(usesCgls ? maximumReductionBlocks : 0);
    std::vector<float> projectionReductionPartials(usesCgls ? maximumReductionBlocks : 0);

    const auto checkCuda = [&](const char* operation) {
        return failCuda(cudaGetLastError(), operation);
    };
    const auto synchronize = [&](const char* operation) {
        return failCuda(cudaDeviceSynchronize(), operation);
    };
    const auto reduceVectors = [&](const float* first, const float* second, size_t count,
                                   DeviceMemory& partialBuffer, std::vector<float>& hostPartials,
                                   double& result) {
        const size_t blockCount = (count + kBlockSize - 1) / kBlockSize;
        const unsigned int reductionGrid = static_cast<unsigned int>(blockCount);
        reduceDotProduct<<<reductionGrid, kBlockSize>>>(first, second, count,
                                                       partialBuffer.as<float>());
        if (checkCuda("launch CGLS vector reduction") ||
            failCuda(cudaMemcpy(hostPartials.data(), partialBuffer.as<float>(),
                blockCount * sizeof(float), cudaMemcpyDeviceToHost), "read CGLS vector reduction")) return false;
        result = 0.0;
        for (size_t index = 0; index < blockCount; ++index) result += hostPartials[index];
        return true;
    };

    if (usesCgls) {
        zeroValues<<<volumeGrid, kBlockSize>>>(direction.as<float>(), geometry->voxelCount);
        zeroValues<<<volumeGrid, kBlockSize>>>(gradient.as<float>(), geometry->voxelCount);
        if (checkCuda("initialize CGLS workspace") || synchronize("initialize CGLS workspace"))
            return ITER_CUDA_FAILURE;
    }

    for (unsigned int iteration = 0; iteration < iterations; ++iteration) {
        if (cancelled->load(std::memory_order_relaxed)) {
            cudaDeviceSynchronize();
            writeMessage(message, messageCapacity, "reconstruction was cancelled");
            return ITER_CUDA_CANCELLED;
        }
        if (algorithm == ITER_CUDA_ALGORITHM_SIRT) {
            zeroValues<<<volumeGrid, kBlockSize>>>(columnSums.as<float>(), geometry->voxelCount);
            if (checkCuda("clear SIRT normalization")) return ITER_CUDA_FAILURE;
            for (unsigned int firstFrame = 0; firstFrame < geometry->frameCount; firstFrame += batchFrames) {
                if (cancelled->load(std::memory_order_relaxed)) {
                    cudaDeviceSynchronize();
                    writeMessage(message, messageCapacity, "reconstruction was cancelled");
                    return ITER_CUDA_CANCELLED;
                }
                const unsigned int frameCount = std::min(batchFrames, geometry->frameCount - firstFrame);
                const size_t count = pixelsPerFrame * frameCount;
                const auto* frameIndices = static_cast<const unsigned int*>(nullptr);
                if (preprocessBatch(firstFrame, frameCount)) return ITER_CUDA_FAILURE;
                accumulateColumnSums<<<rayGrid, kBlockSize>>>(deviceGeometry, deviceFrames.as<DeviceFrame>(),
                    firstFrame, frameIndices, count, columnSums.as<float>());
                if (checkCuda("launch SIRT normalization")) return ITER_CUDA_FAILURE;
            }
            if (synchronize("compute SIRT normalization")) return ITER_CUDA_FAILURE;
            zeroValues<<<volumeGrid, kBlockSize>>>(correction.as<float>(), geometry->voxelCount);
            if (checkCuda("clear SIRT correction")) return ITER_CUDA_FAILURE;
            for (unsigned int firstFrame = 0; firstFrame < geometry->frameCount; firstFrame += batchFrames) {
                if (cancelled->load(std::memory_order_relaxed)) {
                    cudaDeviceSynchronize();
                    writeMessage(message, messageCapacity, "reconstruction was cancelled");
                    return ITER_CUDA_CANCELLED;
                }
                const unsigned int frameCount = std::min(batchFrames, geometry->frameCount - firstFrame);
                const size_t count = pixelsPerFrame * frameCount;
                if (preprocessBatch(firstFrame, frameCount)) return ITER_CUDA_FAILURE;
                formNormalizedResidual<<<rayGrid, kBlockSize>>>(deviceGeometry, deviceFrames.as<DeviceFrame>(),
                    firstFrame, nullptr, count, volume.as<float>(), measured.as<float>(), residual.as<float>());
                if (checkCuda("launch SIRT residual normalization")) return ITER_CUDA_FAILURE;
                backProject<<<rayGrid, kBlockSize>>>(deviceGeometry, deviceFrames.as<DeviceFrame>(),
                    firstFrame, nullptr, count, residual.as<float>(), correction.as<float>());
                if (checkCuda("launch SIRT backprojection")) return ITER_CUDA_FAILURE;
            }
            updateVolume<<<volumeGrid, kBlockSize>>>(volume.as<float>(), correction.as<float>(),
                columnSums.as<float>(), geometry->voxelCount, relaxation);
            if (checkCuda("launch SIRT volume update") || synchronize("update SIRT volume"))
                return ITER_CUDA_FAILURE;
        } else if (algorithm == ITER_CUDA_ALGORITHM_SART ||
                   algorithm == ITER_CUDA_ALGORITHM_OS_SART) {
            const unsigned int subsetCountForRun = algorithm == ITER_CUDA_ALGORITHM_SART
                ? geometry->frameCount : subsetCount;
            for (unsigned int subset = 0; subset < subsetCountForRun; ++subset) {
                if (cancelled->load(std::memory_order_relaxed)) {
                    cudaDeviceSynchronize();
                    writeMessage(message, messageCapacity, "reconstruction was cancelled");
                    return ITER_CUDA_CANCELLED;
                }
                std::vector<unsigned int> subsetFrames;
                subsetFrames.reserve(geometry->frameCount / subsetCountForRun + 1);
                for (unsigned int frame = subset; frame < geometry->frameCount; frame += subsetCountForRun)
                    subsetFrames.push_back(frame);
                zeroValues<<<volumeGrid, kBlockSize>>>(columnSums.as<float>(), geometry->voxelCount);
                zeroValues<<<volumeGrid, kBlockSize>>>(correction.as<float>(), geometry->voxelCount);
                if (checkCuda("clear SART subset accumulators")) return ITER_CUDA_FAILURE;
                for (unsigned int firstFrame = 0; firstFrame < subsetFrames.size(); firstFrame += batchFrames) {
                    if (cancelled->load(std::memory_order_relaxed)) {
                        cudaDeviceSynchronize();
                        writeMessage(message, messageCapacity, "reconstruction was cancelled");
                        return ITER_CUDA_CANCELLED;
                    }
                    const unsigned int frameCount = std::min(batchFrames,
                        static_cast<unsigned int>(subsetFrames.size()) - firstFrame);
                    const size_t count = pixelsPerFrame * frameCount;
                    if (algorithm == ITER_CUDA_ALGORITHM_OS_SART &&
                        !uploadBatchFrameOrder(subsetFrames, firstFrame, frameCount)) return ITER_CUDA_FAILURE;
                    const auto* frameIndices = algorithm == ITER_CUDA_ALGORITHM_OS_SART
                        ? deviceBatchFrameIndices.as<unsigned int>() : nullptr;
                    const unsigned int firstContiguousFrame = algorithm == ITER_CUDA_ALGORITHM_SART
                        ? subsetFrames[firstFrame] : 0;
                    if (preprocessBatch(firstContiguousFrame, frameCount,
                            algorithm == ITER_CUDA_ALGORITHM_OS_SART ? &subsetFrames : nullptr))
                        return ITER_CUDA_FAILURE;
                    accumulateColumnSumsOnly<<<rayGrid, kBlockSize>>>(deviceGeometry,
                        deviceFrames.as<DeviceFrame>(), firstContiguousFrame, frameIndices,
                        count, columnSums.as<float>());
                    if (checkCuda("launch SART subset normalization")) return ITER_CUDA_FAILURE;
                }
                for (unsigned int firstFrame = 0; firstFrame < subsetFrames.size(); firstFrame += batchFrames) {
                    if (cancelled->load(std::memory_order_relaxed)) {
                        cudaDeviceSynchronize();
                        writeMessage(message, messageCapacity, "reconstruction was cancelled");
                        return ITER_CUDA_CANCELLED;
                    }
                    const unsigned int frameCount = std::min(batchFrames,
                        static_cast<unsigned int>(subsetFrames.size()) - firstFrame);
                    const size_t count = pixelsPerFrame * frameCount;
                    if (algorithm == ITER_CUDA_ALGORITHM_OS_SART &&
                        !uploadBatchFrameOrder(subsetFrames, firstFrame, frameCount)) return ITER_CUDA_FAILURE;
                    const auto* frameIndices = algorithm == ITER_CUDA_ALGORITHM_OS_SART
                        ? deviceBatchFrameIndices.as<unsigned int>() : nullptr;
                    const unsigned int firstContiguousFrame = algorithm == ITER_CUDA_ALGORITHM_SART
                        ? subsetFrames[firstFrame] : 0;
                    if (preprocessBatch(firstContiguousFrame, frameCount,
                            algorithm == ITER_CUDA_ALGORITHM_OS_SART ? &subsetFrames : nullptr))
                        return ITER_CUDA_FAILURE;
                    formNormalizedResidual<<<rayGrid, kBlockSize>>>(deviceGeometry,
                        deviceFrames.as<DeviceFrame>(), firstContiguousFrame, frameIndices, count, volume.as<float>(),
                        measured.as<float>(), residual.as<float>());
                    if (checkCuda("launch SART residual normalization")) return ITER_CUDA_FAILURE;
                    backProject<<<rayGrid, kBlockSize>>>(deviceGeometry,
                        deviceFrames.as<DeviceFrame>(), firstContiguousFrame, frameIndices, count,
                        residual.as<float>(), correction.as<float>());
                    if (checkCuda("launch SART subset backprojection")) return ITER_CUDA_FAILURE;
                }
                updateVolume<<<volumeGrid, kBlockSize>>>(volume.as<float>(), correction.as<float>(),
                    columnSums.as<float>(), geometry->voxelCount, relaxation);
                if (checkCuda("launch SART subset update")) return ITER_CUDA_FAILURE;
                progress->store(0.15f + 0.85f *
                    (static_cast<float>(iteration) + static_cast<float>(subset + 1) / subsetCountForRun) /
                    iterations, std::memory_order_relaxed);
            }
            if (synchronize("update SART volume")) return ITER_CUDA_FAILURE;
        } else {
            if (iteration == 0) {
                zeroValues<<<volumeGrid, kBlockSize>>>(gradient.as<float>(), geometry->voxelCount);
                if (checkCuda("clear CGLS initialization")) return ITER_CUDA_FAILURE;
                for (unsigned int firstFrame = 0; firstFrame < geometry->frameCount; firstFrame += batchFrames) {
                    if (cancelled->load(std::memory_order_relaxed)) {
                        cudaDeviceSynchronize();
                        writeMessage(message, messageCapacity, "reconstruction was cancelled");
                        return ITER_CUDA_CANCELLED;
                    }
                    const unsigned int frameCount = std::min(batchFrames, geometry->frameCount - firstFrame);
                    const size_t count = pixelsPerFrame * frameCount;
                    if (preprocessBatch(firstFrame, frameCount)) return ITER_CUDA_FAILURE;
                    forwardProject<<<rayGrid, kBlockSize>>>(deviceGeometry, deviceFrames.as<DeviceFrame>(),
                        firstFrame, nullptr, count, volume.as<float>(), projected.as<float>());
                    if (checkCuda("launch CGLS initial projection")) return ITER_CUDA_FAILURE;
                    formResidual<<<rayGrid, kBlockSize>>>(measured.as<float>(), projected.as<float>(),
                        residual.as<float>(), count);
                    if (checkCuda("form CGLS detector residual")) return ITER_CUDA_FAILURE;
                    backProject<<<rayGrid, kBlockSize>>>(deviceGeometry, deviceFrames.as<DeviceFrame>(),
                        firstFrame, nullptr, count, residual.as<float>(), gradient.as<float>());
                    if (checkCuda("launch CGLS initial backprojection")) return ITER_CUDA_FAILURE;
                }
                if (synchronize("compute CGLS initial gradient")) return ITER_CUDA_FAILURE;
                if (checkCuda("clear CGLS initial direction")) return ITER_CUDA_FAILURE;
                initializeCglsDirection<<<volumeGrid, kBlockSize>>>(direction.as<float>(),
                    gradient.as<float>(), geometry->voxelCount);
                if (checkCuda("initialize CGLS direction")) return ITER_CUDA_FAILURE;
            }

            double gamma = 0.0;
            if (!reduceVectors(gradient.as<float>(), gradient.as<float>(), geometry->voxelCount,
                               dotPartials, reductionPartials, gamma))
                return ITER_CUDA_FAILURE;
            if (!(gamma > 1e-30) || !std::isfinite(gamma)) {
                progress->store(1.0f, std::memory_order_relaxed);
                break;
            }

            double projectionNormSquared = 0.0;
            for (unsigned int firstFrame = 0; firstFrame < geometry->frameCount; firstFrame += batchFrames) {
                if (cancelled->load(std::memory_order_relaxed)) {
                    cudaDeviceSynchronize();
                    writeMessage(message, messageCapacity, "reconstruction was cancelled");
                    return ITER_CUDA_CANCELLED;
                }
                const unsigned int frameCount = std::min(batchFrames, geometry->frameCount - firstFrame);
                const size_t count = pixelsPerFrame * frameCount;
                if (preprocessBatch(firstFrame, frameCount)) return ITER_CUDA_FAILURE;
                forwardProject<<<rayGrid, kBlockSize>>>(deviceGeometry, deviceFrames.as<DeviceFrame>(),
                    firstFrame, nullptr, count, direction.as<float>(), projected.as<float>());
                if (checkCuda("launch CGLS search projection")) return ITER_CUDA_FAILURE;
                double batchNormSquared = 0.0;
                if (!reduceVectors(projected.as<float>(), projected.as<float>(), count,
                                   projectionDotPartials, projectionReductionPartials,
                                   batchNormSquared)) return ITER_CUDA_FAILURE;
                projectionNormSquared += batchNormSquared;
                progress->store(0.15f + 0.28f *
                    (static_cast<float>(iteration) + static_cast<float>(firstFrame + frameCount) /
                        geometry->frameCount) / iterations, std::memory_order_relaxed);
            }
            if (!(projectionNormSquared > 1e-30) || !std::isfinite(projectionNormSquared) ||
                !std::isfinite(gamma)) break;
            const double alpha = gamma / projectionNormSquared;
            if (!std::isfinite(alpha) || std::abs(alpha) > std::numeric_limits<float>::max()) break;
            updateCglsEstimate<<<volumeGrid, kBlockSize>>>(volume.as<float>(), direction.as<float>(),
                geometry->voxelCount, static_cast<float>(alpha));
            if (checkCuda("update CGLS estimate")) return ITER_CUDA_FAILURE;
            zeroValues<<<volumeGrid, kBlockSize>>>(correction.as<float>(), geometry->voxelCount);
            if (checkCuda("clear CGLS gradient")) return ITER_CUDA_FAILURE;
            for (unsigned int firstFrame = 0; firstFrame < geometry->frameCount; firstFrame += batchFrames) {
                if (cancelled->load(std::memory_order_relaxed)) {
                    cudaDeviceSynchronize();
                    writeMessage(message, messageCapacity, "reconstruction was cancelled");
                    return ITER_CUDA_CANCELLED;
                }
                const unsigned int frameCount = std::min(batchFrames, geometry->frameCount - firstFrame);
                const size_t count = pixelsPerFrame * frameCount;
                if (preprocessBatch(firstFrame, frameCount)) return ITER_CUDA_FAILURE;
                forwardProject<<<rayGrid, kBlockSize>>>(deviceGeometry, deviceFrames.as<DeviceFrame>(),
                    firstFrame, nullptr, count, volume.as<float>(), projected.as<float>());
                if (checkCuda("launch CGLS residual projection")) return ITER_CUDA_FAILURE;
                formResidual<<<rayGrid, kBlockSize>>>(measured.as<float>(), projected.as<float>(),
                    residual.as<float>(), count);
                if (checkCuda("form CGLS detector residual")) return ITER_CUDA_FAILURE;
                backProject<<<rayGrid, kBlockSize>>>(deviceGeometry, deviceFrames.as<DeviceFrame>(),
                    firstFrame, nullptr, count, residual.as<float>(), correction.as<float>());
                if (checkCuda("launch CGLS gradient backprojection")) return ITER_CUDA_FAILURE;
                progress->store(0.43f + 0.52f *
                    (static_cast<float>(iteration) + static_cast<float>(firstFrame + frameCount) /
                        geometry->frameCount) / iterations, std::memory_order_relaxed);
            }
            if (checkCuda("finish CGLS gradient backprojection") ||
                synchronize("finish CGLS gradient backprojection")) return ITER_CUDA_FAILURE;
            double nextGamma = 0.0;
            if (!reduceVectors(correction.as<float>(), correction.as<float>(),
                               geometry->voxelCount, dotPartials, reductionPartials,
                               nextGamma)) return ITER_CUDA_FAILURE;
            if (!(nextGamma > 1e-30) || !std::isfinite(nextGamma)) {
                copyValues<<<volumeGrid, kBlockSize>>>(correction.as<float>(), gradient.as<float>(),
                                                       geometry->voxelCount);
                if (checkCuda("finish CGLS estimate")) return ITER_CUDA_FAILURE;
                continue;
            }
            const double beta = nextGamma / gamma;
            if (!std::isfinite(beta) || std::abs(beta) > std::numeric_limits<float>::max()) break;
            updateCglsDirection<<<volumeGrid, kBlockSize>>>(direction.as<float>(), correction.as<float>(),
                geometry->voxelCount, static_cast<float>(beta));
            copyValues<<<volumeGrid, kBlockSize>>>(correction.as<float>(), gradient.as<float>(),
                                                   geometry->voxelCount);
            if (checkCuda("update CGLS direction") || synchronize("update CGLS direction"))
                return ITER_CUDA_FAILURE;
        }
        progress->store(0.15f + 0.85f * static_cast<float>(iteration + 1) / iterations,
                        std::memory_order_relaxed);
    }

    if (cancelled->load(std::memory_order_relaxed)) {
        writeMessage(message, messageCapacity, "reconstruction was cancelled");
        return ITER_CUDA_CANCELLED;
    }
    if (sharedOutput && outputType == ITER_CUDA_OUTPUT_UINT16) {
        constexpr size_t sampleLimit = size_t{1} << 20;
        const size_t stride = 1 + (geometry->voxelCount - 1) / sampleLimit;
        const size_t sampleCount = 1 + (geometry->voxelCount - 1) / stride;
        DeviceMemory sampleBuffer;
        int result = allocateCuda(sampleBuffer, sampleCount * sizeof(float), "UInt16 window samples");
        if (result != ITER_CUDA_SUCCESS) return result;
        std::vector<float> samples(sampleCount);
        const unsigned int sampleGrid = static_cast<unsigned int>((sampleCount + kBlockSize - 1) / kBlockSize);
        sampleOutput<<<sampleGrid, kBlockSize>>>(volume.as<float>(), sampleBuffer.as<float>(),
            geometry->voxelCount, stride, sampleCount);
        if (checkCuda("sample iterative volume for UInt16 window") ||
            failCuda(cudaMemcpy(samples.data(), sampleBuffer.as<float>(),
                sampleCount * sizeof(float), cudaMemcpyDeviceToHost),
                "read iterative UInt16 window samples")) return ITER_CUDA_FAILURE;
        samples.erase(std::remove_if(samples.begin(), samples.end(),
            [](float value) { return !std::isfinite(value); }), samples.end());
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
        if (outputWindow) {
            outputWindow[0] = low;
            outputWindow[1] = high;
        }
        const unsigned int outputGrid = static_cast<unsigned int>((geometry->voxelCount + kBlockSize - 1) / kBlockSize);
        convertOutputUInt16<<<outputGrid, kBlockSize>>>(volume.as<float>(),
            static_cast<uint16_t*>(sharedOutput), geometry->voxelCount, low, high);
        if (checkCuda("convert iterative volume to shared UInt16 output") ||
            synchronize("write iterative shared UInt16 output")) return ITER_CUDA_FAILURE;
    } else if (sharedFloat32Output) {
        if (synchronize("finish iterative shared Float32 output")) return ITER_CUDA_FAILURE;
    } else if (sharedOutput) {
        const unsigned int outputGrid = static_cast<unsigned int>((geometry->voxelCount + kBlockSize - 1) / kBlockSize);
        copyOutput<<<outputGrid, kBlockSize>>>(volume.as<float>(),
            static_cast<float*>(sharedOutput), geometry->voxelCount);
        if (checkCuda("copy iterative volume to shared Float32 output") ||
            synchronize("write iterative shared Float32 output")) return ITER_CUDA_FAILURE;
    } else if (failCuda(cudaMemcpy(output, volume.as<float>(), volumeBytes, cudaMemcpyDeviceToHost),
                        "copy reconstruction to host")) {
        return 1;
    }
    return 0;
}

int IterCuda_Probe(int deviceId, char* deviceName, size_t nameCapacity,
                   char* message, size_t messageCapacity) {
    if (message && messageCapacity) message[0] = '\0';
    if ((deviceName == nullptr) != (nameCapacity == 0)) {
        writeMessage(message, messageCapacity, "pass either a CUDA name buffer or null/0");
        return 1;
    }
    if (deviceName && nameCapacity) deviceName[0] = '\0';

    int deviceCount = 0;
    const cudaError_t countResult = cudaGetDeviceCount(&deviceCount);
    if (countResult != cudaSuccess || deviceCount == 0) {
        const char* reason = countResult == cudaSuccess
            ? "no CUDA-capable device is available"
            : cudaGetErrorString(countResult);
        writeMessage(message, messageCapacity, reason);
        return ITER_CUDA_BACKEND_UNAVAILABLE;
    }
    if (deviceId < 0 || deviceId >= deviceCount) {
        writeMessage(message, messageCapacity, "CUDA device ordinal is out of range");
        return ITER_CUDA_BACKEND_UNAVAILABLE;
    }
    cudaDeviceProp properties{};
    const cudaError_t propertyResult = cudaGetDeviceProperties(&properties, deviceId);
    if (propertyResult != cudaSuccess) {
        reportCuda(message, messageCapacity, propertyResult, "query CUDA device");
        return 1;
    }
    if (deviceName) {
        const size_t nameLength = std::strlen(properties.name);
        if (nameCapacity <= nameLength) {
            writeMessage(message, messageCapacity, "CUDA device-name buffer is too small");
            return ITER_CUDA_BUFFER_TOO_SMALL;
        }
        std::memcpy(deviceName, properties.name, nameLength + 1);
    }
    if (properties.major * 100 + properties.minor * 10 < kMinimumComputeCapability) {
        writeMessage(message, messageCapacity, "CUDA device compute capability is below the compiled kernel target");
        return ITER_CUDA_BACKEND_UNAVAILABLE;
    }
    return 0;
}
