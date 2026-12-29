#include "ReconController.h"
#include "../../app/StartupLog.h"

#include <QDebug>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QPushButton>
#include <QTimer>

#include <atomic>
#include <cmath>
#include <cstring>
#include <exception>
#include <limits>
#include <new>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {
namespace productLog = vg::startup;
Q_LOGGING_CATEGORY(reconBackendDiagnostics, "vgpromax.recon.backend", QtWarningMsg)

std::uint64_t NextRequestId() noexcept {
    // A panel can survive a controller replacement (e.g. new projections).
    static std::atomic<std::uint64_t> lastId{0};
    return lastId.fetch_add(1, std::memory_order_relaxed) + 1;
}

QString BackendName(ReconBackend backend) {
    switch (backend) {
    case RECON_BACKEND_CUDA: return QStringLiteral("CUDA");
    case RECON_BACKEND_VULKAN_COMPUTE: return QStringLiteral("Vulkan Compute");
    case RECON_BACKEND_CPU: return QStringLiteral("CPU");
    default: return QStringLiteral("尚未启动");
    }
}

QString LoadedModulePath(const wchar_t* moduleName) {
#ifdef _WIN32
    const HMODULE module = GetModuleHandleW(moduleName);
    if (!module) return {};
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    path.resize(length);
    return QString::fromStdWString(path);
#else
    Q_UNUSED(moduleName);
    return {};
#endif
}

void LogLoadedReconModules() {
    const auto fdk = LoadedModulePath(L"FDKRecon.dll");
    const auto cufft = LoadedModulePath(L"cufft64_12.dll");
    qCWarning(reconBackendDiagnostics).noquote()
        << "Loaded FDKRecon.dll:" << (fdk.isEmpty() ? QStringLiteral("<not loaded>") : fdk)
        << "; cufft64_12.dll:" << (cufft.isEmpty() ? QStringLiteral("<not loaded>") : cufft);
}

bool CheckedElementCount(size_t width, size_t height, size_t depth, size_t& count) {
    constexpr size_t limit = (std::numeric_limits<size_t>::max)();
    if (width == 0 || height == 0 || depth == 0 || height > limit / width) return false;
    const size_t framePixels = width * height;
    if (depth > limit / framePixels) return false;
    count = framePixels * depth;
    return true;
}

bool CheckedByteCount(size_t elements, size_t bytesPerElement, qsizetype& bytes) {
    constexpr auto limit = static_cast<size_t>((std::numeric_limits<qsizetype>::max)());
    if (elements > limit / bytesPerElement) return false;
    bytes = static_cast<qsizetype>(elements * bytesPerElement);
    return true;
}

QString ProjectionInputError(const vg::app::AppProjectionInput& projection) {
    if (projection.type() != RawScalarType::UInt16)
        return QStringLiteral("Projection data must be UInt16.");
    if (projection.uint16Pixels().empty())
        return QStringLiteral("The UInt16 projection buffer is not aligned.");
    return {};
}

QString CheckSubmission(const ReconParam& p, const vg::app::AppProjectionInput& projection) {
    size_t count = 0;
    if (p.ImageWidth < 2 || p.ImageHeight < 2 || p.ImageWidth != p.ImageFullWidth ||
        p.ImageHeight != p.ImageFullHeight || p.ImageWidth != projection.width() ||
        p.ImageHeight != projection.height() || p.ImageQuantity != projection.depth() ||
        !CheckedElementCount(p.ImageWidth, p.ImageHeight, p.ImageQuantity, count) ||
        count != projection.uint16Pixels().size())
        return QStringLiteral("重建参数必须与当前完整的 UInt16 投影尺寸及帧数一致。");
    if ((p.DataType != RECON_DATA_FLOAT32 && p.DataType != RECON_DATA_UINT16) ||
        (p.RotateDirection != 0 && p.RotateDirection != 1))
        return QStringLiteral("重建输出类型或扫描旋向无效。");
    const float finiteValues[]{p.StartAngle, p.AngleExtent, p.SDD, p.SOD, p.DetectorOffsetV,
        p.DetectorOffsetH, p.AxisRotateX, p.AxisRotateY, p.AxisOffsetH, p.PxSize, p.PySize,
        p.RxStep, p.RyStep, p.RzStep, p.VoxelxOffset, p.VoxelyOffset, p.VoxelzOffset,
        p.VoxelxRotate, p.VoxelyRotate, p.VoxelzRotate};
    for (const auto value : finiteValues)
        if (!std::isfinite(value)) return QStringLiteral("重建几何参数必须为有限数值。");
    if (!(p.SDD > p.SOD && p.SOD > 0 && std::abs(p.AxisOffsetH) < p.SOD && p.AngleExtent > 0 &&
          p.PxSize > 0 && p.PySize > 0 && p.RxStep > 0 && p.RyStep > 0 && p.RzStep > 0))
        return QStringLiteral("重建距离、扫描范围或像素/体素间距无效。");
    return {};
}

bool ReadBrightField(const ReconPanel::BrightFieldInput& input, const ReconParam& p,
                     std::vector<uint16_t>& pixels, QString& error) {
    const bool tiff = input.isTiff();
    const RawVolumeLayout layout{p.ImageWidth, p.ImageHeight, 1, RawScalarType::UInt16,
                                 input.sourceBigEndian, input.headerOffset, 0};
    size_t lightCount = 0;
    qsizetype lightBytes = 0;
    if (!CheckedElementCount(layout.width, layout.height, 1, lightCount) ||
        !CheckedByteCount(lightCount, sizeof(uint16_t), lightBytes)) {
        error = QStringLiteral("明场尺寸超出可寻址范围。");
        return false;
    }
    const auto isSingleMatchingFrame = [&layout](auto width, auto height, auto depth, auto type) {
        return width == layout.width && height == layout.height && depth == 1 && type == RawScalarType::UInt16;
    };
    const auto wrongLayout = [&error] {
        error = QStringLiteral("明场必须是与当前投影宽高一致的单帧 UInt16 图像。");
        return false;
    };
    const auto checkRawFileSize = [&] {
        const auto bytes = static_cast<std::uint64_t>(lightBytes);
        constexpr auto maxBytes = static_cast<std::uint64_t>((std::numeric_limits<qint64>::max)());
        if (layout.headerOffset > maxBytes - bytes ||
            QFileInfo(input.path).size() != static_cast<qint64>(layout.headerOffset + bytes)) {
            error = QStringLiteral("明场 RAW 大小必须等于文件头加一帧 UInt16 像素数据。");
            return false;
        }
        return true;
    };
    if (!tiff && ((input.width && input.width != layout.width) ||
                  (input.height && input.height != layout.height))) return wrongLayout();
    RawVolumeMetadata metadata;
    const auto probe = tiff ? ProbeTiffVolume(input.path, &metadata, &error)
                            : ProbeRawVolume(input.path, layout, &metadata, &error);
    if (probe != RawVolumeReadStatus::Success) return false;
    if (!isSingleMatchingFrame(metadata.width, metadata.height, metadata.depth, metadata.type) ||
        metadata.payloadBytes != static_cast<std::uint64_t>(lightBytes)) return wrongLayout();
    if (!tiff && !checkRawFileSize()) return false;

    // The reader reopens and validates the file. If the TIFF was replaced with
    // a larger stack after the probe, stop before it can allocate that stack.
    bool changed = false;
    RawVolumeReadControl control;
    control.onProgress = [&](std::uint64_t done, std::uint64_t total) noexcept {
        if (done == 0) changed = total != metadata.payloadBytes;
    };
    control.isCancelled = [&changed] { return changed; };
    RawVolumeData decoded;
    const auto read = tiff ? ReadTiffVolume(input.path, &decoded, &error, control)
                           : ReadRawVolume(input.path, layout, &decoded, &error, control);
    if (read != RawVolumeReadStatus::Success) {
        if (changed) error = QStringLiteral("明场文件在预检后发生变化。");
        return false;
    }
    if (!isSingleMatchingFrame(decoded.width, decoded.height, decoded.depth, decoded.type) ||
        decoded.bytes.size() != lightBytes) return wrongLayout();
    if (!tiff && !checkRawFileSize()) return false;
    pixels.resize(lightCount);
    std::memcpy(pixels.data(), decoded.bytes.constData(), static_cast<size_t>(lightBytes));
    return true;
}

int ProgressPercent(float progress) {
    return std::isfinite(progress) ? static_cast<int>(qBound(0.0f, progress, 1.0f) * 100.0f) : 0;
}

RawVolumePose ReconstructionPose(const ReconParam& submitted) {
    const auto geometry = ReconTask::DescribeOutputGeometry(submitted);
    return {geometry.centerMm, geometry.axisX, geometry.axisY, geometry.axisZ};
}
}

ReconController::ReconController(ReconPanel* panel, vg::app::AppProjectionInput::Ptr projection,
                                 ResultCallback installVolume, QObject* parent, StartCallback beforeStart)
    : QObject(parent), panel_(panel), projection_(projection),
      installVolume_(std::move(installVolume)), beforeStart_(std::move(beforeStart)) {
    pollTimer_ = new QTimer(this);
    pollTimer_->setInterval(50);
    connect(pollTimer_, &QTimer::timeout, this, &ReconController::poll);
    if (panel_) {
        connect(panel_, &ReconPanel::startRequested, this, &ReconController::start);
        connect(panel_, &ReconPanel::cancelRequested, this, &ReconController::cancel);
        if (projection_)
            panel_->setProjectionInput({projection_->width(), projection_->height(), projection_->depth()},
                                       ProjectionInputError(*projection_));
        else
            panel_->setProjectionInput({}, {});
    }
}

ReconController::~ReconController() {
    pollTimer_->stop();
    // No worker will post further metadata after this barrier, before QObject
    // destroys the event receiver and drops remaining queued notifications.
    task_.CancelAndWait();
    if (panel_) {
        disconnect(panel_, nullptr, this, nullptr);
        panel_->setRunning(false);
        panel_->setProjectionInput({}, {});
    }
}

void ReconController::start() {
    if (!panel_ || isActive()) return;
    // Freeze the accepted submission before any UI notifications. No geometry,
    // backend policy or bright-field settings are read from widgets after this.
    settings_ = panel_->reconstructionSettings();
    request_ = settings_.parameters;
    request_.lightImage = nullptr;
    requestedBackend_ = static_cast<ReconBackend>(settings_.backend);
    productLog::event(productLog::Level::Info, "recon.request.begin", requestedBackend_);
    productLog::event(productLog::Level::Info, "recon.request.output-count-x", request_.Rxn);
    productLog::event(productLog::Level::Info, "recon.request.output-count-y", request_.Ryn);
    productLog::event(productLog::Level::Info, "recon.request.output-count-z", request_.Rzn);
    productLog::event(productLog::Level::Info, "recon.request.output-spacing-x-nanometers",
                      std::llround(static_cast<double>(request_.RxStep) * 1000000.0));
    productLog::event(productLog::Level::Info, "recon.request.output-spacing-y-nanometers",
                      std::llround(static_cast<double>(request_.RyStep) * 1000000.0));
    productLog::event(productLog::Level::Info, "recon.request.output-spacing-z-nanometers",
                      std::llround(static_cast<double>(request_.RzStep) * 1000000.0));
    productLog::event(productLog::Level::Info, "recon.request.axis-offset-h-nanometers",
                      std::llround(static_cast<double>(request_.AxisOffsetH) * 1000000.0));
    productLog::event(productLog::Level::Info, "recon.request.axis-tilt-x-microdegrees",
                      std::llround(static_cast<double>(request_.AxisRotateX) * 1000000.0));
    productLog::event(productLog::Level::Info, "recon.request.axis-tilt-y-microdegrees",
                      std::llround(static_cast<double>(request_.AxisRotateY) * 1000000.0));
    productLog::event(productLog::Level::Info, "recon.request.voxel-offset-x-nanometers",
                      std::llround(static_cast<double>(request_.VoxelxOffset) * 1000000.0));
    productLog::event(productLog::Level::Info, "recon.request.voxel-offset-y-nanometers",
                      std::llround(static_cast<double>(request_.VoxelyOffset) * 1000000.0));
    productLog::event(productLog::Level::Info, "recon.request.voxel-offset-z-nanometers",
                      std::llround(static_cast<double>(request_.VoxelzOffset) * 1000000.0));
    productLog::event(productLog::Level::Info, "recon.request.voxel-rotation-x-microdegrees",
                      std::llround(static_cast<double>(request_.VoxelxRotate) * 1000000.0));
    productLog::event(productLog::Level::Info, "recon.request.voxel-rotation-y-microdegrees",
                      std::llround(static_cast<double>(request_.VoxelyRotate) * 1000000.0));
    productLog::event(productLog::Level::Info, "recon.request.voxel-rotation-z-microdegrees",
                      std::llround(static_cast<double>(request_.VoxelzRotate) * 1000000.0));
    auto& brightField = settings_.brightField;
    // The panel clears the path to disable external bright-field correction.
    brightField.path = brightField.path.trimmed();
    if (!brightField.path.isEmpty()) brightField.path = QFileInfo(brightField.path).absoluteFilePath();
    const auto id = requestId_ = NextRequestId();
    backendAnnounced_ = false;
    probeCpuReason_.clear();
    const QPointer<ReconController> guard(this);
    phase_ = Phase::Preparing;
    panel_->clearError();
    panel_->beginReconRequest(id);
    panel_->setStatusText(QStringLiteral("Checking reconstruction availability..."));
    panel_->setProgress(0);
    if (!guard || id != requestId_ || phase_ != Phase::Preparing) return;
    if (!panel_) {
        productLog::event(productLog::Level::Info, "recon.cancelled");
        finish(QStringLiteral("Reconstruction start cancelled."));
        return;
    }
    if (!projection_) {
        fail(QStringLiteral("当前没有可用的投影数据，无法开始重建。"));
        return;
    }
    const QString validationError = CheckSubmission(request_, *projection_);
    if (!validationError.isEmpty()) {
        fail(validationError);
        return;
    }
    const auto scalarType = request_.DataType == RECON_DATA_UINT16 ? RawScalarType::UInt16
                                                                    : RawScalarType::Float32;
    size_t voxelCount = 0;
    const auto bytesPerVoxel = static_cast<size_t>(RawScalarSize(scalarType));
    if (!CheckedElementCount(request_.Rxn, request_.Ryn, request_.Rzn, voxelCount) ||
        !bytesPerVoxel || voxelCount > std::numeric_limits<size_t>::max() / bytesPerVoxel) {
        fail(QStringLiteral("Reconstruction output size exceeds the addressable range."));
        return;
    }
    if (!installVolume_ && !installDeviceVolume_) {
        fail(QStringLiteral("No reconstruction result handler is available."));
        return;
    }
    if (requestedBackend_ == RECON_BACKEND_CUDA && !installDeviceVolume_) {
        fail(QStringLiteral("No resident CUDA result handler is available."));
        return;
    }
    if (!runStartGate(StartStage::CheckAvailability)) return;

    // This does not create a reconstruction handle or allocate a result volume.
    // The preflight predicts neither residence nor the actual backend of a future
    // handle; do not publish it as an actual selection or force its result.
    ReconBackend probed = RECON_BACKEND_NONE;
    const auto probeCode = Recon_ProbeBackend(requestedBackend_, request_.deviceId, &probed, nullptr, 0);
    LogLoadedReconModules();
    // The pointer is thread-local and valid only until the next engine operation.
    // Own the UTF-8 diagnostic now, before reading input or dispatching work.
    const bool autoCpu = requestedBackend_ == RECON_BACKEND_AUTOMATIC && probed == RECON_BACKEND_CPU;
    const auto probeDiagnostic = probeCode != RECON_SUCCESS || autoCpu
        ? QString::fromUtf8(Recon_GetLastError(nullptr)) : QString{};
    if (probeCode != RECON_SUCCESS) {
        productLog::event(productLog::Level::Error, "error.recon.backend.probe", probeCode);
        fail(QStringLiteral("重建后端预检失败：%1。现有体数据未改变。")
                 .arg(probeDiagnostic.isEmpty() ? QStringLiteral("无法使用请求的后端") : probeDiagnostic));
        return;
    }
    if (autoCpu) probeCpuReason_ = probeDiagnostic;
    if (probed != RECON_BACKEND_CUDA && request_.DataType == RECON_DATA_UINT16) {
        fail(QStringLiteral("UInt16 自动窗输出需要 CUDA 驻留重建，请选择可用的 CUDA 后端。现有体数据未改变。"));
        return;
    }
    convertResidentOutputToUInt16_ = request_.DataType == RECON_DATA_UINT16 && probed == RECON_BACKEND_CUDA;
    if (probed == RECON_BACKEND_CUDA ? !installDeviceVolume_ : !installVolume_) {
        fail(QStringLiteral("当前后端没有可用的重建结果接收方。现有体数据未改变。"));
        return;
    }
    prepareAndRun(brightField, probed == RECON_BACKEND_CUDA);
}

bool ReconController::runStartGate(StartStage stage) {
    if (!beforeStart_) {
        fail(QStringLiteral("The application has no reconstruction start handler."));
        return false;
    }

    const QPointer<ReconController> guard(this);
    const auto callback = beforeStart_;
    const ReconParam submitted = request_;
    const auto backend = requestedBackend_;
    phase_ = Phase::CheckingStart;
    cancelStartRequested_ = false;
    QString error;
    try {
        callback(stage, submitted, backend);
    } catch (const std::exception& exception) {
        error = QString::fromUtf8(exception.what());
        if (error.isEmpty()) error = QStringLiteral("The application declined to start reconstruction.");
    } catch (...) {
        error = QStringLiteral("The application declined to start reconstruction.");
    }

    if (!guard) return false;
    if (cancelStartRequested_ || !panel_) {
        productLog::event(productLog::Level::Info, "recon.cancelled");
        finish(QStringLiteral("Reconstruction start cancelled."));
        return false;
    }
    if (!error.isEmpty()) {
        fail(error);
        return false;
    }
    phase_ = Phase::Preparing;
    return true;
}

void ReconController::prepareAndRun(const ReconPanel::BrightFieldInput& input, bool requireSharedOutput) {
    if (!panel_ || phase_ != Phase::Preparing) return;
    pendingStartError_.clear();
    panel_->cancelButton()->setEnabled(false);
    std::vector<uint16_t> lightImage;
    const auto* projection = projection_;
    const auto pixels = projection ? projection->uint16Pixels() : std::span<const uint16_t>{};
    if (pixels.empty()) {
        fail(QStringLiteral("No valid UInt16 projection storage is available."));
        return;
    }
    if (!input.path.isEmpty()) {
        panel_->setStatusText(QStringLiteral("正在检查并读取明场…"));
        try {
            QString error;
            if (!ReadBrightField(input, request_, lightImage, error)) {
                if (error.isEmpty()) error = QStringLiteral("无法读取明场文件。");
                fail(QStringLiteral("明场读取失败：%1 现有体数据未改变。").arg(error));
                return;
            }
        } catch (const std::bad_alloc&) {
            fail(QStringLiteral("没有足够内存读取明场。现有体数据未改变。"));
            return;
        } catch (...) {
            fail(QStringLiteral("读取明场时发生错误。现有体数据未改变。"));
            return;
        }
    }

    if (!runStartGate(StartStage::BeforeOutputAllocation)) return;

    bool started = false;
    try {
        productLog::event(productLog::Level::Info, "recon.worker.dispatch");
        qCWarning(reconBackendDiagnostics).noquote()
            << "FDK input: ImageWidth=" << request_.ImageWidth
            << "ImageHeight=" << request_.ImageHeight
            << "ImageQuantity=" << request_.ImageQuantity
            << "Rxn=" << request_.Rxn << "Ryn=" << request_.Ryn << "Rzn=" << request_.Rzn
            << "DataType=" << (request_.DataType == RECON_DATA_FLOAT32 ? "Float32" : "UInt16")
            << "requested=" << BackendName(requestedBackend_);
        ReconParam taskParam = request_;
        if (!task_.SetFilterType(settings_.filterType, settings_.parkerWeighting,
                                 static_cast<float>(settings_.filterCutoff),
                                 static_cast<float>(settings_.verticalSmoothing)))
            throw std::runtime_error("Unable to configure the selected FDK filter.");
        vg::app::SharedVolumeOutput sharedOutput;
        if (requireSharedOutput) {
            sharedOutput = allocateSharedOutput_(request_, convertResidentOutputToUInt16_);
            if (!sharedOutput)
                throw std::runtime_error("无法分配单份全分辨率体数据：显存和系统内存后备均不可用。");
        }
        if (convertResidentOutputToUInt16_) taskParam.DataType = RECON_DATA_FLOAT32;
        taskParam.lightImage = lightImage.empty() ? nullptr : lightImage.data();
        started = task_.StartForDisplay(taskParam, {projection, pixels}, requestedBackend_,
            [](size_t byteCount) {
                auto bytes = std::make_unique<QByteArray>(static_cast<qsizetype>(byteCount), Qt::Uninitialized);
                auto* output = bytes->data();
                return ReconTask::WritableOutput{ReconOwnedBuffer::from(std::move(bytes)), output, byteCount};
            }, [this, id = requestId_](const ReconTask::BackendSelection& selection) {
                QMetaObject::invokeMethod(this, [this, id, selection] {
                    publishActualBackend(id, selection);
                }, Qt::QueuedConnection);
            }, convertResidentOutputToUInt16_, std::move(sharedOutput), false);
        reconTimer_.start();
    } catch (const std::exception& exception) {
        fail(QString::fromUtf8(exception.what()));
        return;
    } catch (...) {
        fail(QStringLiteral("Failed to start the reconstruction worker."));
        return;
    }

    phase_ = Phase::Running;
    panel_->cancelButton()->setEnabled(true);
    panel_->setStatusText(QStringLiteral("Reconstructing..."));
    pollTimer_->start();
    if (!started) poll();
}

void ReconController::setDeviceResultCallback(DeviceResultCallback installVolume) {
    installDeviceVolume_ = std::move(installVolume);
}

void ReconController::setSharedOutputAllocator(SharedOutputAllocator allocateOutput) {
    allocateSharedOutput_ = std::move(allocateOutput);
}

void ReconController::cancel() {
    if (phase_ == Phase::CheckingStart) {
        cancelStartRequested_ = true;
        if (panel_) panel_->cancelButton()->setEnabled(false);
        return;
    }
    if (phase_ == Phase::Preparing) {
        productLog::event(productLog::Level::Info, "recon.cancelled");
        finish(QStringLiteral("Reconstruction start cancelled."));
        return;
    }
    if (phase_ == Phase::Delivering) {
        ReconTask::Result discarded;
        task_.TakeResult(&discarded);
        discarded = {};
        productLog::event(productLog::Level::Info, "recon.cancelled");
        finish(QStringLiteral("Reconstruction cancelled."));
        return;
    }
    if (phase_ != Phase::Running) return;
    phase_ = Phase::Cancelling;
    task_.Cancel();
    if (panel_) {
        panel_->cancelButton()->setEnabled(false);
        panel_->setStatusText(QStringLiteral("Cancellation requested..."));
    }
}

void ReconController::poll() {
    if (phase_ != Phase::Running && phase_ != Phase::Cancelling) return;

    const QPointer<ReconController> guard(this);
    const auto id = requestId_;
    const auto status = task_.Status();
    if (!backendAnnounced_)
        publishActualBackend(id, {status.requestedBackend, status.selectedBackend,
                                  status.cudaDeviceOrdinal, status.cudaDeviceName,
                                  status.backendFallbackReason});
    if (!guard || id != requestId_ || (phase_ != Phase::Running && phase_ != Phase::Cancelling)) return;
    if (status.state == ReconTask::State::Running) {
        if (panel_) panel_->setProgress(qMin(99, ProgressPercent(status.progress)));
        return;
    }

    if (phase_ == Phase::Cancelling || status.state != ReconTask::State::Succeeded) {
        ReconTask::Result discarded;
        if (!task_.TakeResult(&discarded)) return;
        discarded = {};
        if (panel_) panel_->setProgress(qMin(99, ProgressPercent(status.progress)));
        if (phase_ != Phase::Cancelling && status.state != ReconTask::State::Cancelled) {
            productLog::event(productLog::Level::Error, "error.recon.worker.result", status.code);
            fail(QString::fromStdString(status.message));
            return;
        }
        if (!pendingStartError_.isEmpty()) {
            const auto error = std::exchange(pendingStartError_, {});
            fail(error);
            return;
        }
        productLog::event(productLog::Level::Info, "recon.cancelled");
        finish(QStringLiteral("Reconstruction cancelled."));
        return;
    }

    qCWarning(reconBackendDiagnostics) << "Recon_Run completed in"
                                       << reconTimer_.elapsed() << "ms";

    pollTimer_->stop();
    phase_ = Phase::Delivering;
    if (panel_) panel_->setStatusText(QStringLiteral("Installing reconstruction result..."));
    try {
        QTimer::singleShot(0, this, [this, id = requestId_] { deliverResult(id); });
    } catch (...) {
        ReconTask::Result discarded;
        task_.TakeResult(&discarded);
        discarded = {};
        fail(QStringLiteral("Failed to schedule reconstruction result delivery."));
    }
}

void ReconController::publishActualBackend(std::uint64_t id, const ReconTask::BackendSelection& selection) {
    if (id != requestId_ || phase_ == Phase::Idle || backendAnnounced_ ||
        selection.selectedBackend == RECON_BACKEND_NONE)
        return;
    if (!panel_) {
        task_.Cancel();
        return;
    }
    backendAnnounced_ = true;
    productLog::event(productLog::Level::Info, "recon.backend.selected", selection.selectedBackend);
    QString backend = BackendName(selection.selectedBackend);
    if (selection.selectedBackend == RECON_BACKEND_CUDA) {
        if (!selection.cudaDeviceName.empty())
            backend = QStringLiteral("CUDA · %1").arg(QString::fromStdString(selection.cudaDeviceName));
        else if (selection.cudaDeviceOrdinal >= 0)
            backend = QStringLiteral("CUDA · 设备 %1").arg(selection.cudaDeviceOrdinal);
    }
    QString reason;
    if (selection.selectedBackend == RECON_BACKEND_CPU) {
        if (selection.requestedBackend == RECON_BACKEND_AUTOMATIC) {
            const auto detail = selection.backendFallbackReason.empty()
                ? probeCpuReason_ : QString::fromStdString(selection.backendFallbackReason);
            if (!detail.isEmpty())
                qCDebug(reconBackendDiagnostics).noquote() << "Request" << id << "FDK Auto -> CPU:" << detail;
            reason = QStringLiteral("未检测到本版本支持的 CUDA 计算设备，已自动使用 CPU。");
        } else if (selection.requestedBackend == RECON_BACKEND_CPU) {
            reason = QStringLiteral("调试指定 CPU");
        }
    }
    qCWarning(reconBackendDiagnostics).noquote()
        << "FDK backend selection: requested=" << BackendName(selection.requestedBackend)
        << "(" << static_cast<int>(selection.requestedBackend) << ") actual=" << backend
        << "(" << static_cast<int>(selection.selectedBackend) << ")";
    LogLoadedReconModules();
    const QPointer<ReconController> guard(this);
    panel_->setReconActualBackend(id, backend, reason);
    if (guard && id == requestId_ && phase_ != Phase::Idle)
        task_.AcknowledgeSelection();
}

void ReconController::deliverResult(std::uint64_t requestId) {
    if (phase_ != Phase::Delivering || requestId != requestId_) return;
    phase_ = Phase::Installing;
    if (panel_) panel_->cancelButton()->setEnabled(false);
    ReconTask::Result result;
    if (!task_.TakeResult(&result)) {
        fail(QStringLiteral("Reconstruction result is no longer available."));
        return;
    }
    if (result.cudaVolume) {
        const auto* volume = result.cudaVolume.view();
        const bool systemMemory = volume && volume->systemMemory;
        const auto callback = installDeviceVolume_;
        if (!panel_ || !callback || !result.cudaVolume || result.code != RECON_SUCCESS ||
            (result.dataType != RECON_DATA_FLOAT32 && result.dataType != RECON_DATA_UINT16) || result.hostOutput) {
            result.cudaVolume.reset();
            fail(QStringLiteral("No valid resident CUDA result or CUDA volume installer is available."));
            return;
        }
        const QPointer<ReconController> guard(this);
        try {
            callback(std::move(result.cudaVolume));
        } catch (const std::exception& exception) {
            if (guard) fail(QStringLiteral("CUDA volume installation failed: %1").arg(QString::fromUtf8(exception.what())));
            return;
        } catch (...) {
            if (guard) fail(QStringLiteral("CUDA volume installation failed."));
            return;
        }
        if (guard && panel_) panel_->setProgress(100);
        if (guard) {
            productLog::event(productLog::Level::Info, "recon.result.installed");
            finish(systemMemory ? QStringLiteral("Reconstruction completed: shared system-memory volume installed.")
                                : QStringLiteral("Reconstruction completed: shared GPU volume installed."));
        }
        return;
    }
    if (!panel_ || !installVolume_) {
        result.hostOutput.reset();
        fail(QStringLiteral("No reconstruction result handler is available."));
        return;
    }

    const bool isUInt16 = result.dataType == RECON_DATA_UINT16;
    const RawScalarType expectedType = isUInt16 ? RawScalarType::UInt16 : RawScalarType::Float32;
    size_t expectedCount = 0;
    qsizetype bytes = 0;
    auto* output = static_cast<QByteArray*>(result.hostOutput.get());
    if (result.code != RECON_SUCCESS || result.dataType != request_.DataType || result.scalarType != expectedType ||
        !CheckedElementCount(request_.Rxn, request_.Ryn, request_.Rzn, expectedCount) ||
        !CheckedByteCount(expectedCount, vg::imaging::ScalarTypeSize(expectedType), bytes) ||
        !output || output->size() != bytes || result.hostOutputBytes != static_cast<size_t>(bytes)) {
        result.hostOutput.reset();
        fail(QStringLiteral("Reconstruction result does not match the submitted volume dimensions or data type."));
        return;
    }

    const QPointer<ReconController> guard(this);
    try {
        RawVolumeData volume;
        volume.bytes = std::move(*output);
        result.hostOutput.reset();
        volume.width = request_.Rxn;
        volume.height = request_.Ryn;
        volume.depth = request_.Rzn;
        volume.spacingX = static_cast<double>(request_.RxStep);
        volume.spacingY = static_cast<double>(request_.RyStep);
        volume.spacingZ = static_cast<double>(request_.RzStep);
        volume.pose = ReconstructionPose(request_);
        volume.type = expectedType;
        volume.sourcePath = QStringLiteral("reconstruction");
        const auto callback = installVolume_;
        callback(std::move(volume));
    } catch (const std::bad_alloc&) {
        if (guard) fail(QStringLiteral("Not enough memory to install reconstruction result."));
        return;
    } catch (const std::exception& error) {
        if (guard) {
            const QString reason = QString::fromUtf8(error.what());
            fail(reason.isEmpty() ? QStringLiteral("Failed to install reconstruction result.") : reason);
        }
        return;
    } catch (...) {
        if (guard) fail(QStringLiteral("Failed to install reconstruction result."));
        return;
    }

    if (!guard) return;
    if (panel_) panel_->setProgress(100);
    if (guard) {
        productLog::event(productLog::Level::Info, "recon.result.installed");
        finish(QStringLiteral("Reconstruction completed."));
    }
}

void ReconController::finish(const QString& status, const QString& error) {
    pollTimer_->stop();
    const QPointer<ReconController> guard(this);
    if (panel_) {
        panel_->finishReconRequest(requestId_, backendAnnounced_ ? status : status + QStringLiteral("（尚未启动）"));
        if (!guard) return;
        // Consume a temporary debug override; a later ordinary start is Auto.
        if (panel_ && panel_->debugBackendOverride()) panel_->setDebugBackendOverride(false);
        if (!guard) return;
        // Changing the options can revalidate the panel and clear an old error.
        // Publish this request's runtime diagnostic after the reset.
        if (panel_ && !error.isEmpty()) panel_->setErrorText(error);
    }
    phase_ = Phase::Idle;
    pendingStartError_.clear();
    // Settled is an internal lifecycle callback. Let a broken teardown
    // contract propagate instead of silently claiming that the request ended
    // normally while an old volume may still be leased.
    if (beforeStart_) beforeStart_(StartStage::Settled, request_, requestedBackend_);
}

void ReconController::fail(const QString& message) {
    productLog::event(productLog::Level::Error, "error.recon.failed");
    const QString status = QStringLiteral("Reconstruction failed.");
    finish(status, message.isEmpty() ? status : message);
}

