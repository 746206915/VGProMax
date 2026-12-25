#include "BallAdaptiveRefiner.h"

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace vg::balldetection {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kAngleCount = 180;
constexpr double kRadialStep = 0.5;

constexpr double kMinQuality = 0.075;
constexpr double kMinFitCoverage = 0.68;
constexpr double kMinVisibleCoverage = 0.72;
constexpr double kMinRadialSnr = 3.0;
constexpr double kMaxNormalizedRms = 0.018;

bool isCancelled(const Cancel& cancel) { return cancel && cancel(); }

double nanValue() { return std::numeric_limits<double>::quiet_NaN(); }

bool isValidFrame(FrameView frame) {
    if (!frame.width || !frame.height || !frame.pixels.data()) return false;
    const auto w = static_cast<std::size_t>(frame.width);
    const auto h = static_cast<std::size_t>(frame.height);
    if (w > std::numeric_limits<std::size_t>::max() / h) return false;
    return frame.pixels.size() >= w * h;
}

double median(std::vector<double> values) {
    if (values.empty()) return nanValue();
    const std::size_t middle = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(middle), values.end());
    const double high = values[middle];
    if (values.size() % 2 == 1) return high;
    const double low = *std::max_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(middle));
    return 0.5 * (low + high);
}

// Linear interpolation percentile, matching numpy.percentile's default mode.
double percentileLinear(std::vector<double> values, double percent) {
    if (values.empty()) return nanValue();
    std::sort(values.begin(), values.end());
    if (values.size() == 1) return values[0];
    const double rank = (percent / 100.0) * static_cast<double>(values.size() - 1);
    const auto low = static_cast<std::size_t>(std::floor(rank));
    const auto high = static_cast<std::size_t>(std::ceil(rank));
    const double fraction = rank - static_cast<double>(low);
    if (low == high) return values[low];
    return values[low] * (1.0 - fraction) + values[high] * fraction;
}

// Robust sigma: 1.4826 * median absolute deviation.  Requires >= 16 samples.
double madSigma(const std::vector<double>& values) {
    std::vector<double> finite;
    finite.reserve(values.size());
    for (double value : values)
        if (std::isfinite(value)) finite.push_back(value);
    if (finite.size() < 16) return nanValue();
    const double centre = median(finite);
    std::vector<double> deviations;
    deviations.reserve(finite.size());
    for (double value : finite) deviations.push_back(std::abs(value - centre));
    return 1.4826 * median(deviations);
}

struct Sampled {
    cv::Mat values;                  // CV_32F, rows = angles, cols = points
    std::vector<std::uint8_t> valid; // row-major, 1 = inside the source image
};

// Bilinear sampling with reflected borders, matching cv2.remap(...,
// INTER_LINEAR, BORDER_REFLECT_101).  Out-of-bounds samples are flagged so the
// caller can ignore reflected values.
Sampled sampleProfiles(const cv::Mat& image, double cx, double cy,
                       const std::vector<double>& cosTheta,
                       const std::vector<double>& sinTheta,
                       const cv::Mat& radii) {
    Sampled result;
    const int rows = radii.rows;
    const int cols = radii.cols;
    cv::Mat mapX(rows, cols, CV_32F);
    cv::Mat mapY(rows, cols, CV_32F);
    const double maxX = static_cast<double>(image.cols) - 1.0;
    const double maxY = static_cast<double>(image.rows) - 1.0;
    result.valid.resize(static_cast<std::size_t>(rows) * static_cast<std::size_t>(cols));
    for (int row = 0; row < rows; ++row) {
        const double cosine = cosTheta[static_cast<std::size_t>(row)];
        const double sine = sinTheta[static_cast<std::size_t>(row)];
        const auto* radiusRow = radii.ptr<double>(row);
        auto* mapXRow = mapX.ptr<float>(row);
        auto* mapYRow = mapY.ptr<float>(row);
        for (int col = 0; col < cols; ++col) {
            const double radius = radiusRow[col];
            const double xx = cx + cosine * radius;
            const double yy = cy + sine * radius;
            mapXRow[col] = static_cast<float>(xx);
            mapYRow[col] = static_cast<float>(yy);
            const bool inside = xx >= 0.0 && yy >= 0.0 && xx <= maxX && yy <= maxY;
            result.valid[static_cast<std::size_t>(row) * static_cast<std::size_t>(cols) +
                         static_cast<std::size_t>(col)] = inside ? 1 : 0;
        }
    }
    cv::remap(image, result.values, mapX, mapY, cv::INTER_LINEAR, cv::BORDER_REFLECT_101);
    return result;
}

// Central differences along columns with a scalar spacing (numpy.gradient
// default edge handling: first order at the end points).
void gradientAxis1(const cv::Mat& input, double spacing, cv::Mat& output) {
    const int rows = input.rows;
    const int cols = input.cols;
    output.create(rows, cols, CV_64F);
    for (int row = 0; row < rows; ++row) {
        const auto* source = input.ptr<float>(row);
        auto* target = output.ptr<double>(row);
        if (cols == 1) {
            target[0] = 0.0;
            continue;
        }
        target[0] = (static_cast<double>(source[1]) - source[0]) / spacing;
        target[cols - 1] =
            (static_cast<double>(source[cols - 1]) - source[cols - 2]) / spacing;
        for (int col = 1; col < cols - 1; ++col)
            target[col] =
                (static_cast<double>(source[col + 1]) - source[col - 1]) / (2.0 * spacing);
    }
}

std::vector<double> gradient1D(const std::vector<double>& values,
                               const std::vector<double>& coordinates) {
    const int count = static_cast<int>(values.size());
    std::vector<double> result(static_cast<std::size_t>(count), 0.0);
    if (count == 1) return result;
    result[0] = (values[1] - values[0]) / (coordinates[1] - coordinates[0]);
    result[static_cast<std::size_t>(count - 1)] =
        (values[static_cast<std::size_t>(count - 1)] - values[static_cast<std::size_t>(count - 2)]) /
        (coordinates[static_cast<std::size_t>(count - 1)] - coordinates[static_cast<std::size_t>(count - 2)]);
    for (int index = 1; index < count - 1; ++index)
        result[static_cast<std::size_t>(index)] =
            (values[static_cast<std::size_t>(index + 1)] - values[static_cast<std::size_t>(index - 1)]) /
            (coordinates[static_cast<std::size_t>(index + 1)] - coordinates[static_cast<std::size_t>(index - 1)]);
    return result;
}

// Linear fill of NaN gaps by index position, matching numpy.interp bounds.
std::vector<double> interpFill(const std::vector<double>& values) {
    const int count = static_cast<int>(values.size());
    std::vector<double> result = values;
    std::vector<int> known;
    known.reserve(values.size());
    for (int index = 0; index < count; ++index)
        if (std::isfinite(values[static_cast<std::size_t>(index)])) known.push_back(index);
    if (known.empty()) {
        std::fill(result.begin(), result.end(), 0.0);
        return result;
    }
    int cursor = 0;
    for (int index = 0; index < count; ++index) {
        if (std::isfinite(values[static_cast<std::size_t>(index)])) continue;
        if (index < known.front()) {
            result[static_cast<std::size_t>(index)] = values[static_cast<std::size_t>(known.front())];
        } else if (index > known.back()) {
            result[static_cast<std::size_t>(index)] = values[static_cast<std::size_t>(known.back())];
        } else {
            while (cursor + 1 < static_cast<int>(known.size()) && known[static_cast<std::size_t>(cursor + 1)] < index)
                ++cursor;
            const int lo = known[static_cast<std::size_t>(cursor)];
            const int hi = known[static_cast<std::size_t>(cursor + 1)];
            const double fraction = static_cast<double>(index - lo) / static_cast<double>(hi - lo);
            result[static_cast<std::size_t>(index)] =
                values[static_cast<std::size_t>(lo)] * (1.0 - fraction) +
                values[static_cast<std::size_t>(hi)] * fraction;
        }
    }
    return result;
}

struct RobustFit {
    bool ok = false;
    std::vector<double> coefficients;
    std::vector<std::uint8_t> kept;   // per input sample
    std::vector<double> residual;     // only over kept samples
    double rms = 0.0;
};

// Weighted least squares with iteratively reweighted (Huber style) residuals.
RobustFit solveRobust(const cv::Mat& design, const std::vector<double>& observations,
                      const std::vector<double>& baseWeight) {
    RobustFit fit;
    const int sampleCount = design.rows;
    const int parameterCount = design.cols;
    std::vector<int> keptIndex;
    keptIndex.reserve(static_cast<std::size_t>(sampleCount));
    for (int index = 0; index < sampleCount; ++index) {
        const double weight = baseWeight[static_cast<std::size_t>(index)];
        if (std::isfinite(observations[static_cast<std::size_t>(index)]) &&
            std::isfinite(weight) && weight > 0.0)
            keptIndex.push_back(index);
    }
    if (static_cast<int>(keptIndex.size()) < parameterCount + 12) return fit;
    const int keptCount = static_cast<int>(keptIndex.size());

    cv::Mat matrix(keptCount, parameterCount, CV_64F);
    std::vector<double> target(static_cast<std::size_t>(keptCount));
    std::vector<double> base(static_cast<std::size_t>(keptCount));
    for (int row = 0; row < keptCount; ++row) {
        const auto* source = design.ptr<double>(keptIndex[static_cast<std::size_t>(row)]);
        auto* destination = matrix.ptr<double>(row);
        for (int col = 0; col < parameterCount; ++col) destination[col] = source[col];
        target[static_cast<std::size_t>(row)] = observations[static_cast<std::size_t>(keptIndex[static_cast<std::size_t>(row)])];
        base[static_cast<std::size_t>(row)] = baseWeight[static_cast<std::size_t>(keptIndex[static_cast<std::size_t>(row)])];
    }
    const double normalizer = std::max(percentileLinear(base, 80.0), 1e-8);
    for (double& value : base) {
        value /= normalizer;
        value = std::clamp(value, 0.0, 4.0);
    }

    std::vector<double> weight = base;
    const auto solveWeighted = [&](const std::vector<double>& currentWeight) {
        cv::Mat weighted(keptCount, parameterCount, CV_64F);
        cv::Mat weightedTarget(keptCount, 1, CV_64F);
        for (int row = 0; row < keptCount; ++row) {
            const double scale = std::sqrt(std::max(currentWeight[static_cast<std::size_t>(row)], 0.0));
            const auto* source = matrix.ptr<double>(row);
            auto* destination = weighted.ptr<double>(row);
            for (int col = 0; col < parameterCount; ++col) destination[col] = source[col] * scale;
            weightedTarget.at<double>(row, 0) = target[static_cast<std::size_t>(row)] * scale;
        }
        cv::Mat solution;
        cv::solve(weighted, weightedTarget, solution, cv::DECOMP_SVD);
        return solution;
    };

    cv::Mat solution = solveWeighted(weight);
    if (solution.empty()) return fit;

    std::vector<double> residual(static_cast<std::size_t>(keptCount), 0.0);
    for (int iteration = 0; iteration < 5; ++iteration) {
        for (int row = 0; row < keptCount; ++row) {
            const auto* source = matrix.ptr<double>(row);
            double value = target[static_cast<std::size_t>(row)];
            for (int col = 0; col < parameterCount; ++col) value -= source[col] * solution.at<double>(col, 0);
            residual[static_cast<std::size_t>(row)] = value;
        }
        const double centre = median(residual);
        std::vector<double> deviations;
        deviations.reserve(residual.size());
        for (double value : residual) deviations.push_back(std::abs(value - centre));
        const double scale = std::max(1.4826 * median(deviations), 0.12);
        for (int row = 0; row < keptCount; ++row) {
            const double u = std::abs(residual[static_cast<std::size_t>(row)]) / (2.5 * scale);
            const double robust = u > 1.0 ? 1.0 / u : 1.0;
            weight[static_cast<std::size_t>(row)] = base[static_cast<std::size_t>(row)] * robust;
        }
        cv::Mat next = solveWeighted(weight);
        if (next.empty()) return fit;
        solution = next;
    }

    double totalWeight = 0.0;
    double weightedSquares = 0.0;
    for (int row = 0; row < keptCount; ++row) {
        const auto* source = matrix.ptr<double>(row);
        double value = target[static_cast<std::size_t>(row)];
        for (int col = 0; col < parameterCount; ++col) value -= source[col] * solution.at<double>(col, 0);
        residual[static_cast<std::size_t>(row)] = value;
        totalWeight += weight[static_cast<std::size_t>(row)];
        weightedSquares += weight[static_cast<std::size_t>(row)] * value * value;
    }

    fit.coefficients.resize(static_cast<std::size_t>(parameterCount));
    for (int col = 0; col < parameterCount; ++col)
        fit.coefficients[static_cast<std::size_t>(col)] = solution.at<double>(col, 0);
    fit.kept.assign(static_cast<std::size_t>(sampleCount), 0);
    for (int row = 0; row < keptCount; ++row)
        fit.kept[static_cast<std::size_t>(keptIndex[static_cast<std::size_t>(row)])] = 1;
    fit.residual = residual;
    fit.rms = totalWeight > 0.0 ? std::sqrt(weightedSquares / totalWeight) : 0.0;
    fit.ok = true;
    return fit;
}

} // namespace

AdaptiveCircleResult refineAdaptiveCircle(FrameView frame, double seedX, double seedY,
                                          const AdaptiveRefineOptions& options,
                                          const Cancel& cancelled) {
    AdaptiveCircleResult failure;
    failure.x = seedX;
    failure.y = seedY;
    failure.radius = nanValue();
    failure.quality = 0.0;
    failure.status = AdaptiveCircleStatus::LowConfidence;
    failure.coverage = 0.0;
    failure.radialSnr = 0.0;
    failure.fitRmsOverRadius = 1.0;

    if (!isValidFrame(frame) || !std::isfinite(seedX) || !std::isfinite(seedY)) return failure;

    const int width = static_cast<int>(frame.width);
    const int height = static_cast<int>(frame.height);
    if (std::min(width, height) < 48) return failure;
    const double shortSide = static_cast<double>(std::min(width, height));

    double minimumRadius = std::max(2.0, shortSide * 0.012);
    double maximumRadius = shortSide * 0.20;
    if (options.hasRadiusHint && std::isfinite(options.radiusHint) && options.radiusHint > 0.0) {
        const double hint = options.radiusHint;
        minimumRadius = std::max(minimumRadius, hint * 0.70);
        maximumRadius = std::min(maximumRadius, hint * 1.30);
        if (maximumRadius <= minimumRadius + 6.0) {
            minimumRadius = std::max(2.0, hint * 0.55);
            maximumRadius = std::min(shortSide * 0.30, hint * 1.45);
        }
    }
    if (!(maximumRadius > minimumRadius)) return failure;

    const int margin = static_cast<int>(std::ceil(maximumRadius + 5.0));
    const int seedColumn = static_cast<int>(std::floor(seedX));
    const int seedRow = static_cast<int>(std::floor(seedY));
    const int x0 = std::max(0, seedColumn - margin);
    const int x1 = std::min(width, seedColumn + margin + 2);
    const int y0 = std::max(0, seedRow - margin);
    const int y1 = std::min(height, seedRow + margin + 2);
    if (x1 - x0 < 4 || y1 - y0 < 4) return failure;

    if (isCancelled(cancelled)) return failure;

    cv::Mat source(height, width, CV_16UC1, const_cast<std::uint16_t*>(frame.pixels.data()));
    cv::Mat crop = source(cv::Rect(x0, y0, x1 - x0, y1 - y0));
    cv::Mat cropFloat;
    crop.convertTo(cropFloat, CV_32F);
    cv::Mat clamped;
    cv::max(cropFloat, 1.0, clamped);
    cv::Mat localLog;
    cv::log(clamped, localLog);

    const double blurSigma = std::clamp(shortSide * 0.00048, 0.65, 1.8);
    cv::Mat smooth;
    cv::GaussianBlur(localLog, smooth, cv::Size(0, 0), blurSigma);

    const double centreX = seedX - static_cast<double>(x0);
    const double centreY = seedY - static_cast<double>(y0);

    std::vector<double> theta(static_cast<std::size_t>(kAngleCount));
    std::vector<double> cosTheta(static_cast<std::size_t>(kAngleCount));
    std::vector<double> sinTheta(static_cast<std::size_t>(kAngleCount));
    for (int index = 0; index < kAngleCount; ++index) {
        const double angle = 2.0 * kPi * static_cast<double>(index) / static_cast<double>(kAngleCount);
        theta[static_cast<std::size_t>(index)] = angle;
        cosTheta[static_cast<std::size_t>(index)] = std::cos(angle);
        sinTheta[static_cast<std::size_t>(index)] = std::sin(angle);
    }

    std::vector<double> radial;
    {
        const double stop = maximumRadius + 0.26;
        for (double value = minimumRadius; value < stop - 1e-9; value += kRadialStep)
            radial.push_back(value);
    }
    if (radial.size() < 3) return failure;
    const int radialCount = static_cast<int>(radial.size());

    if (isCancelled(cancelled)) return failure;

    cv::Mat radialMap(kAngleCount, radialCount, CV_64F);
    for (int row = 0; row < kAngleCount; ++row)
        for (int col = 0; col < radialCount; ++col)
            radialMap.at<double>(row, col) = radial[static_cast<std::size_t>(col)];
    const Sampled radialSamples = sampleProfiles(smooth, centreX, centreY, cosTheta, sinTheta, radialMap);

    std::vector<double> radialProfile(static_cast<std::size_t>(radialCount), nanValue());
    const int supportThreshold = std::max(30, static_cast<int>(kAngleCount * 0.24));
    for (int col = 0; col < radialCount; ++col) {
        std::vector<double> values;
        values.reserve(static_cast<std::size_t>(kAngleCount));
        for (int row = 0; row < kAngleCount; ++row)
            if (radialSamples.valid[static_cast<std::size_t>(row) * static_cast<std::size_t>(radialCount) +
                                    static_cast<std::size_t>(col)])
                values.push_back(static_cast<double>(radialSamples.values.at<float>(row, col)));
        if (static_cast<int>(values.size()) >= supportThreshold)
            radialProfile[static_cast<std::size_t>(col)] = median(values);
    }
    int finiteBins = 0;
    for (double value : radialProfile)
        if (std::isfinite(value)) ++finiteBins;
    if (finiteBins < 12) return failure;

    const std::vector<double> filledProfile = interpFill(radialProfile);
    cv::Mat profileRow(1, radialCount, CV_32F);
    for (int col = 0; col < radialCount; ++col)
        profileRow.at<float>(0, col) = static_cast<float>(filledProfile[static_cast<std::size_t>(col)]);
    cv::Mat profileBlurred;
    cv::GaussianBlur(profileRow, profileBlurred, cv::Size(0, 0), 1.2);
    std::vector<double> smoothProfile(static_cast<std::size_t>(radialCount));
    for (int col = 0; col < radialCount; ++col)
        smoothProfile[static_cast<std::size_t>(col)] = static_cast<double>(profileBlurred.at<float>(0, col));

    const std::vector<double> radialGradient = gradient1D(smoothProfile, radial);
    int peak = 0;
    for (int index = 1; index < radialCount; ++index)
        if (radialGradient[static_cast<std::size_t>(index)] > radialGradient[static_cast<std::size_t>(peak)])
            peak = index;
    if (peak < 2 || peak >= radialCount - 2) return failure;
    const double curvature =
        radialGradient[static_cast<std::size_t>(peak - 1)] -
        2.0 * radialGradient[static_cast<std::size_t>(peak)] +
        radialGradient[static_cast<std::size_t>(peak + 1)];
    double offset =
        0.5 * (radialGradient[static_cast<std::size_t>(peak - 1)] -
               radialGradient[static_cast<std::size_t>(peak + 1)]) /
        std::max(curvature, -1e-9);
    offset = std::clamp(offset, -0.5, 0.5);
    const double radius0 = radial[static_cast<std::size_t>(peak)] + offset * 0.5;
    if (!std::isfinite(radius0) || radius0 <= 0.0) return failure;

    const double noiseSigmaBlur = std::max(blurSigma, radius0 * 0.018);
    cv::Mat background;
    cv::GaussianBlur(localLog, background, cv::Size(0, 0), noiseSigmaBlur);
    cv::Mat residualImage = localLog - background;

    std::vector<double> outerRadii;
    {
        const double stop = std::min(radius0 * 1.50, maximumRadius) + 0.5;
        for (double value = radius0 * 1.12; value < stop - 1e-9; value += 1.0)
            outerRadii.push_back(value);
    }
    double sigmaNoise = nanValue();
    if (static_cast<int>(outerRadii.size()) >= 4) {
        const int outerCount = static_cast<int>(outerRadii.size());
        cv::Mat outerMap(kAngleCount, outerCount, CV_64F);
        for (int row = 0; row < kAngleCount; ++row)
            for (int col = 0; col < outerCount; ++col)
                outerMap.at<double>(row, col) = outerRadii[static_cast<std::size_t>(col)];
        const Sampled outerSamples = sampleProfiles(residualImage, centreX, centreY, cosTheta, sinTheta, outerMap);
        std::vector<double> values;
        values.reserve(static_cast<std::size_t>(kAngleCount) * static_cast<std::size_t>(outerCount));
        for (int row = 0; row < kAngleCount; ++row)
            for (int col = 0; col < outerCount; ++col)
                if (outerSamples.valid[static_cast<std::size_t>(row) * static_cast<std::size_t>(outerCount) +
                                       static_cast<std::size_t>(col)])
                    values.push_back(static_cast<double>(outerSamples.values.at<float>(row, col)));
        sigmaNoise = madSigma(values);
    }
    if (!std::isfinite(sigmaNoise)) {
        std::vector<double> all;
        all.reserve(static_cast<std::size_t>(residualImage.rows) * static_cast<std::size_t>(residualImage.cols));
        for (int row = 0; row < residualImage.rows; ++row) {
            const auto* sourceRow = residualImage.ptr<float>(row);
            for (int col = 0; col < residualImage.cols; ++col) all.push_back(static_cast<double>(sourceRow[col]));
        }
        sigmaNoise = std::max(madSigma(all), 1e-5);
    }
    sigmaNoise = std::max(sigmaNoise, 1e-5);

    const double halfWidth = std::max(2.5, radius0 * 0.13);
    const double edgeStep = std::clamp(radius0 / 240.0, 0.30, 0.65);
    std::vector<double> edgeOffsets;
    {
        const double stop = halfWidth + edgeStep * 0.51;
        for (double value = -halfWidth; value < stop - 1e-9; value += edgeStep)
            edgeOffsets.push_back(value);
    }
    const int edgeCount = static_cast<int>(edgeOffsets.size());
    if (edgeCount < 5) return failure;

    cv::Mat edgeMap(kAngleCount, edgeCount, CV_64F);
    for (int row = 0; row < kAngleCount; ++row)
        for (int col = 0; col < edgeCount; ++col)
            edgeMap.at<double>(row, col) = radius0 + edgeOffsets[static_cast<std::size_t>(col)];
    const Sampled edgeSamples = sampleProfiles(smooth, centreX, centreY, cosTheta, sinTheta, edgeMap);

    cv::Mat gradient;
    gradientAxis1(edgeSamples.values, edgeStep, gradient);
    for (int row = 0; row < kAngleCount; ++row) {
        bool interiorValid = true;
        for (int col = 1; col <= edgeCount - 2; ++col)
            if (!edgeSamples.valid[static_cast<std::size_t>(row) * static_cast<std::size_t>(edgeCount) +
                                   static_cast<std::size_t>(col)]) {
                interiorValid = false;
                break;
            }
        if (!interiorValid) {
            auto* gradientRow = gradient.ptr<double>(row);
            for (int col = 0; col < edgeCount; ++col) gradientRow[col] = 0.0;
        }
    }

    const double innerProbe = std::max(edgeStep * 2.0, halfWidth * 0.52);
    cv::Mat probeMap(kAngleCount, 2, CV_64F);
    for (int row = 0; row < kAngleCount; ++row) {
        probeMap.at<double>(row, 0) = radius0 - innerProbe;
        probeMap.at<double>(row, 1) = radius0 + innerProbe;
    }
    const Sampled probeSamples = sampleProfiles(smooth, centreX, centreY, cosTheta, sinTheta, probeMap);

    std::vector<double> edgeRadius(static_cast<std::size_t>(kAngleCount), radius0);
    std::vector<double> contrast(static_cast<std::size_t>(kAngleCount), 0.0);
    std::vector<double> snr(static_cast<std::size_t>(kAngleCount), 0.0);
    std::vector<std::uint8_t> edgeOk(static_cast<std::size_t>(kAngleCount), 0);
    for (int row = 0; row < kAngleCount; ++row) {
        const auto* gradientRow = gradient.ptr<double>(row);
        int localPeak = 0;
        for (int col = 1; col < edgeCount; ++col)
            if (gradientRow[col] > gradientRow[localPeak]) localPeak = col;
        edgeRadius[static_cast<std::size_t>(row)] = radius0 + edgeOffsets[static_cast<std::size_t>(localPeak)];
        const double peakGradient = std::max(0.0, gradientRow[localPeak]);
        const int interior = std::clamp(localPeak, 1, edgeCount - 2);
        const double before = gradientRow[interior - 1];
        const double current = gradientRow[interior];
        const double after = gradientRow[interior + 1];
        const double localCurvature = before - 2.0 * current + after;
        double subOffset = 0.0;
        if (std::abs(localCurvature) > 1e-8) subOffset = 0.5 * (before - after) / localCurvature;
        subOffset = std::clamp(subOffset, -0.5, 0.5);
        edgeRadius[static_cast<std::size_t>(row)] += subOffset * edgeStep;

        contrast[static_cast<std::size_t>(row)] =
            static_cast<double>(probeSamples.values.at<float>(row, 1)) -
            static_cast<double>(probeSamples.values.at<float>(row, 0));
        snr[static_cast<std::size_t>(row)] =
            std::max(0.0, contrast[static_cast<std::size_t>(row)]) /
            std::max(sigmaNoise * std::sqrt(2.0), 1e-5);
        const bool probeValid = probeSamples.valid[static_cast<std::size_t>(row) * 2 + 0] != 0 &&
                                probeSamples.valid[static_cast<std::size_t>(row) * 2 + 1] != 0;
        const bool edgeValid = edgeSamples.valid[static_cast<std::size_t>(row) * static_cast<std::size_t>(edgeCount) +
                                                 static_cast<std::size_t>(localPeak)] != 0;
        edgeOk[static_cast<std::size_t>(row)] = (probeValid && edgeValid && peakGradient > 0.0) ? 1 : 0;
    }

    std::vector<double> edgeSnr;
    for (int row = 0; row < kAngleCount; ++row)
        if (edgeOk[static_cast<std::size_t>(row)]) edgeSnr.push_back(snr[static_cast<std::size_t>(row)]);
    const double snrCap = edgeSnr.empty() ? 1.0 : percentileLinear(edgeSnr, 85.0);

    std::vector<double> snrWeight(static_cast<std::size_t>(kAngleCount), 0.0);
    for (int row = 0; row < kAngleCount; ++row) {
        const double capped = std::clamp(snr[static_cast<std::size_t>(row)], 0.0, snrCap);
        snrWeight[static_cast<std::size_t>(row)] = capped * capped;
    }

    cv::Mat design(kAngleCount, 5, CV_64F);
    std::vector<double> observations(static_cast<std::size_t>(kAngleCount), 0.0);
    std::vector<double> baseWeight(static_cast<std::size_t>(kAngleCount), 0.0);
    for (int row = 0; row < kAngleCount; ++row) {
        auto* designRow = design.ptr<double>(row);
        designRow[0] = cosTheta[static_cast<std::size_t>(row)];
        designRow[1] = sinTheta[static_cast<std::size_t>(row)];
        designRow[2] = 1.0;
        designRow[3] = std::cos(2.0 * theta[static_cast<std::size_t>(row)]);
        designRow[4] = std::sin(2.0 * theta[static_cast<std::size_t>(row)]);
        observations[static_cast<std::size_t>(row)] = edgeRadius[static_cast<std::size_t>(row)] - radius0;
        baseWeight[static_cast<std::size_t>(row)] =
            snrWeight[static_cast<std::size_t>(row)] * (edgeOk[static_cast<std::size_t>(row)] ? 1.0 : 0.0);
    }

    const RobustFit fit = solveRobust(design, observations, baseWeight);

    double visibleCoverage = 0.0;
    for (std::uint8_t value : edgeOk) visibleCoverage += value;
    visibleCoverage /= static_cast<double>(kAngleCount);
    const double radialSnr = edgeSnr.empty() ? 0.0 : median(edgeSnr);

    if (!fit.ok) {
        AdaptiveCircleResult result;
        result.x = seedX;
        result.y = seedY;
        result.radius = radius0;
        result.quality = 0.0;
        const bool truncated = (seedX - radius0 < 0.0 || seedX + radius0 > width - 1.0 ||
                                seedY - radius0 < 0.0 || seedY + radius0 > height - 1.0);
        result.status = truncated ? AdaptiveCircleStatus::Truncated : AdaptiveCircleStatus::LowConfidence;
        result.coverage = visibleCoverage;
        result.radialSnr = radialSnr;
        result.fitRmsOverRadius = 1.0;
        return result;
    }

    const double refinedX = seedX + fit.coefficients[0];
    const double refinedY = seedY + fit.coefficients[1];
    const double radius = radius0 + fit.coefficients[2];

    // The opposed-profile centre shift (route B stage 5) is intentionally not
    // implemented in this P1 helper.

    const double normalizedRms = fit.rms / std::max(radius, 1e-8);
    const double inlierTolerance = std::max(1.0, radius * 0.018);
    double inlierCount = 0.0;
    for (double residualValue : fit.residual)
        if (std::abs(residualValue) <= inlierTolerance) inlierCount += 1.0;
    const double fitCoverage =
        fit.residual.empty() ? 0.0 : inlierCount / static_cast<double>(fit.residual.size());

    const double networkScore = std::clamp(options.networkScore, 0.0, 1.0);
    double quality = visibleCoverage * fitCoverage *
                     (1.0 - std::exp(-radialSnr / 5.0)) *
                     std::exp(-normalizedRms / 0.012) * networkScore;
    quality = std::clamp(quality, 0.0, 1.0);

    const bool truncated = (refinedX - radius < 0.0 || refinedX + radius > width - 1.0 ||
                            refinedY - radius < 0.0 || refinedY + radius > height - 1.0);

    AdaptiveCircleResult result;
    result.x = refinedX;
    result.y = refinedY;
    result.radius = radius;
    result.quality = quality;
    if (truncated)
        result.status = AdaptiveCircleStatus::Truncated;
    else if (visibleCoverage < kMinVisibleCoverage || fitCoverage < kMinFitCoverage ||
             radialSnr < kMinRadialSnr || normalizedRms > kMaxNormalizedRms || quality < kMinQuality)
        result.status = AdaptiveCircleStatus::LowConfidence;
    else
        result.status = AdaptiveCircleStatus::Refined;
    result.coverage = visibleCoverage;
    result.radialSnr = radialSnr;
    result.fitRmsOverRadius = normalizedRms;
    return result;
}

} // namespace vg::balldetection
