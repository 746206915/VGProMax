#pragma once

#include "../../app/CudaVolume.h"

#include <array>
#include <cstdint>
#include <memory>
#include <stop_token>

#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
namespace vg::volume3d::cuda {

struct DeviceId {
    std::array<char, 16> uuid{};
    std::array<char, 8> luid{};
    unsigned nodeMask = 0;
};

bool deviceId(int ordinal, DeviceId& id) noexcept;

// Borrows a completed volume and owns only a bounded pinned host buffer and
// a private nonblocking stream. Create, copy and destroy on the saving thread.
class HostReadback {
public:
    virtual ~HostReadback() = default;
    virtual const char* data() const noexcept = 0;
    virtual bool copy(std::uint64_t offset, std::size_t byteLength) noexcept = 0;
};

std::unique_ptr<HostReadback> createHostReadback(app::CudaVolumeRef volume, std::size_t capacity);

class BufferMapping {
public:
    virtual ~BufferMapping() = default;
    virtual void* devicePointer() const noexcept = 0;
    virtual void* hostPointer() const noexcept = 0;
    virtual void* context() const noexcept = 0;
    virtual bool drain() noexcept = 0;
    virtual bool waitWritable() noexcept = 0;
    virtual bool signalReady() noexcept = 0;
};

std::unique_ptr<BufferMapping> importBuffer(int ordinal, void* memoryHandle, std::uint64_t allocationBytes,
                                            void* writableSemaphoreHandle, void* readySemaphoreHandle);
std::unique_ptr<BufferMapping> registerHostBuffer(int ordinal, void* hostPointer, std::uint64_t byteLength,
                                                  void* writableSemaphoreHandle, void* readySemaphoreHandle);

bool createSharedBuffer(int ordinal, std::uint64_t byteLength, bool permitSystemMemory,
                        app::SharedVolumeOutput& output) noexcept;
void destroySharedBuffer(app::SharedVolumeOutput& output) noexcept;

// Copy host voxels into a freshly created shared output and signal the Vulkan
// ready semaphore. Synchronous; call on the thread that created `output`.
bool uploadSharedHost(app::SharedVolumeOutput& output, const void* host, std::uint64_t byteLength) noexcept;

// The caller owns the three NT handles. The imported image is never backed by
// Host staging. Retain this transfer (and its CUDA owner) until drain succeeds.
class Transfer {
public:
    virtual ~Transfer() = default;
    enum class Result { Ready, Cancelled, Failed };
    virtual Result copy(std::stop_token stop) noexcept = 0;
    virtual bool drain() noexcept = 0;
};

std::unique_ptr<Transfer> importImage(app::CudaVolumeRef volume,
    void* memory, void* released, void* ready, std::uint64_t allocationBytes);

} // namespace vg::volume3d::cuda
#endif
