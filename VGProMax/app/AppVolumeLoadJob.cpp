#include "AppVolumeLoadJob.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>
#include <utility>

#ifdef Q_OS_WIN
#include <QDir>
#include <windows.h>
#endif

namespace vg::app {
namespace {

using Phase = AppVolumeLoadJob::Phase;

bool Fail(QString* error, const QString& message) {
    if (error) *error = message;
    return false;
}

bool CanStartAfter(Phase phase) noexcept {
    return phase == Phase::Idle || phase == Phase::Failed || phase == Phase::Cancelled;
}

bool ValidSpacing(double value) noexcept {
    return std::isfinite(value) && value > 0.0 &&
           value <= (std::numeric_limits<float>::max)() && static_cast<float>(value) > 0.0f;
}

bool AgreesWithProbe(const RawVolumeData& volume, const RawVolumeMetadata& metadata) noexcept {
    return volume.width == metadata.width && volume.height == metadata.height &&
           volume.depth == metadata.depth && volume.type == metadata.type &&
           volume.sourceBigEndian == metadata.sourceBigEndian && volume.bytes.capacity() > 0 &&
           static_cast<std::uint64_t>(volume.bytes.size()) == metadata.payloadBytes;
}

static_assert(std::is_nothrow_move_assignable_v<RawVolumeData>);

#ifdef Q_OS_WIN
struct ReadOnlyRawMapping final : AppProjectionInput::Mapping {
    HANDLE file = INVALID_HANDLE_VALUE;
    void* base = nullptr;

    ~ReadOnlyRawMapping() noexcept {
        if (base) UnmapViewOfFile(base);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }

    bool open(const QString& path, QString& error) {
        const auto native = QDir::toNativeSeparators(path);
        // Keep this handle until the last preview/task owner is gone. Deny
        // writers and deletion, not just writes through our own mapping.
        file = CreateFileW(reinterpret_cast<const wchar_t*>(native.utf16()), GENERIC_READ,
                           FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE && GetFileType(file) == FILE_TYPE_DISK) return true;
        const DWORD code = GetLastError();
        return Fail(&error, QStringLiteral("无法锁定 RAW 投影以进行只读映射（Win32 %1）。").arg(code));
    }

    std::span<const char> map(std::uint64_t offset, std::uint64_t bytes, QString& error) {
        LARGE_INTEGER length{};
        SYSTEM_INFO sys{};
        GetSystemInfo(&sys);
        const auto aligned = offset - offset % sys.dwAllocationGranularity;
        const auto delta = static_cast<std::size_t>(offset - aligned);
        if (!GetFileSizeEx(file, &length) || length.QuadPart < 0 ||
            offset > static_cast<std::uint64_t>(length.QuadPart) ||
            bytes > static_cast<std::uint64_t>(length.QuadPart) - offset ||
            bytes > (std::numeric_limits<std::size_t>::max)() - delta) {
            Fail(&error, QStringLiteral("RAW 投影范围超出文件或当前进程可寻址范围。"));
            return {};
        }
        const HANDLE section = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (section) {
            base = MapViewOfFile(section, FILE_MAP_READ, static_cast<DWORD>(aligned >> 32),
                                 static_cast<DWORD>(aligned), delta + static_cast<std::size_t>(bytes));
            const DWORD code = base ? ERROR_SUCCESS : GetLastError();
            CloseHandle(section);
            if (!base) SetLastError(code);
        }
        if (!base) {
            const DWORD code = GetLastError();
            Fail(&error, QStringLiteral("无法建立只读 RAW 投影映射（Win32 %1）；未分配整栈缓冲区。").arg(code));
            return {};
        }
        return {static_cast<const char*>(base) + delta, static_cast<std::size_t>(bytes)};
    }
};

// No C++ objects need unwinding in this leaf. Report an unreadable mapped page
// as an import error instead of letting it escape the worker as an SEH fault.
bool scanProjectionWords(const std::uint16_t* pixels, std::size_t count,
                         std::uint16_t& low, std::uint16_t& high) noexcept {
    __try {
        auto lo = low;
        auto hi = high;
        for (std::size_t i = 0; i < count; ++i) {
            const auto value = pixels[i];
            lo = std::min(lo, value);
            hi = std::max(hi, value);
        }
        low = lo;
        high = hi;
        return true;
    } __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}
#endif

} // namespace

struct AppVolumeLoadJob::State {
    std::mutex mutex;
    std::condition_variable gate;
    Snapshot view;
    Token lastToken = 0;
    RawVolumeData result;
    AppProjectionInput::Owner projectionResult;
    std::jthread worker;

    void stopAndJoin() noexcept {
        if (!worker.joinable()) return;
        {
            std::lock_guard lock(mutex);
            worker.request_stop();
        }
        gate.notify_all();
        worker.join();
    }

    void finishWithoutVolume(std::stop_token stop, RawVolumeReadStatus status, QString error) noexcept {
        std::lock_guard lock(mutex);
        if (stop.stop_requested() || status == RawVolumeReadStatus::Cancelled) {
            view.error.clear();
            view.phase = Phase::Cancelled;
        } else {
            view.error = error.isEmpty() ? QStringLiteral("Unable to load the Host volume.") : std::move(error);
            view.phase = Phase::Failed;
        }
    }

    void run(std::stop_token stop, const Request& request) noexcept {
        try {
            runImport(stop, request);
        } catch (const std::bad_alloc&) {
            finishWithoutVolume(stop, RawVolumeReadStatus::Error, QStringLiteral("Not enough memory to load the Host volume."));
        } catch (...) {
            finishWithoutVolume(stop, RawVolumeReadStatus::Error, QStringLiteral("Unexpected Host volume load failure."));
        }
    }

    void runImport(std::stop_token stop, const Request& request) {
        const RawVolumeLayout layout{request.width, request.height, request.depth, request.type,
                                     request.sourceBigEndian, request.headerOffset, request.frameOffset};
        const bool tiff = request.format == Format::Tiff;
        RawVolumeMetadata metadata;
        QString error;
        RawVolumeReadControl control;
        control.isCancelled = [stop]() noexcept { return stop.stop_requested(); };
#ifdef Q_OS_WIN
        std::unique_ptr<ReadOnlyRawMapping> mapping;
        if (request.target == Target::Projection && !tiff && layout.type == RawScalarType::UInt16 &&
            std::endian::native == std::endian::little && !layout.sourceBigEndian && !layout.frameOffset &&
            layout.headerOffset % alignof(std::uint16_t) == 0) {
            mapping = std::make_unique<ReadOnlyRawMapping>();
            if (!mapping->open(request.path, error)) {
                finishWithoutVolume(stop, RawVolumeReadStatus::Error, std::move(error));
                return;
            }
        }
#endif
        const auto probe = tiff ? ProbeTiffVolume(request.path, &metadata, &error, control)
                                : ProbeRawVolume(request.path, layout, &metadata, &error, control);
        if (probe != RawVolumeReadStatus::Success) {
            finishWithoutVolume(stop, probe, std::move(error));
            return;
        }
        if (!metadata.payloadBytes) {
            finishWithoutVolume(stop, RawVolumeReadStatus::Error, QStringLiteral("The volume has no scalar payload."));
            return;
        }

        {
            std::unique_lock lock(mutex);
            view.volumeBytes = metadata.payloadBytes;
            view.phase = Phase::AwaitingRetirement;
            gate.wait(lock, [&] { return stop.stop_requested() || view.phase == Phase::Reading; });
            if (stop.stop_requested()) {
                view.phase = Phase::Cancelled;
                return;
            }
        }

#ifdef Q_OS_WIN
        if (mapping) {
            const auto mapped = mapping->map(layout.headerOffset, metadata.payloadBytes, error);
            if (mapped.empty()) {
                finishWithoutVolume(stop, RawVolumeReadStatus::Error, std::move(error));
                return;
            }
            // Preserve the preview's exact stack-wide window range. Touch the
            // file-backed pages on the cancellable worker, without copying them.
            constexpr std::size_t chunkBytes = 1024 * 1024;
            std::uint16_t low = 65535;
            std::uint16_t high = 0;
            {
                std::lock_guard lock(mutex);
                view.total = mapped.size();
            }
            for (std::size_t done = 0; done < mapped.size();) {
                if (stop.stop_requested()) {
                    finishWithoutVolume(stop, RawVolumeReadStatus::Cancelled, {});
                    return;
                }
                const auto count = std::min(chunkBytes, mapped.size() - done);
                if (!scanProjectionWords(reinterpret_cast<const std::uint16_t*>(mapped.data() + done),
                                         count / sizeof(std::uint16_t), low, high)) {
                    finishWithoutVolume(stop, RawVolumeReadStatus::Error,
                                        QStringLiteral("读取映射的 RAW 投影数据失败。"));
                    return;
                }
                done += count;
                std::lock_guard lock(mutex);
                view.completed = done;
            }
            RawVolumeData geometry;
            geometry.width = metadata.width;
            geometry.height = metadata.height;
            geometry.depth = metadata.depth;
            geometry.type = metadata.type;
            geometry.sourceBigEndian = metadata.sourceBigEndian;
            geometry.sourcePath = request.path;
            geometry.spacingX = request.spacingX;
            geometry.spacingY = request.spacingY;
            geometry.spacingZ = request.spacingZ;
            auto prepared = AppProjectionInput::Owner(new AppProjectionInput(std::move(geometry), std::move(mapping),
                                                                            mapped, {low, high}));
            std::lock_guard lock(mutex);
            if (stop.stop_requested()) {
                view.phase = Phase::Cancelled;
                return;
            }
            projectionResult = std::move(prepared);
            view.phase = Phase::Ready;
            return;
        }
#endif
        bool sizeChanged = false;
        control.isCancelled = [stop, &sizeChanged]() noexcept { return stop.stop_requested() || sizeChanged; };
        control.onProgress = [this, &sizeChanged, expected = metadata.payloadBytes]
            (std::uint64_t completed, std::uint64_t total) noexcept {
            sizeChanged = total != expected;
            std::lock_guard lock(mutex);
            view.completed = completed;
            view.total = total;
        };
        RawVolumeData volume;
        const auto read = tiff ? ReadTiffVolume(request.path, &volume, &error, control)
                               : ReadRawVolume(request.path, layout, &volume, &error, control);
        if (sizeChanged) {
            volume = {};
            finishWithoutVolume(stop, RawVolumeReadStatus::Error,
                                QStringLiteral("The Host volume size changed after preflight."));
            return;
        }
        if (read != RawVolumeReadStatus::Success || stop.stop_requested()) {
            volume = {};
            finishWithoutVolume(stop, read, std::move(error));
            return;
        }
        if (!AgreesWithProbe(volume, metadata)) {
            volume = {};
            finishWithoutVolume(stop, RawVolumeReadStatus::Error,
                                QStringLiteral("The decoded Host volume no longer matches the preflight metadata."));
            return;
        }
        volume.spacingX = request.spacingX;
        volume.spacingY = request.spacingY;
        volume.spacingZ = request.spacingZ;

        AppProjectionInput::Owner projection;
        if (request.target == Target::Projection) {
            projection = AppProjectionInput::fromOwned(std::move(volume), &error);
            if (!projection) {
                volume = {};
                finishWithoutVolume(stop, RawVolumeReadStatus::Error, std::move(error));
                return;
            }
        }
        std::lock_guard lock(mutex);
        if (stop.stop_requested()) {
            volume = {};
            view.phase = Phase::Cancelled;
            return;
        }
        result = std::move(volume);
        projectionResult = std::move(projection);
        view.phase = Phase::Ready;
    }
};

AppVolumeLoadJob::AppVolumeLoadJob() : state_(std::make_unique<State>()) {}

AppVolumeLoadJob::~AppVolumeLoadJob() noexcept {
    cancelAndWait();
}

AppVolumeLoadJob::Token AppVolumeLoadJob::start(Request request, QString* error) {
    auto& state = *state_;
    {
        std::lock_guard lock(state.mutex);
        if (!CanStartAfter(state.view.phase)) {
            Fail(error, QStringLiteral("Another Host volume load is still active or unclaimed."));
            return 0;
        }
    }
    if (request.path.isEmpty() || (request.format != Format::Raw && request.format != Format::Tiff) ||
        !ValidSpacing(request.spacingX) || !ValidSpacing(request.spacingY) || !ValidSpacing(request.spacingZ)) {
        Fail(error, QStringLiteral("Invalid Host volume path, format, or spacing."));
        return 0;
    }
    if (state.lastToken == (std::numeric_limits<Token>::max)()) {
        Fail(error, QStringLiteral("Host volume load tokens exhausted."));
        return 0;
    }
    if (state.worker.joinable()) state.worker.join();
    const Token token = ++state.lastToken;
    {
        std::lock_guard lock(state.mutex);
        state.view = {};
        state.view.token = token;
        state.view.phase = Phase::Preflighting;
    }
    try {
        state.worker = std::jthread([owner = &state, request = std::move(request)](std::stop_token stop) {
            owner->run(stop, request);
        });
    } catch (...) {
        std::lock_guard lock(state.mutex);
        state.view = {};
        Fail(error, QStringLiteral("Unable to start the Host volume load worker."));
        return 0;
    }
    if (error) error->clear();
    return token;
}

AppVolumeLoadJob::Snapshot AppVolumeLoadJob::snapshot() const {
    std::lock_guard lock(state_->mutex);
    return state_->view;
}

bool AppVolumeLoadJob::confirmRetired(Token token, QString* error) {
    auto& state = *state_;
    {
        std::lock_guard lock(state.mutex);
        if (!token || state.view.token != token || state.view.phase != Phase::AwaitingRetirement)
            return Fail(error, QStringLiteral("No matching Host volume load is waiting for retirement."));
        state.view.phase = Phase::Reading;
    }
    state.gate.notify_one();
    if (error) error->clear();
    return true;
}

bool AppVolumeLoadJob::takeResult(Token token, RawVolumeData* emptyDestination, QString* error) {
    if (!emptyDestination || !emptyDestination->bytes.isEmpty())
        return Fail(error, QStringLiteral("A loaded Host volume requires an empty destination."));
    auto& state = *state_;
    {
        std::lock_guard lock(state.mutex);
        if (!token || state.view.token != token || state.view.phase != Phase::Ready || state.result.bytes.isEmpty())
            return Fail(error, QStringLiteral("No matching Host volume result is ready."));
    }
    state.worker.join();
    {
        std::lock_guard lock(state.mutex);
        *emptyDestination = std::move(state.result);
        state.result = {};
        state.view = {};
    }
    if (error) error->clear();
    return true;
}

bool AppVolumeLoadJob::takeProjectionResult(Token token, AppProjectionInput::Owner* emptyDestination,
                                           QString* error) {
    if (!emptyDestination || *emptyDestination)
        return Fail(error, QStringLiteral("A loaded projection requires an empty destination."));
    auto& state = *state_;
    {
        std::lock_guard lock(state.mutex);
        if (!token || state.view.token != token || state.view.phase != Phase::Ready || !state.projectionResult)
            return Fail(error, QStringLiteral("No matching projection result is ready."));
    }
    state.worker.join();
    {
        std::lock_guard lock(state.mutex);
        *emptyDestination = std::move(state.projectionResult);
        state.view = {};
    }
    if (error) error->clear();
    return true;
}

bool AppVolumeLoadJob::cancel(Token token) noexcept {
    auto& state = *state_;
    {
        std::lock_guard lock(state.mutex);
        if (!token || state.view.token != token || CanStartAfter(state.view.phase)) return false;
    }
    state.stopAndJoin();
    std::lock_guard lock(state.mutex);
    state.result = {};
    state.projectionResult.reset();
    state.view.error.clear();
    state.view.phase = Phase::Cancelled;
    return true;
}

void AppVolumeLoadJob::cancelAndWait() noexcept {
    auto& state = *state_;
    state.stopAndJoin();
    std::lock_guard lock(state.mutex);
    state.result = {};
    state.projectionResult.reset();
    state.view = {};
}

} // namespace vg::app
