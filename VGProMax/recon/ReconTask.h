#pragma once

#include "ReconApi.h"
#include "../app/CudaVolume.h"
#include "../imaging/ScalarType.h"

#include <cstddef>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace vg::app {
class AppProjectionInput;
}

// Type-erased unique ownership for a host result buffer. ReconTask does not
// need to know the concrete buffer type; the producer supplies its deleter
// and the consumer releases it exactly once after copying/moving the bytes.
class ReconOwnedBuffer final {
public:
    using Deleter = void(*)(void*) noexcept;

    ReconOwnedBuffer() noexcept = default;
    ReconOwnedBuffer(const ReconOwnedBuffer&) = delete;
    ReconOwnedBuffer& operator=(const ReconOwnedBuffer&) = delete;
    ReconOwnedBuffer(ReconOwnedBuffer&& other) noexcept
        : pointer_(std::exchange(other.pointer_, nullptr)), deleter_(std::exchange(other.deleter_, nullptr)) {}
    ReconOwnedBuffer& operator=(ReconOwnedBuffer&& other) noexcept {
        if (this != &other) {
            reset();
            pointer_ = std::exchange(other.pointer_, nullptr);
            deleter_ = std::exchange(other.deleter_, nullptr);
        }
        return *this;
    }
    ~ReconOwnedBuffer() { reset(); }

    explicit operator bool() const noexcept { return pointer_ != nullptr; }
    void* get() const noexcept { return pointer_; }
    void reset() noexcept {
        if (pointer_ && deleter_) deleter_(pointer_);
        pointer_ = nullptr;
        deleter_ = nullptr;
    }

    template<typename T>
    static ReconOwnedBuffer from(std::unique_ptr<T> value) noexcept {
        ReconOwnedBuffer result;
        result.pointer_ = value.release();
        result.deleter_ = [](void* pointer) noexcept { delete static_cast<T*>(pointer); };
        return result;
    }

private:
    void* pointer_ = nullptr;
    Deleter deleter_ = nullptr;
};

class ReconTask final {
public:
    enum class State {
        Idle,
        Running,
        Succeeded,
        Failed,
        Cancelled
    };

    struct WritableOutput {
        ReconOwnedBuffer owner;
        void* data = nullptr;
        std::size_t byteCount = 0;
    };
    using OutputAllocator = std::function<WritableOutput(std::size_t byteCount)>;

    struct BackendSelection {
        ReconBackend requestedBackend = RECON_BACKEND_NONE;
        ReconBackend selectedBackend = RECON_BACKEND_NONE;
        int cudaDeviceOrdinal = -1;
        std::string cudaDeviceName;
        std::string backendFallbackReason;
    };
    // Optional worker-thread notification, sent once just after successful
    // Create. Carries no handle, input, output or ownership of the volume.
    // A caller supplying it must acknowledge the selection before Run; it
    // may also acknowledge via the Status() snapshot if notification failed.
    using SelectionCallback = std::function<void(const BackendSelection&)>;

    struct ProjectionInput {
        // Borrowed from the caller. The caller must keep the complete
        // contiguous span immutable and alive until the task has settled.
        const vg::app::AppProjectionInput* owner = nullptr;
        std::span<const uint16_t> pixels;
    };

    struct Result {
        ReconResult code = RECON_INTERNAL_ERROR;
        int dataType = 0;
        vg::imaging::ScalarType scalarType = vg::imaging::ScalarType::Float32;
        std::vector<float> floatVoxels;
        std::vector<uint16_t> uint16Voxels;
        ReconOwnedBuffer hostOutput;
        std::size_t hostOutputBytes = 0;
        vg::app::CudaVolume cudaVolume;
        std::string message;
        ReconBackend requestedBackend = RECON_BACKEND_NONE;
        ReconBackend selectedBackend = RECON_BACKEND_NONE;
        int cudaDeviceOrdinal = -1;
        std::string cudaDeviceName;
        std::string backendFallbackReason;
        float progress = 0.0f;
    };

    struct StatusSnapshot {
        State state = State::Idle;
        ReconResult code = RECON_SUCCESS;
        std::string message;
        ReconBackend requestedBackend = RECON_BACKEND_NONE;
        ReconBackend selectedBackend = RECON_BACKEND_NONE;
        int cudaDeviceOrdinal = -1;
        std::string cudaDeviceName;
        std::string backendFallbackReason;
        float progress = 0.0f;
    };

    ReconTask() = default;
    ReconTask(const ReconTask&) = delete;
    ReconTask& operator=(const ReconTask&) = delete;
    ~ReconTask();

    // Copies projections (and optional lightImage) before returning.
    bool Start(const ReconParam& param, const std::vector<uint16_t>& projections, bool useCuda);
    bool Start(const ReconParam& param, const std::vector<uint16_t>& projections, ReconBackend backend);
    bool SetFilterType(ReconFilterType filterType, int parkerMode = RECON_PARKER_OFF,
                       float filterCutoff = 1.0f, float verticalSmoothing = 0.0f,
                       bool enableSubvoxelSupersampling = false);
    // Retains the projection owner, not a copy of the pixels. Copies lightImage.
    bool StartWithHostOutput(const ReconParam& param, ProjectionInput projections,
                             ReconBackend backend, OutputAllocator allocateOutput);
    // Formal display path: Host allocator for the CPU backend, resident ownership for CUDA.
    // A deferred CUDA output is reserved from the acknowledged backend-selection
    // callback, allowing the session workspace to claim VRAM first.
    bool StartForDisplay(const ReconParam& param, ProjectionInput projections,
                         ReconBackend backend, OutputAllocator allocateHostOutput,
                         SelectionCallback onSelected = {},
                         bool convertFloat32DeviceOutputToUInt16 = false,
                         vg::app::SharedVolumeOutput sharedOutput = {},
                         bool deferSharedOutput = false);
    static vg::app::VolumeGeometry DescribeOutputGeometry(const ReconParam& param) noexcept;
    void Cancel();
    void CancelAndWait();
    bool SetSharedOutput(vg::app::SharedVolumeOutput output);
    void AcknowledgeSelection();
    bool IsRunning() const;
    bool TakeResult(Result* result);
    StatusSnapshot Status() const;

private:
    bool StartImpl(const ReconParam& param, ProjectionInput projections,
                   bool copyProjections, ReconBackend backend, OutputAllocator allocateOutput,
                   bool keepCudaResident = false, SelectionCallback onSelected = {},
                   bool convertFloat32DeviceOutputToUInt16 = false,
                   vg::app::SharedVolumeOutput sharedOutput = {},
                   bool deferSharedOutput = false);
    bool IsCancellationRequested() const;
    void ReleaseInputs();
    ReconResult CopyResult(ReconHandle handle, std::size_t voxelCount, Result& result);
    void RunWorker(std::size_t voxelCount);

    // Serializes Start/destructor access to the std::thread object without
    // making status polling wait for a finished worker to join.
    mutable std::mutex lifecycleMutex_;
    mutable std::mutex mutex_;
    std::condition_variable selectionGate_;
    std::thread worker_;
    ReconParam param_{};
    ReconFilterType filterType_ = RECON_FILTER_HANN_RAM_LAK_GEOMETRIC_SCALE;
    int parkerMode_ = RECON_PARKER_OFF;
    float filterCutoff_ = 1.0f;
    float verticalSmoothing_ = 0.0f;
    bool enableSubvoxelSupersampling_ = false;
    ReconFilterType activeFilterType_ = RECON_FILTER_HANN_RAM_LAK_GEOMETRIC_SCALE;
    int activeParkerMode_ = RECON_PARKER_OFF;
    float activeFilterCutoff_ = 1.0f;
    float activeVerticalSmoothing_ = 0.0f;
    bool activeSubvoxelSupersampling_ = false;
    ProjectionInput projections_;
    // Storage for the owning Start(...) overload. Keeping this buffer as a
    // task member avoids a second ownership mechanism for copied projections.
    std::vector<uint16_t> projectionCopy_;
    std::vector<uint16_t> lightImage_;
    OutputAllocator allocateOutput_;
    SelectionCallback onSelected_;
    vg::app::SharedVolumeOutput sharedOutput_;
    bool sharedOutputRequired_ = false;
    std::size_t sharedOutputBytes_ = 0;
    bool keepCudaResident_ = false;
    bool convertFloat32DeviceOutputToUInt16_ = false;
    ReconBackend requestedBackend_ = RECON_BACKEND_CUDA;
    bool cancelRequested_ = false;
    bool selectionAcknowledged_ = false;
    bool resultAvailable_ = false;
    ReconHandle handle_ = nullptr;
    StatusSnapshot status_{};
    Result result_{};
};
