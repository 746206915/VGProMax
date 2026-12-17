#include "BallDetectionApi.h"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using Detect = decltype(&BallDetection_DetectUInt16);

static_assert(sizeof(BallDetectionOptions) == 48);
static_assert(sizeof(BallDetectionCandidate) == 56);
static_assert(offsetof(BallDetectionCandidate, edgeRefined) == 48);

class Checks {
public:
    void require(bool condition, const char* description) {
        std::cout << (condition ? "PASS " : "FAIL ") << description << std::endl;
        if (!condition) ++failures;
    }

    int failures = 0;
};

struct Frame {
    uint32_t width = 320;
    uint32_t height = 320;
    std::vector<uint16_t> pixels = std::vector<uint16_t>(static_cast<size_t>(width) * height, 48000);

    void sphere(double centerX, double centerY, double radius, uint16_t intensity) {
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                if (std::hypot(x - centerX, y - centerY) <= radius)
                    pixels[static_cast<size_t>(y) * width + x] = intensity;
            }
        }
    }
};

BallDetectionOptions defaults() {
    return {0, 0, 0, 0, 55.0, 110.0, 3.5, 32};
}

struct CallResult {
    BallDetectionStatus status = BALL_DETECTION_INTERNAL_ERROR;
    size_t count = 12345;
    std::array<BallDetectionCandidate, 32> candidates{};
    std::array<char, 192> error{};
};

CallResult run(Detect detect, const Frame& frame, const BallDetectionOptions* options = nullptr) {
    CallResult result;
    result.error.fill('!');
    result.status = detect(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        options, result.candidates.data(), result.candidates.size(), &result.count,
        nullptr, nullptr, nullptr, result.error.data(), result.error.size());
    return result;
}

bool centerMatches(const CallResult& result, double x, double y, double radius) {
    return result.status == BALL_DETECTION_SUCCESS && result.count == 1 &&
        result.candidates[0].edgeRefined == 1 &&
        std::hypot(result.candidates[0].x - x, result.candidates[0].y - y) < 1.0 &&
        std::abs(result.candidates[0].radius - radius) < 1.0;
}

struct CallbackState {
    std::thread::id thread = std::this_thread::get_id();
    int calls = 0;
    float lastProgress = 0.0f;
    bool correctThread = true;
    bool monotonic = true;
    bool cancelAfterProgress = false;
    bool cancellationReturned = false;
};

void BALL_DETECTION_CALL progress(float progressValue, void* context) {
    auto& state = *static_cast<CallbackState*>(context);
    state.correctThread = state.correctThread && state.thread == std::this_thread::get_id();
    state.monotonic = state.monotonic && std::isfinite(progressValue) &&
        progressValue >= state.lastProgress && progressValue <= 1.0f;
    state.lastProgress = progressValue;
    ++state.calls;
}

int32_t BALL_DETECTION_CALL cancelOnce(void* context) {
    auto& state = *static_cast<CallbackState*>(context);
    if (state.cancellationReturned || (state.cancelAfterProgress && state.lastProgress < 0.1f)) return 0;
    state.cancellationReturned = true;
    return 1;
}

void BALL_DETECTION_CALL throwAllocation(float, void*) {
    throw std::bad_alloc();
}

void BALL_DETECTION_CALL throwUnexpected(float, void*) {
    throw std::runtime_error("API boundary regression");
}

void testInvalidArguments(Checks& checks, Detect detect, const Frame& frame) {
    std::array<BallDetectionCandidate, 2> output;
    std::memset(output.data(), 0xa5, sizeof(output));
    const auto untouched = output;
    std::array<char, 8> error{};
    size_t count = 77;
    const auto invalid = [&](const uint16_t* source, size_t pixelCount, uint32_t width,
                             uint32_t height, const BallDetectionOptions* options,
                             BallDetectionCandidate* candidates, size_t capacity,
                             size_t* resultCount, char* errorBuffer, size_t errorSize) {
        count = 77;
        return detect(source, pixelCount, width, height, options, candidates, capacity,
            resultCount, nullptr, nullptr, nullptr, errorBuffer, errorSize) ==
            BALL_DETECTION_INVALID_ARGUMENT;
    };

    checks.require(invalid(nullptr, frame.pixels.size(), frame.width, frame.height, nullptr,
        output.data(), output.size(), &count, error.data(), error.size()) && count == 0 &&
        error[0] != '\0' && error.back() == '\0',
        "null pixels return a bounded NUL-terminated error and zero result count");
    checks.require(invalid(frame.pixels.data(), frame.pixels.size() - 1, frame.width, frame.height,
        nullptr, output.data(), output.size(), &count, nullptr, 0) && count == 0,
        "short UInt16 source length is rejected before reading pixels");
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), 0, frame.height, nullptr,
        output.data(), output.size(), &count, nullptr, 0) && count == 0,
        "zero frame dimensions return invalid argument");
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), 2, 2, nullptr,
        output.data(), output.size(), &count, nullptr, 0),
        "frame too small for quarter-resolution detection is rejected");
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        nullptr, nullptr, 1, &count, nullptr, 0),
        "nonzero candidate capacity requires a caller buffer");
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        nullptr, output.data(), output.size(), nullptr, nullptr, 0),
        "result count pointer is required");
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        nullptr, output.data(), output.size(), &count, nullptr, 1),
        "nonzero error capacity requires an error buffer");

    auto options = defaults();
    options.minimumRadiusPx = std::numeric_limits<double>::quiet_NaN();
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        &options, output.data(), output.size(), &count, nullptr, 0), "NaN minimum radius is rejected");
    options = defaults();
    options.maximumRadiusPx = std::numeric_limits<double>::infinity();
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        &options, output.data(), output.size(), &count, nullptr, 0), "infinite maximum radius is rejected");
    options = defaults();
    options.maximumEdgeFitRmsPx = std::numeric_limits<double>::quiet_NaN();
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        &options, output.data(), output.size(), &count, nullptr, 0), "NaN edge-fit limit is rejected");
    options = defaults();
    options.maximumRadiusPx = options.minimumRadiusPx;
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        &options, output.data(), output.size(), &count, nullptr, 0), "empty radius interval is rejected");
    options = defaults();
    options.maximumCandidates = 0;
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        &options, output.data(), output.size(), &count, nullptr, 0), "zero candidate limit is rejected");
    options = defaults();
    options.roiLeft = frame.width;
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        &options, output.data(), output.size(), &count, nullptr, 0), "ROI origin outside the source is rejected");
    options = defaults();
    options.roiLeft = 20;
    options.roiWidth = frame.width;
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        &options, output.data(), output.size(), &count, nullptr, 0), "ROI extending past the source is rejected");
    options = defaults();
    options.roiWidth = 1;
    checks.require(invalid(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        &options, output.data(), output.size(), &count, nullptr, 0), "ROI too small for resizing is rejected");
    checks.require(std::memcmp(output.data(), untouched.data(), sizeof(output)) == 0,
        "all invalid-argument calls preserve the caller candidate buffer");
}

void testDetection(Checks& checks, Detect detect, const Frame& frame) {
    const auto before = frame.pixels;
    const auto detected = run(detect, frame);
    checks.require(centerMatches(detected, 160.35, 159.65, 85.3),
        "default C API options recover a fractional UInt16 sphere center within one pixel");
    checks.require(detected.error[0] == '\0' && detected.candidates[0].edgeRmsPx >= 0.0 &&
        detected.candidates[0].edgeCoverage >= 0.5 && std::isfinite(detected.candidates[0].score),
        "successful candidate exposes finite fit measurements and clears its error buffer");
    checks.require(frame.pixels == before, "detection leaves caller-owned UInt16 source pixels unchanged");

    size_t required = 0;
    std::array<char, 128> error{};
    const auto queryStatus = detect(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        nullptr, nullptr, 0, &required, nullptr, nullptr, nullptr, error.data(), error.size());
    checks.require(queryStatus == BALL_DETECTION_BUFFER_TOO_SMALL && required == detected.count,
        "zero-capacity query reports required candidate capacity");

    std::array<BallDetectionCandidate, 2> output;
    std::memset(output.data(), 0xa5, sizeof(output));
    const auto untouched = output;
    size_t count = 999;
    const auto smallStatus = detect(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        nullptr, output.data(), 0, &count, nullptr, nullptr, nullptr, nullptr, 0);
    checks.require(smallStatus == BALL_DETECTION_BUFFER_TOO_SMALL && count == detected.count &&
        std::memcmp(output.data(), untouched.data(), sizeof(output)) == 0,
        "insufficient capacity reports the count while preserving every candidate output byte");

    Frame uniform;
    const auto empty = run(detect, uniform);
    checks.require(empty.status == BALL_DETECTION_SUCCESS && empty.count == 0 && empty.error[0] == '\0',
        "uniform UInt16 image returns success with zero candidates");
    count = 999;
    checks.require(detect(uniform.pixels.data(), uniform.pixels.size(), uniform.width, uniform.height,
        nullptr, nullptr, 0, &count, nullptr, nullptr, nullptr, nullptr, 0) == BALL_DETECTION_SUCCESS && count == 0,
        "empty detection succeeds with a NULL zero-capacity output");

    Frame lowContrast;
    std::fill(lowContrast.pixels.begin(), lowContrast.pixels.end(), static_cast<uint16_t>(32768));
    lowContrast.sphere(160.35, 159.65, 85.3, 32968);
    checks.require((lowContrast.pixels.front() >> 8) == (lowContrast.pixels[160 * 320 + 160] >> 8),
        "low-contrast fixture fits within one upper-eight-bit intensity bucket");
    checks.require(centerMatches(run(detect, lowContrast), 160.35, 159.65, 85.3),
        "public DLL detection preserves native UInt16 contrast below eight-bit quantization");

    auto roi = defaults();
    roi.roiLeft = 32;
    roi.roiTop = 32;
    roi.roiWidth = 256;
    roi.roiHeight = 256;
    checks.require(centerMatches(run(detect, frame, &roi), 160.35, 159.65, 85.3),
        "ROI candidate coordinates retain the original full-frame pixel origin");
}

void testCallbacks(Checks& checks, Detect detect, const Frame& frame) {
    std::array<BallDetectionCandidate, 32> output;
    std::memset(output.data(), 0xa5, sizeof(output));
    const auto untouched = output;
    std::array<char, 128> error{};
    size_t count = 999;
    CallbackState preCancelled;
    auto status = detect(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        nullptr, output.data(), output.size(), &count, cancelOnce, progress, &preCancelled,
        error.data(), error.size());
    checks.require(status == BALL_DETECTION_CANCELLED && count == 0 && preCancelled.cancellationReturned &&
        std::memcmp(output.data(), untouched.data(), sizeof(output)) == 0,
        "one-shot cancellation before work returns CANCELLED without writing candidate output");

    CallbackState midCancelled;
    midCancelled.cancelAfterProgress = true;
    status = detect(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        nullptr, output.data(), output.size(), &count, cancelOnce, progress, &midCancelled,
        error.data(), error.size());
    checks.require(status == BALL_DETECTION_CANCELLED && count == 0 && midCancelled.cancellationReturned &&
        midCancelled.lastProgress >= 0.1f &&
        std::memcmp(output.data(), untouched.data(), sizeof(output)) == 0,
        "one-shot cancellation after progress stays latched and discards the whole result");

    CallbackState completed;
    status = detect(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        nullptr, output.data(), output.size(), &count, nullptr, progress, &completed,
        error.data(), error.size());
    checks.require(status == BALL_DETECTION_SUCCESS && count == 1 && completed.calls > 1 &&
        completed.correctThread && completed.monotonic && completed.lastProgress == 1.0f,
        "progress callbacks are monotonic and run on their calling thread");

    std::memset(output.data(), 0xa5, sizeof(output));
    status = detect(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        nullptr, output.data(), output.size(), &count, nullptr, throwAllocation, nullptr,
        error.data(), error.size());
    checks.require(status == BALL_DETECTION_OUT_OF_MEMORY && count == 0 &&
        std::memcmp(output.data(), untouched.data(), sizeof(output)) == 0,
        "defensive ABI boundary contains allocation exceptions and returns OUT_OF_MEMORY");
    status = detect(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
        nullptr, output.data(), output.size(), &count, nullptr, throwUnexpected, nullptr,
        error.data(), error.size());
    checks.require(status == BALL_DETECTION_INTERNAL_ERROR && count == 0 &&
        std::memcmp(output.data(), untouched.data(), sizeof(output)) == 0,
        "defensive ABI boundary contains unexpected C++ exceptions without partial output");

    const auto concurrentCall = [detect, &frame] {
        CallbackState state;
        std::array<BallDetectionCandidate, 32> candidates{};
        std::array<char, 128> threadError{};
        size_t candidateCount = 0;
        const auto threadStatus = detect(frame.pixels.data(), frame.pixels.size(), frame.width, frame.height,
            nullptr, candidates.data(), candidates.size(), &candidateCount, nullptr, progress, &state,
            threadError.data(), threadError.size());
        return threadStatus == BALL_DETECTION_SUCCESS && candidateCount == 1 &&
            state.correctThread && state.monotonic && state.calls > 1 && state.lastProgress == 1.0f &&
            threadError[0] == '\0' && std::hypot(candidates[0].x - 160.35, candidates[0].y - 159.65) < 1.0;
    };
    auto first = std::async(std::launch::async, concurrentCall);
    auto second = std::async(std::launch::async, concurrentCall);
    const bool firstSucceeded = first.get();
    const bool secondSucceeded = second.get();
    checks.require(firstSucceeded && secondSucceeded,
        "concurrent DLL calls keep their results and callback contexts independent");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    Checks checks;
    if (argc != 2) {
        std::cerr << "Pass the absolute BallDetection.dll path." << std::endl;
        return 1;
    }
    const auto dllPath = std::filesystem::absolute(argv[1]);
    HMODULE module = LoadLibraryExW(dllPath.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    checks.require(module != nullptr, "independent BallDetection DLL loads with its runtime dependencies");
    if (!module) {
        std::cerr << "LoadLibraryExW error=" << GetLastError() << std::endl;
        return 1;
    }
    std::array<wchar_t, 32768> loadedPath{};
    GetModuleFileNameW(module, loadedPath.data(), static_cast<DWORD>(loadedPath.size()));
    checks.require(std::filesystem::equivalent(dllPath, loadedPath.data()),
        "test loaded the exact caller-specified DLL");
    const auto address = GetProcAddress(module, "BallDetection_DetectUInt16");
    Detect detect = nullptr;
    static_assert(sizeof(detect) == sizeof(address));
    std::memcpy(&detect, &address, sizeof(detect));
    checks.require(detect != nullptr, "DLL exports the public C detection entry point");
    if (detect) {
        Frame sphere;
        sphere.sphere(160.35, 159.65, 85.3, 12000);
        testInvalidArguments(checks, detect, sphere);
        testDetection(checks, detect, sphere);
        testCallbacks(checks, detect, sphere);
    }
    FreeLibrary(module);
    std::cout << "BallDetectionApiTests failures=" << checks.failures << std::endl;
    return checks.failures == 0 ? 0 : 1;
}
