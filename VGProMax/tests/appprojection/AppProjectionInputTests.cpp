#include "../../app/AppVolumeLoadJob.h"
#include "../../recon/ReconTask.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <windows.h>
#include <winioctl.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

using vg::app::AppProjectionInput;
using Job = vg::app::AppVolumeLoadJob;
using namespace std::chrono_literals;

static void check(bool result, const char* message) {
    if (result) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::abort();
}

template<class Predicate>
static void waitFor(Predicate pred, const char* message) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!pred()) {
        check(std::chrono::steady_clock::now() < deadline, message);
        std::this_thread::sleep_for(1ms);
    }
}

static HANDLE openFile(const QString& path, DWORD access, DWORD sharing, DWORD disposition) {
    const auto native = QDir::toNativeSeparators(path);
    return CreateFileW(reinterpret_cast<const wchar_t*>(native.utf16()), access, sharing, nullptr,
                       disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
}

static constexpr std::uint64_t sparseOffset = (UINT64_C(1) << 32) + 4098;
static constexpr std::array<std::uint16_t, 4> samples{1, 40000, 50000, 65000};

static void writeSparse(const QString& path) {
    auto file = openFile(path, GENERIC_WRITE | GENERIC_READ, 0, CREATE_NEW);
    check(file != INVALID_HANDLE_VALUE, "create sparse fixture");
    DWORD bytes = 0;
    check(DeviceIoControl(file, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &bytes, nullptr) != 0,
          "sparse support (run under an NTFS temporary directory)");
    LARGE_INTEGER position{};
    position.QuadPart = sparseOffset;
    check(SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != 0, "seek beyond 4 GiB");
    check(WriteFile(file, samples.data(), sizeof(samples), &bytes, nullptr) && bytes == sizeof(samples),
          "write sparse payload beyond 4 GiB");
    CloseHandle(file);
}

static void checkWriteAccess(const QString& path, bool allowed) {
    const auto file = openFile(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               OPEN_EXISTING);
    if (allowed) {
        check(file != INVALID_HANDLE_VALUE, "last owner releases file lock");
        CloseHandle(file);
    } else {
        check(file == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION,
              "live owner denies external writes");
    }
}

static bool renameFile(const QString& source, const QString& destination) {
    const auto nativeSource = QDir::toNativeSeparators(source);
    const auto nativeDestination = QDir::toNativeSeparators(destination);
    return MoveFileExW(reinterpret_cast<const wchar_t*>(nativeSource.utf16()),
                       reinterpret_cast<const wchar_t*>(nativeDestination.utf16()), 0) != 0;
}

static void awaitPhase(const Job& job, Job::Phase expected) {
    waitFor([&] {
        const auto state = job.snapshot();
        if (state.phase == Job::Phase::Failed && expected != Job::Phase::Failed)
            std::fprintf(stderr, "Job: %s\n", qPrintable(state.error));
        check(state.phase != Job::Phase::Failed || expected == Job::Phase::Failed, "job did not fail unexpectedly");
        return state.phase == expected;
    }, "job phase deadline");
}

// The real ReconTask runs against a blocking FDK seam so the pointer and
// owner can be checked at the actual Recon_Run call, including cancel/join.
struct ReconContext {};
static ReconContext fakeHandle;
static std::atomic<const std::uint16_t*> expectedAtFdk{};
static std::atomic<bool> entered{}, cancelled{}, allowReturn{}, destroyed{};

ReconResult RECON_CALL Recon_CreateWithBackend(const ReconParam*, ReconBackend backend, ReconHandle* out) {
    check(backend == RECON_BACKEND_CPU, "requested backend forwarded unchanged");
    *out = &fakeHandle;
    return RECON_SUCCESS;
}
ReconResult RECON_CALL Recon_ProbeBackend(ReconBackend, int, ReconBackend*, char*, size_t) {
    std::fputs("FAIL: CPU ownership fixture unexpectedly probed a device\n", stderr);
    std::abort();
}
ReconBackend RECON_CALL Recon_GetRequestedBackend(ReconHandle) { return RECON_BACKEND_CPU; }
ReconBackend RECON_CALL Recon_GetSelectedBackend(ReconHandle) { return RECON_BACKEND_CPU; }
const char* RECON_CALL Recon_GetBackendFallbackReason(ReconHandle) { return ""; }
const char* RECON_CALL Recon_GetLastError(ReconHandle) { return ""; }
float RECON_CALL Recon_GetProgress(ReconHandle) { return 0.0f; }
ReconResult RECON_CALL Recon_RequireDeviceOutput(ReconHandle) { return RECON_BACKEND_UNAVAILABLE; }
ReconResult RECON_CALL Recon_GetDeviceOutput(ReconHandle, const void** output) {
    *output = nullptr;
    return RECON_BACKEND_UNAVAILABLE;
}
ReconResult RECON_CALL Recon_CopyOutput(ReconHandle, void* output) {
    *static_cast<float*>(output) = 12.0f;
    return RECON_SUCCESS;
}
ReconResult RECON_CALL Recon_Run(ReconHandle, const uint16_t* input) {
    check(input == expectedAtFdk.load(), "FDK receives same projection address as preview");
    entered = true;
    waitFor([] { return allowReturn.load() || cancelled.load(); }, "test FDK return or cancellation");
    check(input[0] == samples[0] && input[3] == samples[3], "input remains valid inside worker at teardown");
    return cancelled ? RECON_CANCELLED : RECON_SUCCESS;
}
void RECON_CALL Recon_Cancel(ReconHandle) { cancelled = true; }
void RECON_CALL Recon_Destroy(ReconHandle) { destroyed = true; }

static void checkTask(AppProjectionInput::Ptr input, bool closeTask, const QString& mappedPath = {}) {
    expectedAtFdk = input->uint16Pixels().data();
    entered = cancelled = allowReturn = destroyed = false;
    ReconParam param{};
    param.ImageWidth = input->width();
    param.ImageHeight = input->height();
    param.ImageQuantity = input->depth();
    param.Rxn = param.Ryn = param.Rzn = 1;
    std::weak_ptr<const AppProjectionInput> life = input;
    {
        ReconTask task;
        const auto rejected = task.StartForDisplay(param, {{}, input->uint16Pixels()}, RECON_BACKEND_CPU, {});
        check(!rejected, "borrowed span with no owner refused by task");
        check(task.StartForDisplay(param, {input, input->uint16Pixels()}, RECON_BACKEND_CPU,
             [](size_t bytes) {
                 auto owner = std::make_shared<float>();
                 return ReconTask::WritableOutput{owner, owner.get(), bytes};
             }), "start owned input");
        waitFor([] { return entered.load(); }, "worker reached FDK");
        input.reset();
        check(!life.expired(), "worker keeps input after GUI releases it");
        if (!mappedPath.isEmpty()) checkWriteAccess(mappedPath, false);
        if (!closeTask) {
            allowReturn = true;
            waitFor([&] { return !task.IsRunning(); }, "worker finished");
            ReconTask::Result result;
            check(task.TakeResult(&result) && result.code == RECON_SUCCESS && result.hostOutput,
                  "successful owned-input reconstruction");
        }
    }
    check(destroyed && life.expired(), "FDK destruction and join before last input owner release");
    if (closeTask) check(cancelled, "task closes by cancelling an active FDK call");
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    RawVolumeData resident;
    resident.width = 2;
    resident.height = 1;
    resident.depth = 2;
    resident.bytes = QByteArray::fromRawData(reinterpret_cast<const char*>(samples.data()), sizeof(samples));
    check(!AppProjectionInput::fromOwned(std::move(resident)), "QByteArray::fromRawData is not an owner");
    resident.bytes = QByteArray(reinterpret_cast<const char*>(samples.data()), sizeof(samples));
    const auto* original = resident.bytes.constData();
    auto alias = resident.bytes;
    auto owned = AppProjectionInput::fromOwned(std::move(resident));
    check(owned && owned->bytes().data() == original && owned->frame(1).data() == original + 4,
          "resident owner transfer and frame lookup do not detach");
    alias[0] = 0;
    check(alias.constData() != original && owned->bytes().data() == original, "external Qt write detaches only its alias");
    alias.clear();
    checkTask(std::move(owned), false);

    QTemporaryDir fixture;
    check(fixture.isValid(), "temporary fixture directory");
    const auto path = fixture.filePath(QStringLiteral("beyond-4gib.raw"));
    writeSparse(path);
    Job::Request request;
    request.path = path;
    request.width = request.depth = 2;
    request.height = 1;
    request.headerOffset = sparseOffset;
    request.target = Job::Target::Projection;

    Job job;
    {
        const auto writer = openFile(path, GENERIC_WRITE, FILE_SHARE_READ, OPEN_EXISTING);
        check(writer != INVALID_HANDLE_VALUE, "simulate external file change/writer");
        check(job.start(request) != 0, "start while source is writable");
        awaitPhase(job, Job::Phase::Failed);
        CloseHandle(writer);
    }
    auto token = job.start(request);
    check(token != 0, "start mapped preflight");
    awaitPhase(job, Job::Phase::AwaitingRetirement);
    checkWriteAccess(path, false);
    check(!renameFile(path, path + QStringLiteral(".renamed")), "preflight lock denies replacement by rename");
    check(job.cancel(token) && !job.confirmRetired(token), "cancel preflight without opening read gate");
    checkWriteAccess(path, true);

    token = job.start(request);
    awaitPhase(job, Job::Phase::AwaitingRetirement);
    check(job.confirmRetired(token), "open mapped gate for ready-cancel test");
    awaitPhase(job, Job::Phase::Ready);
    check(job.snapshot().completed == sizeof(samples), "mapping progress counts payload bytes");
    check(job.cancel(token), "discard a ready mapping without delivery");
    checkWriteAccess(path, true);

    token = job.start(request);
    awaitPhase(job, Job::Phase::AwaitingRetirement);
    check(job.confirmRetired(token), "open mapped gate");
    awaitPhase(job, Job::Phase::Ready);
    RawVolumeData wrongDestination;
    AppProjectionInput::Ptr mapped;
    check(!job.takeResult(token, &wrongDestination) && job.takeProjectionResult(token, &mapped) &&
          !job.takeProjectionResult(token, &owned), "mapped result is a distinct, one-shot delivery");
    check(mapped->mappedRange() == AppProjectionInput::Range(1, 65000) && mapped->uint16Pixels()[2] == 50000 &&
          mapped->frame(1).data() == mapped->bytes().data() + 4, "64-bit mapping offset, high UInt16, frame and range");
    MEMORY_BASIC_INFORMATION region{};
    check(VirtualQuery(mapped->bytes().data(), &region, sizeof(region)) == sizeof(region) &&
          region.Type == MEM_MAPPED && region.Protect == PAGE_READONLY, "bytes are file mapped, read-only, not private heap");
    checkTask(std::move(mapped), true, path);
    checkWriteAccess(path, true);

    request.path = fixture.filePath(QStringLiteral("big-endian-gapped.raw"));
    request.headerOffset = request.frameOffset = 1;
    request.sourceBigEndian = true;
    {
        const char input[] = {0, 0, 1, '\x9c', '\x40', 0, '\xc3', '\x50', '\xfd', '\xe8'};
        QFile file(request.path);
        check(file.open(QIODevice::WriteOnly) && file.write(input, sizeof(input)) == sizeof(input), "fallback fixture");
    }
    token = job.start(request);
    awaitPhase(job, Job::Phase::AwaitingRetirement);
    check(job.confirmRetired(token), "open resident fallback gate");
    awaitPhase(job, Job::Phase::Ready);
    check(job.takeProjectionResult(token, &owned) && !owned->mappedRange() && owned->sourceBigEndian() &&
          owned->uint16Pixels()[1] == samples[1] && owned->uint16Pixels()[3] == samples[3],
          "big-endian/header/gap conversion still produces a native contiguous stack");
    std::puts("PASS: resident identity, read-only mapping above 4 GiB, writer/rename refusal, cancellation, one-shot transfer, and FDK owner lifetime.");
}
