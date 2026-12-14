#pragma once

#include "ReconApi.h"
#include "../../IterativeRecon/include/IterativeReconApi.h"
#include "../app/CudaVolume.h"
#include "../imaging/ScalarType.h"

#include <cstddef>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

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
        std::shared_ptr<void> owner;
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
        // The owner must keep the complete contiguous span immutable and alive
        // until released; a borrowed pointer without an owner is not accepted.
        std::shared_ptr<const void> owner;
        std::span<const uint16_t> pixels;
    };

    struct Result {
        ReconResult code = RECON_INTERNAL_ERROR;
        int dataType = 0;
        vg::imaging::ScalarType scalarType = vg::imaging::ScalarType::Float32;
        std::vector<float> floatVoxels;
        std::vector<uint16_t> uint16Voxels;
        std::shared_ptr<void> hostOutput;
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
    bool SetFilterType(ReconFilterType filterType, bool enableParkerWeighting = false);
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
    bool StartIterative(const ReconParam& param, ProjectionInput projections,
                        ReconBackend backend, const IterReconOptions& options,
                        OutputAllocator allocateHostOutput, SelectionCallback onSelected = {},
                        vg::app::SharedVolumeOutput sharedOutput = {}, bool deferSharedOutput = false);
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
                   const IterReconOptions* iterativeOptions = nullptr,
                   vg::app::SharedVolumeOutput sharedOutput = {},
                   bool deferSharedOutput = false);
    bool IsCancellationRequested() const;
    void ReleaseInputs();
    ReconResult CopyResult(ReconHandle handle, std::size_t voxelCount, Result& result);
    void RunWorker(std::size_t voxelCount);
    void RunIterativeWorker(std::size_t voxelCount);

    // Serializes Start/destructor access to the std::thread object without
    // making status polling wait for a finished worker to join.
    mutable std::mutex lifecycleMutex_;
    mutable std::mutex mutex_;
    std::condition_variable selectionGate_;
    std::thread worker_;
    ReconParam param_{};
    ReconFilterType filterType_ = RECON_FILTER_RAMP;
    bool enableParkerWeighting_ = false;
    ReconFilterType activeFilterType_ = RECON_FILTER_RAMP;
    bool activeParkerWeighting_ = false;
    ProjectionInput projections_;
    std::vector<uint16_t> lightImage_;
    OutputAllocator allocateOutput_;
    SelectionCallback onSelected_;
    vg::app::SharedVolumeOutput sharedOutput_;
    bool sharedOutputRequired_ = false;
    std::size_t sharedOutputBytes_ = 0;
    bool keepCudaResident_ = false;
    bool convertFloat32DeviceOutputToUInt16_ = false;
    ReconBackend requestedBackend_ = RECON_BACKEND_AUTOMATIC;
    bool cancelRequested_ = false;
    bool selectionAcknowledged_ = false;
    bool resultAvailable_ = false;
    ReconHandle handle_ = nullptr;
    IterReconHandle iterativeHandle_ = nullptr;
    IterReconOptions iterativeOptions_{};
    bool iterative_ = false;
    StatusSnapshot status_{};
    Result result_{};
};
