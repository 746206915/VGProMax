#pragma once

#include "../core/ReconCudaABI.h"

// Private, same-DLL extension of ReconCudaABI. Calls on a session are serial.
// Begin starts a slab. EnqueueFrame snapshots 12 FP32 values and queues filtering
// into the next slot, in call order. Flush a full batch (and the tail) before
// enqueueing more. Flush is synchronous, including on an empty batch.
// The caller retains each raw frame until Flush returns successfully, or until
// Synchronize/Destroy has drained the stream on cancellation or failure.
// Synchronize discards an unsubmitted batch; Begin starts with no pending views.
// Read/GetOutputPointer also flush defensively. Read makes a non-destructive
// host snapshot. Call GetOutputPointer only once the complete resident scan
// has been accumulated: it finalizes the buffer in place. Only same-scale
// reads/getters are allowed until Begin resets it for the next scan/slab.
// Legacy Frame is synchronous; do not mix legacy Filter/AccumulateHost with
// a pending batch.
// All BP parameters, accumulators, and the output scale are float. Float32
// output is finalized in place. UInt16 resident output uses a replay pass to
// estimate one global automatic window, then quantizes each Float32 slab.
extern "C" {
RC_API uint32_t RC_CALL RSCuda_BatchCapacity(void* session);
RC_API int RC_CALL RSCuda_EnqueueFrame(void* session, const uint16_t* raw,
    const float* coefficients, uint32_t frameIndex, char* error, size_t capacity);
RC_API int RC_CALL RSCuda_Flush(void* session, char* error, size_t capacity);
RC_API int RC_CALL RSCuda_EnableUInt16Output(void* session,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_BeginUInt16WindowPass(void* session,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_BeginUInt16StorePass(void* session,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_ReadUInt16WindowSamples(void* session,float* output,
    size_t firstIndex,size_t stride,size_t sampleCount,float scale,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_EndUInt16WindowSlab(void* session,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_EndUInt16WindowPass(void* session,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_StoreUInt16Slab(void* session,float scale,float low,float high,
    char* error,size_t capacity);
RC_API int RC_CALL RSCuda_GetUInt16OutputPointer(void* session,const void** output,
    char* error,size_t capacity);
RC_API int RC_CALL RSCuda_ReadFloat32WindowSamples(void* session,float* output,
    size_t firstIndex,size_t stride,size_t sampleCount,char* error,size_t capacity);
RC_API int RC_CALL RSCuda_ConvertFloat32ToUInt16(void* session,float low,float high,
    char* error,size_t capacity);
RC_API int RC_CALL RSCuda_GetConvertedUInt16OutputPointer(void* session,const void** output,
    char* error,size_t capacity);
RC_API int RC_CALL RSCuda_Reinitialize(void* session,char* error,size_t capacity);
}
