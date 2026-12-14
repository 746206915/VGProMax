#ifndef VOLUMESLICE_SLICE_API_H
#define VOLUMESLICE_SLICE_API_H

#include <stdint.h>

#if defined(_WIN32)
#  if defined(VOLUMESLICE_EXPORTS)
#    define VOLUMESLICE_API __declspec(dllexport)
#  else
#    define VOLUMESLICE_API __declspec(dllimport)
#  endif
#  define VOLUMESLICE_CALL __cdecl
#else
#  define VOLUMESLICE_API
#  define VOLUMESLICE_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t SliceStatus;
enum {
    SLICE_STATUS_OK = 0,
    SLICE_STATUS_INVALID_ARGUMENT = 1,
    SLICE_STATUS_BACKEND_UNAVAILABLE = 2,
    SLICE_STATUS_SOURCE_MISMATCH = 3,
    SLICE_STATUS_SIZE_OVERFLOW = 4,
    SLICE_STATUS_BUFFER_TOO_SMALL = 5,
    SLICE_STATUS_OUT_OF_MEMORY = 6,
    SLICE_STATUS_EXTRACT_FAILED = 7,
    SLICE_STATUS_INTERNAL_ERROR = 8
};

typedef enum SliceBackend {
    SLICE_BACKEND_CPU = 1,
    SLICE_BACKEND_CUDA = 2,
    SLICE_BACKEND_VULKAN = 3
} SliceBackend;

/* Matches VGProMax imaging ScalarType values. FDK DataType is a different
 * enum; map by named formats rather than casting its numeric values. */
typedef uint32_t SliceScalarType;
enum {
    SLICE_SCALAR_UINT8 = 0,
    SLICE_SCALAR_INT8 = 1,
    SLICE_SCALAR_UINT16 = 2,
    SLICE_SCALAR_INT16 = 3,
    SLICE_SCALAR_UINT32 = 4,
    SLICE_SCALAR_INT32 = 5,
    SLICE_SCALAR_FLOAT32 = 6,
    SLICE_SCALAR_FLOAT16 = 7
};

typedef uint32_t SliceSlabProjection;
enum { SLICE_SLAB_SINGLE = 0, SLICE_SLAB_MAXIMUM = 1, SLICE_SLAB_MEAN = 2, SLICE_SLAB_MINIMUM = 3 };

typedef enum SlicePlane {
    SLICE_PLANE_XY = 0,
    SLICE_PLANE_YZ = 1,
    SLICE_PLANE_XZ = 2
} SlicePlane;

typedef struct SliceHandle SliceHandle;
typedef struct SliceCudaSource SliceCudaSource;
typedef struct SliceVulkanSource SliceVulkanSource;

#pragma pack(push, 8)

typedef struct SliceVec3f {
    float x, y, z;
} SliceVec3f;

typedef struct SliceHostSource {
    const void* data;
    uint64_t byteLength;
} SliceHostSource;

/* Native CUDA linear device allocation (e.g. cudaMalloc), not Host, mapped
 * Host or managed memory. byteLength is the readable span from devicePointer;
 * the pointer must be aligned for its scalar type. Use the CUDA device ordinal
 * of that allocation in the current process. No CUDA headers are required. */
struct SliceCudaSource {
    const void* devicePointer;
    uint64_t byteLength;
    int32_t deviceOrdinal;
};

/* Zero-initialize and fill one source. CPU and Vulkan use host. CUDA uses
 * either host (upload) or cuda (borrowed device allocation). The vulkan
 * member is reserved and must be NULL. */
typedef struct SliceSource {
    SliceHostSource host;
    const SliceCudaSource* cuda;
    const SliceVulkanSource* vulkan;
} SliceSource;

typedef struct SliceCreateInfo {
    SliceScalarType scalarType;
    SliceSource source;
    uint32_t sizeX, sizeY, sizeZ;
    SliceVec3f spacing;
    SliceVec3f center;
    SliceVec3f axisX, axisY, axisZ;
} SliceCreateInfo;

/* Distances are in mm. Volume center is the center of the voxel-center grid.
 * Zero spacing components default to 1; otherwise spacings must be finite and
 * positive. Three all-zero volume axes mean identity; supplied axes must be
 * right-handed and orthonormal.
 * Voxel index a = (sizeA-1)/2 + dot(worldPosition-center, axisA)/spacingA.
 * Host bytes are native-endian and contiguous: X fastest, then Y, then Z. */

typedef struct SliceRequest {
    SlicePlane plane;
    uint32_t width, height;
    float spacing;
    float rotationXDeg, rotationYDeg, rotationZDeg;
    float centerOffsetX, centerOffsetY, centerOffsetZ;
    SliceSlabProjection projection;
    uint32_t slabPixels;
} SliceRequest;

/* Base column/row directions in world coordinates: XY (+X,+Y),
 * YZ (+Y,+Z), XZ (+X,-Z). Rotate both directions by right-handed angles
 * in degrees about the fixed world axes X, then Y, then Z (Rz*Ry*Rx).
 * The resulting directions are u and v, and the normal is cross(u,v).
 * The slice center is volume.center + the world XYZ offset; rotation does
 * not move it. Floating request fields must be finite.
 * Pixel (col,row) is at center + u*(col-(width-1)/2)*spacing
 *                             + v*(row-(height-1)/2)*spacing.
 * Spacing is positive mm (0 defaults to 1) and also sets the slab step.
 * N = slabPixels (0 defaults to 1). N=1 samples the point on the plane;
 * N>1 requires Mean, Minimum or Maximum and samples along the normal at
 * (i-(N-1)/2)*spacing for i=0..N-1, with no rounding to a voxel index.
 * Float16 inputs use IEEE 754 binary16 storage and are converted to Float32
 * before interpolation. Each sample uses trilinear interpolation in Float32.
 * Beyond voxel-center bounds the sample is 0, including in the slab
 * projection. Mean is returned as Float32; backends use Float32 geometry and
 * compensated Float32 accumulation. Geometry rounding can move samples across
 * volume boundaries, causing larger differences near the edge. Volume spacing
 * is independent of slice spacing. */

typedef struct SliceHostOutput {
    SliceScalarType scalarType;
    void* data;
    uint64_t capacityBytes;
    uint64_t rowPitchBytes;
} SliceHostOutput;

#pragma pack(pop)

/* Only the specified backend is attempted. A missing or unsupported GPU
 * backend returns BACKEND_UNAVAILABLE. Use exactly one matching source.
 * Backend 0 and unknown values are invalid. CUDA and Vulkan host uploads
 * support UInt8, Int8, UInt16, Int16, Float16 and Float32. */
/* Create copies the descriptors. CPU borrows the host volume. CUDA borrows a
 * supplied device volume or uploads the supplied host volume. Vulkan uploads
 * the host volume to a private Vulkan device. GPU backends retain their device
 * resources and transfer only the completed 2D output to host. Wait for producer
 * writes before Create and keep the supplied storage (and any borrowed CUDA
 * context) alive, readable and unchanged until Destroy. Use a separate output
 * slot for the handle. A non-NULL outHandle receives NULL on failure. Callers
 * serialize all calls on a given handle. */
VOLUMESLICE_API SliceStatus VOLUMESLICE_CALL Slice_Create(SliceBackend backend,
    const SliceCreateInfo* info, SliceHandle** outHandle);

/* Synchronous 2D output only. HostOutput is a destination descriptor, not a
 * backend or source selector. Set scalarType to UInt16 or Float32 explicitly.
 * Float32 writes the computed value; integer
 * inputs are converted to Float32 before interpolation (integer units above
 * 2^24 may be lost). UInt16 rounds to nearest, ties away from zero, and
 * saturates to [0,65535]; NaN converts to 0. Native-endian pixels.
 * Pitch 0 means tight rows; otherwise pitch >= rowBytes. Capacity must cover
 * (height-1)*pitch + rowBytes; last-row padding is not required. Destination
 * span must not overlap the bound volume or the descriptors. Keep all
 * buffers valid for the call. Only pixels are written, never padding; on a
 * returned error all caller output bytes are unchanged. */
VOLUMESLICE_API SliceStatus VOLUMESLICE_CALL Slice_ExtractToHost(const SliceHandle* handle,
    const SliceRequest* request, const SliceHostOutput* output);

/* Static ASCII string, including for unknown status codes; do not free. */
VOLUMESLICE_API const char* VOLUMESLICE_CALL Slice_StatusString(SliceStatus status);
/* NULL is a no-op. A destroyed handle must not be reused. */
VOLUMESLICE_API void VOLUMESLICE_CALL Slice_Destroy(SliceHandle* handle);

#ifdef __cplusplus
}
#endif

#endif
