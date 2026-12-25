#pragma once

#include "BallDetectionTypes.h"

#include <cstdint>

namespace vg::balldetection {

// Status of one adaptive refinement result. Values are aligned with the
// public ForestCandidate status enum so the result can be copied directly
// into BallDetectionForestCandidate.
enum class AdaptiveCircleStatus : std::int32_t {
    Refined = 0,        // BALL_DETECTION_CANDIDATE_VALID
    LowConfidence = 1,  // BALL_DETECTION_CANDIDATE_LOW_CONFIDENCE
    Truncated = 2,      // BALL_DETECTION_CANDIDATE_TRUNCATED
};

// Scale/noise adaptive refinement result for one coarse network candidate.
// Coordinates are full-frame pixel-centre coordinates; radius is in pixels.
struct AdaptiveCircleResult {
    double x = 0.0;
    double y = 0.0;
    double radius = 0.0;             // NaN when the radius could not be estimated
    double quality = 0.0;            // [0, 1]
    AdaptiveCircleStatus status = AdaptiveCircleStatus::LowConfidence;
    double coverage = 0.0;           // fraction of rays with a valid edge
    double radialSnr = 0.0;          // median per-ray edge SNR
    double fitRmsOverRadius = 1.0;   // weighted fit RMS divided by radius
};

struct AdaptiveRefineOptions {
    double networkScore = 1.0;       // candidate heat score, clipped to [0, 1]
    bool hasRadiusHint = false;      // narrow the radial scan around radiusHint
    double radiusHint = 0.0;         // full-resolution pixels
};

// Refines a coarse candidate with local MAD noise estimation, a scale adaptive
// radial scan, per-ray SNR weighted edge detection and a robust five parameter
// circle fit (centre dx/dy, radius dr and a second harmonic radius term).
[[nodiscard]] AdaptiveCircleResult refineAdaptiveCircle(
    FrameView frame, double seedX, double seedY,
    const AdaptiveRefineOptions& options = {},
    const Cancel& cancelled = {});

} // namespace vg::balldetection
