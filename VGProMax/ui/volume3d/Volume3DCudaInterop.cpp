#include "Volume3DCudaInterop.h"

#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
#include <windows.h>
#include <cuda.h>

#include <QDebug>

#include <bit>
#include <cstddef>
#include <cstring>

namespace vg::volume3d::cuda {
namespace {

// Official SDK declarations supply the ABI; no runtime DLL is needed to run
// the Host path on a machine without an NVIDIA driver.
#define CUDA_FUNCTIONS(X) \
    X(init, cuInit) X(deviceGet, cuDeviceGet) X(uuid, cuDeviceGetUuid) X(luid, cuDeviceGetLuid) \
    X(pointerAttribute, cuPointerGetAttribute) X(addressRange, cuMemGetAddressRange) \
    X(pushContext, cuCtxPushCurrent) X(popContext, cuCtxPopCurrent) X(contextDevice, cuCtxGetDevice) \
    X(primaryContextRetain, cuDevicePrimaryCtxRetain) X(primaryContextRelease, cuDevicePrimaryCtxRelease) \
    X(hostRegister, cuMemHostRegister) X(hostUnregister, cuMemHostUnregister) X(hostGetDevicePointer, cuMemHostGetDevicePointer) \
    X(streamCreate, cuStreamCreate) X(streamSync, cuStreamSynchronize) X(streamDestroy, cuStreamDestroy) \
    X(hostAlloc, cuMemHostAlloc) X(hostFree, cuMemFreeHost) X(copyDtoH, cuMemcpyDtoHAsync) X(copyHtoD, cuMemcpyHtoD_v2) \
    X(importMemory, cuImportExternalMemory) X(destroyMemory, cuDestroyExternalMemory) X(memoryFree, cuMemFree) \
    X(mapBuffer, cuExternalMemoryGetMappedBuffer) \
    X(importSemaphore, cuImportExternalSemaphore) X(destroySemaphore, cuDestroyExternalSemaphore) \
    X(mapArray, cuExternalMemoryGetMappedMipmappedArray) X(getArray, cuMipmappedArrayGetLevel) \
    X(destroyArray, cuMipmappedArrayDestroy) X(wait, cuWaitExternalSemaphoresAsync) \
    X(signal, cuSignalExternalSemaphoresAsync) X(copy3d, cuMemcpy3DAsync)

#define CUDA_STRING_IMPL(symbol) #symbol
#define CUDA_STRING(symbol) CUDA_STRING_IMPL(symbol)

struct Driver {
    HMODULE library = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    bool available = false;
#define CUDA_DECLARE(name, symbol) decltype(&::symbol) name = nullptr;
    CUDA_FUNCTIONS(CUDA_DECLARE)
#undef CUDA_DECLARE

    Driver() noexcept {
        if (!library)
            return;
        available = true;
#define CUDA_RESOLVE(name, symbol) \
        name = std::bit_cast<decltype(name)>(GetProcAddress(library, CUDA_STRING(symbol))); \
        available = available && name;
        CUDA_FUNCTIONS(CUDA_RESOLVE)
#undef CUDA_RESOLVE
    }

    ~Driver() { if (library) FreeLibrary(library); }
};
#undef CUDA_FUNCTIONS
#undef CUDA_STRING
#undef CUDA_STRING_IMPL

const Driver& driver() noexcept {
    static const Driver functions;
    return functions;
}

bool check(CUresult result, const char* where) noexcept {
    if (result == CUDA_SUCCESS)
        return true;
    qWarning("Volume3DCanvas: %s (CUDA driver result %d).", where, static_cast<int>(result));
    return false;
}

class ContextScope {
public:
    explicit ContextScope(CUcontext context) noexcept
        : pushed_(check(driver().pushContext(context), "push volume allocation context")) {}
    ~ContextScope() {
        if (pushed_) {
            CUcontext ignored = nullptr;
            check(driver().popContext(&ignored), "restore previous CUDA context");
        }
    }
    explicit operator bool() const noexcept { return pushed_; }
private:
    bool pushed_;
};

class VolumeHostReadback final : public HostReadback {
public:
    explicit VolumeHostReadback(const app::CudaVolumeView& view) noexcept : view_(view) {}

    ~VolumeHostReadback() override {
        if (!buffer_ && !stream_) return;
        const ContextScope scope(static_cast<CUcontext>(view_.context));
        if (!scope) return;
        if (stream_) {
            check(driver().streamSync(stream_), "join volume save readback");
            check(driver().streamDestroy(stream_), "destroy volume save stream");
        }
        if (buffer_) check(driver().hostFree(buffer_), "free volume save buffer");
    }

    bool initialize(std::size_t capacity) noexcept {
        if (!driver().available || !view_.context || !view_.deviceAddress || !capacity) return false;
        const ContextScope scope(static_cast<CUcontext>(view_.context));
        if (!scope) return false;
        capacity_ = capacity;
        return check(driver().hostAlloc(&buffer_, capacity_, 0), "allocate volume save buffer") &&
               check(driver().streamCreate(&stream_, CU_STREAM_NON_BLOCKING), "create volume save stream");
    }

    const char* data() const noexcept override { return static_cast<const char*>(buffer_); }

    bool copy(std::uint64_t offset, std::size_t byteLength) noexcept override {
        if (offset > view_.byteLength || byteLength > view_.byteLength - offset ||
            byteLength > capacity_) return false;
        const ContextScope scope(static_cast<CUcontext>(view_.context));
        if (!scope) return false;
        const bool copied = check(driver().copyDtoH(buffer_,
            static_cast<CUdeviceptr>(view_.deviceAddress + offset), byteLength, stream_), "read volume save chunk");
        const bool joined = check(driver().streamSync(stream_), "wait for volume save chunk");
        return copied && joined;
    }

private:
    app::CudaVolumeView view_;
    void* buffer_ = nullptr;
    CUstream stream_ = nullptr;
    std::size_t capacity_ = 0;
};

class BufferImportMapping final : public BufferMapping {
public:
    BufferImportMapping(CUcontext context, bool ownsPrimaryContext) noexcept
        : context_(context), ownsPrimaryContext_(ownsPrimaryContext) {}

    ~BufferImportMapping() override {
        drain();
        if (!context_) return;
        const auto& d = driver();
        {
            const ContextScope scope(context_);
            if (!scope)
                return;
            if (stream_) check(d.streamDestroy(stream_), "destroy shared volume CUDA stream");
            if (devicePointer_ && memory_) check(d.memoryFree(devicePointer_), "unmap shared Vulkan volume buffer");
            if (ready_) check(d.destroySemaphore(ready_), "destroy imported CUDA ready semaphore");
            if (writable_) check(d.destroySemaphore(writable_), "destroy imported Vulkan release semaphore");
            if (memory_) check(d.destroyMemory(memory_), "destroy imported shared volume buffer");
            if (hostRegistered_) check(d.hostUnregister(host_), "unregister shared system-memory volume");
        }
        if (ownsPrimaryContext_) check(d.primaryContextRelease(device_), "release shared volume CUDA context");
    }

    bool importDevice(int ordinal, void* memoryHandle, std::uint64_t allocationBytes,
                      void* writableSemaphoreHandle, void* readySemaphoreHandle) noexcept {
        if (!initializeContext(ordinal) || !memoryHandle || !allocationBytes ||
            !writableSemaphoreHandle || !readySemaphoreHandle)
            return false;
        const auto& d = driver();
        const ContextScope scope(context_);
        if (!scope)
            return false;
        CUDA_EXTERNAL_MEMORY_HANDLE_DESC memoryDesc{};
        memoryDesc.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32;
        memoryDesc.handle.win32.handle = memoryHandle;
        memoryDesc.size = allocationBytes;
        memoryDesc.flags = CUDA_EXTERNAL_MEMORY_DEDICATED;
        if (!check(d.importMemory(&memory_, &memoryDesc), "import shared Vulkan volume buffer"))
            return false;
        if (!importSemaphore(writableSemaphoreHandle, &writable_, "import Vulkan volume release semaphore") ||
            !importSemaphore(readySemaphoreHandle, &ready_, "import CUDA volume ready semaphore"))
            return false;
        return mapImportedBuffer(allocationBytes) &&
               check(d.streamCreate(&stream_, CU_STREAM_NON_BLOCKING), "create shared volume CUDA stream");
    }

    bool registerHost(int ordinal, void* host, std::uint64_t byteLength, void* writableSemaphoreHandle,
                      void* readySemaphoreHandle) noexcept {
        if (!initializeContext(ordinal) || !host || !byteLength || !writableSemaphoreHandle || !readySemaphoreHandle ||
            byteLength > static_cast<std::uint64_t>(static_cast<std::size_t>(-1)))
            return false;
        const auto& d = driver();
        const ContextScope scope(context_);
        if (!scope)
            return false;
        if (!check(d.hostRegister(host, static_cast<std::size_t>(byteLength),
                                  CU_MEMHOSTREGISTER_DEVICEMAP | CU_MEMHOSTREGISTER_PORTABLE),
                    "register shared system-memory volume with CUDA"))
            return false;
        hostRegistered_ = true;
        host_ = host;
        if (!importSemaphore(writableSemaphoreHandle, &writable_, "import Vulkan volume release semaphore") ||
            !importSemaphore(readySemaphoreHandle, &ready_, "import CUDA volume ready semaphore"))
            return false;
        return check(d.hostGetDevicePointer(&devicePointer_, host, 0),
                     "map shared system-memory volume into CUDA") &&
               check(d.streamCreate(&stream_, CU_STREAM_NON_BLOCKING), "create shared volume CUDA stream");
    }

    void* devicePointer() const noexcept override {
        return reinterpret_cast<void*>(static_cast<std::uintptr_t>(devicePointer_));
    }
    void* hostPointer() const noexcept override { return host_; }
    void* context() const noexcept override { return context_; }

    bool drain() noexcept override {
        if (!stream_ || !context_) return true;
        const ContextScope scope(context_);
        return scope && check(driver().streamSync(stream_), "drain shared volume CUDA stream");
    }

    bool waitWritable() noexcept override {
        if (!stream_ || !context_)
            return false;
        const ContextScope scope(context_);
        if (!scope)
            return false;
        if (writable_) {
            CUDA_EXTERNAL_SEMAPHORE_WAIT_PARAMS params{};
            if (!check(driver().wait(&writable_, &params, 1, stream_), "wait for Vulkan shared volume release"))
                return false;
        }
        return check(driver().streamSync(stream_), "join shared volume writable wait");
    }

    bool signalReady() noexcept override {
        if (!stream_ || !ready_ || !context_)
            return false;
        const ContextScope scope(context_);
        if (!scope)
            return false;
        CUDA_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS params{};
        return check(driver().signal(&ready_, &params, 1, stream_), "signal shared volume ready") &&
               check(driver().streamSync(stream_), "join shared volume ready signal");
    }

private:
    bool mapImportedBuffer(std::uint64_t bytes) noexcept {
        CUDA_EXTERNAL_MEMORY_BUFFER_DESC bufferDesc{};
        bufferDesc.size = bytes;
        return check(driver().mapBuffer(&devicePointer_, memory_, &bufferDesc),
                     "map shared Vulkan volume buffer");
    }

    bool initializeContext(int ordinal) noexcept {
        const auto& d = driver();
        CUdevice device = -1;
        if (ordinal < 0 || !d.available || !check(d.init(0), "initialize CUDA driver") ||
            !check(d.deviceGet(&device, ordinal), "select shared volume CUDA device") ||
            !check(d.primaryContextRetain(&context_, device), "retain shared volume CUDA context"))
            return false;
        device_ = device;
        ownsPrimaryContext_ = true;
        return true;
    }

    bool importSemaphore(void* handle, CUexternalSemaphore* semaphore, const char* operation) noexcept {
        CUDA_EXTERNAL_SEMAPHORE_HANDLE_DESC desc{};
        desc.type = CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32;
        desc.handle.win32.handle = handle;
        return check(driver().importSemaphore(semaphore, &desc), operation);
    }

    CUcontext context_ = nullptr;
    CUdevice device_ = -1;
    CUdeviceptr devicePointer_ = 0;
    CUexternalMemory memory_ = nullptr;
    CUexternalSemaphore writable_ = nullptr;
    CUexternalSemaphore ready_ = nullptr;
    CUstream stream_ = nullptr;
    void* host_ = nullptr;
    bool hostRegistered_ = false;
    bool ownsPrimaryContext_ = false;
};

class ImageTransfer final : public Transfer {
public:
    explicit ImageTransfer(app::CudaVolumeRef source) : owner_(source) {}

    ~ImageTransfer() override {
        // The renderer must not destroy a transfer that couldn't prove drain.
        Q_ASSERT(!pending_);
        if (!stream_ && !mapped_ && !ready_ && !released_ && !memory_)
            return;
        const auto& d = driver();
        const ContextScope scope(context());
        if (!scope)
            return; // Context lost/unavailable; driver owns further teardown.
        if (stream_) check(d.streamDestroy(stream_), "destroy volume CUDA stream");
        if (mapped_) check(d.destroyArray(mapped_), "unmap imported volume image");
        if (ready_) check(d.destroySemaphore(ready_), "destroy imported ready semaphore");
        if (released_) check(d.destroySemaphore(released_), "destroy imported release semaphore");
        if (memory_) check(d.destroyMemory(memory_), "destroy imported volume memory");
    }

    bool open(void* memory, void* released, void* ready, std::uint64_t allocationBytes) noexcept {
        const auto& d = driver();
        const auto& view = *owner_.view();
        const auto address = static_cast<CUdeviceptr>(view.deviceAddress);
        const ContextScope scope(context());
        if (!scope)
            return false;
        CUcontext sourceContext = nullptr;
        CUdevice ordinal = -1;
        unsigned type = 0, managed = 0;
        CUdeviceptr base = 0;
        std::size_t bytes = 0;
        if (!check(d.contextDevice(&ordinal), "read CUDA context device") || ordinal != view.deviceOrdinal ||
            !check(d.pointerAttribute(&sourceContext, CU_POINTER_ATTRIBUTE_CONTEXT, address), "read CUDA source context") ||
            sourceContext != context() ||
            !check(d.pointerAttribute(&type, CU_POINTER_ATTRIBUTE_MEMORY_TYPE, address), "read CUDA source type") ||
            type != CU_MEMORYTYPE_DEVICE ||
            !check(d.pointerAttribute(&managed, CU_POINTER_ATTRIBUTE_IS_MANAGED, address), "check CUDA source ownership") ||
            managed || !check(d.addressRange(&base, &bytes, address), "query CUDA volume allocation range") ||
            address < base || address - base >= bytes || view.byteLength > bytes - (address - base))
            return false;

        CUDA_EXTERNAL_MEMORY_HANDLE_DESC desc{};
        desc.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32;
        desc.handle.win32.handle = memory;
        desc.size = allocationBytes;
        desc.flags = CUDA_EXTERNAL_MEMORY_DEDICATED;
        if (!check(d.importMemory(&memory_, &desc), "import Vulkan volume image in CUDA"))
            return false;

        CUDA_EXTERNAL_MEMORY_MIPMAPPED_ARRAY_DESC array{};
        const auto dims = view.geometry.sizeXYZ;
        array.arrayDesc.Width = dims[0];
        array.arrayDesc.Height = dims[1];
        array.arrayDesc.Depth = dims[2];
        array.arrayDesc.Format = view.scalarType == vg::imaging::ScalarType::Float16 ? CU_AD_FORMAT_HALF
            : view.scalarType == vg::imaging::ScalarType::UInt16 ? CU_AD_FORMAT_UNSIGNED_INT16
                                                                 : CU_AD_FORMAT_FLOAT;
        array.arrayDesc.NumChannels = 1;
        array.numLevels = 1;
        if (!check(d.mapArray(&mapped_, memory_, &array), "map imported CUDA volume array") ||
            !check(d.getArray(&array_, mapped_, 0), "get CUDA volume array mip level"))
            return false;

        CUDA_EXTERNAL_SEMAPHORE_HANDLE_DESC signal{};
        signal.type = CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32;
        signal.handle.win32.handle = released;
        if (!check(d.importSemaphore(&released_, &signal), "import Vulkan release semaphore"))
            return false;
        signal.handle.win32.handle = ready;
        return check(d.importSemaphore(&ready_, &signal), "import CUDA ready semaphore") &&
               check(d.streamCreate(&stream_, CU_STREAM_NON_BLOCKING), "create private CUDA upload stream");
    }

    Result copy(std::stop_token stop) noexcept override {
        if (stop.stop_requested())
            return Result::Cancelled;
        const auto& d = driver();
        const ContextScope scope(context());
        if (!scope)
            return Result::Failed;

        const auto& view = *owner_.view();
        const auto dims = view.geometry.sizeXYZ;
        const std::size_t scalarBytes = vg::imaging::ScalarTypeSize(view.scalarType);
        CUDA_MEMCPY3D copy{};
        copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
        copy.srcDevice = static_cast<CUdeviceptr>(view.deviceAddress);
        copy.srcPitch = static_cast<std::size_t>(dims[0]) * scalarBytes;
        copy.srcHeight = dims[1];
        copy.dstMemoryType = CU_MEMORYTYPE_ARRAY;
        copy.dstArray = array_;
        copy.WidthInBytes = copy.srcPitch;
        copy.Height = dims[1];
        copy.Depth = dims[2];

        CUDA_EXTERNAL_SEMAPHORE_WAIT_PARAMS wait{};
        CUDA_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS signal{};
        // Vulkan has already joined the release submit. No wait can be left
        // pending on an unsignalled Vulkan semaphore on a cancellation path.
        pending_ = true;
        const bool issued = check(d.wait(&released_, &wait, 1, stream_), "wait for Vulkan image release") &&
                            check(d.copy3d(&copy, stream_), "copy resident CUDA volume to Vulkan image");
        const bool signalled = issued && !stop.stop_requested() &&
                               check(d.signal(&ready_, &signal, 1, stream_), "signal CUDA image ready");
        if (!join())
            return Result::Failed;
        if (stop.stop_requested())
            return Result::Cancelled;
        return signalled ? Result::Ready : Result::Failed;
    }

    bool drain() noexcept override {
        if (!pending_)
            return true;
        const ContextScope scope(context());
        return scope && join();
    }

private:
    CUcontext context() const noexcept { return static_cast<CUcontext>(owner_.view()->context); }

    bool join() noexcept {
        if (check(driver().streamSync(stream_), "join CUDA volume upload")) {
            pending_ = false;
            return true;
        }
        // An unfamiliar asynchronous failure is not proof that a transfer is
        // done. The renderer keeps the imports and the allocation owner pinned.
        return false;
    }

    app::CudaVolumeRef owner_;
    CUexternalMemory memory_ = nullptr;
    CUexternalSemaphore released_ = nullptr;
    CUexternalSemaphore ready_ = nullptr;
    CUmipmappedArray mapped_ = nullptr;
    CUarray array_ = nullptr;
    CUstream stream_ = nullptr;
    bool pending_ = false;
};

} // namespace

bool deviceId(int ordinal, DeviceId& id) noexcept {
    const auto& d = driver();
    CUdevice device;
    CUuuid uuid{};
    if (ordinal < 0 || !d.available || d.init(0) != CUDA_SUCCESS || d.deviceGet(&device, ordinal) != CUDA_SUCCESS ||
        d.uuid(&uuid, device) != CUDA_SUCCESS || d.luid(id.luid.data(), &id.nodeMask, device) != CUDA_SUCCESS)
        return false;
    static_assert(sizeof(uuid.bytes) == std::tuple_size_v<decltype(id.uuid)>);
    std::memcpy(id.uuid.data(), uuid.bytes, sizeof(uuid.bytes));
    return id.nodeMask != 0 && (id.nodeMask & (id.nodeMask - 1)) == 0;
}

std::unique_ptr<HostReadback> createHostReadback(app::CudaVolumeRef volume, std::size_t capacity) {
    if (!volume) return {};
    auto readback = std::make_unique<VolumeHostReadback>(*volume.view());
    if (!readback->initialize(capacity)) return {};
    return readback;
}

std::unique_ptr<BufferMapping> importBuffer(int ordinal, void* memoryHandle, std::uint64_t allocationBytes,
                                            void* writableSemaphoreHandle, void* readySemaphoreHandle) {
    auto mapping = std::make_unique<BufferImportMapping>(nullptr, false);
    if (!mapping->importDevice(ordinal, memoryHandle, allocationBytes, writableSemaphoreHandle, readySemaphoreHandle))
        return {};
    return mapping;
}

std::unique_ptr<BufferMapping> registerHostBuffer(int ordinal, void* hostPointer, std::uint64_t byteLength,
                                                  void* writableSemaphoreHandle, void* readySemaphoreHandle) {
    auto mapping = std::make_unique<BufferImportMapping>(nullptr, false);
    if (!mapping->registerHost(ordinal, hostPointer, byteLength,
                               writableSemaphoreHandle, readySemaphoreHandle))
        return {};
    return mapping;
}

std::unique_ptr<Transfer> importImage(app::CudaVolumeRef volume, void* memory, void* released,
                                      void* ready, std::uint64_t allocationBytes) {
    auto transfer = std::make_unique<ImageTransfer>(volume);
    if (!transfer->open(memory, released, ready, allocationBytes))
        return {};
    return transfer;
}

bool uploadSharedHost(app::SharedVolumeOutput& output, const void* host, std::uint64_t byteLength) noexcept {
    if (!host || !output.devicePointer || byteLength == 0 || byteLength > output.byteLength)
        return false;
    bool copied = false;
    if (output.systemMemory) {
        if (!output.hostPointer)
            return false;
        std::memcpy(output.hostPointer, host, static_cast<std::size_t>(byteLength));
        copied = true;
    } else {
        const ContextScope scope(static_cast<CUcontext>(output.context));
        if (!scope)
            return false;
        copied = check(driver().copyHtoD(
                           static_cast<CUdeviceptr>(reinterpret_cast<std::uintptr_t>(output.devicePointer)),
                           host, static_cast<std::size_t>(byteLength)),
                       "copy host volume into shared CUDA buffer");
    }
    if (!copied)
        return false;
    try {
        return output.signalReady && output.signalReady();
    } catch (...) {
        return false;
    }
}

} // namespace vg::volume3d::cuda
#endif
