#pragma once

#include "BallSegmentation.h"

#include <functional>
#include <span>
#include <vector>

namespace vg::calibration::ball {

struct Candidate {
    double x = 0.0;
    double y = 0.0;
    double radius = 0.0;
    double score = 0.0;
    double edgeRmsPx = 0.0;
    double edgeCoverage = 0.0;
    bool edgeRefined = false;
};

// Scores are uncalibrated model/geometric support values, not probabilities.
// ScoreMap coordinates are mapped to the source frame as (gx * step, gy * step).
[[nodiscard]] std::vector<Candidate> findCircles(
    FrameView frame,
    const ScoreMap& scoreMap,
    const Cancel& cancelled = {});

} // namespace vg::calibration::ball
