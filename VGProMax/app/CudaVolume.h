#pragma once

#include "../imaging/ScalarType.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

class ReconTask;

namespace vg::app {

// A single owner destroys a resource after every GPU/CPU borrower has stopped.
// This base only erases its concrete CUDA/Vulkan cleanup type; it never counts
// or shares ownership.
struct VolumeResource {
    virtual ~VolumeResource() = default;
};

struct VolumeGeometry {
    std::array<std::uint32_t, 3> sizeXYZ{};
    std::array<double, 3> spacingMm{};
    std::array<double, 3> centerMm{};
    std::array<double, 3> axisX{};
    std::array<double, 3> axisY{};
    std::array<double, 3> axisZ{};
};

struct CudaVolumeView {
    VolumeGeometry geometry;
    vg::imaging::ScalarType scalarType = vg::imaging::ScalarType::Float32;
    std::uint64_t deviceAddress = 0; // Borrowed linear CUDA allocation, X fastest.
    std::uint64_t hostAddress = 0;
    std::uint64_t vulkanDeviceAddress = 0;
    std::uint64_t vulkanReadySemaphore = 0;
    std::uint64_t byteLength = 0;
    int deviceOrdinal = -1;
    bool systemMemory = false;
    void* context = nullptr; // The actual allocation's borrowed CUcontext.
    VolumeResource* sharedStorage = nullptr; // Borrowed from the owning resident volume.
};

struct SharedVolumeOutput {
    void* devicePointer = nullptr;
    void* hostPointer = nullptr;
    std::uint64_t vulkanDeviceAddress = 0;
    std::uint64_t vulkanReadySemaphore = 0;
    std::uint64_t byteLength = 0;
    int deviceOrdinal = -1;
    void* context = nullptr;
    void* cudaReleaseSemaphoreHandle = nullptr;
    void* cudaReadySemaphoreHandle = nullptr;
    bool systemMemory = false;
    std::function<bool()> waitWritable;
    std::function<bool()> signalReady;
    std::unique_ptr<VolumeResource> owner;

    explicit operator bool() const noexcept { return devicePointer && owner; }
    void reset() noexcept { *this = {}; }
};

struct ResidentVolume : VolumeResource {
    CudaVolumeView view;
    std::unique_ptr<VolumeResource> storage;
};

class CudaVolumeRef;

// Move-only ownership, transferred from the worker result to VolumeDisplay.
// Its consumers borrow CudaVolumeRef and are drained before reset/destruction.
class CudaVolume final {
public:
    CudaVolume() noexcept = default;
    CudaVolume(CudaVolume&&) noexcept = default;
    CudaVolume& operator=(CudaVolume&&) noexcept = default;
    CudaVolume(const CudaVolume&) = delete;
    CudaVolume& operator=(const CudaVolume&) = delete;
    explicit operator bool() const noexcept { return owner_ != nullptr; }
    const CudaVolumeView* view() const & noexcept { return owner_ ? &owner_->view : nullptr; }
    const CudaVolumeView* view() const && = delete;
    void reset() noexcept { owner_.reset(); }

    // Wrap an already-populated CUDA/Vulkan shared buffer into an owning volume.
    // Used for imported Host volumes so MPR slicing and the 3D view share one
    // device allocation instead of uploading the voxels twice.
    static CudaVolume FromSharedOutput(SharedVolumeOutput output, const VolumeGeometry& geometry,
                                       vg::imaging::ScalarType scalarType, std::uint64_t byteLength) {
        auto resident = std::make_unique<ResidentVolume>();
        auto& view = resident->view;
        view.geometry = geometry;
        view.scalarType = scalarType;
        view.deviceAddress = reinterpret_cast<std::uintptr_t>(output.devicePointer);
        view.byteLength = byteLength;
        view.vulkanDeviceAddress = output.vulkanDeviceAddress;
        view.vulkanReadySemaphore = output.vulkanReadySemaphore;
        view.hostAddress = reinterpret_cast<std::uintptr_t>(output.hostPointer);
        view.systemMemory = output.systemMemory;
        view.deviceOrdinal = output.deviceOrdinal;
        view.context = output.context;
        resident->storage = std::move(output.owner);
        view.sharedStorage = resident->storage.get();
        return CudaVolume(std::move(resident));
    }

private:
    friend class ::ReconTask;
    explicit CudaVolume(std::unique_ptr<ResidentVolume> owner) noexcept : owner_(std::move(owner)) {}
    std::unique_ptr<ResidentVolume> owner_;
};

// Explicitly non-owning. The display coordinator owns the allocation and must
// retire Slice sessions and the renderer before releasing that owner.
class CudaVolumeRef final {
public:
    CudaVolumeRef() noexcept = default;
    CudaVolumeRef(const CudaVolume& volume) noexcept : view_(volume.view()) {}
    explicit operator bool() const noexcept { return view_ != nullptr; }
    const CudaVolumeView* view() const noexcept { return view_; }
    void reset() noexcept { view_ = nullptr; }
private:
    const CudaVolumeView* view_ = nullptr;
};

} // namespace vg::app
