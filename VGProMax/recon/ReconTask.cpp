#include "ReconTask.h"
#include "ReconPoseGeometry.h"

#include <bit>
#include <cmath>
#include <limits>
#include <new>
#include <numbers>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
struct ResidentRecon {
    vg::app::CudaVolumeView view;
    // FDK borrows this exact allocation until Destroy.
    std::vector<uint16_t> lightImage;
    ReconHandle handle = nullptr;
    ~ResidentRecon() noexcept { if (handle) Recon_Destroy(handle); }
};

bool ReadCudaIdentity(vg::app::CudaVolumeView& view, int expectedDevice) noexcept {
#ifdef _WIN32
    const HMODULE driver = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!driver) return false;
    // CUDA Driver API Windows x64 ABI, without an application SDK dependency.
    using GetAttribute = int(WINAPI*)(void*, int, std::uint64_t);
    const auto get = std::bit_cast<GetAttribute>(GetProcAddress(driver, "cuPointerGetAttribute"));
    constexpr int contextAttribute = 1, memoryTypeAttribute = 2, deviceOrdinalAttribute = 9;
    constexpr unsigned deviceMemory = 2;
    unsigned type = 0;
    const bool valid = get &&
        get(&view.context, contextAttribute, view.deviceAddress) == 0 && view.context &&
        get(&type, memoryTypeAttribute, view.deviceAddress) == 0 && type == deviceMemory &&
        get(&view.deviceOrdinal, deviceOrdinalAttribute, view.deviceAddress) == 0 &&
        view.deviceOrdinal == expectedDevice;
    FreeLibrary(driver);
    return valid;
#else
    (void)view;
    (void)expectedDevice;
    return false;
#endif
}

bool CheckedProduct(size_t a, size_t b, size_t* product) {
    if (a != 0 && b > std::numeric_limits<size_t>::max() / a) return false;
    *product = a * b;
    return true;
}

bool GetElementCounts(const ReconParam& param, size_t* inputCount, size_t* outputCount) {
    size_t framePixels = 0;
    if (!CheckedProduct(param.ImageHeight, param.ImageWidth, &framePixels) ||
        !CheckedProduct(framePixels, param.ImageQuantity, inputCount)) {
        return false;
    }
    return CheckedProduct(param.Rxn, param.Ryn, outputCount) &&
           CheckedProduct(*outputCount, param.Rzn, outputCount);
}

std::string CopyApiError(ReconHandle handle) {
    const char* error = Recon_GetLastError(handle);
    return error ? std::string(error) : std::string();
}

bool IsValidBackend(ReconBackend backend) {
    return backend == RECON_BACKEND_AUTOMATIC ||
           backend == RECON_BACKEND_CUDA ||
           backend == RECON_BACKEND_VULKAN_COMPUTE ||
           backend == RECON_BACKEND_CPU;
}

vg::imaging::ScalarType ToScalarType(int dataType) {
    switch (dataType) {
    case RECON_DATA_UINT16: return vg::imaging::ScalarType::UInt16;
    default: return vg::imaging::ScalarType::Float32;
    }
}

void SetStartFailure(ReconTask::StatusSnapshot* status,
                     ReconTask::Result* result,
                     ReconResult code,
                     const std::string& message,
                     ReconBackend requestedBackend,
                     int dataType) {
    status->state = ReconTask::State::Failed;
    status->code = code;
    status->message = message;
    status->requestedBackend = requestedBackend;
    status->selectedBackend = RECON_BACKEND_NONE;
    status->cudaDeviceOrdinal = -1;
    status->cudaDeviceName.clear();
    status->backendFallbackReason.clear();
    status->progress = 0.0f;
    *result = {};
    result->code = code;
    result->dataType = dataType;
    result->scalarType = ToScalarType(dataType);
    result->message = message;
    result->requestedBackend = requestedBackend;
    result->selectedBackend = RECON_BACKEND_NONE;
    result->backendFallbackReason.clear();
    result->progress = 0.0f;
}
}

vg::app::VolumeGeometry ReconTask::DescribeOutputGeometry(const ReconParam& p) noexcept {
    return vg::recon_geometry::describeOutputGeometry(p);
}

ReconTask::~ReconTask() {
    CancelAndWait();
}

void ReconTask::CancelAndWait() {
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_.state == State::Running) {
            cancelRequested_ = true;
            if (iterativeHandle_) IterRecon_Cancel(iterativeHandle_);
            else if (handle_) Recon_Cancel(handle_);
        }
    }
    selectionGate_.notify_all();
    if (worker_.joinable()) worker_.join();
}

bool ReconTask::Start(const ReconParam& param, const std::vector<uint16_t>& projections, bool useCuda) {
    return Start(param, projections, useCuda ? RECON_BACKEND_CUDA : RECON_BACKEND_CPU);
}

bool ReconTask::Start(const ReconParam& param, const std::vector<uint16_t>& projections, ReconBackend backend) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if(status_.state==State::Running)return false;
        filterType_ = RECON_FILTER_RAMP;
        enableParkerWeighting_=false;
    }
    return StartImpl(param, {{}, projections}, true, backend, {});
}

bool ReconTask::SetFilterType(ReconFilterType filterType,bool enableParkerWeighting){
    std::lock_guard<std::mutex> lock(mutex_);
    if(status_.state==State::Running)return false;
    if(filterType!=RECON_FILTER_RAMP&&filterType!=RECON_FILTER_HANN_RAM_LAK)return false;
    filterType_=filterType;
    enableParkerWeighting_=enableParkerWeighting;
    return true;
}

bool ReconTask::StartWithHostOutput(const ReconParam& param, ProjectionInput projections,
                                    ReconBackend backend, OutputAllocator allocateOutput) {
    return StartImpl(param, std::move(projections), false, backend, std::move(allocateOutput));
}

bool ReconTask::StartForDisplay(const ReconParam& param, ProjectionInput projections,
                                ReconBackend backend, OutputAllocator allocateHostOutput,
                                SelectionCallback onSelected, bool convertFloat32DeviceOutputToUInt16,
                                vg::app::SharedVolumeOutput sharedOutput, bool deferSharedOutput) {
    auto displayParam = param;
    if ((sharedOutput || deferSharedOutput) && convertFloat32DeviceOutputToUInt16 &&
        displayParam.DataType == RECON_DATA_FLOAT32) {
        displayParam.DataType = RECON_DATA_UINT16;
        convertFloat32DeviceOutputToUInt16 = false;
    }
    return StartImpl(displayParam, std::move(projections), false, backend, std::move(allocateHostOutput),
                     true, std::move(onSelected), convertFloat32DeviceOutputToUInt16, nullptr,
                     std::move(sharedOutput), deferSharedOutput);
}

bool ReconTask::SetSharedOutput(vg::app::SharedVolumeOutput output) {
    if (!output) return false;
    std::lock_guard lock(mutex_);
    if (status_.state != State::Running || !sharedOutputRequired_ || sharedOutput_ ||
        output.byteLength != sharedOutputBytes_ || output.deviceOrdinal != param_.deviceId ||
        !output.context || !output.vulkanDeviceAddress || !output.vulkanReadySemaphore ||
        (output.systemMemory && !output.hostPointer) || !output.waitWritable || !output.signalReady)
        return false;
    sharedOutput_ = std::move(output);
    return true;
}

bool ReconTask::StartIterative(const ReconParam& param, ProjectionInput projections,
                               ReconBackend backend, const IterReconOptions& options,
                               OutputAllocator allocateHostOutput, SelectionCallback onSelected,
                               vg::app::SharedVolumeOutput sharedOutput, bool deferSharedOutput) {
    if ((backend != RECON_BACKEND_AUTOMATIC && backend != RECON_BACKEND_CUDA) ||
        (param.DataType != RECON_DATA_FLOAT32 && param.DataType != RECON_DATA_UINT16) ||
        (!allocateHostOutput && !sharedOutput && !deferSharedOutput) ||
        (deferSharedOutput && sharedOutput))
        return false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if(status_.state==State::Running)return false;
        filterType_ = RECON_FILTER_RAMP;
        enableParkerWeighting_=false;
    }
    const bool started = StartImpl(param, std::move(projections), false, backend,
                                   std::move(allocateHostOutput), static_cast<bool>(sharedOutput) || deferSharedOutput,
                                   std::move(onSelected), false, &options, std::move(sharedOutput), deferSharedOutput);
    return started;
}

bool ReconTask::StartImpl(const ReconParam& param, ProjectionInput projections,
                          bool copyProjections, ReconBackend backend,
                          OutputAllocator allocateOutput, bool keepCudaResident, SelectionCallback onSelected,
                          bool convertFloat32DeviceOutputToUInt16,
                          const IterReconOptions* iterativeOptions,
                          vg::app::SharedVolumeOutput sharedOutput, bool deferSharedOutput) {
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_.state == State::Running) return false;
        result_ = {};
        resultAvailable_ = false;
    }

    size_t inputCount = 0;
    size_t outputCount = 0;
    size_t outputBytes = 0;
    const bool sharedOutputRequested = sharedOutput.devicePointer || sharedOutput.owner || deferSharedOutput ||
        sharedOutput.hostPointer || sharedOutput.byteLength || sharedOutput.vulkanDeviceAddress || sharedOutput.vulkanReadySemaphore ||
        sharedOutput.deviceOrdinal >= 0 || sharedOutput.context || sharedOutput.cudaReleaseSemaphoreHandle ||
        sharedOutput.cudaReadySemaphoreHandle || sharedOutput.systemMemory || sharedOutput.waitWritable ||
        sharedOutput.signalReady;
    if (!GetElementCounts(param, &inputCount, &outputCount) ||
        !inputCount || inputCount > std::numeric_limits<size_t>::max() / sizeof(uint16_t) ||
        inputCount != projections.pixels.size() || !projections.pixels.data() ||
        reinterpret_cast<std::uintptr_t>(projections.pixels.data()) % alignof(uint16_t) != 0 ||
        (!copyProjections && (!projections.owner || projections.owner.use_count() == 0)) || outputCount == 0 ||
        (param.DataType != RECON_DATA_FLOAT32 && param.DataType != RECON_DATA_UINT16) ||
        !CheckedProduct(outputCount, vg::imaging::ScalarTypeSize(ToScalarType(param.DataType)), &outputBytes) ||
        (deferSharedOutput && (!keepCudaResident || sharedOutput)) ||
        (sharedOutputRequested && (!keepCudaResident ||
                                   (sharedOutput && (sharedOutput.byteLength != outputBytes || !sharedOutput.context ||
                                    sharedOutput.deviceOrdinal != param.deviceId ||
                                    !sharedOutput.vulkanDeviceAddress || !sharedOutput.vulkanReadySemaphore ||
                                    (sharedOutput.systemMemory && !sharedOutput.hostPointer) ||
                                    !sharedOutput.waitWritable || !sharedOutput.signalReady)))) ||
        !IsValidBackend(backend)) {
        std::lock_guard<std::mutex> lock(mutex_);
        SetStartFailure(&status_, &result_, RECON_INVALID_ARGUMENT,
                        "invalid dimensions, projection storage, data type, or backend",
                        backend, param.DataType);
        resultAvailable_ = true;
        return false;
    }

    // Reap the previous worker without holding the state lock.
    std::thread previousWorker = std::move(worker_);
    if (previousWorker.joinable()) previousWorker.join();

    std::vector<uint16_t> lightImageCopy;
    size_t lightCount = 0;
    if (param.lightImage && !CheckedProduct(param.ImageHeight, param.ImageWidth, &lightCount)) {
        std::lock_guard<std::mutex> lock(mutex_);
        SetStartFailure(&status_, &result_, RECON_INVALID_ARGUMENT,
                        "light image dimensions overflow", backend, param.DataType);
        resultAvailable_ = true;
        return false;
    }

    try {
        if (copyProjections) {
            const auto copy = std::make_shared<const std::vector<uint16_t>>(
                projections.pixels.begin(), projections.pixels.end());
            projections = {copy, *copy};
        }
        if (param.lightImage) lightImageCopy.assign(param.lightImage, param.lightImage + lightCount);
    } catch (const std::exception& e) {
        std::lock_guard<std::mutex> lock(mutex_);
        SetStartFailure(&status_, &result_, RECON_OUT_OF_MEMORY, e.what(),
                        backend, param.DataType);
        resultAvailable_ = true;
        return false;
    } catch (...) {
        std::lock_guard<std::mutex> lock(mutex_);
        SetStartFailure(&status_, &result_, RECON_OUT_OF_MEMORY,
                        "failed to start reconstruction worker", backend, param.DataType);
        resultAvailable_ = true;
        return false;
    }

    try {
        std::lock_guard<std::mutex> lock(mutex_);
        projections_ = std::move(projections);
        lightImage_ = std::move(lightImageCopy);
        allocateOutput_ = std::move(allocateOutput);
        onSelected_ = std::move(onSelected);
        sharedOutput_ = std::move(sharedOutput);
        sharedOutputRequired_ = deferSharedOutput || static_cast<bool>(sharedOutput_);
        sharedOutputBytes_ = sharedOutputRequired_ ? outputBytes : 0;
        keepCudaResident_ = keepCudaResident;
        convertFloat32DeviceOutputToUInt16_ = convertFloat32DeviceOutputToUInt16;
        iterative_ = iterativeOptions != nullptr;
        if (iterativeOptions) iterativeOptions_ = *iterativeOptions;
        param_ = param;
        param_.lightImage = lightImage_.empty() ? nullptr : lightImage_.data();
        requestedBackend_ = backend;
        activeFilterType_ = iterativeOptions ? RECON_FILTER_RAMP : filterType_;
        activeParkerWeighting_ = iterativeOptions ? false : enableParkerWeighting_;
        filterType_ = RECON_FILTER_RAMP;
        enableParkerWeighting_ = false;
        cancelRequested_ = false;
        selectionAcknowledged_ = false;
        handle_ = nullptr;
        iterativeHandle_ = nullptr;
        status_ = {State::Running, RECON_SUCCESS, ""};
        status_.requestedBackend = backend;
        status_.selectedBackend = RECON_BACKEND_NONE;
        status_.backendFallbackReason.clear();
        worker_ = iterative_
            ? std::thread(&ReconTask::RunIterativeWorker, this, outputCount)
            : std::thread(&ReconTask::RunWorker, this, outputCount);
    } catch (const std::exception& e) {
        std::lock_guard<std::mutex> lock(mutex_);
        ReleaseInputs();
        SetStartFailure(&status_, &result_, RECON_OUT_OF_MEMORY, e.what(),
                        backend, param.DataType);
        resultAvailable_ = true;
        return false;
    } catch (...) {
        std::lock_guard<std::mutex> lock(mutex_);
        ReleaseInputs();
        SetStartFailure(&status_, &result_, RECON_OUT_OF_MEMORY,
                        "failed to start reconstruction worker", backend, param.DataType);
        resultAvailable_ = true;
        return false;
    }
    return true;
}

void ReconTask::Cancel() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_.state != State::Running) return;
        cancelRequested_ = true;
        if (iterativeHandle_) IterRecon_Cancel(iterativeHandle_);
        else if (handle_) Recon_Cancel(handle_);
    }
    selectionGate_.notify_all();
}

void ReconTask::AcknowledgeSelection() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_.state != State::Running || status_.selectedBackend == RECON_BACKEND_NONE) return;
        selectionAcknowledged_ = true;
    }
    selectionGate_.notify_all();
}

bool ReconTask::IsCancellationRequested() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cancelRequested_;
}

bool ReconTask::IsRunning() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_.state == State::Running;
}

bool ReconTask::TakeResult(Result* result) {
    if (!result) return false;
    Result completed;
    {
        std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex_);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!resultAvailable_) return false;
            completed = std::move(result_);
            result_ = {};
            resultAvailable_ = false;
        }
        if (worker_.joinable()) worker_.join();
    }
    *result = std::move(completed);
    return true;
}

ReconTask::StatusSnapshot ReconTask::Status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    StatusSnapshot snapshot = status_;
    if (snapshot.state == State::Running) {
        if (iterativeHandle_) snapshot.progress = IterRecon_GetProgress(iterativeHandle_);
        else if (handle_) snapshot.progress = Recon_GetProgress(handle_);
    }
    return snapshot;
}

void ReconTask::ReleaseInputs() {
    param_.lightImage = nullptr;
    projections_ = {};
    std::vector<uint16_t>().swap(lightImage_);
    allocateOutput_ = {};
    onSelected_ = {};
    sharedOutput_.reset();
    sharedOutputRequired_ = false;
    sharedOutputBytes_ = 0;
}

ReconResult ReconTask::CopyResult(ReconHandle handle, size_t voxelCount, Result& result) {
    if (allocateOutput_) {
        const bool isUInt16 = param_.DataType == RECON_DATA_UINT16;
        const size_t byteCount = voxelCount * vg::imaging::ScalarTypeSize(ToScalarType(param_.DataType));
        const size_t alignment = isUInt16 ? alignof(uint16_t) : alignof(float);
        auto output = allocateOutput_(byteCount);
        if (!output.owner || !output.data || output.byteCount != byteCount ||
            reinterpret_cast<std::uintptr_t>(output.data) % alignment != 0) {
            result.message = "invalid host reconstruction output storage";
            return RECON_INVALID_ARGUMENT;
        }
        if (IsCancellationRequested()) return RECON_CANCELLED;
        const auto code = Recon_CopyOutput(handle, output.data);
        if (code == RECON_SUCCESS) {
            result.hostOutput = std::move(output.owner);
            result.hostOutputBytes = byteCount;
        }
        return code;
    }

    if (param_.DataType == RECON_DATA_UINT16) {
        result.uint16Voxels.resize(voxelCount);
        return Recon_CopyOutput(handle, result.uint16Voxels.data());
    }
    result.floatVoxels.resize(voxelCount);
    return Recon_CopyOutput(handle, result.floatVoxels.data());
}

void ReconTask::RunWorker(size_t voxelCount) {
    ReconHandle created = nullptr;
    ReconResult code = RECON_CANCELLED;
    float progress = 0.0f;
    int completedDataType = param_.DataType;
    Result completedResult;
    std::shared_ptr<ResidentRecon> resident;
    const bool createShared = sharedOutput_ && requestedBackend_ != RECON_BACKEND_CPU;
    try {
        if (!IsCancellationRequested()) {
            const ReconOptions options{activeParkerWeighting_?1:0,activeFilterType_};
            code = createShared
                ? Recon_CreateSharedWithOptions(&param_, requestedBackend_, &options,
                    sharedOutput_.devicePointer, sharedOutput_.hostPointer,
                    static_cast<size_t>(sharedOutput_.byteLength), sharedOutput_.systemMemory, &created)
                : Recon_CreateWithOptions(&param_, requestedBackend_, &options, &created);
            if (code != RECON_SUCCESS) completedResult.message = CopyApiError(nullptr);
        }
        if (code == RECON_SUCCESS) {
            completedResult.requestedBackend = Recon_GetRequestedBackend(created);
            completedResult.selectedBackend = Recon_GetSelectedBackend(created);
            if (completedResult.selectedBackend == RECON_BACKEND_CUDA) {
                // FDK binds a successful CUDA session to the submitted runtime
                // ordinal, without remapping. Look up that actual device now;
                // neither the GUI preflight nor the Qt renderer supplies the name.
                completedResult.cudaDeviceOrdinal = param_.deviceId;
                ReconBackend deviceBackend = RECON_BACKEND_NONE;
                char name[256]{};
                if (Recon_ProbeBackend(RECON_BACKEND_CUDA, completedResult.cudaDeviceOrdinal,
                                       &deviceBackend, name, sizeof(name)) == RECON_SUCCESS &&
                    deviceBackend == RECON_BACKEND_CUDA) {
                    completedResult.cudaDeviceName = name;
                }
                // Name lookup is diagnostic only. An empty name falls back to
                // the confirmed device ordinal and cannot invalidate Create.
            }
            const char* fallbackReason = Recon_GetBackendFallbackReason(created);
            if (fallbackReason) completedResult.backendFallbackReason = fallbackReason;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                status_.requestedBackend = completedResult.requestedBackend;
                status_.selectedBackend = completedResult.selectedBackend;
                status_.cudaDeviceOrdinal = completedResult.cudaDeviceOrdinal;
                status_.cudaDeviceName = completedResult.cudaDeviceName;
                status_.backendFallbackReason = completedResult.backendFallbackReason;
                handle_ = created;
                if (cancelRequested_) code = RECON_CANCELLED;
            }
            if (onSelected_) {
                try {
                    onSelected_({completedResult.requestedBackend, completedResult.selectedBackend,
                                 completedResult.cudaDeviceOrdinal, completedResult.cudaDeviceName,
                                 completedResult.backendFallbackReason});
                } catch (...) {
                    // Polling still sees the same metadata; an observer cannot fail a reconstruction.
                }
                std::unique_lock lock(mutex_);
                selectionGate_.wait(lock, [this] { return selectionAcknowledged_ || cancelRequested_; });
                if (cancelRequested_) code = RECON_CANCELLED;
            }

            const bool wantsResident = keepCudaResident_ && completedResult.selectedBackend == RECON_BACKEND_CUDA;
            const bool hasSharedOutput = wantsResident && static_cast<bool>(sharedOutput_);
            if (code == RECON_SUCCESS && wantsResident && sharedOutputRequired_ && !hasSharedOutput) {
                code = RECON_BACKEND_UNAVAILABLE;
                completedResult.message = "A shared full-resolution output is required for reconstruction display.";
            } else if (code == RECON_SUCCESS && sharedOutput_ && !hasSharedOutput &&
                       completedResult.selectedBackend != RECON_BACKEND_CUDA) {
                sharedOutput_.reset();
                sharedOutputRequired_ = false;
            }
            bool convertResidentOutput = wantsResident && convertFloat32DeviceOutputToUInt16_ &&
                                         param_.DataType == RECON_DATA_FLOAT32 && !hasSharedOutput;
            bool usingNativeUInt16Fallback = false;
            if (code == RECON_SUCCESS && wantsResident) {
                code = hasSharedOutput
                    ? (createShared ? RECON_SUCCESS : sharedOutput_.systemMemory
                        ? Recon_RequireSharedHostOutput(created, sharedOutput_.hostPointer,
                                                        sharedOutput_.devicePointer,
                                                        static_cast<size_t>(sharedOutput_.byteLength))
                        : Recon_RequireSharedDeviceOutput(created, sharedOutput_.devicePointer,
                                                          static_cast<size_t>(sharedOutput_.byteLength)))
                    : Recon_RequireDeviceOutput(created);
                if (code == RECON_BACKEND_UNAVAILABLE && convertResidentOutput) {
                    const std::string fp32ResidentError = CopyApiError(created);
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        if (cancelRequested_) {
                            code = RECON_CANCELLED;
                        } else if (handle_ == created) {
                            handle_ = nullptr;
                        }
                    }
                    if (code == RECON_BACKEND_UNAVAILABLE) {
                        Recon_Destroy(created);
                        created = nullptr;
                        auto nativeParam = param_;
                        nativeParam.DataType = RECON_DATA_UINT16;
                        const ReconOptions fallbackOptions{activeParkerWeighting_?1:0,activeFilterType_};
                        code = Recon_CreateWithOptions(&nativeParam, RECON_BACKEND_CUDA, &fallbackOptions, &created);
                        if (code != RECON_SUCCESS) {
                            completedResult.message = "Full-volume Float32 residency was unavailable (" +
                                fp32ResidentError + "). Native UInt16 fallback creation failed: " +
                                CopyApiError(nullptr);
                        } else {
                            usingNativeUInt16Fallback = true;
                            std::lock_guard<std::mutex> lock(mutex_);
                            handle_ = created;
                            if (cancelRequested_) {
                                Recon_Cancel(created);
                                code = RECON_CANCELLED;
                            }
                        }
                        if (code == RECON_SUCCESS) {
                            code = sharedOutput_.systemMemory
                                ? Recon_RequireSharedHostOutput(created, sharedOutput_.hostPointer,
                                    sharedOutput_.devicePointer, static_cast<size_t>(sharedOutput_.byteLength))
                                : sharedOutput_
                                    ? Recon_RequireSharedDeviceOutput(created, sharedOutput_.devicePointer,
                                        static_cast<size_t>(sharedOutput_.byteLength))
                                    : Recon_RequireDeviceOutput(created);
                            if (code != RECON_SUCCESS) {
                                completedResult.message = "Full-volume Float32 residency was unavailable (" +
                                    fp32ResidentError + "). Native UInt16 fallback could not reserve its output: " +
                                    CopyApiError(created);
                            }
                        }
                        convertResidentOutput = false;
                    }
                }
            }
            if (code == RECON_SUCCESS && hasSharedOutput) {
                bool writable = false;
                try {
                    writable = sharedOutput_.waitWritable && sharedOutput_.waitWritable();
                } catch (...) {
                    writable = false;
                }
                if (!writable) {
                    code = RECON_CUDA_ERROR;
                    completedResult.message = "Unable to wait for shared reconstruction output ownership.";
                }
            }
            if (code == RECON_SUCCESS) code = IsCancellationRequested() ? RECON_CANCELLED : Recon_Run(created, projections_.pixels.data());
            if (code == RECON_SUCCESS && IsCancellationRequested()) code = RECON_CANCELLED;
            if (code == RECON_SUCCESS && usingNativeUInt16Fallback)
                completedDataType = RECON_DATA_UINT16;
            if (code == RECON_SUCCESS && convertResidentOutput) {
                code = Recon_ConvertDeviceOutputToUInt16(created);
                if (code != RECON_SUCCESS) completedResult.message = CopyApiError(created);
                else completedDataType = RECON_DATA_UINT16;
            }
            if (code == RECON_SUCCESS && wantsResident) {
                const void* output = nullptr;
                ReconDataType outputType = RECON_DATA_FLOAT32;
                size_t outputByteLength = 0;
                code = Recon_GetDeviceOutputInfo(created, &output, &outputType, &outputByteLength);
                if (code == RECON_SUCCESS) {
                    const int resultDataType = convertResidentOutput || usingNativeUInt16Fallback
                        ? RECON_DATA_UINT16 : param_.DataType;
                    const auto expectedType = static_cast<ReconDataType>(resultDataType);
                    const auto expectedScalarType = ToScalarType(resultDataType);
                    const auto bytesPerVoxel = vg::imaging::ScalarTypeSize(expectedScalarType);
                    const bool byteCountFits = bytesPerVoxel != 0 &&
                        voxelCount <= std::numeric_limits<size_t>::max() / bytesPerVoxel;
                    if (outputType != expectedType || !byteCountFits ||
                        outputByteLength != voxelCount * bytesPerVoxel) {
                        code = RECON_INTERNAL_ERROR;
                        completedResult.message = "FDK device output metadata does not match the submitted volume.";
                    }
                }
                if (code == RECON_SUCCESS) {
                    resident = std::make_shared<ResidentRecon>();
                    auto& view = resident->view;
                    view.geometry = DescribeOutputGeometry(param_);
                    view.scalarType = ToScalarType(static_cast<int>(outputType));
                    view.deviceAddress = reinterpret_cast<std::uintptr_t>(output);
                    view.byteLength = outputByteLength;
                    if (hasSharedOutput) {
                        view.vulkanDeviceAddress = sharedOutput_.vulkanDeviceAddress;
                        view.vulkanReadySemaphore = sharedOutput_.vulkanReadySemaphore;
                        view.hostAddress = reinterpret_cast<std::uintptr_t>(sharedOutput_.hostPointer);
                        view.systemMemory = sharedOutput_.systemMemory;
                        view.deviceOrdinal = sharedOutput_.deviceOrdinal;
                        view.context = sharedOutput_.context;
                        view.sharedStorage = sharedOutput_.owner;
                    }
                    if (!view.deviceAddress ||
                        (hasSharedOutput && (!view.vulkanDeviceAddress || !view.vulkanReadySemaphore)) ||
                        (hasSharedOutput
                            ? (view.deviceAddress != reinterpret_cast<std::uintptr_t>(sharedOutput_.devicePointer) ||
                               view.deviceOrdinal != completedResult.cudaDeviceOrdinal || !view.context)
                            : !ReadCudaIdentity(view, completedResult.cudaDeviceOrdinal))) {
                        code = RECON_CUDA_ERROR;
                        completedResult.message = "Cannot verify the CUDA result allocation, device, and context.";
                    } else if (hasSharedOutput) {
                        bool ready = false;
                        try {
                            ready = sharedOutput_.signalReady && sharedOutput_.signalReady();
                        } catch (...) {
                            ready = false;
                        }
                        if (!ready) {
                            code = RECON_CUDA_ERROR;
                            completedResult.message = "Unable to signal shared reconstruction output readiness.";
                        }
                    }
                }
            } else if (code == RECON_SUCCESS) {
                code = CopyResult(created, voxelCount, completedResult);
            }
            if (code != RECON_SUCCESS && completedResult.message.empty())
                completedResult.message = CopyApiError(created);
        }
    } catch (const std::bad_alloc&) {
        code = RECON_OUT_OF_MEMORY;
        completedResult.message = "allocation failed in reconstruction worker";
    } catch (const std::exception& e) {
        code = RECON_INTERNAL_ERROR;
        completedResult.message = e.what();
    } catch (...) {
        code = RECON_INTERNAL_ERROR;
        completedResult.message = "unknown reconstruction worker failure";
    }

    if (created) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            handle_ = nullptr;
        }
        progress = Recon_GetProgress(created);
        if (code == RECON_SUCCESS && resident) {
            if (resident->view.sharedStorage) {
                Recon_Destroy(created);
                created = nullptr;
            } else {
                resident->handle = std::exchange(created, nullptr);
                resident->lightImage.swap(lightImage_);
            }
            completedResult.cudaVolume = vg::app::CudaVolume(
                std::shared_ptr<const vg::app::CudaVolumeView>(resident, &resident->view));
        } else {
            Recon_Destroy(created);
        }
    }
    ReleaseInputs();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cancelRequested_) code = RECON_CANCELLED;
        completedResult.requestedBackend = requestedBackend_;
        completedResult.dataType = completedDataType;
        completedResult.scalarType = ToScalarType(completedDataType);
        if (code != RECON_SUCCESS) {
            std::vector<float>().swap(completedResult.floatVoxels);
            std::vector<uint16_t>().swap(completedResult.uint16Voxels);
            completedResult.hostOutput.reset();
            completedResult.hostOutputBytes = 0;
            completedResult.cudaVolume.reset();
        }
        status_.progress = code == RECON_SUCCESS ? 1.0f : progress;
        completedResult.progress = status_.progress;
        completedResult.code = code;
        status_.code = code;
        status_.message = completedResult.message;
        status_.requestedBackend = requestedBackend_;
        status_.selectedBackend = completedResult.selectedBackend;
        status_.cudaDeviceOrdinal = completedResult.cudaDeviceOrdinal;
        status_.cudaDeviceName = completedResult.cudaDeviceName;
        status_.backendFallbackReason = completedResult.backendFallbackReason;
        result_ = std::move(completedResult);
        if (code == RECON_SUCCESS) {
            status_.state = State::Succeeded;
        } else if (code == RECON_CANCELLED) {
            status_.state = State::Cancelled;
        } else {
            status_.state = State::Failed;
        }
        resultAvailable_ = true;
    }
}

void ReconTask::RunIterativeWorker(size_t voxelCount) {
    IterReconHandle created = nullptr;
    IterReconResult code = ITER_RECON_CANCELLED;
    Result completed;
    try {
        ReconParam param = param_;
        const bool sharedOutputRequired = sharedOutputRequired_;
        if (!sharedOutputRequired) param.DataType = RECON_DATA_FLOAT32;
        if (!IsCancellationRequested())
            code = IterRecon_Create(&param, &iterativeOptions_, &created);
        if (code == ITER_RECON_SUCCESS) {
            completed.requestedBackend = requestedBackend_;
            completed.selectedBackend = RECON_BACKEND_CUDA;
            completed.cudaDeviceOrdinal = param_.deviceId;
            char deviceName[256]{};
            if (IterRecon_ProbeCuda(param_.deviceId, deviceName, sizeof(deviceName)) == ITER_RECON_SUCCESS)
                completed.cudaDeviceName = deviceName;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                status_.requestedBackend = completed.requestedBackend;
                status_.selectedBackend = completed.selectedBackend;
                status_.cudaDeviceOrdinal = completed.cudaDeviceOrdinal;
                status_.cudaDeviceName = completed.cudaDeviceName;
                iterativeHandle_ = created;
                if (cancelRequested_) code = ITER_RECON_CANCELLED;
            }
            if (onSelected_) {
                try {
                    onSelected_({completed.requestedBackend, completed.selectedBackend,
                                 completed.cudaDeviceOrdinal, completed.cudaDeviceName, {}});
                } catch (...) {
                }
                std::unique_lock lock(mutex_);
                selectionGate_.wait(lock, [this] { return selectionAcknowledged_ || cancelRequested_; });
                if (cancelRequested_) code = ITER_RECON_CANCELLED;
            }
            if (code == ITER_RECON_SUCCESS && !sharedOutputRequired)
                code = IterRecon_Run(created, projections_.pixels.data());
            if (code == ITER_RECON_SUCCESS && !IsCancellationRequested()) {
                const auto outputScalarType = ToScalarType(param_.DataType);
                const size_t bytesPerVoxel = vg::imaging::ScalarTypeSize(outputScalarType);
                if (!bytesPerVoxel || voxelCount > std::numeric_limits<size_t>::max() / bytesPerVoxel)
                    throw std::invalid_argument("iterative output size overflows addressable storage");
                const size_t byteCount = voxelCount * bytesPerVoxel;
                if (sharedOutputRequired) {
                    if (!sharedOutput_ || sharedOutput_.byteLength != byteCount) {
                        code = ITER_RECON_BACKEND_UNAVAILABLE;
                        completed.message = "A shared full-resolution output is required for iterative reconstruction.";
                    } else {
                        code = IterRecon_RequireSharedOutput(created, sharedOutput_.devicePointer,
                            static_cast<size_t>(sharedOutput_.byteLength));
                        if (code == ITER_RECON_SUCCESS) {
                            bool writable = false;
                            try {
                                writable = sharedOutput_.waitWritable && sharedOutput_.waitWritable();
                            } catch (...) {
                                writable = false;
                            }
                            if (!writable) {
                                code = ITER_RECON_CUDA_ERROR;
                                completed.message = "Unable to wait for shared iterative output ownership.";
                            } else if (IsCancellationRequested()) {
                                code = ITER_RECON_CANCELLED;
                            } else {
                                code = IterRecon_Run(created, projections_.pixels.data());
                            }
                        }
                        if (code == ITER_RECON_SUCCESS && !IsCancellationRequested()) {
                            auto resident = std::make_shared<ResidentRecon>();
                            auto& view = resident->view;
                            view.geometry = DescribeOutputGeometry(param_);
                            view.scalarType = outputScalarType;
                            view.deviceAddress = reinterpret_cast<std::uintptr_t>(sharedOutput_.devicePointer);
                            view.hostAddress = reinterpret_cast<std::uintptr_t>(sharedOutput_.hostPointer);
                            view.vulkanDeviceAddress = sharedOutput_.vulkanDeviceAddress;
                            view.vulkanReadySemaphore = sharedOutput_.vulkanReadySemaphore;
                            view.byteLength = sharedOutput_.byteLength;
                            view.deviceOrdinal = sharedOutput_.deviceOrdinal;
                            view.systemMemory = sharedOutput_.systemMemory;
                            view.context = sharedOutput_.context;
                            view.sharedStorage = sharedOutput_.owner;
                            if (!view.deviceAddress || !view.vulkanDeviceAddress || !view.vulkanReadySemaphore ||
                                view.deviceOrdinal != param_.deviceId || !view.context) {
                                code = ITER_RECON_CUDA_ERROR;
                                completed.message = "Cannot verify the shared iterative output allocation.";
                            } else {
                                bool ready = false;
                                try {
                                    ready = sharedOutput_.signalReady && sharedOutput_.signalReady();
                                } catch (...) {
                                    ready = false;
                                }
                                if (!ready) {
                                    code = ITER_RECON_CUDA_ERROR;
                                    completed.message = "Unable to signal shared iterative output readiness.";
                                } else {
                                    completed.cudaVolume = vg::app::CudaVolume(
                                        std::shared_ptr<const vg::app::CudaVolumeView>(resident, &view));
                                    if (param_.DataType == RECON_DATA_UINT16) {
                                        const char* window = IterRecon_GetLastError(created);
                                        completed.message = window ? window : "UInt16 automatic window applied by iterative reconstruction.";
                                    }
                                }
                            }
                        } else if (IsCancellationRequested()) {
                            code = ITER_RECON_CANCELLED;
                        }
                    }
                } else {
                    auto output = allocateOutput_ ? allocateOutput_(byteCount) : WritableOutput{};
                    if (!output.owner || !output.data || output.byteCount != byteCount ||
                        reinterpret_cast<std::uintptr_t>(output.data) %
                            (param_.DataType == RECON_DATA_UINT16 ? alignof(uint16_t) : alignof(float)) != 0) {
                        code = ITER_RECON_INVALID_ARGUMENT;
                        completed.message = "invalid host iterative reconstruction output storage";
                    } else {
                        code = param_.DataType == RECON_DATA_UINT16
                            ? IterRecon_CopyOutputUInt16(created, static_cast<uint16_t*>(output.data), voxelCount)
                            : IterRecon_CopyOutput(created, static_cast<float*>(output.data), voxelCount);
                        if (code == ITER_RECON_SUCCESS) {
                            completed.hostOutput = std::move(output.owner);
                            completed.hostOutputBytes = byteCount;
                            if (param_.DataType == RECON_DATA_UINT16)
                                completed.message = "UInt16 automatic window applied by iterative reconstruction.";
                        }
                    }
                }
            } else if (IsCancellationRequested()) {
                code = ITER_RECON_CANCELLED;
            }
        }
        if (code != ITER_RECON_SUCCESS && completed.message.empty()) {
            const char* error = IterRecon_GetLastError(created);
            completed.message = error ? error : "iterative reconstruction failed";
        }
    } catch (const std::bad_alloc&) {
        code = ITER_RECON_OUT_OF_MEMORY;
        completed.message = "allocation failed in iterative reconstruction worker";
    } catch (const std::exception& error) {
        code = ITER_RECON_INTERNAL_ERROR;
        completed.message = error.what();
    } catch (...) {
        code = ITER_RECON_INTERNAL_ERROR;
        completed.message = "unknown iterative reconstruction worker failure";
    }

    if (created) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            iterativeHandle_ = nullptr;
        }
        completed.progress = IterRecon_GetProgress(created);
        IterRecon_Destroy(created);
    }
    ReleaseInputs();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cancelRequested_) code = ITER_RECON_CANCELLED;
        completed.dataType = param_.DataType;
        completed.scalarType = ToScalarType(param_.DataType);
        completed.code = code == ITER_RECON_SUCCESS ? RECON_SUCCESS :
                         code == ITER_RECON_CANCELLED ? RECON_CANCELLED :
                         code == ITER_RECON_OUT_OF_MEMORY ? RECON_OUT_OF_MEMORY :
                         code == ITER_RECON_BACKEND_UNAVAILABLE ? RECON_BACKEND_UNAVAILABLE :
                         code == ITER_RECON_CUDA_ERROR ? RECON_CUDA_ERROR : RECON_INTERNAL_ERROR;
        if (code != ITER_RECON_SUCCESS) {
            completed.hostOutput.reset();
            completed.hostOutputBytes = 0;
            completed.cudaVolume.reset();
        }
        status_.progress = code == ITER_RECON_SUCCESS ? 1.0f : completed.progress;
        completed.progress = status_.progress;
        status_.code = completed.code;
        status_.message = completed.message;
        status_.selectedBackend = completed.selectedBackend;
        status_.state = code == ITER_RECON_SUCCESS ? State::Succeeded :
                        code == ITER_RECON_CANCELLED ? State::Cancelled : State::Failed;
        result_ = std::move(completed);
        resultAvailable_ = true;
    }
}
