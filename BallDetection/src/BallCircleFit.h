#pragma once

#include "BallDetectionTypes.h"

namespace vg::balldetection {

// Fit antipodal UInt16 radial-gradient edge pairs around an existing circle seed.
[[nodiscard]] Candidate refineAntipodalSeed(
    FrameView frame, const Candidate& seed,
    const Cancel& cancelled = {}, double searchRadiusPx = 0.0);

} // namespace vg::balldetection