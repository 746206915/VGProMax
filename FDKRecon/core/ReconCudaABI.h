#pragma once
#include <stddef.h>
#include <stdint.h>
// Internal CUDA bridge linked into the single DLL. Not a public include/export.
#if defined(_WIN32)
#define RC_CALL __stdcall
#else
#define RC_CALL
#endif
#define RC_API
enum RSCudaProbeResult { RC_PROBE_READY, RC_PROBE_NO_DEVICE, RC_PROBE_NO_DRIVER, RC_PROBE_BAD_DEVICE, RC_PROBE_BELOW_FLOOR, RC_PROBE_ERROR };
enum RSCudaOutputType { RC_OUTPUT_FLOAT32 = 0, RC_OUTPUT_UINT16 = 1 };
struct RSCudaPciAddress { int domain, bus, device; };
extern "C" {
RC_API RSCudaProbeResult RC_CALL RSCuda_Probe(int device,int* visibleCount,char* name,size_t nameCapacity,char* error,size_t capacity);
RC_API bool RC_CALL RSCuda_GetBelowFloorPciAddress(int device,RSCudaPciAddress* address);
RC_API int RC_CALL RSCuda_Create(int device,uint32_t rawW,uint32_t rawH,
    uint32_t idealW,uint32_t idealH,uint32_t fftLength,
    uint32_t nx,uint32_t ny,uint32_t nz,uint32_t viewCount,
    const float* col,const float* row,const float* weight,const float* parkerWeights,
    const double* kernelReal,const double* kernelImag,
    const double* kernelParkerReal,const double* kernelParkerImag,
    float u0,float v0,float px,float py,float distance,float axisDistance,float verticalSmoothing,
    int subvoxelSupersampling,
    const uint16_t* light,void* sharedOutput,void* hostAddress,size_t outputBytes,int outputType,int hostMapped,
    void** session,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_EnableUInt16Output(void* session,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_BeginUInt16WindowPass(void* session,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_BeginUInt16StorePass(void* session,char* error,size_t capacity);
RC_API uint32_t RC_CALL RSCuda_SlabDepth(void* session);
RC_API int RC_CALL RSCuda_Begin(void* session,uint32_t z0,uint32_t depth,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_Frame(void* session,const uint16_t* raw,const float* coefficients,
    uint32_t frameIndex,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_Filter(void* session,const uint16_t* raw,uint32_t frameIndex,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_AccumulateHost(void* session,uint32_t z0,uint32_t depth,
    const float* coefficients,float* accum,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_Read(void* session,float* output,float scale,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_GetOutputPointer(void* session,float scale,const void** output,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_BindOutput(void* session,void* output,size_t byteLength,int dataType,
    char* error,size_t capacity);
RC_API int RC_CALL RSCuda_BindHostOutput(void* session,void* hostAddress,void* deviceAlias,size_t byteLength,int dataType,
    char* error,size_t capacity);
RC_API int RC_CALL RSCuda_StoreFloat32Slab(void* session,float scale,size_t outputOffset,
    char* error,size_t capacity);
RC_API int RC_CALL RSCuda_ReadUInt16WindowSamples(void* session,float* output,
    size_t firstIndex,size_t stride,size_t sampleCount,float scale,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_EndUInt16WindowSlab(void* session,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_EndUInt16WindowPass(void* session,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_StoreUInt16Slab(void* session,float scale,float low,float high,
    char* error,size_t capacity);
RC_API int RC_CALL RSCuda_GetUInt16OutputPointer(void* session,const void** output,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_ReadFloat32WindowSamples(void* session,float* output,
    size_t firstIndex,size_t stride,size_t sampleCount,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_ConvertFloat32ToUInt16(void* session,float low,float high,
    char* error,size_t capacity);
RC_API int RC_CALL RSCuda_GetConvertedUInt16OutputPointer(void* session,const void** output,
    char* error,size_t capacity);
RC_API int RC_CALL RSCuda_Reinitialize(void* session,char* error,size_t capacity);
RC_API void RC_CALL RSCuda_Synchronize(void* session);
RC_API void RC_CALL RSCuda_Destroy(void* session);
}
