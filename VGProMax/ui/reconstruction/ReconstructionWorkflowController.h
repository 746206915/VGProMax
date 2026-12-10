#pragma once

#include "ReconController.h"
#include "../mpr/MprWorkspaceController.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>

class ImportWorkflowController;

namespace vg::ui {

class VolumeDisplayController;

class ReconstructionWorkflowController final {
public:
    ReconstructionWorkflowController(ReconPanel& panel, ImportWorkflowController& imports,
                                     VolumeDisplayController& volumeDisplay, MprWorkspaceController& mpr,
                                     std::function<void()> refreshActions);
    ReconstructionWorkflowController(const ReconstructionWorkflowController&) = delete;
    ReconstructionWorkflowController& operator=(const ReconstructionWorkflowController&) = delete;

    // The caller has already accepted the stack in projection preview.
    void setProjection(app::AppProjectionInput::Ptr projection);
    bool isActive() const noexcept;
    void stopForShutdown();

private:
    struct InstallPermit {
        std::array<unsigned int, 3> counts;
        std::array<double, 3> spacing;
        MprWorkspaceController::BodyRotation gridRotation;
        std::optional<MprWorkspaceController::ReferenceSnapshot> viewReference;
        int dataType;
    };

    bool importIsBusy() const noexcept;
    void beforeStart(ReconController::StartStage stage, const ReconParam& submitted, ReconBackend);
    InstallPermit takeInstallPermit(const char* failureMessage);
    void installHostResult(RawVolumeData candidate);
    void installCudaResult(app::CudaVolume candidate);

    ReconPanel& panel_;
    ImportWorkflowController& imports_;
    VolumeDisplayController& volumeDisplay_;
    MprWorkspaceController& mpr_;
    std::function<void()> refreshActions_;
    bool shuttingDown_ = false;
    std::optional<InstallPermit> installPermit_;
    std::unique_ptr<ReconController> controller_;
};

} // namespace vg::ui
