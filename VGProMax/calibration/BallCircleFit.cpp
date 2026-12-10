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

Fits also require at least 45% angular boundary coverage and a radial RMS error
below max(0.8 * step, 0.075 * expected radius). The combined model/geometry
score must be at least 0.15. These cutoffs are prototype operating choices
that require validation against representative labeled projections.

Circle fits use interpolated points on the 0.50 probability contour. Positive
labels can select distinct distance-transform peaks only within an already
model-supported component. A label is never returned as a center. Raw UInt16
values are used only for optional local gradient-edge refinement after a
probability-supported fit exists. The returned score combines model response
and geometric consistency. It is uncalibrated and is not a probability.
Merged circles without distinct model lobes and positive markers may remain one
candidate or be rejected.
*/

namespace vg::calibration::ball {
namespace {

constexpr double probabilityCutoff = 0.50;
constexpr double minimumPeakProbability = 0.65;
constexpr double pi = 3.14159265358979323846;
constexpr double diagonalWeight = 1.41421356237309504880;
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

struct Peak {
    std::size_t cell = 0;
    float distance = 0.0f;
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

bool fitCircleFromMarkerGray(FrameView frame, const ScoreMap& map, double markerX, double markerY,
                             double expectedRadius, Fit& fit) {
    const double minimumRadius = expectedRadius * 0.55;
    const double maximumRadius = expectedRadius * 1.65;
    const double searchStep = std::max(2.0, map.step * 0.5);
    constexpr int angleCount = 72;
    std::vector<Point> bestPoints;
    Fit bestFit;
    for (double radius = minimumRadius; radius <= maximumRadius; radius += searchStep) {
        std::vector<Point> edgePoints;
        edgePoints.reserve(angleCount);
        std::array<bool, 24> angleBins{};
        for (int index = 0; index < angleCount; ++index) {
            const double angle = 2.0 * pi * index / angleCount;
            const double dx = std::cos(angle);
            const double dy = std::sin(angle);
            const double interiorSupport = probabilityAt(
                map, markerX + radius * 0.72 * dx, markerY + radius * 0.72 * dy);
            if (interiorSupport < probabilityCutoff) continue;
            double bestGradient = 0.0;
            Point bestPoint;
            for (double offset = -searchStep; offset <= searchStep; offset += searchStep * 0.5) {
                double inside = 0.0;
                double outside = 0.0;
                const auto candidateRadius = radius + offset;
                if (!pixelAt(frame, markerX + (candidateRadius - 0.75) * dx,
                             markerY + (candidateRadius - 0.75) * dy, inside) ||
                    !pixelAt(frame, markerX + (candidateRadius + 0.75) * dx,
                             markerY + (candidateRadius + 0.75) * dy, outside)) continue;
                const double gradient = std::abs(outside - inside);
                if (gradient > bestGradient) {
                    bestGradient = gradient;
                    bestPoint = {markerX + candidateRadius * dx, markerY + candidateRadius * dy};
                }
            }
            if (bestGradient >= 12.0) {
                edgePoints.push_back(bestPoint);
                const auto bin = static_cast<std::size_t>(angle * angleBins.size() / (2.0 * pi));
                angleBins[std::min(bin, angleBins.size() - 1)] = true;
            }
        }
        const auto coveredBins = std::count(angleBins.begin(), angleBins.end(), true);
        if (edgePoints.size() < 20 || coveredBins < 5) continue;
        Fit candidate;
        if (!fitCircle(edgePoints, candidate) || candidate.radius < minimumRadius ||
            candidate.radius > maximumRadius || candidate.angularCoverage < 0.15 ||
            candidate.rms > std::max(10.0, expectedRadius * 0.16) ||
            std::hypot(candidate.x - markerX, candidate.y - markerY) > expectedRadius * 0.75)
            continue;
        const double support = candidate.angularCoverage - candidate.rms / expectedRadius * 0.25;
        const double bestSupport = bestPoints.empty()
            ? -std::numeric_limits<double>::infinity()
            : bestFit.angularCoverage - bestFit.rms / expectedRadius * 0.25;
        if (support > bestSupport) {
            bestFit = candidate;
            bestPoints = std::move(edgePoints);
        }
    }
    if (bestPoints.empty()) return false;
    fit = bestFit;
    return true;
}

double contourFraction(float first, float second) {
    const double difference = static_cast<double>(second) - first;
    if (std::abs(difference) < 1e-12) return 0.5;
    return std::clamp((probabilityCutoff - first) / difference, 0.0, 1.0);
}

void appendBoundary(std::vector<Point>& boundary, const ScoreMap& map,
                    std::uint32_t x0, std::uint32_t y0, std::uint32_t x1, std::uint32_t y1) {
    const auto first = static_cast<std::size_t>(y0) * map.width + x0;
    const auto second = static_cast<std::size_t>(y1) * map.width + x1;
    const double fraction = contourFraction(map.scores[first], map.scores[second]);
    const double x = std::lerp(static_cast<double>(x0), static_cast<double>(x1), fraction) * map.step;
    const double y = std::lerp(static_cast<double>(y0), static_cast<double>(y1), fraction) * map.step;
    boundary.push_back({x, y});
}

std::vector<Component> connectedComponents(const ScoreMap& map, std::vector<std::int32_t>& componentAt,
                                           const Cancel& cancel) {
    const auto count = static_cast<std::size_t>(map.width) * map.height;
    componentAt.assign(count, -1);
    std::vector<Component> components;
    std::vector<std::size_t> queue;
    queue.reserve(4096);

    for (std::uint32_t y = 0; y < map.height; ++y) {
        if (isCancelled(cancel)) return {};
        for (std::uint32_t x = 0; x < map.width; ++x) {
            const auto start = static_cast<std::size_t>(y) * map.width + x;
            if (componentAt[start] >= 0 || map.scores[start] < probabilityCutoff) continue;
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
                    if (componentAt[neighbor] >= 0 || map.scores[neighbor] < probabilityCutoff) continue;
                    componentAt[neighbor] = id;
                    queue.push_back(neighbor);
                }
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
            if (componentAt[cell - 1] != componentId) appendBoundary(component.boundary, map, x, y, x - 1, y);
            if (componentAt[cell + 1] != componentId) appendBoundary(component.boundary, map, x, y, x + 1, y);
            if (componentAt[cell - map.width] != componentId)
                appendBoundary(component.boundary, map, x, y, x, y - 1);
            if (componentAt[cell + map.width] != componentId)
                appendBoundary(component.boundary, map, x, y, x, y + 1);
        }
    }
    return components;
}

std::vector<float> distanceTransform(const ScoreMap& map, const std::vector<std::int32_t>& componentAt,
                                     const Cancel& cancel) {
    std::vector<float> distances(componentAt.size(), std::numeric_limits<float>::infinity());
    for (std::uint32_t y = 0; y < map.height; ++y) {
        if (isCancelled(cancel)) return {};
        for (std::uint32_t x = 0; x < map.width; ++x) {
            const auto cell = static_cast<std::size_t>(y) * map.width + x;
            const auto id = componentAt[cell];
            if (id < 0) continue;
            for (const auto [dx, dy] : neighborOffsets) {
                const auto nx = static_cast<std::int64_t>(x) + dx;
                const auto ny = static_cast<std::int64_t>(y) + dy;
                if (nx < 0 || ny < 0 || nx >= map.width || ny >= map.height ||
                    componentAt[static_cast<std::size_t>(ny) * map.width + static_cast<std::size_t>(nx)] != id) {
                    distances[cell] = 0.0f;
                    break;
                }
            }
        }
    }

    const auto relax = [&map, &componentAt, &distances](std::uint32_t x, std::uint32_t y,
                                                        std::uint32_t nx, std::uint32_t ny, float weight) {
        const auto cell = static_cast<std::size_t>(y) * map.width + x;
        const auto neighbor = static_cast<std::size_t>(ny) * map.width + nx;
        if (componentAt[neighbor] == componentAt[cell] && distances[neighbor] + weight < distances[cell])
            distances[cell] = distances[neighbor] + weight;
    };
    for (std::uint32_t y = 0; y < map.height; ++y) {
        if (isCancelled(cancel)) return {};
        for (std::uint32_t x = 0; x < map.width; ++x) {
            const auto cell = static_cast<std::size_t>(y) * map.width + x;
            if (componentAt[cell] < 0) continue;
            if (x) relax(x, y, x - 1, y, 1.0f);
            if (y) relax(x, y, x, y - 1, 1.0f);
            if (x && y) relax(x, y, x - 1, y - 1, static_cast<float>(diagonalWeight));
            if (x + 1 < map.width && y) relax(x, y, x + 1, y - 1, static_cast<float>(diagonalWeight));
        }
    }
    for (std::uint32_t y = map.height; y-- > 0;) {
        if (isCancelled(cancel)) return {};
        for (std::uint32_t x = map.width; x-- > 0;) {
            const auto cell = static_cast<std::size_t>(y) * map.width + x;
            if (componentAt[cell] < 0) continue;
            if (x + 1 < map.width) relax(x, y, x + 1, y, 1.0f);
            if (y + 1 < map.height) relax(x, y, x, y + 1, 1.0f);
            if (x + 1 < map.width && y + 1 < map.height)
                relax(x, y, x + 1, y + 1, static_cast<float>(diagonalWeight));
            if (x && y + 1 < map.height)
                relax(x, y, x - 1, y + 1, static_cast<float>(diagonalWeight));
        }
    }
    return distances;
}

std::vector<std::vector<Peak>> regionalPeaks(const ScoreMap& map,
                                             const std::vector<std::int32_t>& componentAt,
                                             const std::vector<float>& distances,
                                             double minimumSeparationCells,
                                             const Cancel& cancel) {
    const auto maximumId = componentAt.empty() ? -1 : *std::max_element(componentAt.begin(), componentAt.end());
    std::vector<std::vector<Peak>> result(maximumId < 0 ? 0u : static_cast<std::size_t>(maximumId) + 1);
    std::vector<Peak> rawPeaks;
    for (std::uint32_t y = 1; y + 1 < map.height; ++y) {
        if (isCancelled(cancel)) return {};
        for (std::uint32_t x = 1; x + 1 < map.width; ++x) {
            const auto cell = static_cast<std::size_t>(y) * map.width + x;
            const auto id = componentAt[cell];
            if (id < 0 || distances[cell] <= 0.0f) continue;
            bool maximum = true;
            for (const auto [dx, dy] : neighborOffsets) {
                const auto neighbor = static_cast<std::size_t>(static_cast<std::int64_t>(y) + dy) * map.width +
                                      static_cast<std::size_t>(static_cast<std::int64_t>(x) + dx);
                if (componentAt[neighbor] == id &&
                    (distances[neighbor] > distances[cell] ||
                     (distances[neighbor] == distances[cell] && neighbor < cell))) {
                    maximum = false;
                    break;
                }
            }
            if (maximum) rawPeaks.push_back({cell, distances[cell]});
        }
    }
    std::sort(rawPeaks.begin(), rawPeaks.end(), [](const Peak& left, const Peak& right) {
        if (left.distance != right.distance) return left.distance > right.distance;
        return left.cell < right.cell;
    });
    for (const auto& peak : rawPeaks) {
        const auto component = static_cast<std::size_t>(componentAt[peak.cell]);
        const double x = static_cast<double>(peak.cell % map.width);
        const double y = static_cast<double>(peak.cell / map.width);
        const bool separated = std::all_of(result[component].begin(), result[component].end(), [&](const Peak& kept) {
            const double keptX = static_cast<double>(kept.cell % map.width);
            const double keptY = static_cast<double>(kept.cell / map.width);
            return std::hypot(x - keptX, y - keptY) >= minimumSeparationCells;
        });
        if (separated) result[component].push_back(peak);
    }
    return result;
}

std::vector<std::size_t> labelMarkers(const ScoreMap& map, const Component& component,
                                      std::span<const Peak> peaks, std::span<const PointLabel> labels,
                                      double expectedRadius) {
    std::vector<std::size_t> selected;
    for (const auto& label : labels) {
        if (!label.foreground || label.x >= map.width * static_cast<std::uint64_t>(map.step) ||
            label.y >= map.height * static_cast<std::uint64_t>(map.step) || peaks.empty()) continue;
        const double gridX = static_cast<double>(label.x) / map.step;
        const double gridY = static_cast<double>(label.y) / map.step;
        const auto cellX = static_cast<std::uint32_t>(std::clamp(std::lround(gridX), 0l,
                                                                 static_cast<long>(map.width - 1)));
        const auto cellY = static_cast<std::uint32_t>(std::clamp(std::lround(gridY), 0l,
                                                                 static_cast<long>(map.height - 1)));
        const auto labelCell = static_cast<std::size_t>(cellY) * map.width + cellX;
        if (component.cells.empty()) continue;

        double nearest = std::numeric_limits<double>::infinity();
        std::size_t nearestPeak = peaks.size();
        for (std::size_t index = 0; index < peaks.size(); ++index) {
            const double peakX = static_cast<double>(peaks[index].cell % map.width);
            const double peakY = static_cast<double>(peaks[index].cell / map.width);
            const double separation = std::hypot((peakX - gridX) * map.step, (peakY - gridY) * map.step);
            if (separation <= expectedRadius * 1.25 && separation < nearest) {
                nearest = separation;
                nearestPeak = index;
            }
        }
        if (nearestPeak == peaks.size()) {
            // A label can select an existing lobe's strongest interior peak, but cannot create one.
            if (labelCell >= map.scores.size() || map.scores[labelCell] < probabilityCutoff) continue;
            continue;
        }
        if (std::find(selected.begin(), selected.end(), nearestPeak) == selected.end())
            selected.push_back(nearestPeak);
    }
    (void)component;
    return selected;
}

std::vector<std::vector<Point>> splitBoundary(const Component& component, const ScoreMap& map,
                                              std::span<const Peak> peaks,
                                              std::span<const std::size_t> selected) {
    std::vector<std::vector<Point>> partitions(selected.size());
    for (const auto& point : component.boundary) {
        std::size_t closest = 0;
        double closestDistance = std::numeric_limits<double>::infinity();
        for (std::size_t index = 0; index < selected.size(); ++index) {
            const auto cell = peaks[selected[index]].cell;
            const double peakX = static_cast<double>(cell % map.width) * map.step;
            const double peakY = static_cast<double>(cell / map.width) * map.step;
            const double distance = std::hypot(point.x - peakX, point.y - peakY);
            if (distance < closestDistance) {
                closestDistance = distance;
                closest = index;
            }
        }
        partitions[closest].push_back(point);
    }
    return partitions;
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

void refineFromGray(FrameView frame, const ScoreMap& map, Fit& fit) {
    constexpr int angleCount = 72;
    constexpr double gradientThreshold = 24.0;
    constexpr double minimumEdgeCoverage = 0.66;
    const double searchRadius = std::clamp(map.step * 0.45, 2.0, 5.0);
    const int radialSteps = std::max(1, static_cast<int>(std::ceil(searchRadius * 2.0)));
    std::vector<Point> edgePoints;
    std::vector<double> polarities;
    edgePoints.reserve(angleCount);
    polarities.reserve(angleCount);

    for (int index = 0; index < angleCount; ++index) {
        const double angle = 2.0 * pi * index / angleCount;
        const double dx = std::cos(angle);
        const double dy = std::sin(angle);
        double strongest = gradientThreshold;
        double selectedRadius = fit.radius;
        double selectedPolarity = 0.0;
        for (int radialIndex = 0; radialIndex <= radialSteps; ++radialIndex) {
            const double offset = -searchRadius + 2.0 * searchRadius * radialIndex / radialSteps;
            const double radius = fit.radius + offset;
            double inside = 0.0;
            double outside = 0.0;
            if (!pixelAt(frame, fit.x + (radius - 0.75) * dx, fit.y + (radius - 0.75) * dy, inside) ||
                !pixelAt(frame, fit.x + (radius + 0.75) * dx, fit.y + (radius + 0.75) * dy, outside)) continue;
            const double gradient = outside - inside;
            if (std::abs(gradient) > strongest) {
                strongest = std::abs(gradient);
                selectedRadius = radius;
                selectedPolarity = gradient;
            }
        }
        if (strongest > gradientThreshold) {
            edgePoints.push_back({fit.x + selectedRadius * dx, fit.y + selectedRadius * dy});
            polarities.push_back(selectedPolarity);
        }
    }
    if (edgePoints.size() < static_cast<std::size_t>(angleCount * minimumEdgeCoverage)) return;
    const auto positive = static_cast<std::size_t>(
        std::count_if(polarities.begin(), polarities.end(), [](double value) { return value > 0.0; }));
    const auto consistent = std::max(positive, polarities.size() - positive);
    if (static_cast<double>(consistent) / polarities.size() < 0.68) return;

    Fit refined;
    if (!fitCircle(edgePoints, refined) || refined.angularCoverage < 0.72 ||
        refined.rms > std::max(2.0, map.step * 0.35) ||
        std::hypot(refined.x - fit.x, refined.y - fit.y) > map.step * 0.6 ||
        std::abs(refined.radius - fit.radius) > map.step * 0.6) return;
    fit = refined;
}


std::vector<std::size_t> markerAssociatedPeaks(const ScoreMap& map, const Component& component,
                                               std::span<const Peak> peaks,
                                               std::span<const std::int32_t> componentAt,
                                               std::size_t componentIndex,
                                               std::span<const PointLabel> labels,
                                               double expectedRadius) {
    std::vector<std::size_t> selected;
    for (const auto& label : labels) {
        if (!label.foreground || label.x >= map.width * static_cast<std::uint64_t>(map.step) ||
            label.y >= map.height * static_cast<std::uint64_t>(map.step)) continue;
        const auto gx = static_cast<std::uint32_t>(std::min<std::uint64_t>(label.x / map.step, map.width - 1));
        const auto gy = static_cast<std::uint32_t>(std::min<std::uint64_t>(label.y / map.step, map.height - 1));
        const auto labelCell = static_cast<std::size_t>(gy) * map.width + gx;
        if (component.cells.empty() || peaks.empty()) continue;
        if (labelCell >= componentAt.size() ||
            componentAt[labelCell] != static_cast<std::int32_t>(componentIndex)) continue;

        double nearestDistance = std::numeric_limits<double>::infinity();
        std::size_t nearestPeak = peaks.size();
        for (std::size_t peakIndex = 0; peakIndex < peaks.size(); ++peakIndex) {
            const auto peakCell = peaks[peakIndex].cell;
            const double peakX = static_cast<double>(peakCell % map.width) * map.step;
            const double peakY = static_cast<double>(peakCell / map.width) * map.step;
            const double distance = std::hypot(peakX - label.x, peakY - label.y);
            if (distance < nearestDistance && distance <= expectedRadius * 1.25) {
                nearestDistance = distance;
                nearestPeak = peakIndex;
            }
        }
        if (nearestPeak < peaks.size() &&
            std::find(selected.begin(), selected.end(), nearestPeak) == selected.end())
            selected.push_back(nearestPeak);
    }
    return selected;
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

} // namespace

namespace {

std::vector<Candidate> findCirclesImpl(FrameView frame, const ScoreMap& scoreMap,
                                       std::span<const PointLabel> currentLabels,
                                       const Cancel& cancelled, bool markerHintsOnly) {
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
    const double minimumPeakSpacing = std::max(1.0, expectedRadius * 0.55 / scoreMap.step);
    const double maximumResidual = std::max(scoreMap.step * 0.8, expectedRadius * 0.075);
    const double residualScale = std::max(2.0, scoreMap.step * 0.75);

    std::vector<std::int32_t> componentAt;
    const auto components = connectedComponents(scoreMap, componentAt, cancelled);
    if (isCancelled(cancelled) || components.empty()) return {};
    const auto distances = distanceTransform(scoreMap, componentAt, cancelled);
    if (isCancelled(cancelled) || distances.size() != componentAt.size()) return {};
    const auto peaksByComponent = regionalPeaks(scoreMap, componentAt, distances,
                                                minimumPeakSpacing, cancelled);
    if (isCancelled(cancelled)) return {};

    std::vector<Candidate> candidates;
    for (std::size_t componentIndex = 0; componentIndex < components.size(); ++componentIndex) {
        if (isCancelled(cancelled)) return {};
        const auto& component = components[componentIndex];
        if (component.touchesGridEdge || component.peak < minimumPeakProbability ||
            component.boundary.size() < 8) continue;

        const auto markerPeakIndices = markerAssociatedPeaks(
            scoreMap, component, peaksByComponent[componentIndex], componentAt,
            componentIndex, currentLabels, expectedRadius);
        if (markerHintsOnly && !markerPeakIndices.empty()) {
            for (const auto peakIndex : markerPeakIndices) {
                const auto peakCell = peaksByComponent[componentIndex][peakIndex].cell;
                const double markerX = static_cast<double>(peakCell % scoreMap.width) * scoreMap.step;
                const double markerY = static_cast<double>(peakCell / scoreMap.width) * scoreMap.step;
                Fit fit;
                if (!fitCircleFromMarkerGray(frame, scoreMap, markerX, markerY, expectedRadius, fit) ||
                    !validFit(fit, frame.width, frame.height, expectedRadius * 0.55,
                              expectedRadius * 1.65, std::max(12.0, expectedRadius * 0.20), 0.25)) continue;
                const double support = geometricScore(scoreMap, component, fit, residualScale);
                candidates.push_back({fit.x, fit.y, fit.radius, support});
            }
            continue;
        }

        std::vector<std::size_t> markers;
        for (const auto& label : currentLabels) {
            if (!label.foreground || label.x >= frame.width || label.y >= frame.height) continue;
            const auto gx = static_cast<std::uint32_t>(std::min<std::uint64_t>(label.x / scoreMap.step, scoreMap.width - 1));
            const auto gy = static_cast<std::uint32_t>(std::min<std::uint64_t>(label.y / scoreMap.step, scoreMap.height - 1));
            const auto labelCell = static_cast<std::size_t>(gy) * scoreMap.width + gx;
            if (componentAt[labelCell] != static_cast<std::int32_t>(componentIndex)) continue;

            double nearestDistance = std::numeric_limits<double>::infinity();
            std::size_t nearestPeak = peaksByComponent[componentIndex].size();
            for (std::size_t peakIndex = 0; peakIndex < peaksByComponent[componentIndex].size(); ++peakIndex) {
                const auto peakCell = peaksByComponent[componentIndex][peakIndex].cell;
                const double peakX = static_cast<double>(peakCell % scoreMap.width) * scoreMap.step;
                const double peakY = static_cast<double>(peakCell / scoreMap.width) * scoreMap.step;
                const double separation = std::hypot(peakX - label.x, peakY - label.y);
                if (separation < nearestDistance && separation <= expectedRadius * 1.25) {
                    nearestDistance = separation;
                    nearestPeak = peakIndex;
                }
            }
            if (nearestPeak < peaksByComponent[componentIndex].size() &&
                std::find(markers.begin(), markers.end(), nearestPeak) == markers.end())
                markers.push_back(nearestPeak);
        }

        std::vector<std::vector<Point>> boundaryParts;
        if (markers.size() >= 2) {
            boundaryParts.resize(markers.size());
            for (std::size_t pointIndex = 0; pointIndex < component.boundary.size(); ++pointIndex) {
                if ((pointIndex & 0x3fff) == 0 && isCancelled(cancelled)) return {};
                const auto& point = component.boundary[pointIndex];
                std::size_t closest = 0;
                double closestDistance = std::numeric_limits<double>::infinity();
                for (std::size_t markerIndex = 0; markerIndex < markers.size(); ++markerIndex) {
                    const auto peakCell = peaksByComponent[componentIndex][markers[markerIndex]].cell;
                    const double peakX = static_cast<double>(peakCell % scoreMap.width) * scoreMap.step;
                    const double peakY = static_cast<double>(peakCell / scoreMap.width) * scoreMap.step;
                    const double distance = std::hypot(point.x - peakX, point.y - peakY);
                    if (distance < closestDistance) {
                        closestDistance = distance;
                        closest = markerIndex;
                    }
                }
                boundaryParts[closest].push_back(point);
            }
        } else {
            boundaryParts.push_back(component.boundary);
        }

        for (std::size_t boundaryIndex = 0; boundaryIndex < boundaryParts.size(); ++boundaryIndex) {
            if (isCancelled(cancelled)) return {};
            const auto& boundary = boundaryParts[boundaryIndex];
            const bool markerGuided = markers.size() >= (markerHintsOnly ? 1u : 2u);
            const double fitMinimumRadius = markerGuided ? expectedRadius * 0.55 : minimumRadius;
            const double fitMaximumRadius = markerGuided ? expectedRadius * 1.65 : maximumRadius;
            const double fitMaximumResidual = markerGuided ? maximumResidual * 2.0 : maximumResidual;
            Fit fit;
            bool fitted = fitCircle(boundary, fit) &&
                validFit(fit, frame.width, frame.height, fitMinimumRadius, fitMaximumRadius,
                         fitMaximumResidual, markerGuided ? 0.15 : 0.45);
            if (markerGuided) {
                const auto markerCell = peaksByComponent[componentIndex][markers[boundaryIndex]].cell;
                const double markerX = static_cast<double>(markerCell % scoreMap.width) * scoreMap.step;
                const double markerY = static_cast<double>(markerCell / scoreMap.width) * scoreMap.step;
                fitted = fitted && std::hypot(fit.x - markerX, fit.y - markerY) <= expectedRadius * 0.75;
                if (!fitted)
                    fitted = fitCircleFromMarkerGray(frame, scoreMap, markerX, markerY, expectedRadius, fit);
            }
            if (!fitted) continue;
            if (!markerGuided) refineFromGray(frame, scoreMap, fit);
            if (!validFit(fit, frame.width, frame.height, fitMinimumRadius, fitMaximumRadius,
                          fitMaximumResidual, markerGuided ? 0.15 : 0.45)) continue;
            if (markerGuided) {
                const auto markerCell = peaksByComponent[componentIndex][markers[boundaryIndex]].cell;
                const double markerX = static_cast<double>(markerCell % scoreMap.width) * scoreMap.step;
                const double markerY = static_cast<double>(markerCell / scoreMap.width) * scoreMap.step;
                if (std::hypot(fit.x - markerX, fit.y - markerY) > expectedRadius * 0.75) continue;
            }
            const double score = geometricScore(scoreMap, component, fit, residualScale);
            if (!markerGuided && score < 0.15) continue;
            candidates.push_back({fit.x, fit.y, fit.radius, score});
        }
    }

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
                                   std::span<const PointLabel> currentLabels,
                                   const Cancel& cancelled) {
    return findCirclesImpl(frame, scoreMap, currentLabels, cancelled, false);
}

std::vector<Candidate> findCirclesWithHints(FrameView frame, const ScoreMap& scoreMap,
                                            std::span<const PointLabel> centerHints,
                                            const Cancel& cancelled) {
    auto candidates = findCirclesImpl(frame, scoreMap, centerHints, cancelled, true);
    std::vector<bool> overlapping(candidates.size(), false);
    for (std::size_t first = 0; first < candidates.size(); ++first) {
        for (std::size_t second = first + 1; second < candidates.size(); ++second) {
            const double separation = std::hypot(candidates[first].x - candidates[second].x,
                                                 candidates[first].y - candidates[second].y);
            if (separation < candidates[first].radius + candidates[second].radius) {
                overlapping[first] = true;
                overlapping[second] = true;
            }
        }
    }
    std::vector<Candidate> isolated;
    isolated.reserve(candidates.size());
    for (std::size_t index = 0; index < candidates.size(); ++index)
        if (!overlapping[index]) isolated.push_back(candidates[index]);
    return isolated;
}

} // namespace vg::calibration::ball
