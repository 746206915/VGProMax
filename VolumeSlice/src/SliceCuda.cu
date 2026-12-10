#include "SliceCuda.h"

#include <cuda.h>
#include <cuda_fp16.h>
#include <cuda_runtime.h>
#include <math_constants.h>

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

__device__ double Dot(Vec3 a, Vec3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }

template<class T>
__device__ float Sample(const Job& j, Vec3 point) {
    const double mx = static_cast<double>(j.sizeX - 1), my = static_cast<double>(j.sizeY - 1),
                 mz = static_cast<double>(j.sizeZ - 1);
    const double x = Dot(point, j.axisX) / j.voxelSpacing.x + mx * 0.5;
    const double y = Dot(point, j.axisY) / j.voxelSpacing.y + my * 0.5;
    const double z = Dot(point, j.axisZ) / j.voxelSpacing.z + mz * 0.5;
    if (x < 0.0 || y < 0.0 || z < 0.0 || x > mx || y > my || z > mz) return 0.f;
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
__global__ void SliceKernel(Job j, void* output) {
    const std::size_t stride = static_cast<std::size_t>(gridDim.x) * blockDim.x;
    for (std::size_t i = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
         i < j.pixels; i += stride) {
        const double du = (static_cast<double>(i % j.width) - (static_cast<double>(j.width)-1)*0.5) * j.spacing;
        const double dv = (static_cast<double>(i / j.width) - (static_cast<double>(j.height)-1)*0.5) * j.spacing;
        float result;
        if (j.samples == 1) {
            result = Sample<T>(j, {j.offset.x + du*j.u.x + dv*j.v.x,
                                   j.offset.y + du*j.u.y + dv*j.v.y,
                                   j.offset.z + du*j.u.z + dv*j.v.z});
        } else {
            double sum = 0.0;
            result = j.projection == SLICE_SLAB_MINIMUM ? CUDART_INF_F : -CUDART_INF_F;
            const double mid = (static_cast<double>(j.samples)-1)*0.5;
            for (std::uint32_t k = 0; k < j.samples; ++k) {
                const double n = (static_cast<double>(k) - mid) * j.spacing;
                const float sample = Sample<T>(j, {(j.offset.x + n*j.normal.x) + du*j.u.x + dv*j.v.x,
                                                     (j.offset.y + n*j.normal.y) + du*j.u.y + dv*j.v.y,
                                                     (j.offset.z + n*j.normal.z) + du*j.u.z + dv*j.v.z});
                if (j.projection == SLICE_SLAB_MEAN) sum += sample;
                else if (j.projection == SLICE_SLAB_MINIMUM ? sample < result : result < sample) result = sample;
            }
            if (j.projection == SLICE_SLAB_MEAN) result = static_cast<float>(sum / j.samples);
        }
        if (j.outputType == SLICE_SCALAR_FLOAT32) static_cast<float*>(output)[i] = result;
        else static_cast<std::uint16_t*>(output)[i] = !(result > 0.f) ? 0 :
            (result >= 65535.f ? 65535 : static_cast<std::uint16_t>(roundf(result)));
    }
}

template<class T>
cudaError_t Launch(Job& job, void* output, cudaStream_t stream, unsigned blocks) {
    void* args[] = {&job, &output};
    return cudaLaunchKernel(reinterpret_cast<const void*>(SliceKernel<T>), blocks, 256, args, 0, stream);
}

cudaError_t LaunchTyped(Job& job, void* output, cudaStream_t stream) {
    const auto count = (job.pixels + 255) / 256;
    const auto blocks = static_cast<unsigned>(count < 65535 ? count : 65535);
    switch (job.inputType) {
    case SLICE_SCALAR_UINT8: return Launch<std::uint8_t>(job, output, stream, blocks);
    case SLICE_SCALAR_INT8: return Launch<std::int8_t>(job, output, stream, blocks);
    case SLICE_SCALAR_UINT16: return Launch<std::uint16_t>(job, output, stream, blocks);
    case SLICE_SCALAR_INT16: return Launch<std::int16_t>(job, output, stream, blocks);
    case SLICE_SCALAR_UINT32: return Launch<std::uint32_t>(job, output, stream, blocks);
    case SLICE_SCALAR_INT32: return Launch<std::int32_t>(job, output, stream, blocks);
    case SLICE_SCALAR_FLOAT32: return Launch<float>(job, output, stream, blocks);
    case SLICE_SCALAR_FLOAT16: return Launch<__half>(job, output, stream, blocks);
    default: return cudaErrorInvalidValue;
    }
}

SliceStatus Map(cudaError_t status) noexcept {
    if (status == cudaSuccess) return SLICE_STATUS_OK;
    if (status == cudaErrorMemoryAllocation) return SLICE_STATUS_OUT_OF_MEMORY;
    return SLICE_STATUS_EXTRACT_FAILED;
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

SliceStatus Extract(void* context, const Job& job, void* staging, std::size_t byteCount) noexcept {
    CurrentContext current(GetDriver(), static_cast<CUcontext>(context));
    if (!current) return SLICE_STATUS_EXTRACT_FAILED;
    cudaStream_t stream = nullptr;
    void* gpuPixels = nullptr;
    auto status = cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking);
    if (status == cudaSuccess) status = cudaMalloc(&gpuPixels, byteCount);
    if (status == cudaSuccess) {
        Job parameters = job;
        // Clear launch errors left from previous uses of this runtime instance.
        cudaGetLastError();
        status = LaunchTyped(parameters, gpuPixels, stream);
        if (status == cudaSuccess)
            status = cudaMemcpyAsync(staging, gpuPixels, byteCount, cudaMemcpyDeviceToHost, stream);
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
