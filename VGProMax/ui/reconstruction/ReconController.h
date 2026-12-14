#pragma once

#include "../../app/AppProjectionInput.h"
#include "../../recon/ReconTask.h"
#include "ReconPanel.h"

#include <QObject>
#include <QPointer>
#include <QElapsedTimer>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>

class QTimer;

class ReconController final : public QObject {
public:
    enum class StartStage { CheckAvailability, BeforeOutputAllocation, Settled };
    using StartCallback = std::function<void(StartStage, const ReconParam&, ReconBackend)>;
    using ResultCallback = std::function<void(RawVolumeData)>;
    using DeviceResultCallback = std::function<void(vg::app::CudaVolume)>;
    using SharedOutputAllocator = std::function<vg::app::SharedVolumeOutput(const ReconParam&, bool)>;

    // Observes the panel and retains the same immutable projection as preview.
    ReconController(ReconPanel* panel, vg::app::AppProjectionInput::Ptr projection,
                    ResultCallback installVolume, QObject* parent = nullptr,
                    StartCallback beforeStart = {});
    ~ReconController() override;

    // True until input preparation, reconstruction, and result delivery have settled.
    bool isActive() const noexcept { return phase_ != Phase::Idle; }
    void cancel();
    void setDeviceResultCallback(DeviceResultCallback installVolume);
    void setSharedOutputAllocator(SharedOutputAllocator allocateOutput);

    ReconController(const ReconController&) = delete;
    ReconController& operator=(const ReconController&) = delete;

private:
    enum class Phase { Idle, Preparing, CheckingStart, Running, Cancelling, Delivering, Installing };

    void start();
    void prepareAndRun(const ReconPanel::BrightFieldInput& input, bool requireSharedOutput);
    void poll();
    void deliverResult(std::uint64_t requestId);
    void publishActualBackend(std::uint64_t requestId, const ReconTask::BackendSelection& selection);
    bool runStartGate(StartStage stage);
    void finish(const QString& status, const QString& error = {});
    void fail(const QString& message);

    QPointer<ReconPanel> panel_;
    vg::app::AppProjectionInput::Ptr projection_;
    std::shared_ptr<ResultCallback> installVolume_;
    std::shared_ptr<DeviceResultCallback> installDeviceVolume_;
    SharedOutputAllocator allocateSharedOutput_;
    std::shared_ptr<StartCallback> beforeStart_;
    ReconTask task_;
    QTimer* pollTimer_ = nullptr;
    Phase phase_ = Phase::Idle;
    bool cancelStartRequested_ = false;
    bool backendAnnounced_ = false;
    std::uint64_t requestId_ = 0;
    ReconParam request_{};
    ReconPanel::ReconstructionSettings settings_{};
    ReconBackend requestedBackend_ = RECON_BACKEND_AUTOMATIC;
    bool convertResidentOutputToUInt16_ = false;
    bool iterativeRequest_ = false;
    IterReconOptions iterativeOptions_{};
    QString probeCpuReason_;
    QString pendingStartError_;
    QElapsedTimer reconTimer_;
};
