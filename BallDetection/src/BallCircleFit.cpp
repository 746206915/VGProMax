#include "BallCircleFit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace vg::balldetection {
namespace {

constexpr double pi = 3.14159265358979323846;

bool isCancelled(const Cancel& cancel) {
    return cancel && cancel();
}

bool checkedProduct(std::uint32_t width, std::uint32_t height, std::size_t& result) {
    if (!width || !height) return false;
    const auto w = static_cast<std::size_t>(width);
    const auto h = static_cast<std::size_t>(height);
    if (w > std::numeric_limits<std::size_t>::max() / h) return false;
    result = w * h;
    return true;
}

bool pixelAt(FrameView frame, double x, double y, double& value) {
    if (x < 0.0 || y < 0.0 || x > frame.width - 1.0 || y > frame.height - 1.0) return false;
    const auto x0 = static_cast<std::uint32_t>(std::floor(x));
    const auto y0 = static_cast<std::uint32_t>(std::floor(y));
    const auto x1 = std::min(x0 + 1, frame.width - 1);
    const auto y1 = std::min(y0 + 1, frame.height - 1);
    const double fx = x - x0;
    const double fy = y - y0;
    const double top = std::lerp(frame.pixels[static_cast<std::size_t>(y0) * frame.width + x0],
                                 frame.pixels[static_cast<std::size_t>(y0) * frame.width + x1], fx);
    const double bottom = std::lerp(frame.pixels[static_cast<std::size_t>(y1) * frame.width + x0],
                                    frame.pixels[static_cast<std::size_t>(y1) * frame.width + x1], fx);
    value = std::lerp(top, bottom, fy);
    return true;
}

} // namespace

Candidate refineAntipodalSeed(FrameView frame, const Candidate& seed, const Cancel& cancelled,
                              double searchRadiusPx) {
    Candidate rejected;
    if (isCancelled(cancelled) || !std::isfinite(seed.x) || !std::isfinite(seed.y) ||
        !std::isfinite(seed.radius) || !std::isfinite(searchRadiusPx) ||
        seed.radius <= 0.0 || searchRadiusPx < 0.0 ||
        seed.x < 0.0 || seed.y < 0.0 || seed.x >= frame.width || seed.y >= frame.height)
        return rejected;

    std::size_t frameSize = 0;
    if (!checkedProduct(frame.width, frame.height, frameSize) || frame.pixels.size() < frameSize)
        return rejected;

    constexpr int rayCount = 64;
    constexpr double radialSampleStep = 0.5;
    constexpr double minimumGradient = 24.0;
    const double searchRadius = searchRadiusPx > 0.0
        ? searchRadiusPx
        : std::clamp(seed.radius * 0.14, 8.0, 16.0);
    const double maximumPairMidpoint = searchRadiusPx > 0.0
        ? std::min(0.85 * searchRadius, 32.0)
        : 18.0;
    const int radialSteps = static_cast<int>(std::ceil(2.0 * searchRadius / radialSampleStep));
    const double radialStep = 2.0 * searchRadius / radialSteps;
    std::vector<double> positiveGradients(static_cast<std::size_t>(radialSteps + 1));
    std::vector<double> negativeGradients(static_cast<std::size_t>(radialSteps + 1));
    std::vector<double> positiveMagnitudes(static_cast<std::size_t>(radialSteps + 1));
    std::vector<double> negativeMagnitudes(static_cast<std::size_t>(radialSteps + 1));

    struct Pair {
        double cosine = 0.0;
        double sine = 0.0;
        double midpoint = 0.0;
        double radius = 0.0;
        double weight = 0.0;
        bool polarityMatches = false;
    };
    std::vector<Pair> pairs;
    pairs.reserve(rayCount);

    const auto interpolatePeak = [radialStep](const std::vector<double>& values, int index, double scale) {
        if (index <= 0 || index + 1 >= static_cast<int>(values.size())) return scale;
        const double before = values[static_cast<std::size_t>(index - 1)];
        const double current = values[static_cast<std::size_t>(index)];
        const double after = values[static_cast<std::size_t>(index + 1)];
        const double curvature = before - 2.0 * current + after;
        if (curvature >= -1e-9) return scale;
        const double shift = std::clamp(0.5 * (before - after) / curvature, -1.0, 1.0);
        return scale + shift * radialStep;
    };

    for (int ray = 0; ray < rayCount; ++ray) {
        if ((ray & 7) == 0 && isCancelled(cancelled)) return rejected;
        const double angle = 2.0 * pi * ray / rayCount;
        const double cosine = std::cos(angle);
        const double sine = std::sin(angle);
        int positivePeak = -1;
        int negativePeak = -1;
        double positiveStrength = 0.0;
        double negativeStrength = 0.0;

        for (int radialIndex = 0; radialIndex <= radialSteps; ++radialIndex) {
            const double offset = -searchRadius + radialStep * radialIndex;
            const double radius = seed.radius + offset;
            double positiveInside = 0.0;
            double positiveOutside = 0.0;
            double negativeInside = 0.0;
            double negativeOutside = 0.0;
            if (!pixelAt(frame, seed.x + (radius - 0.75) * cosine,
                         seed.y + (radius - 0.75) * sine, positiveInside) ||
                !pixelAt(frame, seed.x + (radius + 0.75) * cosine,
                         seed.y + (radius + 0.75) * sine, positiveOutside) ||
                !pixelAt(frame, seed.x - (radius - 0.75) * cosine,
                         seed.y - (radius - 0.75) * sine, negativeInside) ||
                !pixelAt(frame, seed.x - (radius + 0.75) * cosine,
                         seed.y - (radius + 0.75) * sine, negativeOutside)) continue;

            const double positive = positiveOutside - positiveInside;
            const double negative = negativeOutside - negativeInside;
            positiveGradients[static_cast<std::size_t>(radialIndex)] = positive;
            negativeGradients[static_cast<std::size_t>(radialIndex)] = negative;
            positiveMagnitudes[static_cast<std::size_t>(radialIndex)] = std::abs(positive);
            negativeMagnitudes[static_cast<std::size_t>(radialIndex)] = std::abs(negative);
            if (std::abs(positive) > positiveStrength) {
                positiveStrength = std::abs(positive);
                positivePeak = radialIndex;
            }
            if (std::abs(negative) > negativeStrength) {
                negativeStrength = std::abs(negative);
                negativePeak = radialIndex;
            }
        }

        if (positivePeak < 0 || negativePeak < 0 ||
            positiveStrength < minimumGradient || negativeStrength < minimumGradient) continue;

        const double positiveOffset = -searchRadius + positivePeak * radialStep;
        const double negativeOffset = -searchRadius + negativePeak * radialStep;
        const bool positivePolarity = positiveGradients[static_cast<std::size_t>(positivePeak)] > 0.0;
        const bool negativePolarity = negativeGradients[static_cast<std::size_t>(negativePeak)] > 0.0;
        const double positiveRadius = interpolatePeak(positiveMagnitudes, positivePeak, positiveOffset);
        const double negativeRadius = interpolatePeak(negativeMagnitudes, negativePeak, negativeOffset);
        const double midpoint = 0.5 * (positiveRadius - negativeRadius);
        const double pairRadius = seed.radius + 0.5 * (positiveRadius + negativeRadius);
        if (std::abs(midpoint) > maximumPairMidpoint || pairRadius < 32.0 ||
            pairRadius > std::min(frame.width, frame.height) * 0.49) continue;

        pairs.push_back({cosine, sine, midpoint, pairRadius,
                         std::sqrt(positiveStrength * negativeStrength),
                         positivePolarity == negativePolarity});
    }

    if (pairs.size() < 32) return rejected;
    const auto matchingPolarityCount = std::count_if(pairs.begin(), pairs.end(),
        [](const Pair& pair) { return pair.polarityMatches; });
    if (static_cast<double>(matchingPolarityCount) / pairs.size() < 0.75) return rejected;
    pairs.erase(std::remove_if(pairs.begin(), pairs.end(),
        [](const Pair& pair) { return !pair.polarityMatches; }), pairs.end());
    if (pairs.size() < 32) return rejected;

    const auto fitCenter = [&pairs](const std::vector<bool>& inliers, double& x, double& y) {
        std::array<std::array<double, 3>, 2> normal{};
        for (std::size_t index = 0; index < pairs.size(); ++index) {
            if (!inliers[index]) continue;
            const auto& pair = pairs[index];
            normal[0][0] += pair.weight * pair.cosine * pair.cosine;
            normal[0][1] += pair.weight * pair.cosine * pair.sine;
            normal[0][2] += pair.weight * pair.cosine * pair.midpoint;
            normal[1][0] += pair.weight * pair.cosine * pair.sine;
            normal[1][1] += pair.weight * pair.sine * pair.sine;
            normal[1][2] += pair.weight * pair.sine * pair.midpoint;
        }
        const double determinant = normal[0][0] * normal[1][1] - normal[0][1] * normal[1][0];
        if (std::abs(determinant) < 1e-12) return false;
        x = (normal[0][2] * normal[1][1] - normal[1][2] * normal[0][1]) / determinant;
        y = (normal[0][0] * normal[1][2] - normal[1][0] * normal[0][2]) / determinant;
        return std::isfinite(x) && std::isfinite(y);
    };

    std::vector<bool> inliers(pairs.size(), true);
    double offsetX = 0.0;
    double offsetY = 0.0;
    if (!fitCenter(inliers, offsetX, offsetY)) return rejected;
    for (int iteration = 0; iteration < 5; ++iteration) {
        std::vector<double> residuals;
        residuals.reserve(pairs.size());
        for (const auto& pair : pairs)
            residuals.push_back(pair.midpoint - offsetX * pair.cosine - offsetY * pair.sine);
        auto orderedResiduals = residuals;
        const auto middle = orderedResiduals.begin() + orderedResiduals.size() / 2;
        std::nth_element(orderedResiduals.begin(), middle, orderedResiduals.end());
        const double median = *middle;
        for (auto& residual : orderedResiduals) residual = std::abs(residual - median);
        std::nth_element(orderedResiduals.begin(), middle, orderedResiduals.end());
        const double cutoff = std::max(1.25, 3.0 * 1.4826 * *middle);
        std::vector<bool> nextInliers(pairs.size(), false);
        std::size_t nextCount = 0;
        for (std::size_t index = 0; index < residuals.size(); ++index) {
            nextInliers[index] = std::abs(residuals[index]) <= cutoff;
            nextCount += nextInliers[index] ? 1 : 0;
        }
        if (nextCount < 32 || nextCount == pairs.size()) break;
        if (!fitCenter(nextInliers, offsetX, offsetY)) return rejected;
        inliers = std::move(nextInliers);
    }

    double weightedSquaredResidual = 0.0;
    double totalWeight = 0.0;
    double radiusSum = 0.0;
    std::size_t inlierCount = 0;
    std::array<bool, 24> angleBins{};
    for (std::size_t index = 0; index < pairs.size(); ++index) {
        if (!inliers[index]) continue;
        const auto& pair = pairs[index];
        const double residual = pair.midpoint - offsetX * pair.cosine - offsetY * pair.sine;
        weightedSquaredResidual += pair.weight * residual * residual;
        totalWeight += pair.weight;
        radiusSum += pair.radius;
        double angle = std::atan2(pair.sine, pair.cosine);
        if (angle < 0.0) angle += 2.0 * pi;
        const auto bin = static_cast<std::size_t>(angle * angleBins.size() / (2.0 * pi));
        angleBins[std::min(bin, angleBins.size() - 1)] = true;
        ++inlierCount;
    }
    const auto coveredBins = std::count(angleBins.begin(), angleBins.end(), true);
    const double pairRms = totalWeight > 0.0 ? std::sqrt(weightedSquaredResidual / totalWeight) : 0.0;
    const double centerShift = std::hypot(offsetX, offsetY);
    if (inlierCount < 32 || coveredBins < 16 || pairRms > 2.0 || centerShift > 20.0) return rejected;

    const double centerX = seed.x + offsetX;
    const double centerY = seed.y + offsetY;
    const double radius = radiusSum / inlierCount;
    if (centerX - radius <= 0.0 || centerY - radius <= 0.0 ||
        centerX + radius >= frame.width - 1.0 || centerY + radius >= frame.height - 1.0)
        return rejected;

    const double coverage = static_cast<double>(inlierCount) / rayCount;
    return {centerX, centerY, radius,
            std::clamp(coverage * std::exp(-pairRms / 2.0), 0.0, 1.0),
            pairRms, coverage, true};
}

} // namespace vg::balldetection
