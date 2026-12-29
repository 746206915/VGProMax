#include "VolumeDisplayController.h"

#include "../volume3d/Volume3DCanvas.h"
#include "../volume3d/Volume3DCudaInterop.h"
#include "../widgets/GrayscaleWindowController.h"

#include <QLabel>
#include <QFileInfo>
#include <QSaveFile>
#include <QLoggingCategory>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <span>
#include <utility>

namespace vg::ui {
namespace {

Q_LOGGING_CATEGORY(displayVolumeLifecycle, "vgpromax.volume.lifecycle", QtWarningMsg)

QString sliceBackendStatus(const std::optional<SliceBackend>& backend) {
    if (!backend) return QStringLiteral("内存");
    switch (*backend) {
    case SLICE_BACKEND_CUDA: return QStringLiteral("CUDA");
    case SLICE_BACKEND_VULKAN: return QStringLiteral("Vulkan");
    case SLICE_BACKEND_CPU: return QStringLiteral("内存");
    }
    return QStringLiteral("内存");
}

app::VolumeGeometry hostGeometry(const RawVolumeData& data) {
    return {{data.width, data.height, data.depth}, {data.spacingX, data.spacingY, data.spacingZ},
            data.pose.centerMm, data.pose.axisX, data.pose.axisY, data.pose.axisZ};
}

mpr::Vec3d toVector(const std::array<double, 3>& values) {
    return {values[0], values[1], values[2]};
}

mpr::VolumeView hostVolumeView(const RawVolumeData& data) {
    mpr::VolumeView view;
    view.data = data.bytes.constData();
    view.byteLength = static_cast<std::size_t>(data.bytes.size());
    view.sizeX = data.width;
    view.sizeY = data.height;
    view.sizeZ = data.depth;
    view.scalarType = data.type;
    view.spacingX = data.spacingX;
    view.spacingY = data.spacingY;
    view.spacingZ = data.spacingZ;
    view.center = toVector(data.pose.centerMm);
    view.axisX = toVector(data.pose.axisX);
    view.axisY = toVector(data.pose.axisY);
    view.axisZ = toVector(data.pose.axisZ);
    return view;
}

std::optional<gray_sampling::Range> initialSliceRange(const mpr::planner::MprSlices& slices) {
    // Window the device volume using the delivered slices to avoid a
    // separate whole-volume readback.
    double low = std::numeric_limits<double>::infinity();
    double high = -low;
    for (const auto& slice : slices.pixels) {
        for (std::size_t offset = 0; offset < slice.byteSize(); offset += sizeof(float)) {
            float value;
            std::memcpy(&value, slice.data() + offset, sizeof(value));
            if (std::isfinite(value)) {
                low = std::min(low, static_cast<double>(value));
                high = std::max(high, static_cast<double>(value));
            }
        }
    }
    if (!std::isfinite(low)) return std::nullopt;
    return std::pair{low, high};
}

std::pair<float, float> displayEndpoints(const std::optional<gray_sampling::Range>& range) {
    if (!range) return {-0.5f, 0.5f};
    const auto [low, high] = *range;
    const float center = static_cast<float>((low + high) * 0.5);
    const float width = high > low ? static_cast<float>(std::clamp(high - low,
        static_cast<double>(std::numeric_limits<float>::epsilon()),
        static_cast<double>(std::numeric_limits<float>::max()))) : 1.0f;
    float displayLow = center - width * 0.5f;
    float displayHigh = center + width * 0.5f;
    if (!(displayHigh > displayLow)) {
        if (center > 0) displayLow = std::nextafter(center, 0.0f);
        else displayHigh = std::nextafter(center, std::numeric_limits<float>::max());
    }
    return {displayLow, displayHigh};
}

} // namespace

VolumeDisplayController::VolumeDisplayController(Volume3DCanvas& canvas3D, QWidget& surface3D,
                                                 QLabel& unavailable3D, QLabel& volumeInfo,
                                                 GrayscaleWindowController& grayWindow)
    : canvas3D_(canvas3D), surface3D_(surface3D), unavailable3D_(unavailable3D), volumeInfo_(volumeInfo),
      grayWindow_(grayWindow) {}

std::optional<app::VolumeGeometry> VolumeDisplayController::currentGeometry() const {
    if (shuttingDown_ || !sliceSession_.hasVolume()) return std::nullopt;
    if (const auto* cuda = cudaVolume_.view()) return cuda->geometry;
    if (hasHostVolume()) return hostGeometry(hostVolume_);
    return std::nullopt;
}

bool VolumeDisplayController::hasHostVolume() const noexcept {
    return !hostVolume_.bytes.isEmpty();
}

bool VolumeDisplayController::hasVolumeLease() const noexcept {
    return cudaVolume_ || hasHostVolume();
}

QString VolumeDisplayController::sourceDirectory() const {
    if (sourcePath_.isEmpty()) return {};
    const QFileInfo info(sourcePath_);
    return info.isAbsolute() ? info.absolutePath() : QString{};
}

bool VolumeDisplayController::saveVolume(const QString& path, QString& error, const std::atomic_bool& cancelled,
                                         std::function<void(std::uint64_t, std::uint64_t)> progress) const {
    error.clear();
    const RawVolumeData* host = hasHostVolume() ? &hostVolume_ : nullptr;
    const auto* cuda = cudaVolume_.view();
    const auto total = host ? static_cast<std::uint64_t>(host->bytes.size()) : cuda ? cuda->byteLength : 0;
    if (!total) {
        error = QStringLiteral("当前没有可保存的体数据。");
        return false;
    }
    if (cancelled.load()) return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        error = QStringLiteral("无法写入体数据文件：%1\n%2").arg(path, file.errorString());
        return false;
    }
    constexpr std::uint64_t chunkBytes = 16ull * 1024ull * 1024ull;
    const char* hostData = host ? host->bytes.constData()
        : cuda && cuda->systemMemory ? reinterpret_cast<const char*>(cuda->hostAddress) : nullptr;
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    std::unique_ptr<vg::volume3d::cuda::HostReadback> readback;
    if (!hostData) {
        readback = vg::volume3d::cuda::createHostReadback(cudaVolume_,
            static_cast<std::size_t>(std::min(chunkBytes, total)));
        if (!readback) {
            error = QStringLiteral("无法创建 CUDA 分块回读缓冲区。");
            return false;
        }
    }
#else
    if (!hostData) {
        error = QStringLiteral("当前构建不支持 CUDA 分块回读。");
        return false;
    }
#endif
    std::uint64_t offset = 0;
    while (offset < total) {
        if (cancelled.load()) return false;
        const auto size = std::min<std::uint64_t>(chunkBytes, total - offset);
        const char* data = hostData ? hostData + offset : nullptr;
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
        if (readback) {
            if (!readback->copy(offset, static_cast<std::size_t>(size))) {
                error = QStringLiteral("CUDA 体数据分块回读失败（字节偏移 %1）。").arg(offset);
                return false;
            }
            data = readback->data();
        }
#endif
        if (cancelled.load()) return false;
        if (file.write(data, static_cast<qint64>(size)) != static_cast<qint64>(size)) {
            error = QStringLiteral("写入体数据文件失败：%1\n%2").arg(path, file.errorString());
            return false;
        }
        offset += size;
        if (progress) progress(offset, total);
    }
    if (cancelled.load()) return false;
    if (!file.commit()) {
        error = QStringLiteral("无法完成体数据文件写入：%1\n%2").arg(path, file.errorString());
        return false;
    }
    error.clear();
    return true;
}

app::SharedVolumeOutput VolumeDisplayController::createSharedOutput(std::uint64_t byteLength, QString& error) {
    Q_ASSERT(QThread::currentThread() == thread());
    if (shuttingDown_ || hasVolumeLease()) {
        error = QStringLiteral("旧体数据尚未退役，拒绝分配重建体数据。");
        return {};
    }
    QString detail;
    auto output = canvas3D_.createSharedOutput(byteLength, &detail);
    if (!output)
        error = detail.isEmpty()
            ? QStringLiteral("无法分配全分辨率体数据缓冲；CUDA 显存和系统内存均不可用。")
            : detail;
    else
        error.clear();
    return output;
}

bool VolumeDisplayController::installImported(RawVolumeData candidate, MprWorkspaceController& mpr,
                                              QString& error) {
    return installHostVolume(std::move(candidate), mpr, error, HostVolumeSource::Imported, nullptr, std::nullopt);
}

bool VolumeDisplayController::installHost(RawVolumeData candidate, MprWorkspaceController& mpr,
                                          QString& error, const MprWorkspaceController::ReferenceSnapshot* reference,
                                          std::optional<MprWorkspaceController::BodyRotation> gridRotation) {
    return installHostVolume(std::move(candidate), mpr, error, HostVolumeSource::Reconstructed, reference, gridRotation);
}

bool VolumeDisplayController::installHostVolume(RawVolumeData candidate, MprWorkspaceController& mpr,
                                                QString& error, HostVolumeSource source,
                                                const MprWorkspaceController::ReferenceSnapshot* reference,
                                                std::optional<MprWorkspaceController::BodyRotation> gridRotation) {
    Q_ASSERT(QThread::currentThread() == thread());
    if (hasVolumeLease()) {
        error = QStringLiteral("旧体数据尚未退役，拒绝安装新体数据。");
        return false;
    }
    if (!candidate.depth || candidate.depth - 1 > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
        error = QStringLiteral("体数据层数超出滑块范围。");
        return false;
    }

    // Imported UInt16/Float32 volumes prefer the single shared CUDA/Vulkan
    // buffer so MPR slicing and the 3D view read one device copy. Anything that
    // cannot use it falls through to the Host path below (still one VRAM copy
    // for slicing, but a Host 3D buffer).
    if (source == HostVolumeSource::Imported && tryInstallImportedShared(candidate, mpr, error))
        return true;
    if (source == HostVolumeSource::Imported)
        error.clear();

    app::AppSliceSession session;
    const bool imported = source == HostVolumeSource::Imported;
    const bool sliceSessionReady = imported ? session.installImported(candidate, &error)
                                            : session.install(candidate, &error);
    if (!sliceSessionReady) return false;
    auto prepared = mpr.prepareVolume(hostGeometry(candidate), session, error, reference, gridRotation);
    if (!prepared) return false;
    Q_ASSERT(QThread::currentThread() == canvas3D_.thread());
    if (!canvas3D_.setVolume(hostVolumeView(candidate), candidate.bytes)) {
        error = QStringLiteral("无法安装 3D 体数据快照。");
        return false;
    }

    sliceSession_ = std::move(session);
    sourcePath_ = candidate.sourcePath;
    hostVolume_ = std::move(candidate);
    const auto voxels = std::span(hostVolume_.bytes.constData(), static_cast<std::size_t>(hostVolume_.bytes.size()));
    grayWindow_.installMprHistogram(gray_sampling::sampleHistogram(hostVolume_.type, std::array{std::as_bytes(voxels)}),
                                    QStringLiteral("三向 MPR 共用：从原始体素分段抽样，范围取自样本"));
    mpr.installVolume(std::move(*prepared));
    volumeInfo_.setText(imported
        ? QStringLiteral("体数据已加载到 %1").arg(sliceBackendStatus(sliceSession_.selectedBackend()))
        : QStringLiteral("体数据已加载到内存"));
    return true;
}

bool VolumeDisplayController::installCuda(app::CudaVolume candidate, MprWorkspaceController& mpr,
                                          QString& error, const MprWorkspaceController::ReferenceSnapshot* reference,
                                          MprWorkspaceController::BodyRotation gridRotation) {
    Q_ASSERT(QThread::currentThread() == thread());
    if (hasVolumeLease()) {
        error = QStringLiteral("旧体数据尚未退役，拒绝安装新体数据。");
        return false;
    }
    const auto* source = candidate.view();
    if (!source) {
        error = QStringLiteral("Invalid CUDA volume source.");
        return false;
    }
    const auto depth = source->geometry.sizeXYZ[2];
    if (!depth || depth - 1 > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
        error = QStringLiteral("CUDA volume depth exceeds the slice slider range.");
        return false;
    }

    app::AppSliceSession session;
    if (source->systemMemory) {
        if (!session.installSharedHost(candidate, &error)) return false;
    } else if (!session.install(candidate, &error)) {
        return false;
    }
    auto prepared = mpr.prepareVolume(source->geometry, session, error, reference, gridRotation);
    if (!prepared) return false;
    const auto& slices = prepared->slices();
    const auto range = initialSliceRange(slices);
    gray_sampling::Sources<3> planes;
    for (std::size_t index = 0; index < planes.size(); ++index) {
        const auto& pixels = slices.pixels[index];
        planes[index] = std::as_bytes(std::span(pixels.data(), pixels.byteSize()));
    }

    const auto bytes = source->byteLength;
    const auto device = source->deviceOrdinal;
    const bool systemMemory = source->systemMemory;
    sliceSession_ = std::move(session);
    cudaVolume_ = std::move(candidate);
    grayWindow_.installMprHistogram(gray_sampling::sampleHistogram(RawScalarType::Float32, planes, range),
                                    QStringLiteral("三向 MPR 共用：仅从初始 XY/XZ/YZ 切片抽样，范围取自这三片"));
    mpr.installVolume(std::move(*prepared));
    // The 3D transfer function is independent of the MPR window.
    const auto [displayLow, displayHigh] = displayEndpoints(range);
    installCuda3D(++cudaVolumeRevision_, displayLow, displayHigh, 25);
    volumeInfo_.setText(systemMemory
        ? QStringLiteral("体数据已加载到内存（3D 128MB 代理）")
        : QStringLiteral("体数据已加载到 CUDA（3D 128MB 代理）"));
    qCDebug(displayVolumeLifecycle) << "FDK: reconstruction volume installed"
                                    << (systemMemory ? "system memory" : "CUDA VRAM")
                                    << device << bytes;
    return true;
}

void VolumeDisplayController::installCuda3D(std::uint64_t revision, float low, float high, int retries) {
    if (shuttingDown_ || revision != cudaVolumeRevision_ || !cudaVolume_) return;
    using Status = Volume3DCanvas::DeviceVolumeStatus;
    const auto result = canvas3D_.setDeviceVolume(cudaVolume_, low, high);
    if (result == Status::Installed) {
        unavailable3D_.hide();
        surface3D_.show();
        return;
    }
    if (result == Status::NotReady && retries > 0) {
        // Only the revision and range survive the delay. Retirement releases
        // every volume lease that the next allocation must wait for.
        surface3D_.show();
        QTimer::singleShot(40, this,
            std::bind_front(&VolumeDisplayController::installCuda3D, this, revision, low, high, retries - 1));
        return;
    }
    QString reason;
    switch (result) {
    case Status::WrongAdapter: reason = QStringLiteral("3D Vulkan 设备不是重建所用的 CUDA 设备"); break;
    case Status::NotReady: reason = QStringLiteral("3D Vulkan 设备未完成初始化"); break;
    case Status::Unsupported: reason = QStringLiteral("当前设备不支持 CUDA/Vulkan 3D 互操作"); break;
    case Status::InvalidVolume: reason = QStringLiteral("3D 体数据描述无效"); break;
    case Status::Busy: reason = QStringLiteral("3D 视图暂忙"); break;
    case Status::OutOfMemory: reason = QStringLiteral("3D 视图显存不足"); break;
    case Status::Cancelled: reason = QStringLiteral("3D 安装已取消"); break;
    case Status::TransferFailed: reason = QStringLiteral("CUDA/Vulkan 3D 互操作传输失败"); break;
    }
    surface3D_.hide();
    unavailable3D_.setText(QStringLiteral("3D 不可用：%1。\nCUDA 体仍在显存，三向切片可用。").arg(reason));
    unavailable3D_.show();
}

bool VolumeDisplayController::tryInstallImportedShared(RawVolumeData& candidate, MprWorkspaceController& mpr,
                                                       QString& error) {
#if defined(_WIN32) && defined(VGPRO_VOLUME3D_CUDA_INTEROP)
    if (candidate.type != RawScalarType::UInt16 && candidate.type != RawScalarType::Float32)
        return false;
    const std::size_t count = static_cast<std::size_t>(candidate.width) * candidate.height * candidate.depth;
    const std::size_t scalarBytes = RawScalarSize(candidate.type);
    if (count == 0 || scalarBytes == 0)
        return false;
    const std::uint64_t byteLength = static_cast<std::uint64_t>(count) * scalarBytes;
    if (static_cast<std::uint64_t>(candidate.bytes.size()) < byteLength)
        return false;

    // One CUDA/Vulkan shared allocation serves both MPR slicing and the 3D view.
    auto output = createSharedOutput(byteLength, error);
    if (!output) {
        error.clear();
        return false;
    }
    if (!vg::volume3d::cuda::uploadSharedHost(output, candidate.bytes.constData(), byteLength)) {
        error.clear();
        return false;
    }
    const auto scalarType = candidate.type == RawScalarType::UInt16 ? vg::imaging::ScalarType::UInt16
                                                                    : vg::imaging::ScalarType::Float32;
    const bool systemMemory = output.systemMemory;
    app::CudaVolume volume = app::CudaVolume::FromSharedOutput(std::move(output), hostGeometry(candidate),
                                                               scalarType, byteLength);
    if (!volume) {
        error.clear();
        return false;
    }
    app::AppSliceSession session;
    const bool sliceInstalled = systemMemory
        ? session.installSharedHost(app::CudaVolumeRef(volume), &error)
        : session.install(app::CudaVolumeRef(volume), &error);
    if (!sliceInstalled) {
        error.clear();
        return false;
    }
    auto prepared = mpr.prepareVolume(hostGeometry(candidate), session, error, nullptr, std::nullopt);
    if (!prepared) {
        error.clear();
        return false;
    }

    const auto voxels = std::span(candidate.bytes.constData(), static_cast<std::size_t>(candidate.bytes.size()));
    auto histogram = gray_sampling::sampleHistogram(candidate.type, std::array{std::as_bytes(voxels)});

    float low = 0.0f;
    float high = 1.0f;
    if (scalarType == vg::imaging::ScalarType::Float32) {
        const auto* values = reinterpret_cast<const float*>(candidate.bytes.constData());
        double lo = std::numeric_limits<double>::infinity();
        double hi = -lo;
        for (std::size_t index = 0; index < count; ++index) {
            const double value = static_cast<double>(values[index]);
            if (std::isfinite(value)) {
                lo = std::min(lo, value);
                hi = std::max(hi, value);
            }
        }
        if (std::isfinite(lo) && std::isfinite(hi) && hi > lo) {
            low = static_cast<float>(lo);
            high = static_cast<float>(hi);
        } else {
            low = -0.5f;
            high = 0.5f;
        }
    }

    sliceSession_ = std::move(session);
    cudaVolume_ = std::move(volume);
    hostVolume_ = {};
    sourcePath_ = candidate.sourcePath;
    grayWindow_.installMprHistogram(std::move(histogram),
        QStringLiteral("三向 MPR 共用：从原始体素分段抽样，范围取自样本"));
    mpr.installVolume(std::move(*prepared));
    ++cudaVolumeRevision_;
    installCuda3D(cudaVolumeRevision_, low, high, 25);
    volumeInfo_.setText(systemMemory
        ? QStringLiteral("体数据已加载到内存（3D 128MB 代理）")
        : QStringLiteral("体数据已加载到 CUDA（3D 128MB 代理）"));
    return true;
#else
    Q_UNUSED(candidate);
    Q_UNUSED(mpr);
    Q_UNUSED(error);
    return false;
#endif
}

bool VolumeDisplayController::retire(MprWorkspaceController& mpr, QString& error) {
    Q_ASSERT(QThread::currentThread() == thread());
    ++cudaVolumeRevision_;
    const bool retired = canvas3D_.retireVolume();
    sliceSession_.clear();
    const bool wasCuda = static_cast<bool>(cudaVolume_);
    if (retired) cudaVolume_.reset(); // Keep the application lease after a failed GPU wait.
    hostVolume_ = {};
    sourcePath_.clear();
    mpr.clearVolume();
    volumeInfo_.setText(QStringLiteral("未加载体数据"));
    if (!retired) {
        // Clear the display even if a diagnostic reader or the GPU still
        // holds resources. Each retry must pass the retirement barrier.
        if (!wasCuda) canvas3D_.clearVolume();
        surface3D_.hide();
        error = QStringLiteral("旧 3D 体数据未能安全退役；未分配新体数据。");
        return false;
    }
    unavailable3D_.hide();
    surface3D_.show();
    return true;
}

void VolumeDisplayController::stopForShutdown() noexcept {
    shuttingDown_ = true;
}

void VolumeDisplayController::clearSliceSession() noexcept {
    sliceSession_.clear();
}

} // namespace vg::ui
