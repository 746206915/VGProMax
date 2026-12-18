#include "BallCircleFit.h"
#include "BallUInt16EdgeDetector.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>
#include <vector>

namespace {

using vg::balldetection::Candidate;
using vg::balldetection::FrameView;
using vg::balldetection::UInt16EdgeDetectorOptions;
using vg::balldetection::findUInt16EdgeCircles;
using vg::balldetection::refineAntipodalSeed;

struct Checks {
    int failures = 0;

    void require(bool passed, std::string_view description) {
        std::cout << (passed ? "PASS " : "FAIL ") << description << '\n';
        if (!passed) ++failures;
    }
};

class SyntheticFrame {
public:
    SyntheticFrame(std::uint32_t width, std::uint32_t height, std::uint16_t background = 8000)
        : width_(width), height_(height), pixels_(static_cast<std::size_t>(width) * height, background) {}

    void addSphere(double centerX, double centerY, double radius, std::uint16_t intensity) {
        const int left = std::max(0, static_cast<int>(std::floor(centerX - radius - 2)));
        const int right = std::min(static_cast<int>(width_) - 1,
                                  static_cast<int>(std::ceil(centerX + radius + 2)));
        const int top = std::max(0, static_cast<int>(std::floor(centerY - radius - 2)));
        const int bottom = std::min(static_cast<int>(height_) - 1,
                                   static_cast<int>(std::ceil(centerY + radius + 2)));
        for (int y = top; y <= bottom; ++y) {
            for (int x = left; x <= right; ++x) {
                if (std::hypot(x - centerX, y - centerY) <= radius)
                    pixels_[static_cast<std::size_t>(y) * width_ + x] = intensity;
            }
        }
    }

    [[nodiscard]] FrameView view() const noexcept { return {pixels_, width_, height_}; }
    [[nodiscard]] const std::vector<std::uint16_t>& pixels() const noexcept { return pixels_; }

private:
    std::uint32_t width_;
    std::uint32_t height_;
    std::vector<std::uint16_t> pixels_;
};

const Candidate* nearestCandidate(const std::vector<Candidate>& candidates, double x, double y) {
    const Candidate* nearest = nullptr;
    double bestDistance = std::numeric_limits<double>::infinity();
    for (const auto& candidate : candidates) {
        const double distance = std::hypot(candidate.x - x, candidate.y - y);
        if (distance < bestDistance) {
            nearest = &candidate;
            bestDistance = distance;
        }
    }
    return bestDistance <= 28.0 ? nearest : nullptr;
}

void testAntipodalUInt16EdgeRefinement(Checks& checks) {
    constexpr std::uint32_t width = 800;
    constexpr std::uint32_t height = 700;
    constexpr double centerX = 400.35;
    constexpr double centerY = 350.65;
    constexpr double radius = 85.3;
    SyntheticFrame sphere(width, height, 52000);
    sphere.addSphere(centerX, centerY, radius, 12000);
    SyntheticFrame noEdge(width, height, 32000);

    const Candidate shiftedSeed{centerX + 6.0, centerY - 5.0, radius + 2.0, 0.5, 0.0, 0.0, false};
    const auto refined = refineAntipodalSeed(sphere.view(), shiftedSeed);
    checks.require(refined.edgeRefined &&
                       std::hypot(refined.x - centerX, refined.y - centerY) < 1.0 &&
                       std::abs(refined.radius - radius) < 1.0,
                   "paired UInt16 radial edges recover a shifted circle seed within one pixel");
    checks.require(refined.edgeRefined && refined.edgeRmsPx <= 2.0 && refined.edgeCoverage >= 0.5,
                   "paired UInt16 edge fit reports its residual and angular coverage");

    const Candidate widelyShiftedSeed{
        centerX + 4.0, centerY - 19.0, radius + 15.0, 0.5, 0.0, 0.0, false
    };
    const auto expandedRecovery = refineAntipodalSeed(sphere.view(), widelyShiftedSeed, {}, 36.0);
    checks.require(expandedRecovery.edgeRefined && std::isfinite(expandedRecovery.x) &&
                       std::isfinite(expandedRecovery.y) && expandedRecovery.edgeCoverage >= 0.5,
                   "expanded UInt16 radial-edge search accepts a seed beyond the default range");
    checks.require(!refineAntipodalSeed(noEdge.view(), widelyShiftedSeed, {}, 36.0).edgeRefined,
                   "expanded UInt16 radial-edge search rejects a uniform image");
    checks.require(!refineAntipodalSeed(noEdge.view(), shiftedSeed).edgeRefined,
                   "paired radial-edge recovery rejects a seed without a UInt16 sphere edge");

    SyntheticFrame brightSphere(width, height, 12000);
    brightSphere.addSphere(centerX, centerY, radius, 52000);
    const auto brightRefined = refineAntipodalSeed(brightSphere.view(), shiftedSeed);
    checks.require(brightRefined.edgeRefined &&
                       std::hypot(brightRefined.x - centerX, brightRefined.y - centerY) < 1.0 &&
                       std::abs(brightRefined.radius - radius) < 1.0,
                   "paired UInt16 radial edges recover bright spheres with a shifted seed");
}

void testDirectUInt16EdgeDetector(Checks& checks) {
    constexpr std::uint32_t width = 1400;
    constexpr std::uint32_t height = 700;
    constexpr double centerX = 700.35;
    constexpr double centerY = 350.65;
    SyntheticFrame darkSphere(width, height, 52000);
    darkSphere.addSphere(centerX, centerY, 85.3, 12000);
    const auto originalPixels = darkSphere.pixels();

    std::vector<float> progress;
    const auto detections = findUInt16EdgeCircles(
        darkSphere.view(), {}, {}, [&progress](float value) { progress.push_back(value); });
    const auto* detected = nearestCandidate(detections, centerX, centerY);
    checks.require(detected && detected->edgeRefined,
                   "direct OpenCV UInt16 detector identifies an isolated dark sphere");
    if (detected) {
        checks.require(std::hypot(detected->x - centerX, detected->y - centerY) < 1.0,
                       "direct UInt16 edge fit recovers a fractional center within one pixel");
        checks.require(std::abs(detected->radius - 85.3) < 1.0 && detected->edgeRmsPx <= 3.5,
                       "direct UInt16 candidate exposes its fitted radius and source-edge residual");
    }
    checks.require(!progress.empty() && progress.front() > 0.0f && progress.back() == 1.0f &&
                       std::is_sorted(progress.begin(), progress.end()),
                   "direct UInt16 candidate search reports monotonic progress");
    checks.require(darkSphere.pixels() == originalPixels,
                   "direct detection preserves the source UInt16 pixel buffer");

    SyntheticFrame brightSphere(width, height, 12000);
    brightSphere.addSphere(centerX, centerY, 85.3, 52000);
    const auto brightDetections = findUInt16EdgeCircles(brightSphere.view());
    const auto* brightDetected = nearestCandidate(brightDetections, centerX, centerY);
    checks.require(brightDetected && brightDetected->edgeRefined &&
                       std::hypot(brightDetected->x - centerX, brightDetected->y - centerY) < 1.0,
                   "direct UInt16 edge detector supports the opposite sphere polarity");

    SyntheticFrame uniform(width, height, 32768);
    checks.require(findUInt16EdgeCircles(uniform.view()).empty(),
                   "direct UInt16 detector rejects a uniform image");

    UInt16EdgeDetectorOptions roi;
    roi.roiLeft = 400;
    roi.roiTop = 100;
    roi.roiWidth = 600;
    roi.roiHeight = 500;
    const auto croppedDetections = findUInt16EdgeCircles(darkSphere.view(), roi);
    const auto* cropped = nearestCandidate(croppedDetections, centerX, centerY);
    checks.require(cropped && cropped->edgeRefined &&
                       std::hypot(cropped->x - centerX, cropped->y - centerY) < 1.0,
                   "ROI detection reports the center in full-frame source coordinates");
}

void testUInt16ContrastIsPreserved(Checks& checks) {
    constexpr std::uint16_t background = 32990;
    constexpr std::uint16_t foreground = 32770;
    constexpr double centerX = 400.35;
    constexpr double centerY = 350.65;
    constexpr double radius = 85.3;
    checks.require((background >> 8) == (foreground >> 8),
                   "native contrast fixture occupies one upper-eight-bit intensity bucket");
    SyntheticFrame sphere(800, 700, background);
    sphere.addSphere(centerX, centerY, radius, foreground);

    const auto detections = findUInt16EdgeCircles(sphere.view());
    const auto* detected = nearestCandidate(detections, centerX, centerY);
    checks.require(detected && detected->edgeRefined &&
                       std::hypot(detected->x - centerX, detected->y - centerY) < 1.0,
                   "direct UInt16 detection retains contrast within one upper-eight-bit bucket");
    const Candidate seed{centerX + 6.0, centerY - 5.0, radius + 2.0};
    const auto refined = refineAntipodalSeed(sphere.view(), seed);
    checks.require(refined.edgeRefined &&
                       std::hypot(refined.x - centerX, refined.y - centerY) < 1.0,
                   "paired native UInt16 edges retain sub-eight-bit intensity contrast");
}

void testSeparatedCirclesAndCandidateLimit(Checks& checks) {
    SyntheticFrame frame(1400, 800, 52000);
    constexpr std::array<std::array<double, 2>, 3> centers{{
        {300.35, 250.65}, {700.35, 400.65}, {1100.35, 550.65}
    }};
    for (const auto& center : centers) frame.addSphere(center[0], center[1], 85.3, 12000);

    const auto detections = findUInt16EdgeCircles(frame.view());
    bool allMatched = detections.size() == centers.size();
    for (const auto& center : centers) {
        const auto* candidate = nearestCandidate(detections, center[0], center[1]);
        allMatched = allMatched && candidate && candidate->edgeRefined &&
            std::hypot(candidate->x - center[0], candidate->y - center[1]) < 1.0;
    }
    checks.require(allMatched, "direct UInt16 detector recovers three separated circle centers within one pixel");
    checks.require(std::is_sorted(detections.begin(), detections.end(),
                       [](const Candidate& left, const Candidate& right) { return left.y < right.y; }),
                   "direct UInt16 candidates retain source-image vertical ordering");

    UInt16EdgeDetectorOptions options;
    options.maximumCandidates = 1;
    checks.require(findUInt16EdgeCircles(frame.view(), options).size() == 1,
                   "direct UInt16 detector honors the requested candidate limit");
}

void testCancellation(Checks& checks) {
    SyntheticFrame frame(800, 700, 52000);
    frame.addSphere(400.35, 350.65, 85.3, 12000);
    checks.require(findUInt16EdgeCircles(frame.view(), {}, [] { return true; }).empty(),
                   "pre-cancelled direct UInt16 detection returns no candidates");

    bool cancellationRequested = false;
    std::vector<float> progress;
    const auto interrupted = findUInt16EdgeCircles(frame.view(), {},
        [&cancellationRequested] { return cancellationRequested; },
        [&cancellationRequested, &progress](float value) {
            progress.push_back(value);
            cancellationRequested = true;
        });
    checks.require(interrupted.empty() && !progress.empty() && progress.back() < 1.0f,
                   "mid-search cancellation discards partial UInt16 detections");

    const Candidate seed{406.35, 345.65, 87.3};
    checks.require(!refineAntipodalSeed(frame.view(), seed, [] { return true; }).edgeRefined,
                   "pre-cancelled paired edge fitting returns no refined center");
    int cancellationChecks = 0;
    const auto interruptedFit = refineAntipodalSeed(frame.view(), seed,
        [&cancellationChecks] { return ++cancellationChecks >= 3; });
    checks.require(!interruptedFit.edgeRefined && cancellationChecks >= 3,
                   "mid-fit cancellation discards a partial paired edge fit");
}

void testInvalidInputs(Checks& checks) {
    const std::vector<std::uint16_t> shortPixels(100, 32000);
    const FrameView shortFrame{shortPixels, 11, 10};
    checks.require(findUInt16EdgeCircles(shortFrame).empty(),
                   "direct UInt16 detector rejects an incomplete image buffer");
    checks.require(findUInt16EdgeCircles({}).empty(), "direct UInt16 detector rejects an empty frame");
    checks.require(!refineAntipodalSeed(shortFrame, {5.0, 5.0, 3.0}).edgeRefined,
                   "paired edge fitting rejects an incomplete image buffer");

    SyntheticFrame frame(800, 700, 52000);
    frame.addSphere(400.35, 350.65, 85.3, 12000);
    UInt16EdgeDetectorOptions invalidRoi;
    invalidRoi.roiLeft = 800;
    invalidRoi.roiWidth = 1;
    invalidRoi.roiHeight = 1;
    checks.require(findUInt16EdgeCircles(frame.view(), invalidRoi).empty(),
                   "direct UInt16 detector rejects an out-of-bounds search window");

    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    std::array<UInt16EdgeDetectorOptions, 5> invalidOptions{};
    invalidOptions[0].minimumRadiusPx = 0.0;
    invalidOptions[1].maximumRadiusPx = invalidOptions[1].minimumRadiusPx;
    invalidOptions[2].maximumEdgeFitRmsPx = nan;
    invalidOptions[3].maximumCandidates = 0;
    invalidOptions[4].maximumRadiusPx = std::numeric_limits<double>::infinity();
    const bool invalidOptionsRejected = std::all_of(invalidOptions.begin(), invalidOptions.end(),
        [&frame](const UInt16EdgeDetectorOptions& options) {
            return findUInt16EdgeCircles(frame.view(), options).empty();
        });
    checks.require(invalidOptionsRejected, "direct UInt16 detector rejects invalid radius, fit and count options");

    const Candidate seed{400.35, 350.65, 85.3};
    checks.require(!refineAntipodalSeed(frame.view(), {nan, seed.y, seed.radius}).edgeRefined &&
                       !refineAntipodalSeed(frame.view(), {seed.x, seed.y, -1.0}).edgeRefined &&
                       !refineAntipodalSeed(frame.view(), seed, {}, -1.0).edgeRefined &&
                       !refineAntipodalSeed(frame.view(), seed, {}, nan).edgeRefined,
                   "paired edge fitting rejects invalid seeds and search radii");
}

} // namespace

int main() {
    Checks checks;
    testAntipodalUInt16EdgeRefinement(checks);
    testDirectUInt16EdgeDetector(checks);
    testUInt16ContrastIsPreserved(checks);
    testSeparatedCirclesAndCandidateLimit(checks);
    testCancellation(checks);
    testInvalidInputs(checks);
    std::cout << "BallUInt16EdgeTests failures=" << checks.failures << '\n';
    return checks.failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
