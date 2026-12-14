#include "AppSliceSession.h"
#include "../imaging/RawData.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QLoggingCategory>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>
#include <utility>

namespace vg::app {
namespace {

Q_LOGGING_CATEGORY(sliceBackendLog, "vgpromax.slice.backend")

void appendMprDiagnostic(const QString& line) {
    const QString directory = QCoreApplication::applicationDirPath() + QStringLiteral("/log");
    QDir().mkpath(directory);
    QFile file(directory + QStringLiteral("/mpr-diagnostic.log"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) return;
    file.write((line + QLatin1Char('\n')).toUtf8());
    file.flush();
}

bool Fail(QString* error, const QString& message) {
    if (error) *error = message;
    return false;
}

bool FailSlice(QString* error, const QString& operation, SliceStatus status) {
    if (error)
        *error = QStringLiteral("%1: %2 (status %3)")
            .arg(operation, QString::fromLatin1(Slice_StatusString(status))).arg(status);
    return false;
}

bool MapScalar(RawScalarType input, SliceScalarType& output) noexcept {
    switch (input) {
    case RawScalarType::UInt8: output = SLICE_SCALAR_UINT8; return true;
    case RawScalarType::Int8: output = SLICE_SCALAR_INT8; return true;
    case RawScalarType::UInt16: output = SLICE_SCALAR_UINT16; return true;
    case RawScalarType::Int16: output = SLICE_SCALAR_INT16; return true;
    case RawScalarType::UInt32: output = SLICE_SCALAR_UINT32; return true;
    case RawScalarType::Int32: output = SLICE_SCALAR_INT32; return true;
    case RawScalarType::Float32: output = SLICE_SCALAR_FLOAT32; return true;
    case RawScalarType::Float16: output = SLICE_SCALAR_FLOAT16; return true;
    }
    return false;
}

QString BackendName(SliceBackend backend) {
    switch (backend) {
    case SLICE_BACKEND_CUDA: return QStringLiteral("CUDA");
    case SLICE_BACKEND_VULKAN: return QStringLiteral("Vulkan Compute");
    case SLICE_BACKEND_CPU: return QStringLiteral("CPU");
    }
    return QStringLiteral("未知");
}

std::optional<SliceBackend> FallbackBackend(SliceBackend current, SliceStatus failure) noexcept {
    if (current == SLICE_BACKEND_CPU) return std::nullopt;
    if (failure == SLICE_STATUS_OUT_OF_MEMORY) return SLICE_BACKEND_CPU;
    if (failure == SLICE_STATUS_BACKEND_UNAVAILABLE)
        return current == SLICE_BACKEND_CUDA ? SLICE_BACKEND_VULKAN : SLICE_BACKEND_CPU;
    return std::nullopt;
}

bool RequiredVolumeBytes(const RawVolumeData& volume, std::uint64_t& required) noexcept {
    required = vg::imaging::ScalarTypeSize(volume.type);
    if (required == 0) return false;
    const std::array dimensions{volume.width, volume.height, volume.depth};
    for (const auto dimension : dimensions) {
        if (!dimension || required > (std::numeric_limits<std::uint64_t>::max)() / dimension)
            return false;
        required *= dimension;
    }
    return required <= static_cast<std::uint64_t>((std::numeric_limits<qsizetype>::max)());
}

bool NarrowFinite(double value, float& output) noexcept {
    if (!std::isfinite(value) || std::abs(value) > (std::numeric_limits<float>::max)())
        return false;
    output = static_cast<float>(value);
    return true;
}

bool NarrowSpacing(double value, float& output) noexcept {
    return NarrowFinite(value, output) && output > 0.0f;
}

bool NarrowVector(const std::array<double, 3>& input, SliceVec3f& output) noexcept {
    return NarrowFinite(input[0], output.x) && NarrowFinite(input[1], output.y) &&
           NarrowFinite(input[2], output.z);
}

bool NarrowAxis(const std::array<double, 3>& input, SliceVec3f& output) noexcept {
    return NarrowVector(input, output) && (output.x != 0 || output.y != 0 || output.z != 0);
}

} // namespace

AppSliceSession::~AppSliceSession() noexcept {
    clear();
}

AppSliceSession::AppSliceSession(AppSliceSession&& other) noexcept {
    swap(other);
}

AppSliceSession& AppSliceSession::operator=(AppSliceSession&& other) noexcept {
    if (this != &other) {
        clear();
        swap(other);
    }
    return *this;
}

void AppSliceSession::clear() noexcept {
    if (handle_) Slice_Destroy(std::exchange(handle_, nullptr));
    cudaVolume_.reset();
    sharedHostData_ = nullptr;
    QByteArray{}.swap(bytes_);
    hostInfo_ = {};
    backend_ = SLICE_BACKEND_CPU;
    fallbackReason_.clear();
}

void AppSliceSession::swap(AppSliceSession& other) noexcept {
    bytes_.swap(other.bytes_);
    std::swap(cudaVolume_, other.cudaVolume_);
    std::swap(sharedHostData_, other.sharedHostData_);
    std::swap(handle_, other.handle_);
    std::swap(hostInfo_, other.hostInfo_);
    std::swap(backend_, other.backend_);
    fallbackReason_.swap(other.fallbackReason_);
}

bool AppSliceSession::install(const RawVolumeData& volume, QString* error) {
    return installHost(volume, SLICE_BACKEND_CPU, error);
}

bool AppSliceSession::installImported(const RawVolumeData& volume, QString* error) {
    return installHost(volume, SLICE_BACKEND_CUDA, error);
}

bool AppSliceSession::installHost(const RawVolumeData& volume, SliceBackend firstBackend, QString* error) {
    SliceCreateInfo info{};
    if (!IsSupportedImportScalarType(volume.type) || !MapScalar(volume.type, info.scalarType))
        return Fail(error, QStringLiteral("Unsupported Host volume scalar type."));

    std::uint64_t required = 0;
    if (!RequiredVolumeBytes(volume, required))
        return Fail(error, QStringLiteral("Invalid or overflowing Host volume dimensions."));
    const qsizetype requiredSize = static_cast<qsizetype>(required);
    if (volume.bytes.size() < requiredSize)
        return Fail(error, QStringLiteral("Host volume buffer is smaller than its geometry requires."));

    info.sizeX = volume.width;
    info.sizeY = volume.height;
    info.sizeZ = volume.depth;
    if (!NarrowSpacing(volume.spacingX, info.spacing.x) ||
        !NarrowSpacing(volume.spacingY, info.spacing.y) ||
        !NarrowSpacing(volume.spacingZ, info.spacing.z))
        return Fail(error, QStringLiteral("Host volume spacing must be representable as positive Float32 mm."));
    if (!NarrowVector(volume.pose.centerMm, info.center) ||
        !NarrowAxis(volume.pose.axisX, info.axisX) || !NarrowAxis(volume.pose.axisY, info.axisY) ||
        !NarrowAxis(volume.pose.axisZ, info.axisZ))
        return Fail(error, QStringLiteral("Invalid or out-of-range Host volume pose."));

    AppSliceSession candidate;
    try {
        candidate.bytes_ = volume.bytes.capacity() == 0
            ? QByteArray(volume.bytes.constData(), requiredSize) : volume.bytes;
    } catch (const std::bad_alloc&) {
        return Fail(error, QStringLiteral("Unable to retain Host volume bytes."));
    }
    info.source.host = {candidate.bytes_.constData(), required};
    candidate.hostInfo_ = info;
    candidate.backend_ = firstBackend;
    if (!candidate.createHostHandle(error)) return false;
    swap(candidate);
    if (error) error->clear();
    return true;
}

bool AppSliceSession::createHostHandle(QString* error) const {
    while (!handle_) {
        const auto status = Slice_Create(backend_, &hostInfo_, &handle_);
        if (status == SLICE_STATUS_OK) {
            if (!handle_) return Fail(error, QStringLiteral("VolumeSlice returned no slice session."));
            qCInfo(sliceBackendLog).noquote() << "Host volume slice backend:" << BackendName(backend_);
            return true;
        }
        const auto next = FallbackBackend(backend_, status);
        if (!next)
            return FailSlice(error, QStringLiteral("Unable to create %1 slice session").arg(BackendName(backend_)), status);
        switchBackend(*next, status);
    }
    return true;
}

void AppSliceSession::switchBackend(SliceBackend next, SliceStatus reason) const {
    if (handle_) Slice_Destroy(std::exchange(handle_, nullptr));
    const auto detail = QStringLiteral("%1 → %2 (%3)")
        .arg(BackendName(backend_), BackendName(next), QString::fromLatin1(Slice_StatusString(reason)));
    backend_ = next;
    if (!fallbackReason_.isEmpty()) fallbackReason_ += QStringLiteral(" / ");
    fallbackReason_ += detail;
    qCInfo(sliceBackendLog).noquote() << "Host slice backend fallback" << detail;
}

bool AppSliceSession::install(const CudaVolume& volume, QString* error) {
    const auto* source = volume.view();
    if (!source || !source->deviceAddress || !source->context || source->deviceOrdinal < 0 ||
        (source->scalarType != vg::imaging::ScalarType::Float32 &&
         source->scalarType != vg::imaging::ScalarType::UInt16))
        return Fail(error, QStringLiteral("Invalid CUDA reconstruction volume source."));

    const auto& geom = source->geometry;
    const auto scalarBytes = vg::imaging::ScalarTypeSize(source->scalarType);
    std::uint64_t required = scalarBytes;
    for (const auto size : geom.sizeXYZ) {
        if (!size || required > (std::numeric_limits<std::uint64_t>::max)() / size)
            return Fail(error, QStringLiteral("Invalid or overflowing CUDA volume dimensions."));
        required *= size;
    }
    if (source->byteLength != required ||
        source->deviceAddress > (std::numeric_limits<std::uintptr_t>::max)() ||
        source->deviceAddress % scalarBytes != 0)
        return Fail(error, QStringLiteral("Invalid CUDA volume byte range."));

    SliceCreateInfo info{};
    if (!MapScalar(source->scalarType, info.scalarType))
        return Fail(error, QStringLiteral("Unsupported CUDA volume type."));
    info.sizeX = geom.sizeXYZ[0];
    info.sizeY = geom.sizeXYZ[1];
    info.sizeZ = geom.sizeXYZ[2];
    if (!NarrowSpacing(geom.spacingMm[0], info.spacing.x) ||
        !NarrowSpacing(geom.spacingMm[1], info.spacing.y) ||
        !NarrowSpacing(geom.spacingMm[2], info.spacing.z) ||
        !NarrowVector(geom.centerMm, info.center) || !NarrowAxis(geom.axisX, info.axisX) ||
        !NarrowAxis(geom.axisY, info.axisY) || !NarrowAxis(geom.axisZ, info.axisZ))
        return Fail(error, QStringLiteral("Invalid or out-of-range CUDA volume geometry."));

    appendMprDiagnostic(QStringLiteral(
        "VOLUMESLICE_CREATE_DIAGNOSTIC center=(%1,%2,%3) spacing=(%4,%5,%6) "
        "axisX=(%7,%8,%9) axisY=(%10,%11,%12) axisZ=(%13,%14,%15)")
        .arg(info.center.x, 0, 'f', 9).arg(info.center.y, 0, 'f', 9).arg(info.center.z, 0, 'f', 9)
        .arg(info.spacing.x, 0, 'f', 9).arg(info.spacing.y, 0, 'f', 9).arg(info.spacing.z, 0, 'f', 9)
        .arg(info.axisX.x, 0, 'f', 9).arg(info.axisX.y, 0, 'f', 9).arg(info.axisX.z, 0, 'f', 9)
        .arg(info.axisY.x, 0, 'f', 9).arg(info.axisY.y, 0, 'f', 9).arg(info.axisY.z, 0, 'f', 9)
        .arg(info.axisZ.x, 0, 'f', 9).arg(info.axisZ.y, 0, 'f', 9).arg(info.axisZ.z, 0, 'f', 9));

    const SliceCudaSource cuda{reinterpret_cast<const void*>(static_cast<std::uintptr_t>(source->deviceAddress)),
                               source->byteLength, source->deviceOrdinal};
    info.source.cuda = &cuda;
    AppSliceSession candidate;
    candidate.cudaVolume_ = volume;
    candidate.backend_ = SLICE_BACKEND_CUDA;
    const SliceStatus status = Slice_Create(SLICE_BACKEND_CUDA, &info, &candidate.handle_);
    if (status != SLICE_STATUS_OK)
        return FailSlice(error, QStringLiteral("Unable to create resident CUDA slice session"), status);
    if (!candidate.handle_)
        return Fail(error, QStringLiteral("VolumeSlice returned no CUDA slice session."));
    swap(candidate);
    if (error) error->clear();
    return true;
}

bool AppSliceSession::installSharedHost(const CudaVolume& volume, QString* error) {
    const auto* source = volume.view();
    if (!source || !source->systemMemory || !source->hostAddress || !source->sharedStorage ||
        source->deviceOrdinal < 0 ||
        (source->scalarType != vg::imaging::ScalarType::Float32 &&
         source->scalarType != vg::imaging::ScalarType::UInt16))
        return Fail(error, QStringLiteral("Invalid shared system-memory reconstruction volume."));

    const auto& geom = source->geometry;
    const auto scalarBytes = vg::imaging::ScalarTypeSize(source->scalarType);
    std::uint64_t required = scalarBytes;
    for (const auto size : geom.sizeXYZ) {
        if (!size || required > (std::numeric_limits<std::uint64_t>::max)() / size)
            return Fail(error, QStringLiteral("Invalid or overflowing shared volume dimensions."));
        required *= size;
    }
    if (source->byteLength != required || source->hostAddress > (std::numeric_limits<std::uintptr_t>::max)() ||
        source->hostAddress % scalarBytes != 0)
        return Fail(error, QStringLiteral("Invalid shared system-memory volume byte range."));

    SliceCreateInfo info{};
    if (!MapScalar(source->scalarType, info.scalarType))
        return Fail(error, QStringLiteral("Unsupported shared volume scalar type."));
    info.sizeX = geom.sizeXYZ[0];
    info.sizeY = geom.sizeXYZ[1];
    info.sizeZ = geom.sizeXYZ[2];
    if (!NarrowSpacing(geom.spacingMm[0], info.spacing.x) ||
        !NarrowSpacing(geom.spacingMm[1], info.spacing.y) ||
        !NarrowSpacing(geom.spacingMm[2], info.spacing.z) ||
        !NarrowVector(geom.centerMm, info.center) || !NarrowAxis(geom.axisX, info.axisX) ||
        !NarrowAxis(geom.axisY, info.axisY) || !NarrowAxis(geom.axisZ, info.axisZ))
        return Fail(error, QStringLiteral("Invalid or out-of-range shared volume geometry."));

    AppSliceSession candidate;
    candidate.cudaVolume_ = volume;
    candidate.sharedHostData_ = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(source->hostAddress));
    candidate.hostInfo_ = info;
    candidate.hostInfo_.source.host = {candidate.sharedHostData_, source->byteLength};
    candidate.backend_ = SLICE_BACKEND_CPU;
    if (!candidate.createHostHandle(error)) return false;
    swap(candidate);
    if (error) error->clear();
    return true;
}

bool AppSliceSession::extract(const ::SliceRequest& request, vg::imaging::SliceBuffer* output,
                              QString* error) const {
    if (!output) return Fail(error, QStringLiteral("Missing slice output buffer."));
    if (!hasVolume()) return Fail(error, QStringLiteral("No volume is installed for slicing."));
    if (!request.width || !request.height)
        return Fail(error, QStringLiteral("Slice dimensions must be positive."));

    static bool requestDiagnosticWritten = false;
    if (!requestDiagnosticWritten) {
        requestDiagnosticWritten = true;
        appendMprDiagnostic(QStringLiteral(
            "VOLUMESLICE_REQUEST_DIAGNOSTIC centerOffset=(%1,%2,%3) rotation=(%4,%5,%6) "
            "sliceSpacing=%7 size=%8x%9 slab=%10")
            .arg(request.centerOffsetX, 0, 'f', 9).arg(request.centerOffsetY, 0, 'f', 9).arg(request.centerOffsetZ, 0, 'f', 9)
            .arg(request.rotationXDeg, 0, 'f', 9).arg(request.rotationYDeg, 0, 'f', 9).arg(request.rotationZDeg, 0, 'f', 9)
            .arg(request.spacing, 0, 'f', 9).arg(request.width).arg(request.height).arg(request.slabPixels));
    }

    vg::imaging::SliceBuffer pending;
    if (!pending.Reset(request.width, request.height, vg::imaging::ScalarType::Float32))
        return Fail(error, QStringLiteral("Unable to allocate the Float32 slice buffer."));
    const SliceHostOutput hostOutput{SLICE_SCALAR_FLOAT32, pending.data(),
        static_cast<std::uint64_t>(pending.byteSize()), static_cast<std::uint64_t>(pending.stride())};
    for (;;) {
        if (!handle_ && !createHostHandle(error)) return false;
        const auto status = Slice_ExtractToHost(handle_, &request, &hostOutput);
        if (status == SLICE_STATUS_OK) break;
        const auto next = hostInfo_.source.host.data ? FallbackBackend(backend_, status) : std::nullopt;
        if (!next)
            return FailSlice(error, QStringLiteral("%1 slice extraction failed").arg(BackendName(backend_)), status);
        switchBackend(*next, status);
    }
    *output = std::move(pending);
    if (error) error->clear();
    return true;
}

} // namespace vg::app
