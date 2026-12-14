#pragma once

#include <atomic>
#include <stddef.h>
#include <stdint.h>

struct IterCudaFrame {
    float source[3];
    float detectorCenter[3];
    float detectorColumnStep[3];
    float detectorRowStep[3];
};

struct IterCudaGeometry {
    uint32_t detectorWidth;
    uint32_t detectorHeight;
    uint32_t frameCount;
    uint32_t volumeWidth;
    uint32_t volumeHeight;
    uint32_t volumeDepth;
    size_t detectorPixels;
    size_t rayCount;
    size_t planeVoxels;
    size_t voxelCount;
    float voxelSpacing[3];
    float volumeExtent[3];
};

enum IterCudaAlgorithm {
    ITER_CUDA_ALGORITHM_SIRT = 1,
    ITER_CUDA_ALGORITHM_SART = 2,
    ITER_CUDA_ALGORITHM_OS_SART = 3,
    ITER_CUDA_ALGORITHM_CGLS = 4
};

enum IterCudaResult {
    ITER_CUDA_SUCCESS = 0,
    ITER_CUDA_FAILURE = 1,
    ITER_CUDA_CANCELLED = 2,
    ITER_CUDA_BACKEND_UNAVAILABLE = 3,
    ITER_CUDA_OUT_OF_MEMORY = 4,
    ITER_CUDA_BUFFER_TOO_SMALL = 5
};

enum IterCudaOutputType {
    ITER_CUDA_OUTPUT_FLOAT32 = 0,
    ITER_CUDA_OUTPUT_UINT16 = 1
};

int IterCuda_Run(int deviceId, const IterCudaGeometry* geometry, const IterCudaFrame* frames,
                 const uint16_t* projections, const uint16_t* lightImage,
                 int algorithm, unsigned int iterations, unsigned int subsetCount,
                 float relaxation,
                 const std::atomic<bool>* cancelled, std::atomic<float>* progress,
                 float* output, void* sharedOutput, int outputType,
                 float* outputWindow,
                 char* message, size_t messageCapacity);

int IterCuda_ValidateSharedOutput(int deviceId, void* sharedOutput, size_t byteLength,
                                 int outputType, char* message, size_t messageCapacity);

int IterCuda_Probe(int deviceId, char* deviceName, size_t nameCapacity,
                   char* message, size_t messageCapacity);
