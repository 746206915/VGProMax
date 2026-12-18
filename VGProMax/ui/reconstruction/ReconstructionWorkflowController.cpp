#include "ReconstructionWorkflowController.h"

#include "../import/ImportWorkflowController.h"
#include "../volume/VolumeDisplayController.h"

#include <QLoggingCategory>
#include <QThread>

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>

namespace vg::ui {
namespace {

Q_LOGGING_CATEGORY(reconstructionLifecycle, "vgpromax.volume.lifecycle", QtWarningMsg)

} // namespace

ReconstructionWorkflowController::ReconstructionWorkflowController(ReconPanel& panel,
    ImportWorkflowController& imports, VolumeDisplayController& volumeDisplay,
    MprWorkspaceController& mpr, std::function<void()> refreshActions)
    : panel_(panel), imports_(imports), volumeDisplay_(volumeDisplay), mpr_(mpr),
      refreshActions_(std::move(refreshActions)) {}

void ReconstructionWorkflowController::setProjection(app::AppProjectionInput::Ptr projection) {
    Q_ASSERT(QThread::currentThread() == panel_.thread());
    Q_ASSERT(!shuttingDown_ && !isActive());
    installPermit_.reset();
    // Destroying the controller joins any reconstruction worker and clears
    // the panel's borrowed input before MainWindow releases its Owner.
    controller_.reset();
    if (!projection) return;

    const auto width = projection->width();
    const auto height = projection->height();
    const auto depth = projection->depth();
    panel_.setProjectionDimensions(width, height, width, height, depth);
    auto status = QStringLiteral("已加载 %1 帧投影（%2 × %3，%4）")
        .arg(depth).arg(width).arg(height).arg(RawScalarTypeName(projection->type()));
    if (projection->type() != RawScalarType::UInt16)
        status += QStringLiteral("。FDKRecon 当前要求 UInt16 投影。");
    panel_.setStatusText(status);

    controller_ = std::make_unique<ReconController>(&panel_, std::move(projection),
        std::bind_front(&ReconstructionWorkflowController::installHostResult, this), nullptr,
        std::bind_front(&ReconstructionWorkflowController::beforeStart, this));
    controller_->setDeviceResultCallback(std::bind_front(&ReconstructionWorkflowController::installCudaResult, this));
    controller_->setSharedOutputAllocator([this](const ReconParam& param, bool convertToUInt16) {
        std::uint64_t byteLength = param.DataType == RECON_DATA_UINT16 || convertToUInt16
            ? sizeof(std::uint16_t) : sizeof(float);
        for (const auto dimension : {param.Rxn, param.Ryn, param.Rzn}) {
            if (!dimension || byteLength > std::numeric_limits<std::uint64_t>::max() / dimension)
                throw std::overflow_error("reconstruction volume byte count overflow");
            byteLength *= dimension;
        }
        QString error;
        auto output = volumeDisplay_.createSharedOutput(byteLength, error);
        if (!output) throw std::runtime_error(error.toUtf8().constData());
        return output;
    });
}

bool ReconstructionWorkflowController::isActive() const noexcept {
    return controller_ && controller_->isActive();
}

void ReconstructionWorkflowController::stopForShutdown() {
    shuttingDown_ = true;
    installPermit_.reset();
    controller_.reset();
}

bool ReconstructionWorkflowController::importIsBusy() const noexcept {
    return imports_.hasDialog() || imports_.isActive();
}

void ReconstructionWorkflowController::beforeStart(ReconController::StartStage stage,
    const ReconParam& submitted, ReconBackend) {
    if (stage == ReconController::StartStage::Settled) {
        installPermit_.reset();
        return;
    }
    installPermit_.reset();
    if (shuttingDown_ || importIsBusy())
        throw std::runtime_error("Data import is active; reconstruction cannot start.");

    if (stage == ReconController::StartStage::CheckAvailability) {
        refreshActions_();
        // Poll until the controller settles its input and result delivery.
        imports_.startIdlePolling();
        return;
    }

    auto viewReference = mpr_.referenceSnapshot();
    QString error;
    if (!volumeDisplay_.retire(mpr_, error)) throw std::runtime_error(error.toUtf8().constData());
    qCDebug(reconstructionLifecycle) << "Reconstruction: old volume retired; output allocation permitted";
    installPermit_ = InstallPermit{
        {submitted.Rxn, submitted.Ryn, submitted.Rzn},
        {submitted.RxStep, submitted.RyStep, submitted.RzStep},
        MprWorkspaceController::outputGridRotation(submitted), std::move(viewReference), submitted.DataType};
}

ReconstructionWorkflowController::InstallPermit ReconstructionWorkflowController::takeInstallPermit(
    const char* failureMessage) {
    Q_ASSERT(QThread::currentThread() == panel_.thread());
    auto permit = std::exchange(installPermit_, std::nullopt);
    if (!permit || shuttingDown_ || importIsBusy() || !isActive())
        throw std::runtime_error(failureMessage);
    return std::move(*permit);
}

void ReconstructionWorkflowController::installHostResult(RawVolumeData candidate) {
    const auto permit = takeInstallPermit("Reconstruction has no active volume installation permit.");
    if (!candidate.width || !candidate.height || !candidate.depth || !imaging::IsValidScalarType(candidate.type))
        throw std::runtime_error("Reconstruction returned invalid volume metadata.");

    const RawScalarType expectedType = permit.dataType == RECON_DATA_UINT16 ? RawScalarType::UInt16
                                                                            : RawScalarType::Float32;
    if (std::array{candidate.width, candidate.height, candidate.depth} != permit.counts ||
        std::array{candidate.spacingX, candidate.spacingY, candidate.spacingZ} != permit.spacing ||
        candidate.type != expectedType)
        throw std::runtime_error(
            "Reconstruction result dimensions, spacing, or scalar type do not match the submitted parameters.");

    const auto bytes = static_cast<std::uint64_t>(candidate.bytes.size());
    const auto rowBytes = static_cast<std::uint64_t>(candidate.width) * RawScalarSize(candidate.type);
    if (!rowBytes || candidate.height > bytes / rowBytes / candidate.depth ||
        rowBytes * candidate.height * candidate.depth != bytes)
        throw std::runtime_error("Reconstruction result byte count does not match its dimensions and scalar type.");

    QString error;
    const auto* reference = permit.viewReference ? &*permit.viewReference : nullptr;
    if (!volumeDisplay_.installHost(std::move(candidate), mpr_, error, reference, permit.gridRotation))
        throw std::runtime_error(error.toUtf8().constData());
    qCDebug(reconstructionLifecycle) << "FDK: volume installed";
}

void ReconstructionWorkflowController::installCudaResult(app::CudaVolume candidate) {
    constexpr auto failureMessage = "CUDA reconstruction has no active volume installation permit.";
    const auto permit = takeInstallPermit(failureMessage);
    if (volumeDisplay_.hasVolumeLease()) throw std::runtime_error(failureMessage);

    const auto* source = candidate.view();
    const RawScalarType expectedType = permit.dataType == RECON_DATA_UINT16 ? RawScalarType::UInt16
                                                                            : RawScalarType::Float32;
    if (!source || (permit.dataType != RECON_DATA_FLOAT32 && permit.dataType != RECON_DATA_UINT16) ||
        source->scalarType != expectedType || source->geometry.sizeXYZ != permit.counts ||
        source->geometry.spacingMm != permit.spacing)
        throw std::runtime_error("CUDA volume metadata does not match the submitted parameters.");

    QString error;
    const auto* reference = permit.viewReference ? &*permit.viewReference : nullptr;
    if (!volumeDisplay_.installCuda(std::move(candidate), mpr_, error, reference, permit.gridRotation))
        throw std::runtime_error(error.toUtf8().constData());
}

} // namespace vg::ui
