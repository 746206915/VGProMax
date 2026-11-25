#pragma once
#include <stddef.h>
#include <stdint.h>
// Internal CUDA bridge linked into the single DLL. Not a public include/export.
#if defined(_WIN32)
#define RC_CALL __stdcall
#else
#define RC_CALL
#endif
#define RC_ABI_VERSION 2
#define RC_API
extern "C" {
RC_API int RC_CALL RSCuda_Version();
RC_API int RC_CALL RSCuda_Create(int device,uint32_t rawW,uint32_t rawH,
    uint32_t idealW,uint32_t idealH,uint32_t fftLength,
    uint32_t nx,uint32_t ny,uint32_t nz,
    const float* col,const float* row,const float* weight,
    const double* kernelReal,const double* kernelImag,
    double u0,double v0,double px,double py,double distance,double axisDistance,
    const uint16_t* light,void** session,char* error,size_t capacity);
RC_API uint32_t RC_CALL RSCuda_SlabDepth(void* session);
RC_API int RC_CALL RSCuda_Begin(void* session,uint32_t z0,uint32_t depth,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_Frame(void* session,const uint16_t* raw,const double* coefficients,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_Filter(void* session,const uint16_t* raw,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_AccumulateHost(void* session,uint32_t z0,uint32_t depth,
    const double* coefficients,double* accum,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_Read(void* session,float* output,double scale,char* error,size_t capacity);
RC_API void RC_CALL RSCuda_Synchronize(void* session);
RC_API void RC_CALL RSCuda_Destroy(void* session);
}
