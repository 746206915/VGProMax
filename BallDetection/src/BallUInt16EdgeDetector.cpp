#include "BallUInt16EdgeDetector.h"
#include "BallCircleFit.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <numeric>
#include <vector>

namespace vg::balldetection {
namespace {

struct EdgePoint {
    double x = 0.0;
    double y = 0.0;
    std::size_t angleIndex = 0;
    double gradient = 0.0;
};

bool isCancelled(const Cancel& cancel) {
    return cancel && cancel();
}

double quantile(std::vector<double>& values, double fraction) {
    if (values.empty()) return 0.0;
    const auto index = static_cast<std::size_t>(fraction * (values.size() - 1));
    auto position = values.begin() + static_cast<std::ptrdiff_t>(index);
    std::nth_element(values.begin(), position, values.end());
    return *position;
}

bool fitCircle(std::span<const EdgePoint> points, const std::vector<bool>& included,
               double& centerX, double& centerY, double& radius) {
    double normal[3][4]{};
    for (std::size_t index = 0; index < points.size(); ++index) {
        if (!included[index]) continue;
        const auto& point = points[index];
        const double row[3]{point.x, point.y, 1.0};
        const double value = -(point.x * point.x + point.y * point.y);
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) normal[r][c] += row[r] * row[c];
            normal[r][3] += row[r] * value;
        }
    }

    for (int column = 0; column < 3; ++column) {
        int pivot = column;
        for (int row = column + 1; row < 3; ++row)
            if (std::abs(normal[row][column]) > std::abs(normal[pivot][column])) pivot = row;
        if (std::abs(normal[pivot][column]) < 1e-9) return false;
        for (int valueColumn = column; valueColumn < 4; ++valueColumn)
            std::swap(normal[column][valueColumn], normal[pivot][valueColumn]);
        const double diagonal = normal[column][column];
        for (int valueColumn = column; valueColumn < 4; ++valueColumn)
            normal[column][valueColumn] /= diagonal;
        for (int row = 0; row < 3; ++row) {
            if (row == column) continue;
            const double factor = normal[row][column];
            for (int valueColumn = column; valueColumn < 4; ++valueColumn)
                normal[row][valueColumn] -= factor * normal[column][valueColumn];
        }
    }

    const double a = normal[0][3];
    const double b = normal[1][3];
    const double c = normal[2][3];
    const double radiusSquared = (a * a + b * b) * 0.25 - c;
    if (radiusSquared <= 0.0) return false;
    centerX = -a * 0.5;
    centerY = -b * 0.5;
    radius = std::sqrt(radiusSquared);
    return std::isfinite(centerX) && std::isfinite(centerY) && std::isfinite(radius);
}

double sampleLinear(const cv::Mat& image, double x, double y) {
    x = std::clamp(x, 0.0, image.cols - 1.001);
    y = std::clamp(y, 0.0, image.rows - 1.001);
    const auto x0 = static_cast<int>(x);
    const auto y0 = static_cast<int>(y);
    const double fx = x - x0;
    const double fy = y - y0;
    const auto row0 = image.ptr<float>(y0);
    const auto row1 = image.ptr<float>(y0 + 1);
    const double top = std::lerp(row0[x0], row0[x0 + 1], fx);
    const double bottom = std::lerp(row1[x0], row1[x0 + 1], fx);
    return std::lerp(top, bottom, fy);
}

Candidate refineCircularEdge(const cv::Mat& source, const Candidate& seed,
                             double minimumRadius, double maximumRadius,
                             double maximumFitRmsPx,
                             const Cancel& cancelled) {
    constexpr int angleCount = 96;
    constexpr double radialStep = 0.5;
    constexpr double minimumGradient = 100.0;
    const double searchRadius = std::clamp(seed.radius * 0.30, 8.0, 32.0);
    const int radialSteps = static_cast<int>(std::ceil(2.0 * searchRadius / radialStep));
    std::vector<double> gradients(static_cast<std::size_t>(radialSteps + 1));
    std::vector<double> polarities;
    std::vector<EdgePoint> edgePoints;
    polarities.reserve(angleCount);
    edgePoints.reserve(angleCount);
    const double pi = std::acos(-1.0);

    for (int angleIndex = 0; angleIndex < angleCount; ++angleIndex) {
        if ((angleIndex & 7) == 0 && isCancelled(cancelled)) return {};
        const double angle = 2.0 * pi * angleIndex / angleCount;
        const double dx = std::cos(angle);
        const double dy = std::sin(angle);
        double strongestMagnitude = 0.0;
        double selectedRadius = seed.radius;
        double selectedGradient = 0.0;
        std::fill(gradients.begin(), gradients.end(), 0.0);

        for (int sampleIndex = 0; sampleIndex <= radialSteps; ++sampleIndex) {
            const double offset = -searchRadius + sampleIndex * radialStep;
            const double radius = seed.radius + offset;
            const double inside = sampleLinear(source, seed.x + (radius - 0.75) * dx,
                                               seed.y + (radius - 0.75) * dy);
            const double outside = sampleLinear(source, seed.x + (radius + 0.75) * dx,
                                                seed.y + (radius + 0.75) * dy);
            const double gradient = outside - inside;
            gradients[static_cast<std::size_t>(sampleIndex)] = gradient;
            if (std::abs(gradient) > strongestMagnitude) {
                strongestMagnitude = std::abs(gradient);
                selectedRadius = radius;
                selectedGradient = gradient;
            }
        }

        if (strongestMagnitude < minimumGradient) continue;
        const int peak = std::clamp(static_cast<int>(std::lround(
            (selectedRadius - seed.radius + searchRadius) / radialStep)), 0, radialSteps);
        if (peak > 0 && peak < radialSteps) {
            const auto magnitude = [&gradients](int index) {
                return std::abs(gradients[static_cast<std::size_t>(index)]);
            };
            const double before = magnitude(peak - 1);
            const double current = magnitude(peak);
            const double after = magnitude(peak + 1);
            const double curvature = before - 2.0 * current + after;
            if (curvature < -1e-9) {
                const double shift = std::clamp(0.5 * (before - after) / curvature, -1.0, 1.0);
                selectedRadius += shift * radialStep;
                selectedGradient = std::lerp(gradients[static_cast<std::size_t>(peak - 1)],
                    gradients[static_cast<std::size_t>(peak + 1)], (shift + 1.0) * 0.5);
            }
        }
        edgePoints.push_back({seed.x + selectedRadius * dx, seed.y + selectedRadius * dy});
        polarities.push_back(selectedGradient);
    }

    if (edgePoints.size() < static_cast<std::size_t>(angleCount * 0.62)) return {};
    const auto positiveCount = static_cast<std::size_t>(std::count_if(
        polarities.begin(), polarities.end(), [](double polarity) { return polarity > 0.0; }));
    const auto agreeingCount = std::max(positiveCount, polarities.size() - positiveCount);
    if (static_cast<double>(agreeingCount) / polarities.size() < 0.68) return {};
    const bool dominantPositive = positiveCount * 2 >= polarities.size();

    std::vector<bool> included(edgePoints.size(), true);
    double centerX = 0.0;
    double centerY = 0.0;
    double radius = 0.0;
    double rms = 0.0;
    for (int iteration = 0; iteration < 6; ++iteration) {
        if (isCancelled(cancelled)) return {};
        if (!fitCircle(edgePoints, included, centerX, centerY, radius)) return {};
        std::vector<double> absoluteResiduals;
        for (std::size_t index = 0; index < edgePoints.size(); ++index) {
            if (!included[index] || (polarities[index] > 0.0) != dominantPositive) continue;
            const auto& point = edgePoints[index];
            absoluteResiduals.push_back(std::abs(std::hypot(point.x - centerX, point.y - centerY) - radius));
        }
        if (absoluteResiduals.size() < 50) return {};
        auto medianIterator = absoluteResiduals.begin() + absoluteResiduals.size() / 2;
        std::nth_element(absoluteResiduals.begin(), medianIterator, absoluteResiduals.end());
        const double median = *medianIterator;
        for (auto& value : absoluteResiduals) value = std::abs(value - median);
        std::nth_element(absoluteResiduals.begin(), medianIterator, absoluteResiduals.end());
        const double cutoff = std::max(1.0, median + 3.0 * 1.4826 * *medianIterator);

        std::size_t kept = 0;
        double squaredResidual = 0.0;
        for (std::size_t index = 0; index < edgePoints.size(); ++index) {
            const auto& point = edgePoints[index];
            const double residual = std::hypot(point.x - centerX, point.y - centerY) - radius;
            included[index] = (polarities[index] > 0.0) == dominantPositive &&
                              std::abs(residual) <= cutoff && std::abs(residual) <= maximumFitRmsPx;
            if (!included[index]) continue;
            squaredResidual += residual * residual;
            ++kept;
        }
        if (kept < static_cast<std::size_t>(angleCount * 0.50)) return {};
        rms = std::sqrt(squaredResidual / kept);
    }

    if (!fitCircle(edgePoints, included, centerX, centerY, radius)) return {};
    double squaredResidual = 0.0;
    std::array<bool, 24> angularBins{};
    std::size_t accepted = 0;
    for (std::size_t index = 0; index < edgePoints.size(); ++index) {
        if (!included[index]) continue;
        const auto& point = edgePoints[index];
        const double residual = std::hypot(point.x - centerX, point.y - centerY) - radius;
        squaredResidual += residual * residual;
        const double angle = 2.0 * pi * index / angleCount;
        const auto bin = static_cast<std::size_t>(angle * angularBins.size() / (2.0 * pi));
        angularBins[std::min(bin, angularBins.size() - 1)] = true;
        ++accepted;
    }
    const auto coveredBins = static_cast<std::size_t>(std::count(angularBins.begin(), angularBins.end(), true));
    rms = accepted ? std::sqrt(squaredResidual / accepted) : 0.0;
    if (accepted < static_cast<std::size_t>(angleCount * 0.50) || coveredBins < 14 || rms > maximumFitRmsPx ||
        std::hypot(centerX - seed.x, centerY - seed.y) > 36.0 ||
        radius < minimumRadius || radius > maximumRadius) return {};
    return {centerX, centerY, radius, static_cast<double>(accepted) / angleCount,
            rms, static_cast<double>(accepted) / angleCount, true};
}

bool sampleUInt16(FrameView frame, double x, double y, double& value) {
    if (x < 0.0 || y < 0.0 || x > frame.width - 1.0 || y > frame.height - 1.0)
        return false;
    const auto x0 = static_cast<std::uint32_t>(x);
    const auto y0 = static_cast<std::uint32_t>(y);
    const auto x1 = std::min(x0 + 1, frame.width - 1);
    const auto y1 = std::min(y0 + 1, frame.height - 1);
    const double fx = x - x0;
    const double fy = y - y0;
    const auto topIndex = static_cast<std::size_t>(y0) * frame.width + x0;
    const double top = std::lerp(frame.pixels[topIndex],
        frame.pixels[topIndex + (x1 - x0)], fx);
    const auto bottomIndex = static_cast<std::size_t>(y1) * frame.width + x0;
    const double bottom = std::lerp(frame.pixels[bottomIndex],
        frame.pixels[bottomIndex + (x1 - x0)], fx);
    value = std::lerp(top, bottom, fy);
    return true;
}

Candidate refineRadialUInt16Edge(FrameView frame, const Candidate& seed,
                                 double minimumRadius, double maximumRadius,
                                 double maximumFitRmsPx, const Cancel& cancelled) {
    constexpr int angleCount = 96;
    constexpr double radialStep = 0.5;
    constexpr double minimumGradient = 100.0;
    const double searchRadius = std::clamp(seed.radius * 0.30, 8.0, 32.0);
    const int radialSteps = static_cast<int>(std::ceil(2.0 * searchRadius / radialStep));
    std::vector<double> gradients(static_cast<std::size_t>(radialSteps + 1));
    std::vector<EdgePoint> edgePoints;
    std::vector<double> polarities;
    edgePoints.reserve(angleCount);
    polarities.reserve(angleCount);
    const double pi = std::acos(-1.0);

    for (int angleIndex = 0; angleIndex < angleCount; ++angleIndex) {
        if ((angleIndex & 7) == 0 && isCancelled(cancelled)) return {};
        const double angle = 2.0 * pi * angleIndex / angleCount;
        const double dx = std::cos(angle);
        const double dy = std::sin(angle);
        std::fill(gradients.begin(), gradients.end(), 0.0);
        double strongestGradient = 0.0;
        double selectedRadius = seed.radius;
        double selectedPolarity = 0.0;

        for (int sampleIndex = 0; sampleIndex <= radialSteps; ++sampleIndex) {
            const double radius = seed.radius - searchRadius + sampleIndex * radialStep;
            double inside = 0.0;
            double outside = 0.0;
            if (!sampleUInt16(frame, seed.x + (radius - 0.75) * dx,
                              seed.y + (radius - 0.75) * dy, inside) ||
                !sampleUInt16(frame, seed.x + (radius + 0.75) * dx,
                              seed.y + (radius + 0.75) * dy, outside)) continue;
            const double gradient = outside - inside;
            gradients[static_cast<std::size_t>(sampleIndex)] = gradient;
            if (std::abs(gradient) > strongestGradient) {
                strongestGradient = std::abs(gradient);
                selectedRadius = radius;
                selectedPolarity = gradient;
            }
        }

        if (strongestGradient < minimumGradient) continue;
        const int peak = std::clamp(static_cast<int>(std::lround(
            (selectedRadius - seed.radius + searchRadius) / radialStep)), 0, radialSteps);
        if (peak > 0 && peak < radialSteps) {
            const double before = std::abs(gradients[static_cast<std::size_t>(peak - 1)]);
            const double current = std::abs(gradients[static_cast<std::size_t>(peak)]);
            const double after = std::abs(gradients[static_cast<std::size_t>(peak + 1)]);
            const double curvature = before - 2.0 * current + after;
            if (curvature < -1e-9) {
                const double shift = std::clamp(0.5 * (before - after) / curvature, -1.0, 1.0);
                selectedRadius += shift * radialStep;
                selectedPolarity = std::lerp(
                    gradients[static_cast<std::size_t>(peak - 1)],
                    gradients[static_cast<std::size_t>(peak + 1)],
                    (shift + 1.0) * 0.5);
            }
        }

        edgePoints.push_back({seed.x + selectedRadius * dx, seed.y + selectedRadius * dy,
                              static_cast<std::size_t>(angleIndex), strongestGradient});
        polarities.push_back(selectedPolarity);
    }

    if (edgePoints.size() < static_cast<std::size_t>(angleCount * 0.62)) return {};
    const auto positiveCount = static_cast<std::size_t>(std::count_if(
        polarities.begin(), polarities.end(), [](double polarity) { return polarity > 0.0; }));
    const auto agreementCount = std::max(positiveCount, polarities.size() - positiveCount);
    if (static_cast<double>(agreementCount) / polarities.size() < 0.68) return {};
    const bool positivePolarity = positiveCount * 2 >= polarities.size();

    std::vector<bool> included(edgePoints.size(), true);
    double centerX = seed.x;
    double centerY = seed.y;
    double radius = seed.radius;
    for (int iteration = 0; iteration < 5; ++iteration) {
        if (!fitCircle(edgePoints, included, centerX, centerY, radius)) return {};
        std::vector<double> residuals;
        for (std::size_t index = 0; index < edgePoints.size(); ++index) {
            if (!included[index] || (polarities[index] > 0.0) != positivePolarity) continue;
            const auto& point = edgePoints[index];
            residuals.push_back(std::abs(std::hypot(point.x - centerX, point.y - centerY) - radius));
        }
        if (residuals.size() < 50) return {};
        auto medianIterator = residuals.begin() + residuals.size() / 2;
        std::nth_element(residuals.begin(), medianIterator, residuals.end());
        const double median = *medianIterator;
        for (auto& residual : residuals) residual = std::abs(residual - median);
        std::nth_element(residuals.begin(), medianIterator, residuals.end());
        const double cutoff = std::max(1.0, median + 3.0 * 1.4826 * *medianIterator);

        std::size_t kept = 0;
        for (std::size_t index = 0; index < edgePoints.size(); ++index) {
            const auto& point = edgePoints[index];
            const double residual = std::hypot(point.x - centerX, point.y - centerY) - radius;
            included[index] = (polarities[index] > 0.0) == positivePolarity &&
                              std::abs(residual) <= cutoff;
            if (included[index]) ++kept;
        }
        if (kept < static_cast<std::size_t>(angleCount * 0.50)) return {};
    }

    if (!fitCircle(edgePoints, included, centerX, centerY, radius)) return {};
    std::array<bool, 24> angularBins{};
    double squaredResidual = 0.0;
    std::size_t accepted = 0;
    for (std::size_t index = 0; index < edgePoints.size(); ++index) {
        if (!included[index]) continue;
        const auto& point = edgePoints[index];
        const double residual = std::hypot(point.x - centerX, point.y - centerY) - radius;
        squaredResidual += residual * residual;
        angularBins[edgePoints[index].angleIndex * angularBins.size() / angleCount] = true;
        ++accepted;
    }
    const double rms = accepted ? std::sqrt(squaredResidual / accepted) : 0.0;
    const auto coveredBins = static_cast<std::size_t>(
        std::count(angularBins.begin(), angularBins.end(), true));
    if (accepted < static_cast<std::size_t>(angleCount * 0.50) || coveredBins < 14 ||
        rms > maximumFitRmsPx || std::hypot(centerX - seed.x, centerY - seed.y) > 36.0 ||
        radius < minimumRadius || radius > maximumRadius) return {};

    const double coverage = static_cast<double>(accepted) / angleCount;
    return {centerX, centerY, radius, coverage, rms, coverage, true};
}

std::vector<Candidate> findUInt16EdgeCirclesImpl(
    FrameView frame, const UInt16EdgeDetectorOptions& options,
    const Cancel& cancelled, const Progress& progress) {
    constexpr double scale = 0.25;
    constexpr double radiusStep = 1.5;
    constexpr int angularSamples = 40;
    std::size_t framePixelCount = 0;
    if (!frame.width || !frame.height ||
        frame.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        frame.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        static_cast<std::size_t>(frame.width) > std::numeric_limits<std::size_t>::max() / frame.height)
        return {};
    framePixelCount = static_cast<std::size_t>(frame.width) * frame.height;
    if (frame.pixels.size() < framePixelCount ||
        !std::isfinite(options.minimumRadiusPx) || !std::isfinite(options.maximumRadiusPx) ||
        !std::isfinite(options.maximumEdgeFitRmsPx) ||
        options.minimumRadiusPx <= 0.0 || options.maximumRadiusPx <= options.minimumRadiusPx ||
        options.maximumEdgeFitRmsPx <= 0.0 || !options.maximumCandidates)
        return {};

    const auto roiWidth = options.roiWidth ? options.roiWidth : frame.width - options.roiLeft;
    const auto roiHeight = options.roiHeight ? options.roiHeight : frame.height - options.roiTop;
    if (options.roiLeft >= frame.width || options.roiTop >= frame.height || !roiWidth || !roiHeight ||
        roiWidth > frame.width - options.roiLeft || roiHeight > frame.height - options.roiTop)
        return {};

    cv::Mat source(static_cast<int>(frame.height), static_cast<int>(frame.width), CV_16UC1,
                   const_cast<std::uint16_t*>(frame.pixels.data()));
    const cv::Rect roi(static_cast<int>(options.roiLeft), static_cast<int>(options.roiTop),
                       static_cast<int>(roiWidth), static_cast<int>(roiHeight));
    cv::Mat reduced;
    cv::resize(source(roi), reduced, cv::Size(), scale, scale, cv::INTER_AREA);
    cv::Mat floatImage;
    reduced.convertTo(floatImage, CV_32F);
    cv::Mat smoothed;
    cv::GaussianBlur(floatImage, smoothed, cv::Size(5, 5), 0.8);

    std::vector<double> deviations;
    std::vector<double> brightness;
    for (int y = 0; y < floatImage.rows; y += 2) {
        if ((y & 15) == 0 && isCancelled(cancelled)) return {};
        const auto* sourceRow = floatImage.ptr<float>(y);
        const auto* smoothRow = smoothed.ptr<float>(y);
        for (int x = 0; x < floatImage.cols; x += 2) {
            deviations.push_back(std::abs(sourceRow[x] - smoothRow[x]));
            brightness.push_back(sourceRow[x]);
        }
    }
    const double noise = 1.4826 * quantile(deviations, 0.5);
    const double dynamicRange = quantile(brightness, 0.95) - quantile(brightness, 0.05);
    const double contrastThreshold = std::max(4.0 * noise, 0.02 * dynamicRange);

    std::vector<double> radii;
    for (double radius = options.minimumRadiusPx * scale;
         radius <= options.maximumRadiusPx * scale + 1e-9; radius += radiusStep)
        radii.push_back(radius);
    if (radii.empty()) return {};
    cv::Mat best(floatImage.size(), CV_32F, cv::Scalar(-std::numeric_limits<float>::max()));
    cv::Mat bestRadius(floatImage.size(), CV_32F, cv::Scalar(0.0f));
    for (std::size_t radiusIndex = 0; radiusIndex < radii.size(); ++radiusIndex) {
        if (isCancelled(cancelled)) return {};
        const double radius = radii[radiusIndex];
        const int halfWidth = static_cast<int>(std::ceil(radius * 1.30));
        cv::Mat kernel(2 * halfWidth + 1, 2 * halfWidth + 1, CV_32F, cv::Scalar(0.0f));
        std::size_t interiorCount = 0;
        std::size_t exteriorCount = 0;
        for (int y = -halfWidth; y <= halfWidth; ++y) {
            for (int x = -halfWidth; x <= halfWidth; ++x) {
                const double distance = std::hypot(static_cast<double>(x), static_cast<double>(y));
                if (distance < radius * 0.70) ++interiorCount;
                else if (distance > radius * 1.04 && distance < radius * 1.28) ++exteriorCount;
            }
        }
        if (!interiorCount || !exteriorCount) continue;
        const float insideWeight = -1.0f / static_cast<float>(interiorCount);
        const float outsideWeight = 1.0f / static_cast<float>(exteriorCount);
        for (int y = -halfWidth; y <= halfWidth; ++y) {
            for (int x = -halfWidth; x <= halfWidth; ++x) {
                const double distance = std::hypot(static_cast<double>(x), static_cast<double>(y));
                if (distance < radius * 0.70) kernel.at<float>(y + halfWidth, x + halfWidth) = insideWeight;
                else if (distance > radius * 1.04 && distance < radius * 1.28)
                    kernel.at<float>(y + halfWidth, x + halfWidth) = outsideWeight;
            }
        }
        cv::Mat response;
        cv::filter2D(smoothed, response, CV_32F, kernel, cv::Point(-1, -1), 0,
                     cv::BORDER_REFLECT_101);
        cv::Mat magnitude;
        cv::absdiff(response, cv::Scalar::all(0.0), magnitude);
        cv::Mat better = magnitude > best;
        magnitude.copyTo(best, better);
        bestRadius.setTo(static_cast<float>(radius), better);
        if (progress) progress(static_cast<float>(radiusIndex + 1) /
                               static_cast<float>(radii.size()) * 0.30f);
    }

    cv::Mat maxima;
    const int peakDistance = static_cast<int>(options.minimumRadiusPx * scale * 0.70) | 1;
    cv::dilate(best, maxima, cv::getStructuringElement(cv::MORPH_ELLIPSE,
        cv::Size(std::max(3, peakDistance), std::max(3, peakDistance))));

    std::vector<Candidate> coarseCandidates;
    for (int y = 1; y + 2 < best.rows; ++y) {
        if ((y & 15) == 0 && isCancelled(cancelled)) return {};
        const auto* scoreRow = best.ptr<float>(y);
        const auto* maximumRow = maxima.ptr<float>(y);
        const auto* radiusRow = bestRadius.ptr<float>(y);
        for (int x = 1; x + 2 < best.cols; ++x) {
            const double score = scoreRow[x];
            if (score < contrastThreshold || score < maximumRow[x]) continue;
            const double radius = radiusRow[x];
            if (radius <= 0.0) continue;
            std::size_t validDirections = 0;
            std::size_t contrastDirections = 0;
            for (int direction = 0; direction < angularSamples; ++direction) {
                const double angle = 2.0 * std::acos(-1.0) * direction / angularSamples;
                const double cosine = std::cos(angle);
                const double sine = std::sin(angle);
                const double outsideX = x + 1.22 * radius * cosine;
                const double outsideY = y + 1.22 * radius * sine;
                if (outsideX < 1.0 || outsideY < 1.0 ||
                    outsideX >= best.cols - 2.0 || outsideY >= best.rows - 2.0) continue;
                ++validDirections;
                const double inside = sampleLinear(smoothed,
                    x + 0.65 * radius * cosine, y + 0.65 * radius * sine);
                const double outside = sampleLinear(smoothed, outsideX, outsideY);
                if (std::abs(outside - inside) > std::max(noise, 0.06 * score))
                    ++contrastDirections;
            }
            const double coverage = validDirections
                ? static_cast<double>(contrastDirections) / validDirections : 0.0;
            if (validDirections < 24 || coverage < 0.65) continue;
            const Candidate candidate{static_cast<double>(x), static_cast<double>(y),
                                      radius, score, 0.0, coverage, false};
            const auto duplicate = std::find_if(coarseCandidates.begin(), coarseCandidates.end(),
                [&candidate](const Candidate& prior) {
                return std::hypot(candidate.x - prior.x, candidate.y - prior.y) <
                       0.70 * std::min(candidate.radius, prior.radius);
            });
            if (duplicate == coarseCandidates.end()) coarseCandidates.push_back(candidate);
            else if (candidate.score > duplicate->score) *duplicate = candidate;
        }
    }
    std::sort(coarseCandidates.begin(), coarseCandidates.end(), [](const Candidate& left, const Candidate& right) {
        return left.score > right.score;
    });
    const std::size_t maximumSeeds = std::max<std::size_t>(64, options.maximumCandidates * 16);
    if (coarseCandidates.size() > maximumSeeds) coarseCandidates.resize(maximumSeeds);

    std::vector<Candidate> fittedCandidates;
    for (std::size_t index = 0; index < coarseCandidates.size(); ++index) {
        if ((index & 15u) == 0 && isCancelled(cancelled)) return {};
        if (progress)
            progress(0.40f + 0.60f * static_cast<float>(index + 1) /
                                 static_cast<float>(std::max<std::size_t>(coarseCandidates.size(), 1)));
        const auto& coarse = coarseCandidates[index];
        auto refined = refineCircularEdge(smoothed, coarse,
            options.minimumRadiusPx * scale, options.maximumRadiusPx * scale,
            options.maximumEdgeFitRmsPx * scale, cancelled);
        if (refined.edgeRefined) {
            refined.x = (refined.x + 0.5) / scale - 0.5 + roi.x;
            refined.y = (refined.y + 0.5) / scale - 0.5 + roi.y;
            refined.radius /= scale;
            refined.edgeRmsPx /= scale;
        } else {
            if (index >= options.maximumCandidates * 2) continue;
            const Candidate fullResolutionSeed{
                (coarse.x + 0.5) / scale - 0.5 + roi.x,
                (coarse.y + 0.5) / scale - 0.5 + roi.y,
                coarse.radius / scale,
                coarse.score,
                0.0,
                coarse.edgeCoverage,
                false
            };
            refined = refineRadialUInt16Edge(frame, fullResolutionSeed,
                options.minimumRadiusPx, options.maximumRadiusPx,
                options.maximumEdgeFitRmsPx, cancelled);
            if (!refined.edgeRefined)
                refined = refineAntipodalSeed(frame, fullResolutionSeed, cancelled, 36.0);
            if (!refined.edgeRefined) continue;
        }
        if (refined.radius < options.minimumRadiusPx ||
            refined.radius > options.maximumRadiusPx ||
            refined.edgeRmsPx > options.maximumEdgeFitRmsPx) continue;
        const auto duplicate = std::find_if(fittedCandidates.begin(), fittedCandidates.end(),
            [&refined](const Candidate& prior) {
                return std::hypot(refined.x - prior.x, refined.y - prior.y) <
                       0.70 * std::min(refined.radius, prior.radius);
            });
        if (duplicate == fittedCandidates.end()) fittedCandidates.push_back(refined);
    }
    std::sort(fittedCandidates.begin(), fittedCandidates.end(), [](const Candidate& left, const Candidate& right) {
        if (left.y != right.y) return left.y < right.y;
        return left.x < right.x;
    });
    if (fittedCandidates.size() > options.maximumCandidates)
        fittedCandidates.resize(options.maximumCandidates);
    if (progress) progress(1.0f);
    return fittedCandidates;
}

} // namespace

std::vector<Candidate> findUInt16EdgeCircles(FrameView frame,
                                             const UInt16EdgeDetectorOptions& options,
                                             const Cancel& cancelled,
                                             const Progress& progress) {
    return findUInt16EdgeCirclesImpl(frame, options, cancelled, progress);
}

} // namespace vg::balldetection
