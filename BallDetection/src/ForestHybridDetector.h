#pragma once

#include "BallDetectionApi.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace vg::balldetection {

struct ForestFrameView {
    const std::uint16_t* pixels = nullptr;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::size_t strideBytes = 0;
};

struct ForestCandidate {
    double x = 0.0;
    double y = 0.0;
    double radius = 0.0;
    double quality = 0.0;
    std::int32_t status = BALL_DETECTION_CANDIDATE_LOW_CONFIDENCE;
    double edgeCoverage = 0.0;
    double radialSnr = 0.0;
    double fitRmsOverRadius = 0.0;
};

enum class ForestEngineError {
    None,
    ModelUnavailable,
    InferenceFailed,
    OutOfMemory,
    Cancelled,
};

using ForestCancel = std::function<bool()>;
using ForestProgress = std::function<void(float)>;

[[nodiscard]] std::vector<ForestCandidate> findForestHybrid(
    ForestFrameView frame,
    std::uint32_t roiLeft,
    std::uint32_t roiTop,
    std::uint32_t roiWidth,
    std::uint32_t roiHeight,
    double minimumRadiusPx,
    double maximumRadiusPx,
    const ForestCancel& cancelled,
    const ForestProgress& progress,
    ForestEngineError& error,
    std::string& detail);

} // namespace vg::balldetection
