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

// Algorithms implemented by the CUDA iterative reconstruction DLL.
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
    unsigned int subsetCount = 4; // OS-SART only. Views are assigned to interleaved subsets.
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
 * Creates a CUDA iterative reconstruction context. Geometry and input image fields
 * use the same units, detector convention, and layout as ReconParam in
 * FDKRecon/include/ReconApi.h. The result is always Float32 attenuation in
 * inverse millimetres. DataType must be RECON_DATA_FLOAT32. CGLS requires a
 * relaxation of exactly 1.0. Call
 * IterRecon_ProbeCuda first when the caller needs an explicit device check.
 * The context copies lightImage during creation, so its input storage may be
 * released after this function returns.
 */
ITER_RECON_API IterReconResult ITER_RECON_CALL IterRecon_Create(
    const ReconParam* param, const IterReconOptions* options, IterReconHandle* outHandle);

/** Verifies a CUDA device ordinal and optionally returns its name. */
ITER_RECON_API IterReconResult ITER_RECON_CALL IterRecon_ProbeCuda(
    int deviceId, char* deviceName, size_t nameCapacity);

/**
 * Runs the selected iterative algorithm on frame-major UInt16 projections. Input storage remains
 * borrowed only for this call. A new run replaces any previous output.
 */
ITER_RECON_API IterReconResult ITER_RECON_CALL IterRecon_Run(
    IterReconHandle handle, const uint16_t* projections);

/** Copies the completed Float32 volume in X-fastest, Z-slowest order. */
ITER_RECON_API IterReconResult ITER_RECON_CALL IterRecon_CopyOutput(
    IterReconHandle handle, float* output, size_t elementCount);

/** Returns a handle-owned pointer to completed output, valid until the next run or destroy. */
ITER_RECON_API IterReconResult ITER_RECON_CALL IterRecon_GetOutput(
    IterReconHandle handle, const float** output);

/** Returns the current run progress in [0, 1]. */
ITER_RECON_API float ITER_RECON_CALL IterRecon_GetProgress(IterReconHandle handle);

/** May be called by another thread while IterRecon_Run is executing. */
ITER_RECON_API void ITER_RECON_CALL IterRecon_Cancel(IterReconHandle handle);

/** Returns a library-owned diagnostic string, valid until the next operation. */
ITER_RECON_API const char* ITER_RECON_CALL IterRecon_GetLastError(IterReconHandle handle);

/** Releases a context. The caller must wait for IterRecon_Run to return first. */
ITER_RECON_API void ITER_RECON_CALL IterRecon_Destroy(IterReconHandle handle);

}
