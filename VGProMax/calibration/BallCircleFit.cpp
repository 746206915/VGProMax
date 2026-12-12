#include "BallCircleFit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <numeric>
#include <stdexcept>
#include <utility>

/*
Assumptions and score interpretation
-------------------------------------
ScoreMap stores row-major foreground probabilities in [0, 1] at source
coordinates (gx * step, gy * step). The 0.50 contour defines the shape. A
connected region must peak at 0.65 before it can support a circle. These are
working thresholds, not calibrated confidence values.

The expected projected radius is 85 px for a full-size frame, based on the
80-95 px raw-detector radii in the labeled projection. For smaller frames it
scales to 16% of the shorter dimension, with a 32 px lower bound. Accepted radii are 0.65-1.45 times
this estimate. The broad range allows modest magnification and segmentation
bias while rejecting implausible fits. Circles touching a frame edge are
omitted because their full boundary cannot be verified.

Fits use the component's full boundary. They require at least 45% angular
coverage and a radial RMS error below max(0.8 * step, 0.075 * expected radius).
The combined model/geometry score must be at least 0.15. These cutoffs are
prototype operating choices that require validation against representative labeled projections.

Circle fits use interpolated points on the 0.50 probability contour. Raw UInt16
values are used for local gradient-edge refinement after a probability-supported
fit exists. The returned candidate records whether refinement passed. The
returned score combines model response and geometric consistency. It is
uncalibrated and is not a probability.
Merged circles may remain one candidate or be rejected.
*/

namespace vg::calibration::ball {
namespace {

constexpr double probabilityCutoff = 0.50;
constexpr double minimumPeakProbability = 0.65;
constexpr double pi = 3.14159265358979323846;
constexpr std::array<std::pair<int, int>, 8> neighborOffsets{{
    {-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}
}};

struct Point {
    double x = 0.0;
    double y = 0.0;
};

struct Fit {
    double x = 0.0;
    double y = 0.0;
    double radius = 0.0;
    double rms = 0.0;
    double median = 0.0;
    double angularCoverage = 0.0;
};

struct Component {
    std::vector<std::size_t> cells;
    std::vector<Point> boundary;
    double peak = 0.0;
    bool touchesGridEdge = false;
};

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

std::uint32_t ceilDivide(std::uint32_t value, std::uint32_t divisor) {
    return value / divisor + (value % divisor != 0 ? 1u : 0u);
}

bool solve3x3(std::array<std::array<double, 4>, 3>& matrix, std::array<double, 3>& solution) {
    for (std::size_t column = 0; column < 3; ++column) {
        std::size_t pivot = column;
        for (std::size_t row = column + 1; row < 3; ++row) {
            if (std::abs(matrix[row][column]) > std::abs(matrix[pivot][column])) pivot = row;
        }
        const double pivotValue = matrix[pivot][column];
        if (!std::isfinite(pivotValue) || std::abs(pivotValue) < 1e-12) return false;
        if (pivot != column) std::swap(matrix[pivot], matrix[column]);

        const double divisor = matrix[column][column];
        for (std::size_t entry = column; entry < 4; ++entry) matrix[column][entry] /= divisor;
        for (std::size_t row = 0; row < 3; ++row) {
            if (row == column) continue;
            const double factor = matrix[row][column];
            for (std::size_t entry = column; entry < 4; ++entry)
                matrix[row][entry] -= factor * matrix[column][entry];
        }
    }
    for (std::size_t row = 0; row < 3; ++row) solution[row] = matrix[row][3];
    return true;
}

bool fitCircle(std::span<const Point> points, Fit& fit) {
    if (points.size() < 8) return false;
    double meanX = 0.0;
    double meanY = 0.0;
    for (const auto& point : points) {
        meanX += point.x;
        meanY += point.y;
    }
    meanX /= points.size();
    meanY /= points.size();

    // Centering coordinates keeps the algebraic least-squares solve stable for large images.
    std::array<std::array<double, 4>, 3> normal{};
    for (const auto& point : points) {
        const double x = point.x - meanX;
        const double y = point.y - meanY;
        const double squared = x * x + y * y;
        const std::array<double, 3> row{x, y, 1.0};
        for (std::size_t r = 0; r < 3; ++r) {
            for (std::size_t c = 0; c < 3; ++c) normal[r][c] += row[r] * row[c];
            normal[r][3] -= row[r] * squared;
        }
    }

    std::array<double, 3> parameters{};
    if (!solve3x3(normal, parameters)) return false;
    const double localX = -parameters[0] * 0.5;
    const double localY = -parameters[1] * 0.5;
    const double radiusSquared = localX * localX + localY * localY - parameters[2];
    if (!(radiusSquared > 0.0) || !std::isfinite(radiusSquared)) return false;

    const double centerX = meanX + localX;
    const double centerY = meanY + localY;
    const double radius = std::sqrt(radiusSquared);
    std::vector<double> residuals;
    residuals.reserve(points.size());
    std::array<bool, 24> angleBins{};
    for (const auto& point : points) {
        const double dx = point.x - centerX;
        const double dy = point.y - centerY;
        residuals.push_back(std::abs(std::hypot(dx, dy) - radius));
        double angle = std::atan2(dy, dx);
        if (angle < 0.0) angle += 2.0 * pi;
        const auto bin = static_cast<std::size_t>(angle * angleBins.size() / (2.0 * pi));
        angleBins[std::min(bin, angleBins.size() - 1)] = true;
    }
    const double squaredError = std::inner_product(residuals.begin(), residuals.end(), residuals.begin(), 0.0);
    std::nth_element(residuals.begin(), residuals.begin() + residuals.size() / 2, residuals.end());
    const auto coveredBins = std::count(angleBins.begin(), angleBins.end(), true);
    fit = {centerX, centerY, radius, std::sqrt(squaredError / points.size()),
           residuals[residuals.size() / 2], static_cast<double>(coveredBins) / angleBins.size()};
    return std::isfinite(fit.x) && std::isfinite(fit.y) && std::isfinite(fit.radius) &&
           std::isfinite(fit.rms) && std::isfinite(fit.median);
}

bool pixelAt(FrameView frame, double x, double y, double& value);
double probabilityAt(const ScoreMap& map, double x, double y);

double contourFraction(float first, float second, double cutoff) {
    const double difference = static_cast<double>(second) - first;
    if (std::abs(difference) < 1e-12) return 0.5;
    return std::clamp((cutoff - first) / difference, 0.0, 1.0);
}

void appendBoundary(std::vector<Point>& boundary, const ScoreMap& map,
                    std::uint32_t x0, std::uint32_t y0, std::uint32_t x1, std::uint32_t y1,
                    double cutoff) {
    const auto first = static_cast<std::size_t>(y0) * map.width + x0;
    const auto second = static_cast<std::size_t>(y1) * map.width + x1;
    const double fraction = contourFraction(map.scores[first], map.scores[second], cutoff);
    const double x = std::lerp(static_cast<double>(x0), static_cast<double>(x1), fraction) * map.step;
    const double y = std::lerp(static_cast<double>(y0), static_cast<double>(y1), fraction) * map.step;
    boundary.push_back({x, y});
}

std::vector<Component> connectedComponents(const ScoreMap& map, std::vector<std::int32_t>& componentAt,
                                           const Cancel& cancel, float cutoff = probabilityCutoff,
                                           std::span<const std::size_t> seeds = {}) {
    const auto count = static_cast<std::size_t>(map.width) * map.height;
    componentAt.assign(count, -1);
    std::vector<Component> components;
    std::vector<std::size_t> queue;
    queue.reserve(4096);

    const auto seedCount = seeds.empty() ? count : seeds.size();
    for (std::size_t seed = 0; seed < seedCount; ++seed) {
        if ((seed & 0x3fff) == 0 && isCancelled(cancel)) return {};
        const auto start = seeds.empty() ? seed : seeds[seed];
        if (componentAt[start] >= 0 || map.scores[start] < cutoff) continue;
            if (components.size() >= static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) return {};
            const auto id = static_cast<std::int32_t>(components.size());
            components.emplace_back();
            auto& component = components.back();
            queue.clear();
            queue.push_back(start);
            componentAt[start] = id;
            for (std::size_t cursor = 0; cursor < queue.size(); ++cursor) {
                if ((cursor & 0x3fff) == 0 && isCancelled(cancel)) return {};
                const auto cell = queue[cursor];
                component.cells.push_back(cell);
                component.peak = std::max(component.peak, static_cast<double>(map.scores[cell]));
                const auto cx = static_cast<std::uint32_t>(cell % map.width);
                const auto cy = static_cast<std::uint32_t>(cell / map.width);
                if (!cx || !cy || cx + 1 == map.width || cy + 1 == map.height)
                    component.touchesGridEdge = true;
                for (const auto [dx, dy] : neighborOffsets) {
                    const auto nx = static_cast<std::int64_t>(cx) + dx;
                    const auto ny = static_cast<std::int64_t>(cy) + dy;
                    if (nx < 0 || ny < 0 || nx >= map.width || ny >= map.height) continue;
                    const auto neighbor = static_cast<std::size_t>(ny) * map.width + static_cast<std::size_t>(nx);
                    if (componentAt[neighbor] >= 0 || map.scores[neighbor] < cutoff) continue;
                    componentAt[neighbor] = id;
                    queue.push_back(neighbor);
                }
            }
    }

    for (std::size_t id = 0; id < components.size(); ++id) {
        if (isCancelled(cancel)) return {};
        auto& component = components[id];
        if (component.touchesGridEdge) continue;
        const auto componentId = static_cast<std::int32_t>(id);
        for (std::size_t index = 0; index < component.cells.size(); ++index) {
            if ((index & 0x3fff) == 0 && isCancelled(cancel)) return {};
            const auto cell = component.cells[index];
            const auto x = static_cast<std::uint32_t>(cell % map.width);
            const auto y = static_cast<std::uint32_t>(cell / map.width);
            if (componentAt[cell - 1] != componentId)
                appendBoundary(component.boundary, map, x, y, x - 1, y, cutoff);
            if (componentAt[cell + 1] != componentId)
                appendBoundary(component.boundary, map, x, y, x + 1, y, cutoff);
            if (componentAt[cell - map.width] != componentId)
                appendBoundary(component.boundary, map, x, y, x, y - 1, cutoff);
            if (componentAt[cell + map.width] != componentId)
                appendBoundary(component.boundary, map, x, y, x, y + 1, cutoff);
        }
    }
    return components;
}

double probabilityAt(const ScoreMap& map, double x, double y) {
    const double gridX = x / map.step;
    const double gridY = y / map.step;
    const auto x0 = static_cast<std::uint32_t>(std::clamp(std::floor(gridX), 0.0, static_cast<double>(map.width - 1)));
    const auto y0 = static_cast<std::uint32_t>(std::clamp(std::floor(gridY), 0.0, static_cast<double>(map.height - 1)));
    const auto x1 = std::min(x0 + 1, map.width - 1);
    const auto y1 = std::min(y0 + 1, map.height - 1);
    const double fx = std::clamp(gridX - x0, 0.0, 1.0);
    const double fy = std::clamp(gridY - y0, 0.0, 1.0);
    const double top = std::lerp(map.scores[static_cast<std::size_t>(y0) * map.width + x0],
                                 map.scores[static_cast<std::size_t>(y0) * map.width + x1], fx);
    const double bottom = std::lerp(map.scores[static_cast<std::size_t>(y1) * map.width + x0],
                                    map.scores[static_cast<std::size_t>(y1) * map.width + x1], fx);
    return std::lerp(top, bottom, fy);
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

bool refineFromGray(FrameView frame, const ScoreMap& map, Fit& fit,
                    double& edgeRmsPx, double& edgeCoverage) {
    constexpr int angleCount = 96;
    constexpr double gradientThreshold = 24.0;
    constexpr double minimumEdgeCoverage = 0.66;
    constexpr double minimumPolarityAgreement = 0.68;
    constexpr double radialSampleStep = 0.5;
    const double searchRadius = std::clamp(
        std::max(static_cast<double>(map.step), fit.radius * 0.18), 3.0, 20.0);
    const int radialSteps = static_cast<int>(std::ceil(2.0 * searchRadius / radialSampleStep));
    const double radialStep = 2.0 * searchRadius / radialSteps;
    std::vector<Point> edgePoints;
    std::vector<double> polarities;
    std::vector<double> gradients(static_cast<std::size_t>(radialSteps + 1));
    edgePoints.reserve(angleCount);
    polarities.reserve(angleCount);

    for (int index = 0; index < angleCount; ++index) {
        const double angle = 2.0 * pi * index / angleCount;
        const double dx = std::cos(angle);
        const double dy = std::sin(angle);
        double strongest = 0.0;
        int strongestIndex = -1;
        double selectedRadius = fit.radius;
        double selectedGradient = 0.0;
        std::fill(gradients.begin(), gradients.end(), 0.0);
        for (int radialIndex = 0; radialIndex <= radialSteps; ++radialIndex) {
            const double offset = -searchRadius + radialStep * radialIndex;
            const double radius = fit.radius + offset;
            double inside = 0.0;
            double outside = 0.0;
            if (!pixelAt(frame, fit.x + (radius - 0.75) * dx, fit.y + (radius - 0.75) * dy, inside) ||
                !pixelAt(frame, fit.x + (radius + 0.75) * dx, fit.y + (radius + 0.75) * dy, outside)) continue;
            const double gradient = outside - inside;
            gradients[static_cast<std::size_t>(radialIndex)] = gradient;
            if (std::abs(gradient) > strongest) {
                strongest = std::abs(gradient);
                strongestIndex = radialIndex;
                selectedRadius = radius;
                selectedGradient = gradient;
            }
        }
        if (strongest >= gradientThreshold && strongestIndex >= 0) {
            if (strongestIndex > 0 && strongestIndex < radialSteps) {
                const auto magnitude = [&gradients](int sample) {
                    return std::abs(gradients[static_cast<std::size_t>(sample)]);
                };
                const double before = magnitude(strongestIndex - 1);
                const double current = magnitude(strongestIndex);
                const double after = magnitude(strongestIndex + 1);
                const double curvature = before - 2.0 * current + after;
                if (curvature < -1e-9) {
                    const double shift = std::clamp(0.5 * (before - after) / curvature, -1.0, 1.0);
                    selectedRadius += shift * radialStep;
                    selectedGradient = std::lerp(gradients[static_cast<std::size_t>(strongestIndex - 1)],
                        gradients[static_cast<std::size_t>(strongestIndex + 1)], (shift + 1.0) * 0.5);
                }
            }
            edgePoints.push_back({fit.x + selectedRadius * dx, fit.y + selectedRadius * dy});
            polarities.push_back(selectedGradient);
        }
    }
    if (edgePoints.size() < static_cast<std::size_t>(angleCount * minimumEdgeCoverage)) return false;
    const auto positive = static_cast<std::size_t>(
        std::count_if(polarities.begin(), polarities.end(), [](double value) { return value > 0.0; }));
    const auto consistent = std::max(positive, polarities.size() - positive);
    if (static_cast<double>(consistent) / polarities.size() < minimumPolarityAgreement) return false;

    const bool dominantPositive = positive * 2 >= polarities.size();
    std::vector<Point> inliers;
    inliers.reserve(edgePoints.size());
    for (std::size_t index = 0; index < edgePoints.size(); ++index)
        if ((polarities[index] > 0.0) == dominantPositive) inliers.push_back(edgePoints[index]);

    Fit refined;
    if (!fitCircle(inliers, refined)) return false;
    for (int iteration = 0; iteration < 5; ++iteration) {
        std::vector<double> residuals;
        residuals.reserve(inliers.size());
        for (const auto& point : inliers)
            residuals.push_back(std::abs(std::hypot(point.x - refined.x, point.y - refined.y) - refined.radius));
        auto orderedResiduals = residuals;
        const auto middle = orderedResiduals.begin() + orderedResiduals.size() / 2;
        std::nth_element(orderedResiduals.begin(), middle, orderedResiduals.end());
        const double median = *middle;
        for (auto& residual : orderedResiduals) residual = std::abs(residual - median);
        std::nth_element(orderedResiduals.begin(), middle, orderedResiduals.end());
        const double cutoff = std::max(0.75, median + 3.0 * 1.4826 * *middle);
        std::vector<Point> nextInliers;
        nextInliers.reserve(inliers.size());
        for (std::size_t index = 0; index < inliers.size(); ++index)
            if (residuals[index] <= cutoff) nextInliers.push_back(inliers[index]);
        if (nextInliers.size() < static_cast<std::size_t>(angleCount * minimumEdgeCoverage)) return false;
        if (nextInliers.size() == inliers.size()) break;
        inliers = std::move(nextInliers);
        if (!fitCircle(inliers, refined)) return false;
    }
    if (!fitCircle(inliers, refined) || refined.angularCoverage < 0.72 ||
        refined.rms > std::max(1.75, map.step * 0.45) ||
        std::hypot(refined.x - fit.x, refined.y - fit.y) > 20.0 ||
        std::abs(refined.radius - fit.radius) > searchRadius) return false;
    fit = refined;
    edgeRmsPx = refined.rms;
    edgeCoverage = static_cast<double>(inliers.size()) / angleCount;
    return true;
}


bool validFit(const Fit& fit, std::uint32_t width, std::uint32_t height,
              double minimumRadius, double maximumRadius, double maximumResidual,
              double minimumCoverage) {
    if (fit.radius < minimumRadius || fit.radius > maximumRadius ||
        fit.rms > maximumResidual || fit.angularCoverage < minimumCoverage) return false;
    return fit.x - fit.radius > 0.0 && fit.y - fit.radius > 0.0 &&
           fit.x + fit.radius < width - 1.0 && fit.y + fit.radius < height - 1.0;
}

double geometricScore(const ScoreMap& map, const Component& component, const Fit& fit,
                      double residualScale) {
    constexpr int samples = 48;
    double interiorSupport = 0.0;
    for (int index = 0; index < samples; ++index) {
        const double angle = 2.0 * pi * index / samples;
        interiorSupport += probabilityAt(map, fit.x + fit.radius * 0.72 * std::cos(angle),
                                         fit.y + fit.radius * 0.72 * std::sin(angle));
    }
    interiorSupport /= samples;
    const double peakSupport = std::clamp((component.peak - probabilityCutoff) /
                                          (1.0 - probabilityCutoff), 0.0, 1.0);
    const double geometrySupport = std::exp(-fit.rms / residualScale) * fit.angularCoverage;
    return std::clamp(peakSupport * interiorSupport * geometrySupport, 0.0, 1.0);
}

void appendGradientVoteCandidates(FrameView frame, const ScoreMap& map, const Component& component,
                                  double expectedRadius, double minimumRadius, double maximumRadius,
                                  double maximumResidual, double residualScale,
                                  std::vector<Candidate>& candidates, const Cancel& cancelled) {
    if (component.cells.size() < 256 || isCancelled(cancelled)) return;

    auto minGridX = map.width;
    auto maxGridX = 0u;
    auto minGridY = map.height;
    auto maxGridY = 0u;
    for (const auto cell : component.cells) {
        const auto x = static_cast<std::uint32_t>(cell % map.width);
        const auto y = static_cast<std::uint32_t>(cell / map.width);
        minGridX = std::min(minGridX, x);
        maxGridX = std::max(maxGridX, x);
        minGridY = std::min(minGridY, y);
        maxGridY = std::max(maxGridY, y);
    }

    constexpr std::uint32_t centerStep = 2;
    const auto left = minGridX * map.step > 32 ? minGridX * map.step - 32 : 1u;
    const auto top = minGridY * map.step > 32 ? minGridY * map.step - 32 : 1u;
    const auto right = std::min(frame.width - 2, (maxGridX + 1) * map.step + 32);
    const auto bottom = std::min(frame.height - 2, (maxGridY + 1) * map.step + 32);
    const auto firstCenterX = (left + centerStep - 1) / centerStep;
    const auto firstCenterY = (top + centerStep - 1) / centerStep;
    const auto gridWidth = right / centerStep - firstCenterX + 1;
    const auto gridHeight = bottom / centerStep - firstCenterY + 1;
    if (!gridWidth || !gridHeight || gridWidth > std::numeric_limits<std::size_t>::max() / gridHeight) return;

    struct Edge {
        double x = 0.0;
        double y = 0.0;
        double directionX = 0.0;
        double directionY = 0.0;
        double weight = 0.0;
    };
    std::vector<Edge> edges;
    for (std::uint32_t y = top; y <= bottom; ++y) {
        if (((y - top) & 31u) == 0 && isCancelled(cancelled)) return;
        for (std::uint32_t x = left; x <= right; ++x) {
            const auto index = static_cast<std::size_t>(y) * frame.width + x;
            const double gradientX = static_cast<double>(frame.pixels[index + 1]) - frame.pixels[index - 1];
            const double gradientY = static_cast<double>(frame.pixels[index + frame.width]) -
                                     frame.pixels[index - frame.width];
            const double magnitude = std::hypot(gradientX, gradientY);
            if (gradientX > 0.0 && magnitude >= 250.0) {
                edges.push_back({static_cast<double>(x), static_cast<double>(y),
                                 gradientX / magnitude,
                                 gradientY / magnitude,
                                 std::min(magnitude, 5000.0)});
            }
        }
    }
    if (edges.size() < 64) return;

    struct Vote {
        double weight = 0.0;
        double x = 0.0;
        double y = 0.0;
        double radius = 0.0;
    };
    std::vector<Vote> votes;
    std::vector<double> accumulator(static_cast<std::size_t>(gridWidth) * gridHeight);
    std::array<std::pair<double, std::size_t>, 8> topVotes{};
    constexpr double radiusStep = 2.0;
    const double firstRadius = std::max(minimumRadius, expectedRadius - 20.0);
    const double lastRadius = std::min(maximumRadius, expectedRadius + 20.0);
    for (double radius = firstRadius; radius <= lastRadius + 1e-6; radius += radiusStep) {
        if (isCancelled(cancelled)) return;
        std::fill(accumulator.begin(), accumulator.end(), 0.0);
        for (std::size_t edgeIndex = 0; edgeIndex < edges.size(); ++edgeIndex) {
            if ((edgeIndex & 0x3fffu) == 0 && isCancelled(cancelled)) return;
            const auto& edge = edges[edgeIndex];
            const double centerX = edge.x - radius * edge.directionX;
            const double centerY = edge.y - radius * edge.directionY;
            const auto gridX = static_cast<std::int64_t>(std::lround(centerX / centerStep)) - firstCenterX;
            const auto gridY = static_cast<std::int64_t>(std::lround(centerY / centerStep)) - firstCenterY;
            if (gridX < 0 || gridY < 0 || gridX >= gridWidth || gridY >= gridHeight) continue;
            accumulator[static_cast<std::size_t>(gridY) * gridWidth + static_cast<std::size_t>(gridX)] += edge.weight;
        }

        const double maximumVotes = *std::max_element(accumulator.begin(), accumulator.end());
        if (maximumVotes <= 0.0) continue;
        const double minimumVotes = maximumVotes * 0.78;
        topVotes.fill({0.0, 0});
        for (std::size_t index = 0; index < accumulator.size(); ++index) {
            const double weight = accumulator[index];
            if (weight < minimumVotes) continue;
            if (weight > topVotes.back().first) {
                topVotes.back() = {weight, index};
                for (std::size_t rank = topVotes.size() - 1; rank > 0 &&
                     topVotes[rank].first > topVotes[rank - 1].first; --rank)
                    std::swap(topVotes[rank], topVotes[rank - 1]);
            }
        }
        std::size_t keptAtRadius = 0;
        for (const auto& [weight, index] : topVotes) {
            if (weight <= 0.0 || weight < minimumVotes) break;
            const auto gridY = index / gridWidth;
            const auto gridX = index % gridWidth;
            const double centerX = static_cast<double>(firstCenterX + gridX) * centerStep;
            const double centerY = static_cast<double>(firstCenterY + gridY) * centerStep;
            if (std::any_of(votes.begin(), votes.end(), [&](const Vote& prior) {
                return std::hypot(centerX - prior.x, centerY - prior.y) < 24.0;
            })) continue;
            votes.push_back({weight, centerX, centerY, radius});
            if (++keptAtRadius == 2) break;
        }
    }
    std::sort(votes.begin(), votes.end(), [](const Vote& left, const Vote& right) {
        return left.weight > right.weight;
    });

    std::size_t attempted = 0;
    for (const auto& vote : votes) {
        if (attempted >= 16 || isCancelled(cancelled)) break;
        if (std::any_of(candidates.begin(), candidates.end(), [&](const Candidate& prior) {
            return std::hypot(vote.x - prior.x, vote.y - prior.y) < expectedRadius * 0.60;
        })) continue;
        ++attempted;
        Fit fit{vote.x, vote.y, vote.radius, 0.0, 0.0, 1.0};
        double edgeRmsPx = 0.0;
        double edgeCoverage = 0.0;
        if (!refineFromGray(frame, map, fit, edgeRmsPx, edgeCoverage) ||
            !validFit(fit, frame.width, frame.height, minimumRadius, maximumRadius,
                      maximumResidual, 0.45)) continue;
        const double score = geometricScore(map, component, fit, residualScale);
        if (score < 0.15) continue;
        candidates.push_back({fit.x, fit.y, fit.radius, score, edgeRmsPx, edgeCoverage, true});
    }
}

} // namespace

namespace {

std::vector<Candidate> findCirclesImpl(FrameView frame, const ScoreMap& scoreMap,
                                       const Cancel& cancelled) {
    try {
    std::size_t frameSize = 0;
    std::size_t scoreSize = 0;
    if (!frame.width || !frame.height || !scoreMap.width || !scoreMap.height || !scoreMap.step ||
        !checkedProduct(frame.width, frame.height, frameSize) || frame.pixels.size() < frameSize ||
        !checkedProduct(scoreMap.width, scoreMap.height, scoreSize) || scoreMap.scores.size() != scoreSize ||
        scoreMap.width != ceilDivide(frame.width, scoreMap.step) ||
        scoreMap.height != ceilDivide(frame.height, scoreMap.step)) return {};
    if (isCancelled(cancelled)) return {};
    for (std::size_t index = 0; index < scoreMap.scores.size(); ++index) {
        if ((index & 0x3fff) == 0 && isCancelled(cancelled)) return {};
        const float value = scoreMap.scores[index];
        if (!std::isfinite(value) || value < 0.0f || value > 1.0f) return {};
    }

    // A sphere with an approximately 85 px radius remains the expected target
    // for both full-resolution and genuinely smaller preview frames.
    const double expectedRadius = std::clamp(std::min(frame.width, frame.height) * 0.16, 32.0, 85.0);
    const double minimumRadius = expectedRadius * 0.65;
    const double maximumRadius = expectedRadius * 1.45;
    const double maximumResidual = std::max(scoreMap.step * 0.8, expectedRadius * 0.075);
    const double residualScale = std::max(2.0, scoreMap.step * 0.75);

    std::vector<std::int32_t> componentAt;
    const auto components = connectedComponents(scoreMap, componentAt, cancelled);
    if (isCancelled(cancelled) || components.empty()) return {};
    std::vector<Candidate> candidates;

    const auto addCandidate = [&](const Component& component, bool requireEdgeRefinement) {
        if (component.touchesGridEdge || component.peak < minimumPeakProbability ||
            component.boundary.size() < 8) return false;

        Fit fit;
        if (!fitCircle(component.boundary, fit) ||
            !validFit(fit, frame.width, frame.height, minimumRadius, maximumRadius,
                      maximumResidual, 0.45)) return false;
        const Fit segmentationFit = fit;
        double edgeRmsPx = 0.0;
        double edgeCoverage = 0.0;
        const bool edgeRefined = refineFromGray(frame, scoreMap, fit, edgeRmsPx, edgeCoverage);
        if (requireEdgeRefinement && !edgeRefined) return false;
        if (!edgeRefined) fit = segmentationFit;
        if (!validFit(fit, frame.width, frame.height, minimumRadius, maximumRadius,
                      maximumResidual, 0.45)) return false;
        const double score = geometricScore(scoreMap, component, fit, residualScale);
        if (score < 0.15) return false;

        const Candidate candidate{fit.x, fit.y, fit.radius, score,
                                  edgeRefined ? edgeRmsPx : 0.0,
                                  edgeRefined ? edgeCoverage : 0.0, edgeRefined};
        if (requireEdgeRefinement) {
            const auto duplicate = std::find_if(candidates.begin(), candidates.end(), [&](const Candidate& prior) {
                return std::hypot(fit.x - prior.x, fit.y - prior.y) <
                       0.5 * std::min(fit.radius, prior.radius);
            });
            if (duplicate != candidates.end()) {
                const bool improvedEdgeFit = !duplicate->edgeRefined || candidate.edgeRmsPx < duplicate->edgeRmsPx ||
                    (candidate.edgeRmsPx == duplicate->edgeRmsPx &&
                     (candidate.edgeCoverage > duplicate->edgeCoverage ||
                      (candidate.edgeCoverage == duplicate->edgeCoverage && candidate.score > duplicate->score)));
                if (improvedEdgeFit) *duplicate = candidate;
                return true;
            }
        }
        candidates.push_back(candidate);
        return true;
    };

    constexpr std::array<float, 9> recoveryThresholds{
        0.70f, 0.90f, 0.98f, 0.99f, 0.995f, 0.997f, 0.999f, 0.9995f, 0.9999f};
    std::vector<std::size_t> recoverySeeds;
    std::vector<const Component*> gradientVoteComponents;
    for (const auto& component : components) {
        if (isCancelled(cancelled)) return {};
        const bool hasBaseCandidate = addCandidate(component, false);
        const double componentArea = component.cells.size() * static_cast<double>(scoreMap.step) * scoreMap.step;
        if (component.peak < recoveryThresholds.front() || componentArea < minimumRadius * minimumRadius) continue;

        auto minX = scoreMap.width;
        auto maxX = 0u;
        auto minY = scoreMap.height;
        auto maxY = 0u;
        for (const auto cell : component.cells) {
            const auto x = static_cast<std::uint32_t>(cell % scoreMap.width);
            const auto y = static_cast<std::uint32_t>(cell / scoreMap.width);
            minX = std::min(minX, x);
            maxX = std::max(maxX, x);
            minY = std::min(minY, y);
            maxY = std::max(maxY, y);
        }
        const double extent = std::max(static_cast<double>(maxX - minX), static_cast<double>(maxY - minY)) *
                              scoreMap.step;
        if (component.touchesGridEdge || extent > 2.0 * maximumRadius) {
            recoverySeeds.insert(recoverySeeds.end(), component.cells.begin(), component.cells.end());
            gradientVoteComponents.push_back(&component);
        } else if (!hasBaseCandidate) {
            continue;
        }
    }

    for (const float cutoff : recoveryThresholds) {
        if (recoverySeeds.empty()) break;
        if (isCancelled(cancelled)) return {};
        const auto splitComponents = connectedComponents(scoreMap, componentAt, cancelled, cutoff, recoverySeeds);
        if (isCancelled(cancelled)) return {};
        for (const auto& component : splitComponents) {
            if (isCancelled(cancelled)) return {};
            addCandidate(component, true);
        }
    }

    for (const auto* component : gradientVoteComponents)
        appendGradientVoteCandidates(frame, scoreMap, *component, expectedRadius, minimumRadius,
                                     maximumRadius, maximumResidual, residualScale, candidates, cancelled);

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
        if (left.y != right.y) return left.y < right.y;
        return left.x < right.x;
    });
    return candidates;
    } catch (const std::bad_alloc&) {
        return {};
    } catch (const std::length_error&) {
        return {};
    }
}

} // namespace

std::vector<Candidate> findCircles(FrameView frame, const ScoreMap& scoreMap,
                                   const Cancel& cancelled) {
    return findCirclesImpl(frame, scoreMap, cancelled);
}

} // namespace vg::calibration::ball
