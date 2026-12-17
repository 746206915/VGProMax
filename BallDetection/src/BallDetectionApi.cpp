#include "BallDetectionApi.h"

#include "BallUInt16EdgeDetector.h"

#include <opencv2/core.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>

namespace {

void writeMessage(char* output, size_t capacity, const char* message) noexcept {
    if (!output || capacity == 0) return;
    const size_t length = std::min(capacity - 1, std::strlen(message));
    std::memcpy(output, message, length);
    output[length] = '\0';
}

bool validOptions(const BallDetectionOptions& options, uint32_t width, uint32_t height) noexcept {
    constexpr double maximumSafeRadius =
        (static_cast<double>(std::numeric_limits<int>::max()) - 3.0) / (2.0 * 1.30 * 0.25);
    if (!std::isfinite(options.minimumRadiusPx) ||
        !std::isfinite(options.maximumRadiusPx) ||
        !std::isfinite(options.maximumEdgeFitRmsPx) ||
        options.minimumRadiusPx <= 0.0 || options.maximumRadiusPx <= options.minimumRadiusPx ||
        options.maximumRadiusPx > maximumSafeRadius || options.maximumEdgeFitRmsPx <= 0.0 ||
        options.maximumCandidates == 0 ||
        options.maximumCandidates > std::numeric_limits<uint32_t>::max() / 16 ||
        options.roiLeft >= width || options.roiTop >= height) return false;

    const uint32_t remainingWidth = width - options.roiLeft;
    const uint32_t remainingHeight = height - options.roiTop;
    const uint32_t roiWidth = options.roiWidth ? options.roiWidth : remainingWidth;
    const uint32_t roiHeight = options.roiHeight ? options.roiHeight : remainingHeight;
    return roiWidth >= 3 && roiHeight >= 3 &&
        roiWidth <= remainingWidth && roiHeight <= remainingHeight;
}

bool validCandidate(const vg::balldetection::Candidate& candidate) noexcept {
    return std::isfinite(candidate.x) && std::isfinite(candidate.y) &&
        std::isfinite(candidate.radius) && candidate.radius > 0.0 &&
        std::isfinite(candidate.score) && std::isfinite(candidate.edgeRmsPx) &&
        candidate.edgeRmsPx >= 0.0 && std::isfinite(candidate.edgeCoverage) &&
        candidate.edgeCoverage >= 0.0 && candidate.edgeCoverage <= 1.0;
}

} // namespace

BallDetectionStatus BALL_DETECTION_CALL BallDetection_DetectUInt16(
    const uint16_t* pixels,
    size_t pixelCount,
    uint32_t width,
    uint32_t height,
    const BallDetectionOptions* requestedOptions,
    BallDetectionCandidate* outputCandidates,
    size_t outputCapacity,
    size_t* outCandidateCount,
    BallDetectionCancelCallback cancelCallback,
    BallDetectionProgressCallback progressCallback,
    void* userContext,
    char* errorMessage,
    size_t errorCapacity) {
    if (outCandidateCount) *outCandidateCount = 0;
    writeMessage(errorMessage, errorCapacity, "");
    if (!pixels || width < 3 || height < 3 || !outCandidateCount ||
        width > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
        height > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
        static_cast<size_t>(width) > std::numeric_limits<size_t>::max() / height ||
        static_cast<size_t>(width) * height > pixelCount ||
        reinterpret_cast<std::uintptr_t>(pixels) % alignof(uint16_t) != 0 ||
        outputCapacity > std::numeric_limits<size_t>::max() / sizeof(BallDetectionCandidate) ||
        (outputCapacity && !outputCandidates) || (!errorMessage && errorCapacity)) {
        writeMessage(errorMessage, errorCapacity, "Frame dimensions, pixels, result count, or output buffer are invalid.");
        return BALL_DETECTION_INVALID_ARGUMENT;
    }

    BallDetectionOptions defaults{};
    defaults.minimumRadiusPx = 55.0;
    defaults.maximumRadiusPx = 110.0;
    defaults.maximumEdgeFitRmsPx = 3.5;
    defaults.maximumCandidates = 32;
    const auto options = requestedOptions ? *requestedOptions : defaults;
    if (!validOptions(options, width, height)) {
        writeMessage(errorMessage, errorCapacity, "Circle radii, fit limit, candidate limit, or ROI are invalid.");
        return BALL_DETECTION_INVALID_ARGUMENT;
    }

    try {
        bool cancelled = false;
        float lastProgress = 0.0f;
        const auto cancellationRequested = [&cancelled, cancelCallback, userContext] {
            if (!cancelled && cancelCallback) cancelled = cancelCallback(userContext) != 0;
            return cancelled;
        };
        const auto reportProgress = [&lastProgress, progressCallback, userContext](float progress) {
            if (!progressCallback) return;
            lastProgress = std::clamp(progress, lastProgress, 1.0f);
            progressCallback(lastProgress, userContext);
        };
        if (cancellationRequested()) {
            writeMessage(errorMessage, errorCapacity, "Circle detection was cancelled.");
            return BALL_DETECTION_CANCELLED;
        }
        reportProgress(0.0f);
        const auto candidates = vg::balldetection::findUInt16EdgeCircles(
            {{pixels, static_cast<size_t>(width) * height}, width, height},
            {options.roiLeft, options.roiTop, options.roiWidth, options.roiHeight,
             options.minimumRadiusPx, options.maximumRadiusPx, options.maximumEdgeFitRmsPx,
             options.maximumCandidates},
            cancellationRequested, reportProgress);
        if (cancellationRequested()) {
            writeMessage(errorMessage, errorCapacity, "Circle detection was cancelled.");
            return BALL_DETECTION_CANCELLED;
        }

        if (candidates.size() > options.maximumCandidates ||
            !std::all_of(candidates.begin(), candidates.end(), validCandidate)) {
            writeMessage(errorMessage, errorCapacity, "Circle detection produced invalid candidate measurements.");
            return BALL_DETECTION_INTERNAL_ERROR;
        }
        if (candidates.size() > outputCapacity) {
            *outCandidateCount = candidates.size();
            writeMessage(errorMessage, errorCapacity, "Output candidate buffer is too small.");
            return BALL_DETECTION_BUFFER_TOO_SMALL;
        }
        for (size_t index = 0; index < candidates.size(); ++index) {
            const auto& input = candidates[index];
            outputCandidates[index] = {
                input.x,
                input.y,
                input.radius,
                input.score,
                input.edgeRmsPx,
                input.edgeCoverage,
                input.edgeRefined ? 1 : 0
            };
        }
        *outCandidateCount = candidates.size();
        return BALL_DETECTION_SUCCESS;
    } catch (const std::bad_alloc&) {
        writeMessage(errorMessage, errorCapacity, "Circle detection ran out of memory.");
        return BALL_DETECTION_OUT_OF_MEMORY;
    } catch (const cv::Exception& error) {
        if (error.code == cv::Error::StsNoMem) {
            writeMessage(errorMessage, errorCapacity, "OpenCV ran out of memory during circle detection.");
            return BALL_DETECTION_OUT_OF_MEMORY;
        }
        writeMessage(errorMessage, errorCapacity, "OpenCV failed during circle detection.");
        return BALL_DETECTION_INTERNAL_ERROR;
    } catch (...) {
        writeMessage(errorMessage, errorCapacity, "Circle detection failed unexpectedly.");
        return BALL_DETECTION_INTERNAL_ERROR;
    }
}
