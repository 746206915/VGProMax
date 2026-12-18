#pragma once

#include "BallDetectionTypes.h"

#include <vector>

namespace vg::balldetection {

struct UInt16EdgeDetectorOptions {
    std::uint32_t roiLeft = 0;
    std::uint32_t roiTop = 0;
    std::uint32_t roiWidth = 0;
    std::uint32_t roiHeight = 0;
    double minimumRadiusPx = 55.0;
    double maximumRadiusPx = 110.0;
    double maximumEdgeFitRmsPx = 3.5;
    std::uint32_t maximumCandidates = 32;
};

// Finds circular-edge candidates from the source UInt16 projection without
// segmentation scores, a trained model, 8-bit conversion, or center seeds.
[[nodiscard]] std::vector<Candidate> findUInt16EdgeCircles(
    FrameView frame,
    const UInt16EdgeDetectorOptions& options = {},
    const Cancel& cancelled = {},
    const Progress& progress = {});

} // namespace vg::balldetection
