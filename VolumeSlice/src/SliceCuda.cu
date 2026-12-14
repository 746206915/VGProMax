#include "SliceCuda.h"

#include <cuda.h>
#include <cuda_fp16.h>
#include <cuda_runtime.h>
#include <math_constants.h>

#include <algorithm>
#include <cstdint>

namespace vg::slice_cuda {
namespace {

template<class Function>
Function DriverEntry(const char* name) noexcept {
    void* pointer = nullptr;
    cudaDriverEntryPointQueryResult query{};
    if (cudaGetDriverEntryPointByVersion(name, &pointer, 12000, cudaEnableDefault, &query) != cudaSuccess ||
        query != cudaDriverEntryPointSuccess) return nullptr;
    return reinterpret_cast<Function>(pointer);
}

struct Driver {
    decltype(&cuPointerGetAttribute) attribute = DriverEntry<decltype(attribute)>("cuPointerGetAttribute");
    decltype(&cuMemGetAddressRange) range = DriverEntry<decltype(range)>("cuMemGetAddressRange");
    decltype(&cuCtxPushCurrent) push = DriverEntry<decltype(push)>("cuCtxPushCurrent");
    decltype(&cuCtxPopCurrent) pop = DriverEntry<decltype(pop)>("cuCtxPopCurrent");
    decltype(&cuDeviceGet) getDevice = DriverEntry<decltype(getDevice)>("cuDeviceGet");
    decltype(&cuDevicePrimaryCtxRetain) retainPrimary = DriverEntry<decltype(retainPrimary)>("cuDevicePrimaryCtxRetain");
    decltype(&cuDevicePrimaryCtxRelease) releasePrimary = DriverEntry<decltype(releasePrimary)>("cuDevicePrimaryCtxRelease");

    bool complete() const noexcept { return attribute && range && push && pop; }
};

const Driver& GetDriver() noexcept {
    static const Driver driver;
    return driver;
}

class CurrentContext {
public:
    CurrentContext(const Driver& driver, CUcontext context) noexcept
        : driver_(driver), context_(context), pushed_(driver.push(context) == CUDA_SUCCESS) {}
    ~CurrentContext() { if (pushed_) Leave(); }
    explicit operator bool() const noexcept { return pushed_; }
    bool Leave() noexcept {
        pushed_ = false;
        CUcontext popped = nullptr;
        return driver_.pop(&popped) == CUDA_SUCCESS && popped == context_;
    }
private:
    const Driver& driver_;
    CUcontext context_;
    bool pushed_;
};

template<class T>
__device__ float Read(const Job& job, std::size_t x, std::size_t y, std::size_t z) {
    return static_cast<float>(static_cast<const T*>(job.volume)[(z * job.sizeY + y) * job.sizeX + x]);
}

template<>
__device__ float Read<__half>(const Job& job, std::size_t x, std::size_t y, std::size_t z) {
    const auto value = static_cast<const __half*>(job.volume)[(z * job.sizeY + y) * job.sizeX + x];
    return __half2float(value);
}

__device__ float Dot(Vec3 a, Vec3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }

template<class T>
__device__ float Sample(const Job& j, Vec3 point) {
    const float mx = static_cast<float>(j.sizeX - 1), my = static_cast<float>(j.sizeY - 1),
                mz = static_cast<float>(j.sizeZ - 1);
    const float x = Dot(point, j.axisX) / j.voxelSpacing.x + mx * 0.5f;
    const float y = Dot(point, j.axisY) / j.voxelSpacing.y + my * 0.5f;
    const float z = Dot(point, j.axisZ) / j.voxelSpacing.z + mz * 0.5f;
    if (!isfinite(x) || !isfinite(y) || !isfinite(z) || x < 0.0f || y < 0.0f || z < 0.0f ||
        x > mx || y > my || z > mz) return 0.f;
    const auto x0 = static_cast<std::size_t>(x), y0 = static_cast<std::size_t>(y), z0 = static_cast<std::size_t>(z);
    const auto x1 = x0 < j.sizeX - 1 ? x0 + 1 : x0;
    const auto y1 = y0 < j.sizeY - 1 ? y0 + 1 : y0;
    const auto z1 = z0 < j.sizeZ - 1 ? z0 + 1 : z0;
    const float tx = static_cast<float>(x - x0), ty = static_cast<float>(y - y0), tz = static_cast<float>(z - z0);
    const float c00 = Read<T>(j,x0,y0,z0)*(1.f-tx)+Read<T>(j,x1,y0,z0)*tx;
    const float c10 = Read<T>(j,x0,y1,z0)*(1.f-tx)+Read<T>(j,x1,y1,z0)*tx;
    const float c01 = Read<T>(j,x0,y0,z1)*(1.f-tx)+Read<T>(j,x1,y0,z1)*tx;
    const float c11 = Read<T>(j,x0,y1,z1)*(1.f-tx)+Read<T>(j,x1,y1,z1)*tx;
    return (c00*(1.f-ty)+c10*ty)*(1.f-tz)+(c01*(1.f-ty)+c11*ty)*tz;
}

template<class T>
__global__ void SliceKernel(Job j, void* output, std::size_t firstPixel, std::size_t count) {
    const std::size_t stride = static_cast<std::size_t>(gridDim.x) * blockDim.x;
    for (std::size_t local = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
         local < count; local += stride) {
        const auto i = firstPixel + local;
        const float du = (static_cast<float>(i % j.width) - (static_cast<float>(j.width)-1)*0.5f) * j.spacing;
        const float dv = (static_cast<float>(i / j.width) - (static_cast<float>(j.height)-1)*0.5f) * j.spacing;
        float result;
        if (j.samples == 1) {
            result = Sample<T>(j, {j.offset.x + du*j.u.x + dv*j.v.x,
                                   j.offset.y + du*j.u.y + dv*j.v.y,
                                   j.offset.z + du*j.u.z + dv*j.v.z});
        } else {
            float sum = 0.0f;
            float compensation = 0.0f;
            result = j.projection == SLICE_SLAB_MINIMUM ? CUDART_INF_F : -CUDART_INF_F;
            const float mid = (static_cast<float>(j.samples)-1)*0.5f;
            for (std::uint32_t k = 0; k < j.samples; ++k) {
                const float n = (static_cast<float>(k) - mid) * j.spacing;
                const float sample = Sample<T>(j, {(j.offset.x + n*j.normal.x) + du*j.u.x + dv*j.v.x,
                                                     (j.offset.y + n*j.normal.y) + du*j.u.y + dv*j.v.y,
                                                     (j.offset.z + n*j.normal.z) + du*j.u.z + dv*j.v.z});
                if (j.projection == SLICE_SLAB_MEAN) {
                    if (isfinite(sample) && isfinite(sum)) {
                        const float adjusted = sample - compensation;
                        const float next = sum + adjusted;
                        compensation = (next - sum) - adjusted;
                        sum = next;
                    } else {
                        sum += sample;
                        compensation = 0.0f;
                    }
                }
                else if (j.projection == SLICE_SLAB_MINIMUM ? sample < result : result < sample) result = sample;
            }
            if (j.projection == SLICE_SLAB_MEAN) result = sum / static_cast<float>(j.samples);
        }
        if (j.outputType == SLICE_SCALAR_FLOAT32) static_cast<float*>(output)[local] = result;
        else static_cast<std::uint16_t*>(output)[local] = !(result > 0.f) ? 0 :
            (result >= 65535.f ? 65535 : static_cast<std::uint16_t>(roundf(result)));
    }
}

template<class T>
cudaError_t Launch(Job& job, void* output, std::size_t firstPixel, std::size_t count, cudaStream_t stream) {
    const auto blocks = static_cast<unsigned>((count + 255) / 256);
    void* args[] = {&job, &output, &firstPixel, &count};
    return cudaLaunchKernel(reinterpret_cast<const void*>(SliceKernel<T>), blocks, 256, args, 0, stream);
}

cudaError_t LaunchTyped(Job& job, void* output, std::size_t first, std::size_t count, cudaStream_t stream) {
    switch (job.inputType) {
    case SLICE_SCALAR_UINT8: return Launch<std::uint8_t>(job, output, first, count, stream);
    case SLICE_SCALAR_INT8: return Launch<std::int8_t>(job, output, first, count, stream);
    case SLICE_SCALAR_UINT16: return Launch<std::uint16_t>(job, output, first, count, stream);
    case SLICE_SCALAR_INT16: return Launch<std::int16_t>(job, output, first, count, stream);
    case SLICE_SCALAR_UINT32: return Launch<std::uint32_t>(job, output, first, count, stream);
    case SLICE_SCALAR_INT32: return Launch<std::int32_t>(job, output, first, count, stream);
    case SLICE_SCALAR_FLOAT32: return Launch<float>(job, output, first, count, stream);
    case SLICE_SCALAR_FLOAT16: return Launch<__half>(job, output, first, count, stream);
    default: return cudaErrorInvalidValue;
    }
}

SliceStatus Map(cudaError_t status) noexcept {
    if (status == cudaSuccess) return SLICE_STATUS_OK;
    if (status == cudaErrorMemoryAllocation) return SLICE_STATUS_OUT_OF_MEMORY;
    return SLICE_STATUS_EXTRACT_FAILED;
}

SliceStatus UploadStatus(cudaError_t status) noexcept {
    switch (status) {
    case cudaErrorNoDevice:
    case cudaErrorInsufficientDriver:
    case cudaErrorSystemDriverMismatch:
    case cudaErrorCompatNotSupportedOnDevice:
    case cudaErrorDevicesUnavailable:
        return SLICE_STATUS_BACKEND_UNAVAILABLE;
    default:
        return Map(status);
    }
}

SliceStatus FindUploadDevice(int& ordinal) noexcept {
    int count = 0;
    auto status = cudaGetDeviceCount(&count);
    if (status != cudaSuccess) return UploadStatus(status);
    for (int index = 0; index < count; ++index) {
        int major = 0, minor = 0;
        status = cudaDeviceGetAttribute(&major, cudaDevAttrComputeCapabilityMajor, index);
        if (status != cudaSuccess) return UploadStatus(status);
        status = cudaDeviceGetAttribute(&minor, cudaDevAttrComputeCapabilityMinor, index);
        if (status != cudaSuccess) return UploadStatus(status);
        if (major > 7 || (major == 7 && minor >= 5)) {
            ordinal = index;
            return SLICE_STATUS_OK;
        }
    }
    return SLICE_STATUS_BACKEND_UNAVAILABLE;
}

} // namespace

bool Available() noexcept {
    int count = 0;
    return cudaGetDeviceCount(&count) == cudaSuccess && count > 0 && GetDriver().complete();
}

SliceStatus Bind(const SliceCudaSource& source, void*& context) noexcept {
    cudaPointerAttributes attributes{};
    // Query the memory domain first: unregistered Host addresses are not
    // CUDA allocations and must never reach the driver range query.
    if (cudaPointerGetAttributes(&attributes, source.devicePointer) != cudaSuccess ||
        attributes.type != cudaMemoryTypeDevice || attributes.device != source.deviceOrdinal)
        return SLICE_STATUS_SOURCE_MISMATCH;
    const auto& driver = GetDriver();
    const auto pointer = reinterpret_cast<CUdeviceptr>(source.devicePointer);
    CUcontext owner = nullptr;
    if (driver.attribute(&owner, CU_POINTER_ATTRIBUTE_CONTEXT, pointer) != CUDA_SUCCESS || !owner)
        return SLICE_STATUS_SOURCE_MISMATCH;
    int major = 0, minor = 0;
    if (cudaDeviceGetAttribute(&major, cudaDevAttrComputeCapabilityMajor, attributes.device) != cudaSuccess ||
        cudaDeviceGetAttribute(&minor, cudaDevAttrComputeCapabilityMinor, attributes.device) != cudaSuccess ||
        major < 7 || (major == 7 && minor < 5)) return SLICE_STATUS_BACKEND_UNAVAILABLE;
    CurrentContext current(driver, owner);
    if (!current) return SLICE_STATUS_SOURCE_MISMATCH;
    CUdeviceptr base = 0;
    std::size_t allocationBytes = 0;
    const auto rangeStatus = driver.range(&base, &allocationBytes, pointer);
    if (!current.Leave()) return SLICE_STATUS_INTERNAL_ERROR;
    if (rangeStatus != CUDA_SUCCESS || pointer < base || pointer - base >= allocationBytes)
        return SLICE_STATUS_SOURCE_MISMATCH;
    if (source.byteLength > allocationBytes - (pointer - base)) return SLICE_STATUS_BUFFER_TOO_SMALL;
    context = owner;
    return SLICE_STATUS_OK;
}

SliceStatus Upload(const void* host, std::size_t bytes, void*& allocation, void*& context, int& device) noexcept {
    allocation = nullptr;
    context = nullptr;
    device = -1;
    int ordinal = -1;
    const auto availability = FindUploadDevice(ordinal);
    if (availability != SLICE_STATUS_OK) return availability;

    const auto& driver = GetDriver();
    if (!driver.push || !driver.pop || !driver.getDevice || !driver.retainPrimary || !driver.releasePrimary)
        return SLICE_STATUS_BACKEND_UNAVAILABLE;
    CUdevice selected = -1;
    if (driver.getDevice(&selected, ordinal) != CUDA_SUCCESS) return SLICE_STATUS_EXTRACT_FAILED;
    CUcontext primary = nullptr;
    const auto retained = driver.retainPrimary(&primary, selected);
    if (retained != CUDA_SUCCESS)
        return retained == CUDA_ERROR_OUT_OF_MEMORY ? SLICE_STATUS_OUT_OF_MEMORY : SLICE_STATUS_EXTRACT_FAILED;
    CurrentContext current(driver, primary);
    if (!current) {
        driver.releasePrimary(selected);
        return SLICE_STATUS_EXTRACT_FAILED;
    }

    void* gpu = nullptr;
    cudaStream_t stream = nullptr;
    auto status = cudaMalloc(&gpu, bytes);
    if (status == cudaSuccess) status = cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking);
    if (status == cudaSuccess) {
        status = cudaMemcpyAsync(gpu, host, bytes, cudaMemcpyHostToDevice, stream);
        const auto drained = cudaStreamSynchronize(stream);
        if (status == cudaSuccess) status = drained;
    }
    if (stream) {
        const auto released = cudaStreamDestroy(stream);
        if (status == cudaSuccess) status = released;
    }
    if (status != cudaSuccess && gpu) {
        cudaFree(gpu);
        gpu = nullptr;
    }
    const bool restored = current.Leave();
    if (!restored || status != cudaSuccess) {
        ReleaseUpload(gpu, primary, selected);
        return restored ? UploadStatus(status) : SLICE_STATUS_INTERNAL_ERROR;
    }
    allocation = gpu;
    context = primary;
    device = selected;
    return SLICE_STATUS_OK;
}

void ReleaseUpload(void* allocation, void* context, int device) noexcept {
    const auto& driver = GetDriver();
    if (allocation) {
        CurrentContext current(driver, static_cast<CUcontext>(context));
        if (current) cudaFree(allocation);
    }
    driver.releasePrimary(device);
}

SliceStatus Extract(void* context, const Job& job, void* staging, std::size_t byteCount) noexcept {
    CurrentContext current(GetDriver(), static_cast<CUcontext>(context));
    if (!current) return SLICE_STATUS_EXTRACT_FAILED;
    cudaStream_t stream = nullptr;
    void* gpuPixels = nullptr;
    auto status = cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking);
    constexpr std::size_t scratchBytes = 4u << 20;
    const std::size_t pixelBytes = byteCount / job.pixels;
    std::size_t bandLimit = std::min(job.pixels, scratchBytes / pixelBytes);
    if (status == cudaSuccess) {
        for (;;) {
            status = cudaMalloc(&gpuPixels, bandLimit * pixelBytes);
            if (status != cudaErrorMemoryAllocation || bandLimit == 1) break;
            bandLimit /= 2;
        }
    }
    if (status == cudaSuccess) {
        const auto bandPixels = bandLimit >= job.width ? bandLimit / job.width * job.width : bandLimit;
        Job parameters = job;
        // Clear launch errors left from previous uses of this runtime instance.
        cudaGetLastError();
        for (std::size_t offset = 0; offset < job.pixels; offset += bandPixels) {
            const auto count = std::min(bandPixels, job.pixels - offset);
            status = LaunchTyped(parameters, gpuPixels, offset, count, stream);
            if (status != cudaSuccess) break;
            status = cudaMemcpyAsync(static_cast<unsigned char*>(staging) + offset * pixelBytes,
                                     gpuPixels, count * pixelBytes, cudaMemcpyDeviceToHost, stream);
            if (status != cudaSuccess) break;
        }
        // Always drain the private stream before freeing scratch/returning staging.
        const auto sync = cudaStreamSynchronize(stream);
        if (status == cudaSuccess) status = sync;
    }
    if (gpuPixels) {
        const auto released = cudaFree(gpuPixels);
        if (status == cudaSuccess) status = released;
    }
    if (stream) {
        const auto released = cudaStreamDestroy(stream);
        if (status == cudaSuccess) status = released;
    }
    if (!current.Leave()) return SLICE_STATUS_INTERNAL_ERROR;
    return Map(status);
}

} // namespace vg::slice_cuda
