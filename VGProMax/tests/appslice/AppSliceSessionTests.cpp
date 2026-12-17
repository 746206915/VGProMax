#include "../../app/AppSliceSession.h"
#include "../../imaging/RawData.h"

#include <QCoreApplication>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <type_traits>
#include <utility>

namespace {

using vg::app::AppSliceSession;
using vg::imaging::SliceBuffer;

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::cerr << __FILE__ << '(' << __LINE__ << "): " << #expression << '\n'; \
        std::exit(EXIT_FAILURE); \
    } \
} while (false)

static_assert(!std::is_copy_constructible_v<AppSliceSession>);
static_assert(!std::is_copy_assignable_v<AppSliceSession>);
static_assert(std::is_nothrow_move_constructible_v<AppSliceSession>);
static_assert(std::is_nothrow_move_assignable_v<AppSliceSession>);
static_assert(noexcept(std::declval<AppSliceSession&>().swap(std::declval<AppSliceSession&>())));

SliceRequest Request(std::uint32_t width, std::uint32_t height) {
    SliceRequest request{};
    request.width = width;
    request.height = height;
    return request;
}

template <typename Sample, std::size_t count>
RawVolumeData MakeVolume(const std::array<Sample, count>& samples, RawScalarType type,
                         std::uint32_t width, std::uint32_t height, std::uint32_t depth) {
    RawVolumeData volume;
    volume.bytes = QByteArray(reinterpret_cast<const char*>(samples.data()),
                              static_cast<qsizetype>(count * sizeof(Sample)));
    volume.type = type;
    volume.width = width;
    volume.height = height;
    volume.depth = depth;
    return volume;
}

template <std::size_t count>
void CheckSlice(const AppSliceSession& session, const SliceRequest& request, SliceBuffer& output,
                const std::array<float, count>& expected) {
    QString error = QStringLiteral("old error");
    const bool extracted = session.extract(request, &output, &error);
    if (!extracted) std::cerr << error.toStdString() << '\n';
    CHECK(extracted && error.isEmpty());
    CHECK(output.scalarType() == RawScalarType::Float32);
    CHECK(output.width() == request.width && output.height() == request.height);
    CHECK(output.stride() == request.width * sizeof(float));
    CHECK(output.byteSize() == count * sizeof(float));
    std::array<float, count> actual{};
    std::memcpy(actual.data(), output.data(), output.byteSize());
    CHECK(actual == expected);
}

void TestOwnershipAndReplacement() {
    AppSliceSession session;
    QString error;
    {
        const std::array<std::uint16_t, 4> samples{10, 20, 30, 40};
        auto volume = MakeVolume(samples, RawScalarType::UInt16, 2, 2, 1);
        CHECK(session.install(volume, &error));
        volume.bytes.fill('\0');
    }
    SliceBuffer output;
    const auto request = Request(2, 2);
    const std::array<float, 4> owned{10, 20, 30, 40};
    CheckSlice(session, request, output, owned);

    AppSliceSession candidate;
    {
        std::array<std::uint16_t, 4> raw{7, 8, 9, 10};
        auto volume = MakeVolume(raw, RawScalarType::UInt16, 2, 2, 1);
        volume.bytes = QByteArray::fromRawData(reinterpret_cast<const char*>(raw.data()), sizeof(raw));
        CHECK(candidate.install(volume, &error));
        raw.fill(999);
    }
    session.swap(candidate);
    const std::array<float, 4> snapshot{7, 8, 9, 10};
    CheckSlice(session, request, output, snapshot);
    CheckSlice(candidate, request, output, owned);

    AppSliceSession moved(std::move(session));
    CHECK(!session.extract(request, &output, &error) && !error.isEmpty());
    candidate = std::move(moved);
    CheckSlice(candidate, request, output, snapshot);
    CHECK(!moved.extract(request, &output, &error) && !error.isEmpty());
    candidate.clear();
    candidate.clear();
    CHECK(!candidate.extract(request, &output, &error) && !error.isEmpty());
}

void TestPoseAndSlabRequests() {
    const std::array<std::uint16_t, 9> samples{0, 1, 2, 10, 11, 12, 20, 21, 22};
    auto volume = MakeVolume(samples, RawScalarType::UInt16, 3, 3, 1);
    volume.spacingX = 2.0;
    volume.pose.centerMm = {100.0, 200.0, 300.0};
    volume.pose.axisX = {0.0, 1.0, 0.0};
    volume.pose.axisY = {-1.0, 0.0, 0.0};
    AppSliceSession session;
    SliceBuffer output;
    CHECK(session.install(volume));
    const std::array<float, 9> expected{20.5f, 10.5f, 0.5f, 21, 11, 1, 21.5f, 11.5f, 1.5f};
    CheckSlice(session, Request(3, 3), output, expected);
    auto point = Request(1, 1);
    point.centerOffsetX = 1.0f;
    CheckSlice(session, point, output, std::array{1.0f});

    const std::array<std::uint16_t, 2> layers{10, 20};
    CHECK(session.install(MakeVolume(layers, RawScalarType::UInt16, 1, 1, 2)));
    auto slab = Request(1, 1);
    slab.spacing = 1.0f;
    slab.projection = SLICE_SLAB_MEAN;
    slab.slabPixels = 4;
    CheckSlice(session, slab, output, std::array{7.5f});
    slab.projection = SLICE_SLAB_MAXIMUM;
    CheckSlice(session, slab, output, std::array{20.0f});
}

void TestFailuresKeepPreviousSessionAndOutput() {
    const std::array<std::uint16_t, 4> samples{11, 12, 13, 14};
    const auto original = MakeVolume(samples, RawScalarType::UInt16, 2, 2, 1);
    AppSliceSession session;
    SliceBuffer output;
    QString error;
    CHECK(session.install(original, &error));
    const auto request = Request(2, 2);
    const std::array<float, 4> expected{11, 12, 13, 14};
    CheckSlice(session, request, output, expected);

    auto invalid = original;
    invalid.bytes.chop(1);
    CHECK(!session.install(invalid, &error) && !error.isEmpty());
    invalid = original;
    invalid.width = invalid.height = invalid.depth = (std::numeric_limits<std::uint32_t>::max)();
    CHECK(!session.install(invalid, &error) && !error.isEmpty());
    invalid = original;
    invalid.spacingZ = (std::numeric_limits<double>::denorm_min)();
    CHECK(!session.install(invalid, &error) && !error.isEmpty());
    invalid = original;
    invalid.pose.centerMm[0] = (std::numeric_limits<double>::max)();
    CHECK(!session.install(invalid, &error) && !error.isEmpty());
    invalid = original;
    invalid.pose.axisY = invalid.pose.axisX;
    CHECK(!session.install(invalid, &error) && error.contains(QStringLiteral("status 1")));
    CheckSlice(session, request, output, expected);

    auto invalidRequest = request;
    invalidRequest.slabPixels = 2;
    const auto* previous = output.data();
    CHECK(!session.extract(invalidRequest, &output, &error) && error.contains(QStringLiteral("status 1")));
    CHECK(output.data() == previous && output.byteSize() == sizeof(expected));
    CHECK(std::memcmp(output.data(), expected.data(), sizeof(expected)) == 0);
}

template <typename Sample>
void CheckScalar(RawScalarType type, Sample value, float expected, SliceBackend importedBackend) {
    AppSliceSession session;
    SliceBuffer output;
    const auto volume = MakeVolume(std::array{value}, type, 1, 1, 1);
    CHECK(session.install(volume));
    CHECK(session.selectedBackend() == SLICE_BACKEND_CPU);
    CheckSlice(session, Request(1, 1), output, std::array{expected});
    CHECK(session.installImported(volume));
    CHECK(session.selectedBackend() == importedBackend);
    CheckSlice(session, Request(1, 1), output, std::array{expected});
}

template <typename Sample>
void CheckUnsupportedScalar(RawScalarType type, Sample value) {
    AppSliceSession session;
    QString error;
    const auto volume = MakeVolume(std::array{value}, type, 1, 1, 1);
    CHECK(!session.installImported(volume, &error));
    CHECK(error.contains(QStringLiteral("Unsupported Host volume scalar type")));
    CHECK(!session.hasVolume());
}

void TestAllScalarTypes(SliceBackend importedBackend) {
    CheckScalar(RawScalarType::UInt8, std::uint8_t{250}, 250.0f, importedBackend);
    CheckScalar(RawScalarType::Int8, std::int8_t{-19}, -19.0f, importedBackend);
    CheckScalar(RawScalarType::UInt16, std::uint16_t{60000}, 60000.0f, importedBackend);
    CheckScalar(RawScalarType::Int16, std::int16_t{-30000}, -30000.0f, importedBackend);
    CheckUnsupportedScalar(RawScalarType::UInt32, std::uint32_t{16777217});
    CheckUnsupportedScalar(RawScalarType::Int32, std::int32_t{-16777217});
    CheckScalar(RawScalarType::Float32, 0.25f, 0.25f, importedBackend);
    CheckScalar(RawScalarType::Float16, std::uint16_t{0x3c00u}, 1.0f, importedBackend);
}

} // namespace

int main(int argc, char* argv[]) {
    const QCoreApplication app(argc, argv);
    SliceBackend importedBackend = SLICE_BACKEND_CPU;
    if (argc > 1) {
        if (std::strcmp(argv[1], "--expect-vulkan") == 0) importedBackend = SLICE_BACKEND_VULKAN;
        else if (std::strcmp(argv[1], "--expect-cuda") == 0) importedBackend = SLICE_BACKEND_CUDA;
        else CHECK(false);
    }
    TestOwnershipAndReplacement();
    TestPoseAndSlabRequests();
    TestFailuresKeepPreviousSessionAndOutput();
    TestAllScalarTypes(importedBackend);
    std::cout << "AppSliceSession tests passed\n";
}
