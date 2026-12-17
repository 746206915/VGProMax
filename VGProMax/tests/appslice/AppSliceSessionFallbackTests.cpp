#include "../../app/AppSliceSession.h"
#include "../../imaging/RawData.h"

#include <QCoreApplication>

#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::cerr << __FILE__ << '(' << __LINE__ << "): " << #expression << '\n'; \
        std::exit(EXIT_FAILURE); \
    } \
} while (false)

using vg::app::AppSliceSession;
using vg::app::CudaVolume;
using vg::app::CudaVolumeView;
using vg::imaging::SliceBuffer;

class ReconTask {
public:
    static CudaVolume residentVolume() {
        auto view = std::make_shared<CudaVolumeView>();
        view->geometry = {{1, 1, 1}, {1, 1, 1}, {}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        view->deviceAddress = 0x4000;
        view->byteLength = 4;
        view->deviceOrdinal = 0;
        view->context = reinterpret_cast<void*>(0x1000);
        return CudaVolume(std::move(view));
    }
};

struct SliceHandle { SliceBackend backend; };

namespace {

enum class Op { Create, Extract, Destroy };

struct ExpectedCall {
    Op op;
    SliceBackend backend;
    SliceStatus status = SLICE_STATUS_OK;
};

std::deque<ExpectedCall> calls;
bool residentCuda = false;
const void* originalOwnedBytes = nullptr;
constexpr std::uint16_t voxel = 60000;
constexpr float expectedPixel = 60000.0f;
constexpr SliceRequest request{SLICE_PLANE_YZ, 1, 1, 1.25f, 5.f, -7.f, 3.f, 2.f, 4.f, 6.f, SLICE_SLAB_MEAN, 3};

SliceStatus next(Op op, SliceBackend backend) {
    CHECK(!calls.empty());
    const auto call = calls.front();
    calls.pop_front();
    CHECK(call.op == op && call.backend == backend);
    return call.status;
}

RawVolumeData hostVolume() {
    RawVolumeData volume;
    volume.width = volume.height = volume.depth = 1;
    volume.bytes = QByteArray(reinterpret_cast<const char*>(&voxel), sizeof(voxel));
    return volume;
}

void checkPixel(const SliceBuffer& output) {
    CHECK(output.byteSize() == sizeof(float));
    float pixel{};
    std::memcpy(&pixel, output.data(), sizeof(pixel));
    CHECK(pixel == expectedPixel);
}

void checkInstall(std::initializer_list<ExpectedCall> initial, SliceBackend expectedBackend) {
    calls = initial;
    {
        AppSliceSession session;
        QString reason = QStringLiteral("old error");
        CHECK(session.installImported(hostVolume(), &reason));
        CHECK(reason.isEmpty());
        CHECK(session.selectedBackend() == expectedBackend);
    }
    CHECK(calls.empty());
}

void creationFallback() {
    checkInstall({{Op::Create, SLICE_BACKEND_CUDA, SLICE_STATUS_BACKEND_UNAVAILABLE},
                  {Op::Create, SLICE_BACKEND_VULKAN}, {Op::Destroy, SLICE_BACKEND_VULKAN}}, SLICE_BACKEND_VULKAN);
    checkInstall({{Op::Create, SLICE_BACKEND_CUDA, SLICE_STATUS_BACKEND_UNAVAILABLE},
                  {Op::Create, SLICE_BACKEND_VULKAN, SLICE_STATUS_BACKEND_UNAVAILABLE},
                  {Op::Create, SLICE_BACKEND_CPU}, {Op::Destroy, SLICE_BACKEND_CPU}}, SLICE_BACKEND_CPU);
    checkInstall({{Op::Create, SLICE_BACKEND_CUDA, SLICE_STATUS_OUT_OF_MEMORY},
                  {Op::Create, SLICE_BACKEND_CPU}, {Op::Destroy, SLICE_BACKEND_CPU}}, SLICE_BACKEND_CPU);
    checkInstall({{Op::Create, SLICE_BACKEND_CUDA, SLICE_STATUS_BACKEND_UNAVAILABLE},
                  {Op::Create, SLICE_BACKEND_VULKAN, SLICE_STATUS_OUT_OF_MEMORY},
                  {Op::Create, SLICE_BACKEND_CPU}, {Op::Destroy, SLICE_BACKEND_CPU}}, SLICE_BACKEND_CPU);
}

void runtimeFallbackReusesHostAndReplacement() {
    calls = {{Op::Create, SLICE_BACKEND_CUDA},
             {Op::Extract, SLICE_BACKEND_CUDA, SLICE_STATUS_BACKEND_UNAVAILABLE}, {Op::Destroy, SLICE_BACKEND_CUDA},
             {Op::Create, SLICE_BACKEND_VULKAN},
             {Op::Extract, SLICE_BACKEND_VULKAN, SLICE_STATUS_OUT_OF_MEMORY}, {Op::Destroy, SLICE_BACKEND_VULKAN},
             {Op::Create, SLICE_BACKEND_CPU}, {Op::Extract, SLICE_BACKEND_CPU},
             {Op::Extract, SLICE_BACKEND_CPU}, {Op::Destroy, SLICE_BACKEND_CPU}};
    {
        AppSliceSession session;
        {
            auto volume = hostVolume();
            originalOwnedBytes = volume.bytes.constData();
            CHECK(session.installImported(volume));
            volume.bytes.fill('\0');
        }
        AppSliceSession moved(std::move(session));
        CHECK(!session.hasVolume());
        SliceBuffer output;
        CHECK(moved.extract(request, &output));
        checkPixel(output);
        CHECK(moved.selectedBackend() == SLICE_BACKEND_CPU);
        CHECK(moved.fallbackReason().contains(QStringLiteral("CUDA → Vulkan Compute")));
        CHECK(moved.fallbackReason().contains(QStringLiteral("Vulkan Compute → CPU")));
        CHECK(moved.extract(request, &output));
        checkPixel(output);
    }
    originalOwnedBytes = nullptr;
    CHECK(calls.empty());
}

void failedFallbackPreservesOutputAndHost() {
    calls = {{Op::Create, SLICE_BACKEND_CUDA},
             {Op::Extract, SLICE_BACKEND_CUDA},
             {Op::Extract, SLICE_BACKEND_CUDA, SLICE_STATUS_OUT_OF_MEMORY}, {Op::Destroy, SLICE_BACKEND_CUDA},
             {Op::Create, SLICE_BACKEND_CPU, SLICE_STATUS_OUT_OF_MEMORY},
             {Op::Create, SLICE_BACKEND_CPU}, {Op::Extract, SLICE_BACKEND_CPU}, {Op::Destroy, SLICE_BACKEND_CPU}};
    {
        AppSliceSession session;
        CHECK(session.installImported(hostVolume()));
        SliceBuffer output;
        CHECK(session.extract(request, &output));
        const auto* oldOutput = output.data();
        QString reason;
        CHECK(!session.extract(request, &output, &reason) && reason.contains(QStringLiteral("status 6")));
        CHECK(output.data() == oldOutput);
        checkPixel(output);
        CHECK(!session.selectedBackend() && session.hasVolume());
        CHECK(session.extract(request, &output, &reason) && reason.isEmpty());
        CHECK(session.selectedBackend() == SLICE_BACKEND_CPU);
        checkPixel(output);
    }
    CHECK(calls.empty());
}

void otherErrorsPropagate() {
    calls = {{Op::Create, SLICE_BACKEND_CUDA},
             {Op::Create, SLICE_BACKEND_CUDA, SLICE_STATUS_INVALID_ARGUMENT},
             {Op::Extract, SLICE_BACKEND_CUDA, SLICE_STATUS_EXTRACT_FAILED},
             {Op::Extract, SLICE_BACKEND_CUDA}, {Op::Destroy, SLICE_BACKEND_CUDA}};
    {
        AppSliceSession session;
        CHECK(session.installImported(hostVolume()));
        QString reason;
        CHECK(!session.installImported(hostVolume(), &reason) && reason.contains(QStringLiteral("status 1")));
        SliceBuffer output;
        CHECK(!session.extract(request, &output, &reason) && reason.contains(QStringLiteral("status 7")));
        CHECK(output.empty() && session.selectedBackend() == SLICE_BACKEND_CUDA && session.fallbackReason().isEmpty());
        CHECK(session.extract(request, &output));
        checkPixel(output);
    }
    CHECK(calls.empty());
}

void residentCudaNeverFallsBack() {
    residentCuda = true;
    calls = {{Op::Create, SLICE_BACKEND_CUDA},
             {Op::Extract, SLICE_BACKEND_CUDA, SLICE_STATUS_OUT_OF_MEMORY},
             {Op::Extract, SLICE_BACKEND_CUDA, SLICE_STATUS_BACKEND_UNAVAILABLE},
             {Op::Destroy, SLICE_BACKEND_CUDA}};
    {
        AppSliceSession session;
        CHECK(session.install(ReconTask::residentVolume()));
        SliceBuffer output;
        QString reason;
        CHECK(!session.extract(request, &output, &reason) && reason.contains(QStringLiteral("status 6")));
        CHECK(!session.extract(request, &output, &reason) && reason.contains(QStringLiteral("status 2")));
        CHECK(output.empty() && session.selectedBackend() == SLICE_BACKEND_CUDA && session.fallbackReason().isEmpty());
    }
    residentCuda = false;
    CHECK(calls.empty());
}

} // namespace

SliceStatus VOLUMESLICE_CALL Slice_Create(SliceBackend backend, const SliceCreateInfo* info, SliceHandle** handle) {
    CHECK(info->sizeX == 1 && info->sizeY == 1 && info->sizeZ == 1 && !info->source.vulkan);
    if (residentCuda) {
        CHECK(!info->source.host.data && info->source.cuda && backend == SLICE_BACKEND_CUDA);
        CHECK(info->scalarType == SLICE_SCALAR_FLOAT32 && info->source.cuda->byteLength == 4);
        CHECK(info->source.cuda->devicePointer == reinterpret_cast<void*>(0x4000));
    } else {
        CHECK(info->source.host.data && !info->source.cuda);
        CHECK(info->scalarType == SLICE_SCALAR_UINT16 && info->source.host.byteLength == sizeof(voxel));
        if (originalOwnedBytes) CHECK(info->source.host.data == originalOwnedBytes);
        CHECK(std::memcmp(info->source.host.data, &voxel, sizeof(voxel)) == 0);
    }
    const auto status = next(Op::Create, backend);
    *handle = status == SLICE_STATUS_OK ? new SliceHandle{backend} : nullptr;
    return status;
}

SliceStatus VOLUMESLICE_CALL Slice_ExtractToHost(const SliceHandle* handle, const SliceRequest* input,
                                               const SliceHostOutput* output) {
    CHECK(input == &request);
    CHECK(output->scalarType == SLICE_SCALAR_FLOAT32 && output->capacityBytes == sizeof(expectedPixel));
    const auto status = next(Op::Extract, handle->backend);
    if (status == SLICE_STATUS_OK) std::memcpy(output->data, &expectedPixel, sizeof(expectedPixel));
    return status;
}

const char* VOLUMESLICE_CALL Slice_StatusString(SliceStatus status) {
    if (status == SLICE_STATUS_BACKEND_UNAVAILABLE) return "backend unavailable";
    if (status == SLICE_STATUS_OUT_OF_MEMORY) return "out of memory";
    return "mock status";
}

void VOLUMESLICE_CALL Slice_Destroy(SliceHandle* handle) {
    next(Op::Destroy, handle->backend);
    delete handle;
}

int main(int argc, char* argv[]) {
    const QCoreApplication app(argc, argv);
    creationFallback();
    runtimeFallbackReusesHostAndReplacement();
    failedFallbackPreservesOutputAndHost();
    otherErrorsPropagate();
    residentCudaNeverFallsBack();
    std::cout << "AppSliceSession fallback tests passed\n";
}
