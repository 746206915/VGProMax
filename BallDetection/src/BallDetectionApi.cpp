#include "BallDetectionApi.h"

#include "ForestHybridDetector.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <string>

namespace {

void writeMessage(char* output, std::size_t capacity, const char* message) noexcept {
    if (!output || capacity == 0) return;
    const auto length = std::min(capacity - 1, std::strlen(message));
    std::memcpy(output, message, length);
    output[length] = '\0';
}

bool validCandidate(const vg::balldetection::ForestCandidate& candidate) noexcept {
    return std::isfinite(candidate.x) && std::isfinite(candidate.y) &&
        std::isfinite(candidate.radius) && candidate.radius > 0.0 &&
        std::isfinite(candidate.quality) && candidate.quality >= 0.0 &&
        candidate.quality <= 1.0 &&
        (candidate.status == BALL_DETECTION_CANDIDATE_VALID ||
         candidate.status == BALL_DETECTION_CANDIDATE_LOW_CONFIDENCE ||
         candidate.status == BALL_DETECTION_CANDIDATE_TRUNCATED) &&
        std::isfinite(candidate.edgeCoverage) && candidate.edgeCoverage >= 0.0 &&
        candidate.edgeCoverage <= 1.0 && std::isfinite(candidate.radialSnr) &&
        candidate.radialSnr >= 0.0 && std::isfinite(candidate.fitRmsOverRadius) &&
        candidate.fitRmsOverRadius >= 0.0;
}

} // namespace

BallDetectionStatus BALL_DETECTION_CALL BallDetection_DetectRoi(
    const uint16_t* pixels,
    uint32_t width,
    uint32_t height,
    size_t strideBytes,
    uint32_t roiLeft,
    uint32_t roiTop,
    uint32_t roiWidth,
    uint32_t roiHeight,
    double minimumRadiusPx,
    double maximumRadiusPx,
    BallDetectionForestCandidate* outputCandidates,
    size_t outputCapacity,
    size_t* outCandidateCount,
    BallDetectionCancelCallback cancelCallback,
    BallDetectionProgressCallback progressCallback,
    void* userContext,
    char* errorMessage,
    size_t errorCapacity) {
    if (outCandidateCount) *outCandidateCount = 0;
    writeMessage(errorMessage, errorCapacity, "");

    const auto widthBytes = static_cast<std::size_t>(width) * sizeof(uint16_t);
    if (!pixels || !outCandidateCount || width < 3 || height < 3 ||
        width > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
        height > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
        strideBytes < widthBytes || (strideBytes & 1u) != 0u ||
        static_cast<std::size_t>(height) > std::numeric_limits<std::size_t>::max() / strideBytes ||
        roiLeft >= width || roiTop >= height || roiWidth == 0 || roiHeight == 0 ||
        roiWidth > width - roiLeft || roiHeight > height - roiTop ||
        !std::isfinite(minimumRadiusPx) || !std::isfinite(maximumRadiusPx) ||
        minimumRadiusPx <= 0.0 || maximumRadiusPx <= minimumRadiusPx ||
        (outputCapacity && !outputCandidates) || (!errorMessage && errorCapacity) ||
        reinterpret_cast<std::uintptr_t>(pixels) % alignof(uint16_t) != 0) {
        writeMessage(errorMessage, errorCapacity,
                     "Frame dimensions, stride, result count, or output buffer are invalid.");
        return BALL_DETECTION_INVALID_ARGUMENT;
    }

    try {
        bool cancelled = false;
        float lastProgress = 0.0f;
        const auto cancellationRequested = [&] {
            if (!cancelled && cancelCallback) cancelled = cancelCallback(userContext) != 0;
            return cancelled;
        };
        const auto reportProgress = [&](float progress) {
            if (!progressCallback) return;
            lastProgress = std::clamp(progress, lastProgress, 1.0f);
            progressCallback(lastProgress, userContext);
        };
        if (cancellationRequested()) {
            writeMessage(errorMessage, errorCapacity, "Forest detection was cancelled.");
            return BALL_DETECTION_CANCELLED;
        }
        reportProgress(0.0f);

        vg::balldetection::ForestEngineError engineError =
            vg::balldetection::ForestEngineError::None;
        std::string detail;
        const auto candidates = vg::balldetection::findForestHybrid(
            {pixels, width, height, strideBytes}, roiLeft, roiTop, roiWidth, roiHeight,
            minimumRadiusPx, maximumRadiusPx, cancellationRequested, reportProgress,
            engineError, detail);
        if (engineError != vg::balldetection::ForestEngineError::None) {
            switch (engineError) {
            case vg::balldetection::ForestEngineError::Cancelled:
                writeMessage(errorMessage, errorCapacity,
                             detail.empty() ? "Forest detection was cancelled." : detail.c_str());
                return BALL_DETECTION_CANCELLED;
            case vg::balldetection::ForestEngineError::ModelUnavailable:
                writeMessage(errorMessage, errorCapacity,
                             detail.empty() ? "Forest detection model is unavailable." : detail.c_str());
                return BALL_DETECTION_MODEL_UNAVAILABLE;
            case vg::balldetection::ForestEngineError::InferenceFailed:
                writeMessage(errorMessage, errorCapacity,
                             detail.empty() ? "Forest network inference failed." : detail.c_str());
                return BALL_DETECTION_INFERENCE_FAILED;
            case vg::balldetection::ForestEngineError::OutOfMemory:
                writeMessage(errorMessage, errorCapacity,
                             detail.empty() ? "Forest detection ran out of memory." : detail.c_str());
                return BALL_DETECTION_OUT_OF_MEMORY;
            default:
                break;
            }
        }
        if (!std::all_of(candidates.begin(), candidates.end(), validCandidate)) {
            writeMessage(errorMessage, errorCapacity,
                         "Forest detection produced invalid candidate measurements.");
            return BALL_DETECTION_INTERNAL_ERROR;
        }
        if (candidates.size() > outputCapacity) {
            *outCandidateCount = candidates.size();
            writeMessage(errorMessage, errorCapacity, "Output candidate buffer is too small.");
            return BALL_DETECTION_BUFFER_TOO_SMALL;
        }
        for (std::size_t index = 0; index < candidates.size(); ++index) {
            const auto& input = candidates[index];
            outputCandidates[index] = {
                input.x,
                input.y,
                input.radius,
                std::clamp(input.quality, 0.0, 1.0),
                input.status,
                std::clamp(input.edgeCoverage, 0.0, 1.0),
                std::max(0.0, input.radialSnr),
                std::max(0.0, input.fitRmsOverRadius),
            };
        }
        *outCandidateCount = candidates.size();
        reportProgress(1.0f);
        return BALL_DETECTION_SUCCESS;
    } catch (const std::bad_alloc&) {
        writeMessage(errorMessage, errorCapacity, "Forest detection ran out of memory.");
        return BALL_DETECTION_OUT_OF_MEMORY;
    } catch (...) {
        writeMessage(errorMessage, errorCapacity, "Forest detection failed unexpectedly.");
        return BALL_DETECTION_INTERNAL_ERROR;
    }
}

BallDetectionStatus BALL_DETECTION_CALL BallDetection_Detect(
    const uint16_t* pixels,
    uint32_t width,
    uint32_t height,
    size_t strideBytes,
    BallDetectionForestCandidate* outputCandidates,
    size_t outputCapacity,
    size_t* outCandidateCount,
    BallDetectionCancelCallback cancelCallback,
    BallDetectionProgressCallback progressCallback,
    void* userContext,
    char* errorMessage,
    size_t errorCapacity) {
    return BallDetection_DetectRoi(
        pixels, width, height, strideBytes, 0, 0, width, height, 20.0, 104.0,
        outputCandidates, outputCapacity, outCandidateCount, cancelCallback,
        progressCallback, userContext, errorMessage, errorCapacity);
}
