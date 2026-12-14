#pragma once

#include "ReconApi.h"

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#define ITER_RECON_CALL __stdcall
#if defined(ITERATIVERECON_EXPORTS)
#define ITER_RECON_API __declspec(dllexport)
#else
#define ITER_RECON_API __declspec(dllimport)
#endif
#else
#define ITER_RECON_CALL
#define ITER_RECON_API __attribute__((visibility("default")))
#endif

enum IterReconAlgorithm {
    ITER_RECON_ALGORITHM_SIRT = 1,
    ITER_RECON_ALGORITHM_SART = 2,
    ITER_RECON_ALGORITHM_OS_SART = 3,
    ITER_RECON_ALGORITHM_CGLS = 4
};

struct IterReconOptions {
    IterReconAlgorithm algorithm = ITER_RECON_ALGORITHM_SIRT;
    unsigned int iterations = 20;
    float relaxation = 1.0f;
    unsigned int subsetCount = 4;
};

struct IterReconContext;
typedef struct IterReconContext* IterReconHandle;

enum IterReconResult {
    ITER_RECON_SUCCESS = 0,
    ITER_RECON_INVALID_ARGUMENT = 1,
    ITER_RECON_OUT_OF_MEMORY = 2,
    ITER_RECON_CANCELLED = 3,
    ITER_RECON_BUSY = 4,
    ITER_RECON_UNSUPPORTED_ALGORITHM = 5,
    ITER_RECON_INTERNAL_ERROR = 6,
    ITER_RECON_CUDA_ERROR = 7,
    ITER_RECON_BACKEND_UNAVAILABLE = 8,
    ITER_RECON_BUFFER_TOO_SMALL = 9
};

extern "C" {

/**
 * Creates a CUDA reconstruction context using ReconParam geometry. The
 * iterative solution is calculated in Float32 attenuation, in inverse
 * millimetres. DataType selects Float32 or UInt16 output. UInt16 output uses a
 * global sampled P99.9 automatic window. CGLS requires relaxation == 1.0.
 * lightImage is copied during creation.
 */
ITER_RECON_API IterReconResult ITER_RECON_CALL IterRecon_Create(
    const ReconParam* param, const IterReconOptions* options, IterReconHandle* outHandle);

/** Verifies a CUDA device ordinal and optionally returns its name. */
ITER_RECON_API IterReconResult ITER_RECON_CALL IterRecon_ProbeCuda(
    int deviceId, char* deviceName, size_t nameCapacity);

/**
 * Binds the canonical output allocation before IterRecon_Run. devicePointer
 * may be CUDA device memory or a CUDA-mapped system-memory alias. Its byte
 * length and type must match ReconParam::DataType and the volume dimensions.
 */
ITER_RECON_API IterReconResult ITER_RECON_CALL IterRecon_RequireSharedOutput(
    IterReconHandle handle, void* devicePointer, size_t byteLength);

/** Runs the selected method on frame-major UInt16 projection data. */
ITER_RECON_API IterReconResult ITER_RECON_CALL IterRecon_Run(
    IterReconHandle handle, const uint16_t* projections);

/** Copies Float32 output in X-fastest, Z-slowest order. */
ITER_RECON_API IterReconResult ITER_RECON_CALL IterRecon_CopyOutput(
    IterReconHandle handle, float* output, size_t elementCount);

/** Converts the completed Float32 volume and copies UInt16 output. */
ITER_RECON_API IterReconResult ITER_RECON_CALL IterRecon_CopyOutputUInt16(
    IterReconHandle handle, uint16_t* output, size_t elementCount);

/** Returns the completed Float32 volume unless output was bound externally. */
ITER_RECON_API IterReconResult ITER_RECON_CALL IterRecon_GetOutput(
    IterReconHandle handle, const float** output);

/** Returns the current run progress in [0, 1]. */
ITER_RECON_API float ITER_RECON_CALL IterRecon_GetProgress(IterReconHandle handle);

/** May be called from another thread while IterRecon_Run is executing. */
ITER_RECON_API void ITER_RECON_CALL IterRecon_Cancel(IterReconHandle handle);

/** Returns the last library-owned diagnostic string. */
ITER_RECON_API const char* ITER_RECON_CALL IterRecon_GetLastError(IterReconHandle handle);

/** Destroys the context after IterRecon_Run has returned. */
ITER_RECON_API void ITER_RECON_CALL IterRecon_Destroy(IterReconHandle handle);

}
