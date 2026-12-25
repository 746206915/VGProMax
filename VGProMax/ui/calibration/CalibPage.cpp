#include "CalibPage.h"
#include "../widgets/WheelNeutralEditors.h"

#include <QDoubleSpinBox>
#include <QComboBox>
#include <QFrame>
#include <QFormLayout>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QKeyEvent>
#include <QMessageBox>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStringList>
#include <QThread>
#include <QFont>
#include <QRectF>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <numeric>
#include <utility>



namespace {

bool isCancelled(const std::atomic_bool& cancelled) {
    return cancelled.load(std::memory_order_relaxed);
}

QImage makeDisplayImage(std::span<const std::uint16_t> pixels, int width, int height,
                        const std::function<bool()>& cancelled) {
    if (pixels.empty() || width <= 0 || height <= 0 || cancelled()) return {};

    try {
        // Estimate the display window from one dispersed sample per 4x4 block.
        constexpr std::uint32_t histogramSampleStep = 4;
        std::array<std::uint64_t, 65536> histogram{};
        std::uint64_t histogramSampleCount = 0;
        for (std::uint32_t y = 0; y < static_cast<std::uint32_t>(height);
             y += histogramSampleStep) {
            if ((y & 31u) == 0 && cancelled()) return {};
            const auto row = static_cast<std::size_t>(y) * width;
            const auto xOffset = (y / histogramSampleStep) % histogramSampleStep;
            for (std::uint32_t x = xOffset; x < static_cast<std::uint32_t>(width);
                 x += histogramSampleStep) {
                ++histogram[pixels[row + x]];
                ++histogramSampleCount;
            }
        }

        const auto percentileValue = [&histogram, histogramSampleCount](double percentile) {
            const auto target = static_cast<std::uint64_t>((histogramSampleCount - 1) * percentile);
            std::uint64_t sum = 0;
            for (std::size_t value = 0; value < histogram.size(); ++value) {
                sum += histogram[value];
                if (sum > target) return static_cast<int>(value);
            }
            return 65535;
        };

        const int low = percentileValue(0.005);
        const int high = std::max(low + 1, percentileValue(0.995));
        QImage image(width, height, QImage::Format_Grayscale16);
        if (image.isNull()) return {};
        const double scale = 65535.0 / (high - low);
        for (int y = 0; y < height; ++y) {
            if ((y & 31) == 0 && cancelled()) return {};
            auto* row = reinterpret_cast<std::uint16_t*>(image.scanLine(y));
            const auto source = static_cast<std::size_t>(y) * width;
            for (int x = 0; x < width; ++x) {
                const int value = pixels[source + x];
                row[x] = static_cast<std::uint16_t>(
                    std::clamp((value - low) * scale, 0.0, 65535.0));
            }
        }
        return image;
    } catch (...) {
        return {};
    }
}

bool validProjection(const vg::app::AppProjectionInput::Ptr& projection) {
    return projection && projection->type() == RawScalarType::UInt16 &&
        projection->width() > 0 && projection->height() > 0 && projection->depth() > 0 &&
        projection->width() <= static_cast<std::uint32_t>(std::numeric_limits<int>::max()) &&
        projection->height() <= static_cast<std::uint32_t>(std::numeric_limits<int>::max()) &&
        projection->depth() <= static_cast<std::uint32_t>(std::numeric_limits<int>::max());
}

template <typename SpinBox>
vg::ui::WheelNeutralEditor<SpinBox>* makeWheelNeutralSpinBox(QWidget* parent) {
    auto* editor = new vg::ui::WheelNeutralEditor<SpinBox>(parent);
    editor->setButtonSymbols(QAbstractSpinBox::NoButtons);
    return editor;
}

std::span<const std::uint16_t> framePixels(const vg::app::AppProjectionInput::Ptr& projection,
                                         std::uint32_t frame, std::span<const std::uint16_t> pixels) {
    if (!validProjection(projection) || frame >= projection->depth()) return {};
    const auto width = projection->width();
    const auto height = projection->height();
    const auto frameSize = static_cast<std::size_t>(width) * height;
    const auto start = static_cast<std::size_t>(frame) * frameSize;
    if (frameSize > pixels.size() || start > pixels.size() - frameSize) return {};
    return pixels.subspan(start, frameSize);
}

bool candidateUsable(const BallDetectionForestCandidate& candidate) {
    constexpr double minimumQuality = 0.001;
    constexpr double maximumEdgeFitRmsPx = 3.5;
    return candidate.status != BALL_DETECTION_CANDIDATE_TRUNCATED &&
        std::isfinite(candidate.x) && std::isfinite(candidate.y) &&
        std::isfinite(candidate.radius) && candidate.radius > 0.0 &&
        std::isfinite(candidate.quality) && candidate.quality > minimumQuality &&
        std::isfinite(candidate.fitRmsOverRadius) && candidate.fitRmsOverRadius >= 0.0 &&
        candidate.fitRmsOverRadius * candidate.radius <= maximumEdgeFitRmsPx;
}

bool candidateInsideRoi(const BallDetectionForestCandidate& candidate, const QRect& roi) {
    return candidate.x >= roi.left() && candidate.x < roi.left() + roi.width() &&
           candidate.y >= roi.top() && candidate.y < roi.top() + roi.height();
}

std::vector<BallDetectionForestCandidate> filterCalibrationCandidates(
    const std::vector<BallDetectionForestCandidate>& candidates, const QRect& roi,
    double minimumRadius, double maximumRadius) {
    std::vector<BallDetectionForestCandidate> filtered;
    filtered.reserve(candidates.size());
    for (const auto& candidate : candidates) {
        if (!candidateUsable(candidate) || !candidateInsideRoi(candidate, roi) ||
            !std::isfinite(candidate.radius) || candidate.radius < minimumRadius ||
            candidate.radius > maximumRadius) continue;
        filtered.push_back(candidate);
    }
    std::sort(filtered.begin(), filtered.end(),
        [](const BallDetectionForestCandidate& left, const BallDetectionForestCandidate& right) {
            return left.y < right.y;
        });
    return filtered;
}

using CandidateTrack = std::vector<std::pair<std::uint32_t, BallDetectionForestCandidate>>;

std::vector<int> minimumCostAssignment(const std::vector<std::vector<double>>& costs) {
    const std::size_t rows = costs.size();
    if (rows == 0) return {};
    const std::size_t columns = costs.front().size();
    std::vector<double> rowPotential(rows + 1, 0.0);
    std::vector<double> columnPotential(columns + 1, 0.0);
    std::vector<int> matchedRow(columns + 1, 0);
    std::vector<int> previousColumn(columns + 1, 0);

    for (std::size_t row = 1; row <= rows; ++row) {
        matchedRow[0] = static_cast<int>(row);
        std::size_t currentColumn = 0;
        std::vector<double> minimum(columns + 1, std::numeric_limits<double>::infinity());
        std::vector<bool> visited(columns + 1, false);
        do {
            visited[currentColumn] = true;
            const int currentRow = matchedRow[currentColumn];
            double delta = std::numeric_limits<double>::infinity();
            std::size_t nextColumn = 0;
            for (std::size_t column = 1; column <= columns; ++column) {
                if (visited[column]) continue;
                const double reduced = costs[static_cast<std::size_t>(currentRow - 1)][column - 1] -
                    rowPotential[static_cast<std::size_t>(currentRow)] - columnPotential[column];
                if (reduced < minimum[column]) {
                    minimum[column] = reduced;
                    previousColumn[column] = static_cast<int>(currentColumn);
                }
                if (minimum[column] < delta) {
                    delta = minimum[column];
                    nextColumn = column;
                }
            }
            for (std::size_t column = 0; column <= columns; ++column) {
                if (visited[column]) {
                    rowPotential[static_cast<std::size_t>(matchedRow[column])] += delta;
                    columnPotential[column] -= delta;
                } else {
                    minimum[column] -= delta;
                }
            }
            currentColumn = nextColumn;
        } while (matchedRow[currentColumn] != 0);

        do {
            const std::size_t nextColumn = static_cast<std::size_t>(previousColumn[currentColumn]);
            matchedRow[currentColumn] = matchedRow[nextColumn];
            currentColumn = nextColumn;
        } while (currentColumn != 0);
    }

    std::vector<int> assignment(rows, -1);
    for (std::size_t column = 1; column <= columns; ++column)
        if (matchedRow[column] > 0)
            assignment[static_cast<std::size_t>(matchedRow[column] - 1)] = static_cast<int>(column - 1);
    return assignment;
}

struct TrackedTargetSamples {
    std::vector<CalibCenterSample> samples;
    std::array<std::uint32_t, CALIB_MAX_TARGETS> targetSampleCounts{};
    std::vector<std::vector<std::optional<BallDetectionForestCandidate>>> assignments;
    std::size_t anchorFrame = 0;
    std::size_t completeFrames = 0;
    std::size_t incompleteFrames = 0;
    std::size_t framesWithSamples = 0;
    std::size_t visibleTargetCount = 0;
};

TrackedTargetSamples trackSelectedTargets(
    const std::vector<std::vector<BallDetectionForestCandidate>>& orderedFrames,
    const std::vector<bool>& evaluatedFrames, const QVector<int>& selectedTargetIndices) {
    TrackedTargetSamples output;
    if (selectedTargetIndices.isEmpty() || orderedFrames.size() != evaluatedFrames.size()) return output;

    const int lastSelectedIndex = selectedTargetIndices.back();
    std::size_t anchorFrame = orderedFrames.size();
    for (std::size_t frame = 0; frame < orderedFrames.size(); ++frame) {
        if (evaluatedFrames[frame] &&
            orderedFrames[frame].size() > static_cast<std::size_t>(lastSelectedIndex)) {
            anchorFrame = frame;
            break;
        }
    }
    if (anchorFrame == orderedFrames.size()) return output;
    output.anchorFrame = anchorFrame;

    std::vector<CandidateTrack> tracks(static_cast<std::size_t>(selectedTargetIndices.size()));
    std::vector<std::vector<std::optional<BallDetectionForestCandidate>>> assignments(
        orderedFrames.size(), std::vector<std::optional<BallDetectionForestCandidate>>(tracks.size()));
    for (std::size_t target = 0; target < tracks.size(); ++target) {
        const auto rank = static_cast<std::size_t>(selectedTargetIndices.at(static_cast<int>(target)));
        tracks[target].push_back({static_cast<std::uint32_t>(anchorFrame), orderedFrames[anchorFrame][rank]});
        assignments[anchorFrame][target] = orderedFrames[anchorFrame][rank];
    }

    for (std::size_t frame = anchorFrame + 1; frame < orderedFrames.size(); ++frame) {
        if (!evaluatedFrames[frame]) continue;
        const auto& candidates = orderedFrames[frame];
        const std::size_t trackCount = tracks.size();
        std::vector<std::vector<double>> costs(
            trackCount, std::vector<double>(candidates.size() + trackCount, 1.0));
        std::vector<bool> active(trackCount, false);
        for (std::size_t trackIndex = 0; trackIndex < trackCount; ++trackIndex) {
            const auto& track = tracks[trackIndex];
            const auto& [lastFrame, last] = track.back();
            const std::size_t gap = frame - lastFrame;
            if (gap > 8) {
                std::fill_n(costs[trackIndex].begin(), candidates.size(), 2.0);
                continue;
            }
            active[trackIndex] = true;
            double predictedX = last.x;
            double predictedY = last.y;
            double gate = 0.0;
            if (track.size() > 1) {
                const auto& [previousFrame, previous] = track[track.size() - 2];
                const double timeStep = static_cast<double>(lastFrame - previousFrame);
                predictedX += (last.x - previous.x) * static_cast<double>(gap) / timeStep;
                predictedY += (last.y - previous.y) * static_cast<double>(gap) / timeStep;
                gate = std::min(55.0, 10.0 + 1.5 * static_cast<double>(gap * gap));
            } else {
                gate = std::min(92.0, 25.0 * static_cast<double>(gap));
            }
            const double squaredGate = gate * gate;
            for (std::size_t candidate = 0; candidate < candidates.size(); ++candidate) {
                const double dx = candidates[candidate].x - predictedX;
                const double dy = candidates[candidate].y - predictedY;
                costs[trackIndex][candidate] = (dx * dx + dy * dy) / squaredGate;
            }
        }

        const auto assignment = minimumCostAssignment(costs);
        for (std::size_t trackIndex = 0; trackIndex < trackCount; ++trackIndex) {
            if (!active[trackIndex]) continue;
            const int assigned = assignment[trackIndex];
            if (assigned < 0 || static_cast<std::size_t>(assigned) >= candidates.size() ||
                costs[trackIndex][static_cast<std::size_t>(assigned)] >= 1.0) continue;
            const auto& candidate = candidates[static_cast<std::size_t>(assigned)];
            tracks[trackIndex].push_back({static_cast<std::uint32_t>(frame), candidate});
            assignments[frame][trackIndex] = candidate;
        }
    }

    for (std::size_t frame = anchorFrame; frame < orderedFrames.size(); ++frame) {
        if (!evaluatedFrames[frame]) continue;
        bool complete = true;
        for (const auto& target : assignments[frame])
            if (!target) complete = false;
        if (!complete) {
            ++output.incompleteFrames;
            continue;
        }
        ++output.completeFrames;
        for (std::size_t target = 0; target < tracks.size(); ++target) {
            const auto& candidate = *assignments[frame][target];
            output.samples.push_back({static_cast<std::uint32_t>(frame),
                static_cast<std::uint32_t>(selectedTargetIndices[static_cast<int>(target)]),
                candidate.x, candidate.y});
            ++output.targetSampleCounts[static_cast<std::size_t>(selectedTargetIndices[static_cast<int>(target)])];
        }
    }
    output.framesWithSamples = output.completeFrames;
    output.visibleTargetCount = tracks.size();
    return output;
}

struct HarmonicTrackFit {
    std::array<double, 8> coefficients{};
    std::vector<std::array<double, 2>> predictedCenters;
    std::vector<double> residuals;
    double denominatorAmplitude = std::numeric_limits<double>::infinity();
    double meanY = 0.0;
    bool valid = false;
};

bool solveEightByEight(std::array<std::array<double, 9>, 8>& matrix,
                       std::array<double, 8>& solution) {
    for (std::size_t column = 0; column < 8; ++column) {
        std::size_t pivot = column;
        for (std::size_t row = column + 1; row < 8; ++row)
            if (std::abs(matrix[row][column]) > std::abs(matrix[pivot][column])) pivot = row;
        if (std::abs(matrix[pivot][column]) < 1.0e-14) return false;
        if (pivot != column) std::swap(matrix[pivot], matrix[column]);
        const double diagonal = matrix[column][column];
        for (std::size_t item = column; item < 9; ++item) matrix[column][item] /= diagonal;
        for (std::size_t row = 0; row < 8; ++row) {
            if (row == column) continue;
            const double factor = matrix[row][column];
            for (std::size_t item = column; item < 9; ++item)
                matrix[row][item] -= factor * matrix[column][item];
        }
    }
    for (std::size_t index = 0; index < 8; ++index) solution[index] = matrix[index][8];
    return true;
}

HarmonicTrackFit fitCandidateTrack(const CandidateTrack& track, std::size_t frameCount) {
    HarmonicTrackFit fit;
    if (track.size() < 8 || frameCount == 0) return fit;

    constexpr double center = 1535.5;
    constexpr double scale = 1536.0;
    constexpr double tau = 6.2831853071795864769;
    std::array<std::array<double, 9>, 8> normal{};
    for (const auto& [frame, candidate] : track) {
        const double angle = static_cast<double>(frame) * tau /
            static_cast<double>(frameCount);
        const double cosine = std::cos(angle);
        const double sine = std::sin(angle);
        const double x = (candidate.x - center) / scale;
        const double y = (candidate.y - center) / scale;
        const std::array<double, 8> xRow{1.0, cosine, sine, 0.0, 0.0, 0.0,
                                        -x * cosine, -x * sine};
        const std::array<double, 8> yRow{0.0, 0.0, 0.0, 1.0, cosine, sine,
                                        -y * cosine, -y * sine};
        for (std::size_t row = 0; row < 8; ++row) {
            for (std::size_t column = 0; column < 8; ++column) {
                normal[row][column] += xRow[row] * xRow[column] + yRow[row] * yRow[column];
            }
            normal[row][8] += xRow[row] * x + yRow[row] * y;
        }
    }
    if (!solveEightByEight(normal, fit.coefficients)) return fit;
    fit.denominatorAmplitude = std::hypot(fit.coefficients[6], fit.coefficients[7]);
    fit.predictedCenters.resize(frameCount);
    fit.residuals.reserve(track.size());
    for (std::size_t frame = 0; frame < fit.predictedCenters.size(); ++frame) {
        const double angle = static_cast<double>(frame) * tau / static_cast<double>(frameCount);
        const double cosine = std::cos(angle);
        const double sine = std::sin(angle);
        const double denominator = 1.0 + fit.coefficients[6] * cosine + fit.coefficients[7] * sine;
        if (!std::isfinite(denominator) || std::abs(denominator) < 1.0e-8) return HarmonicTrackFit{};
        fit.predictedCenters[frame] = {
            ((fit.coefficients[0] + fit.coefficients[1] * cosine + fit.coefficients[2] * sine) /
                denominator) * scale + center,
            ((fit.coefficients[3] + fit.coefficients[4] * cosine + fit.coefficients[5] * sine) /
                denominator) * scale + center};
        if (!std::isfinite(fit.predictedCenters[frame][0]) ||
            !std::isfinite(fit.predictedCenters[frame][1])) return HarmonicTrackFit{};
        fit.meanY += fit.predictedCenters[frame][1] / static_cast<double>(fit.predictedCenters.size());
    }
    for (const auto& [frame, candidate] : track) {
        const double dx = fit.predictedCenters[frame][0] - candidate.x;
        const double dy = fit.predictedCenters[frame][1] - candidate.y;
        fit.residuals.push_back(std::hypot(dx, dy));
    }
    fit.valid = true;
    return fit;
}

double medianValue(std::vector<double> values) {
    if (values.empty()) return std::numeric_limits<double>::infinity();
    const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), middle, values.end());
    const double upper = *middle;
    if ((values.size() & 1u) != 0u) return upper;
    const auto lower = std::max_element(values.begin(), middle);
    return (upper + *lower) * 0.5;
}

bool tracksOverlapFrames(const CandidateTrack& left, const CandidateTrack& right) {
    std::size_t leftIndex = 0;
    std::size_t rightIndex = 0;
    while (leftIndex < left.size() && rightIndex < right.size()) {
        if (left[leftIndex].first == right[rightIndex].first) return true;
        if (left[leftIndex].first < right[rightIndex].first) ++leftIndex;
        else ++rightIndex;
    }
    return false;
}

std::vector<CandidateTrack> mergeCandidateTrackFragments(std::vector<CandidateTrack> tracks,
                                                         std::size_t frameCount) {
    std::erase_if(tracks, [](const CandidateTrack& track) { return track.size() < 8; });
    bool changed = true;
    while (changed) {
        changed = false;
        std::vector<std::size_t> order(tracks.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&tracks](std::size_t left, std::size_t right) {
            return tracks[left].size() > tracks[right].size();
        });
        for (const std::size_t baseIndex : order) {
            const auto& base = tracks[baseIndex];
            if (base.size() < 31) break;
            const auto fit = fitCandidateTrack(base, frameCount);
            if (!fit.valid || fit.denominatorAmplitude > 0.6 || medianValue(fit.residuals) > 2.5) continue;
            for (const std::size_t otherIndex : order) {
                if (otherIndex == baseIndex || tracksOverlapFrames(base, tracks[otherIndex])) continue;
                std::vector<double> errors;
                errors.reserve(tracks[otherIndex].size());
                for (const auto& [frame, candidate] : tracks[otherIndex])
                    errors.push_back(std::hypot(fit.predictedCenters[frame][0] - candidate.x,
                                                fit.predictedCenters[frame][1] - candidate.y));
                const auto maximum = errors.empty() ? std::numeric_limits<double>::infinity()
                    : *std::max_element(errors.begin(), errors.end());
                if (medianValue(errors) >= 6.0 || maximum >= 14.0) continue;

                CandidateTrack merged = base;
                merged.insert(merged.end(), tracks[otherIndex].begin(), tracks[otherIndex].end());
                std::sort(merged.begin(), merged.end(), [](const auto& left, const auto& right) {
                    return left.first < right.first;
                });
                const auto highIndex = std::max(baseIndex, otherIndex);
                const auto lowIndex = std::min(baseIndex, otherIndex);
                tracks.erase(tracks.begin() + static_cast<std::ptrdiff_t>(highIndex));
                tracks.erase(tracks.begin() + static_cast<std::ptrdiff_t>(lowIndex));
                tracks.push_back(std::move(merged));
                changed = true;
                break;
            }
            if (changed) break;
        }
    }

    std::vector<std::pair<double, CandidateTrack>> ranked;
    ranked.reserve(tracks.size());
    for (auto& track : tracks) {
        const auto fit = fitCandidateTrack(track, frameCount);
        double meanY = 0.0;
        if (fit.valid && track.size() >= 30 && fit.denominatorAmplitude < 0.6) {
            meanY = fit.meanY;
        } else {
            for (const auto& [frame, candidate] : track) {
                (void)frame;
                meanY += candidate.y / static_cast<double>(track.size());
            }
        }
        ranked.emplace_back(meanY, std::move(track));
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& left, const auto& right) {
        return left.first < right.first;
    });
    tracks.clear();
    tracks.reserve(ranked.size());
    for (auto& item : ranked) tracks.push_back(std::move(item.second));
    return tracks;
}

TrackedTargetSamples trackVisibleTargets(
    const std::vector<std::vector<BallDetectionForestCandidate>>& orderedFrames,
    const std::vector<bool>& evaluatedFrames, std::size_t targetCount,
    const QVector<int>& selectedTargetIndices, bool requireCompleteSelectedFrames,
    std::size_t frameStride = 1) {
    TrackedTargetSamples output;
    if (orderedFrames.size() != evaluatedFrames.size() || selectedTargetIndices.isEmpty() ||
        targetCount > CALIB_MAX_TARGETS) return output;
    output.targetSampleCounts.fill(0);

    bool allTargetsSelected = static_cast<std::size_t>(selectedTargetIndices.size()) == targetCount;
    for (std::size_t target = 0; allTargetsSelected && target < targetCount; ++target)
        allTargetsSelected = selectedTargetIndices.at(static_cast<int>(target)) == static_cast<int>(target);
    bool allTargetRanksVisible = allTargetsSelected;
    for (std::size_t frame = 0; allTargetRanksVisible && frame < orderedFrames.size(); ++frame)
        if (evaluatedFrames[frame] && orderedFrames[frame].size() < targetCount)
            allTargetRanksVisible = false;
    if (allTargetRanksVisible) {
        output.visibleTargetCount = targetCount;
        for (std::size_t frame = 0; frame < orderedFrames.size(); ++frame) {
            if (!evaluatedFrames[frame]) continue;
            ++output.framesWithSamples;
            ++output.completeFrames;
            for (std::size_t target = 0; target < targetCount; ++target) {
                const auto& candidate = orderedFrames[frame][target];
                output.samples.push_back({static_cast<std::uint32_t>(frame),
                    static_cast<std::uint32_t>(target), candidate.x, candidate.y});
                ++output.targetSampleCounts[target];
            }
        }
        return output;
    }

    std::vector<CandidateTrack> tracks;
    const std::size_t activeWindow = 8 * std::max<std::size_t>(1, frameStride);
    for (std::size_t frame = 0; frame < orderedFrames.size(); ++frame) {
        if (!evaluatedFrames[frame]) continue;
        const auto& candidates = orderedFrames[frame];
        std::vector<std::size_t> activeTrackIndices;
        for (std::size_t track = 0; track < tracks.size(); ++track)
            if (frame - tracks[track].back().first <= activeWindow) activeTrackIndices.push_back(track);

        std::vector<std::vector<double>> costs(activeTrackIndices.size(),
            std::vector<double>(candidates.size() + activeTrackIndices.size(), 1.0));
        for (std::size_t activeIndex = 0; activeIndex < activeTrackIndices.size(); ++activeIndex) {
            const auto& track = tracks[activeTrackIndices[activeIndex]];
            const auto& [lastFrame, last] = track.back();
            const std::size_t gap = frame - lastFrame;
            double predictedX = last.x;
            double predictedY = last.y;
            double gate = 0.0;
            if (track.size() > 1) {
                const auto& [previousFrame, previous] = track[track.size() - 2];
                const double timeStep = static_cast<double>(lastFrame - previousFrame);
                predictedX += (last.x - previous.x) * static_cast<double>(gap) / timeStep;
                predictedY += (last.y - previous.y) * static_cast<double>(gap) / timeStep;
                gate = std::min(55.0, 10.0 + 1.5 * static_cast<double>(gap * gap));
            } else {
                gate = std::min(92.0, 25.0 * static_cast<double>(gap));
            }
            const double squaredGate = gate * gate;
            for (std::size_t candidate = 0; candidate < candidates.size(); ++candidate) {
                const double dx = candidates[candidate].x - predictedX;
                const double dy = candidates[candidate].y - predictedY;
                costs[activeIndex][candidate] = (dx * dx + dy * dy) / squaredGate;
            }
        }

        const auto assignment = minimumCostAssignment(costs);
        std::vector<bool> used(candidates.size(), false);
        for (std::size_t activeIndex = 0; activeIndex < activeTrackIndices.size(); ++activeIndex) {
            const int assigned = assignment[activeIndex];
            if (assigned < 0 || static_cast<std::size_t>(assigned) >= candidates.size() ||
                costs[activeIndex][static_cast<std::size_t>(assigned)] >= 1.0) continue;
            const auto candidateIndex = static_cast<std::size_t>(assigned);
            tracks[activeTrackIndices[activeIndex]].push_back({static_cast<std::uint32_t>(frame),
                candidates[candidateIndex]});
            used[candidateIndex] = true;
        }
        for (std::size_t candidate = 0; candidate < candidates.size(); ++candidate) {
            if (used[candidate]) continue;
            tracks.push_back({{static_cast<std::uint32_t>(frame), candidates[candidate]}});
        }
    }

    tracks = mergeCandidateTrackFragments(std::move(tracks), orderedFrames.size());
    const std::size_t trackCount = std::min(targetCount, tracks.size());
    output.visibleTargetCount = trackCount;
    output.assignments.resize(orderedFrames.size());
    for (std::size_t frame = 0; frame < orderedFrames.size(); ++frame)
        output.assignments[frame].resize(trackCount);
    for (std::size_t target = 0; target < trackCount; ++target) {
        for (const auto& [frame, candidate] : tracks[target])
            output.assignments[frame][target] = candidate;
    }

    std::vector<bool> selected(targetCount, false);
    for (const int index : selectedTargetIndices)
        if (index >= 0 && static_cast<std::size_t>(index) < targetCount) selected[static_cast<std::size_t>(index)] = true;
    for (std::size_t frame = 0; frame < output.assignments.size(); ++frame) {
        if (!evaluatedFrames[frame]) continue;
        std::size_t observedSelected = 0;
        for (std::size_t target = 0; target < trackCount; ++target)
            if (selected[target] && output.assignments[frame][target]) ++observedSelected;
        const auto selectedCount = static_cast<std::size_t>(selectedTargetIndices.size());
        if (requireCompleteSelectedFrames && observedSelected != selectedCount) continue;
        if (observedSelected) ++output.framesWithSamples;
        if (observedSelected != selectedCount) ++output.incompleteFrames;
        if (observedSelected == selectedCount) ++output.completeFrames;
        for (std::size_t target = 0; target < trackCount; ++target) {
            if (!selected[target] || !output.assignments[frame][target]) continue;
            const auto& candidate = *output.assignments[frame][target];
            output.samples.push_back({static_cast<std::uint32_t>(frame),
                static_cast<std::uint32_t>(target), candidate.x, candidate.y});
            ++output.targetSampleCounts[target];
        }
    }
    return output;
}

} // namespace

struct BallInferenceResult {
    std::atomic<int> progressPercent{0};
    std::atomic_bool cancelled = false;
    const vg::app::AppProjectionInput* projectionIdentity = nullptr;
    std::uint32_t frame = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint64_t optionsRevision = 0;
    bool detectCandidates = true;
    bool completed = false;
    QString error;
    QImage image;
    std::vector<BallDetectionForestCandidate> candidates;
};

struct CalibrationComputationResult {
    std::atomic_bool cancelled = false;
    std::uint64_t inputRevision = 0;
    CalibConfig config{};
    CalibResult result{};
    std::array<std::uint32_t, CALIB_MAX_TARGETS> targetSampleCounts{};
    CalibStatus status = CALIB_INVALID_ARGUMENT;
    QString error;
};

class CalibPreviewCanvas final : public QWidget {
public:
    explicit CalibPreviewCanvas(QWidget* parent = nullptr) : QWidget(parent) {
        setMinimumSize(480, 360);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
    }

    void setContent(QImage image, int width, int height,
                    std::vector<BallDetectionForestCandidate> candidates, QRect roi) {
        image_ = std::move(image);
        setProperty("sourcePixelDepth", image_.depth());
        setProperty("sourceImageFormat", static_cast<int>(image_.format()));
        width_ = width;
        height_ = height;
        candidates_ = std::move(candidates);
        roi_ = roi;
        update();
    }

    void setZoom(double zoom) {
        zoom_ = std::clamp(zoom, 1.0, 12.0);
        update();
    }

    void zoomBy(double factor) {
        setZoom(zoom_ * factor);
        if (onZoomChanged) onZoomChanged(zoom_);
    }

    void resetView() {
        panOffset_ = {};
        setZoom(1.0);
        if (onZoomChanged) onZoomChanged(zoom_);
    }

    void setRoiSelectionEnabled(bool enabled) {
        roiSelectionEnabled_ = enabled;
        selectingRoi_ = false;
        panning_ = false;
        if (enabled) {
            setCursor(Qt::CrossCursor);
            setFocus(Qt::OtherFocusReason);
        } else {
            unsetCursor();
        }
        update();
    }

    std::function<void(double)> onZoomChanged;
    std::function<void(QRect)> onRoiSelected;

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(24, 24, 24));
        if (image_.isNull()) {
            painter.setPen(QColor(208, 208, 208));
            painter.drawText(rect(), Qt::AlignCenter,
                             QStringLiteral("加载 UInt16 投影后显示球缘检测结果"));
            return;
        }
        const QSize fitted = image_.size().scaled(size(), Qt::KeepAspectRatio);
        const auto scaledWidth = static_cast<int>(std::lround(fitted.width() * zoom_));
        const auto scaledHeight = static_cast<int>(std::lround(fitted.height() * zoom_));
        imageRect_ = QRect((width() - scaledWidth) / 2 + static_cast<int>(std::lround(panOffset_.x())),
                           (height() - scaledHeight) / 2 + static_cast<int>(std::lround(panOffset_.y())),
                           scaledWidth, scaledHeight);
        setProperty("sourceImageRect", imageRect_);
        painter.drawImage(imageRect_, image_);
        const double sx = static_cast<double>(imageRect_.width()) / width_;
        const double sy = static_cast<double>(imageRect_.height()) / height_;
        const QRectF displayedRoi = selectingRoi_ ? QRectF(roiStart_, roiEnd_).normalized()
            : QRectF(roi_.left(), roi_.top(), roi_.width(), roi_.height());
        if (!displayedRoi.isEmpty() && (selectingRoi_ || roi_ != QRect(0, 0, width_, height_))) {
            painter.save();
            painter.setPen(QPen(QColor(122, 167, 216), 2, Qt::DashLine));
            if (selectingRoi_) painter.setBrush(QColor(122, 167, 216, 35));
            painter.drawRect(QRectF(imageRect_.left() + displayedRoi.left() * sx,
                                    imageRect_.top() + displayedRoi.top() * sy,
                                    displayedRoi.width() * sx, displayedRoi.height() * sy));
            painter.restore();
        }
        for (std::size_t index = 0; index < candidates_.size(); ++index) {
            const auto& candidate = candidates_[index];
            const QPointF point(imageRect_.left() + (candidate.x + 0.5) * sx,
                                imageRect_.top() + (candidate.y + 0.5) * sy);
            painter.setPen(QPen(QColor(122, 167, 216), 2, Qt::SolidLine));
            painter.drawEllipse(point, candidate.radius * sx, candidate.radius * sy);
            painter.drawLine(point + QPointF(-6, 0), point + QPointF(6, 0));
            painter.drawLine(point + QPointF(0, -6), point + QPointF(0, 6));
            painter.drawText(point + QPointF(8, -8), QStringLiteral("R %1")
                .arg(candidate.radius, 0, 'f', 2));
        }
    }

    void mousePressEvent(QMouseEvent* event) override {
        if ((event->button() != Qt::LeftButton && event->button() != Qt::MiddleButton) ||
            image_.isNull() || imageRect_.isEmpty()) return;
        if (roiSelectionEnabled_ && event->button() == Qt::LeftButton) {
            if (!QRectF(imageRect_).contains(event->position())) return;
            selectingRoi_ = true;
            roiStart_ = imagePosition(event->position());
            roiEnd_ = roiStart_;
            update();
            event->accept();
            return;
        }
        if (selectingRoi_) return;
        panning_ = true;
        lastPanPosition_ = event->position();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (selectingRoi_) {
            roiEnd_ = imagePosition(event->position());
            update();
            event->accept();
            return;
        }
        if (!panning_) return;
        panOffset_ += event->position() - lastPanPosition_;
        lastPanPosition_ = event->position();
        update();
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (selectingRoi_ && event->button() == Qt::LeftButton) {
            roiEnd_ = imagePosition(event->position());
            const QRectF selectedImageRect(roiStart_, roiEnd_);
            const QRectF normalizedImageRect = selectedImageRect.normalized();
            const int left = std::clamp(static_cast<int>(std::floor(normalizedImageRect.left())), 0, width_);
            const int top = std::clamp(static_cast<int>(std::floor(normalizedImageRect.top())), 0, height_);
            const int right = std::clamp(static_cast<int>(std::ceil(normalizedImageRect.right())), left, width_);
            const int bottom = std::clamp(static_cast<int>(std::ceil(normalizedImageRect.bottom())), top, height_);
            const QRect selected(left, top, right - left, bottom - top);
            setRoiSelectionEnabled(false);
            event->accept();
            if (onRoiSelected)
                onRoiSelected(selected.width() >= 3 && selected.height() >= 3 ? selected : QRect{});
            return;
        }
        if (panning_ && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
            panning_ = false;
            if (roiSelectionEnabled_) setCursor(Qt::CrossCursor);
            else unsetCursor();
            event->accept();
        }
    }

    void wheelEvent(QWheelEvent* event) override {
        if (image_.isNull() || event->angleDelta().y() == 0 || imageRect_.isEmpty()) return;
        const QPointF cursor = event->position();
        const QPointF sourcePosition((cursor.x() - imageRect_.left()) / imageRect_.width(),
                                     (cursor.y() - imageRect_.top()) / imageRect_.height());
        const double scale = event->angleDelta().y() > 0 ? 1.2 : 1.0 / 1.2;
        setZoom(zoom_ * scale);
        const QSize fitted = image_.size().scaled(size(), Qt::KeepAspectRatio);
        const auto scaledWidth = static_cast<int>(std::lround(fitted.width() * zoom_));
        const auto scaledHeight = static_cast<int>(std::lround(fitted.height() * zoom_));
        panOffset_ = cursor - QPointF((width() - scaledWidth) / 2.0 + sourcePosition.x() * scaledWidth,
                                     (height() - scaledHeight) / 2.0 + sourcePosition.y() * scaledHeight);
        update();
        if (onZoomChanged) onZoomChanged(zoom_);
        event->accept();
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && !roiSelectionEnabled_) resetView();
    }

    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Escape && roiSelectionEnabled_) {
            setRoiSelectionEnabled(false);
            if (onRoiSelected) onRoiSelected({});
            event->accept();
            return;
        }
        QWidget::keyPressEvent(event);
    }

private:
    QPointF imagePosition(const QPointF& position) const {
        return {std::clamp((position.x() - imageRect_.left()) * width_ / imageRect_.width(),
                           0.0, static_cast<double>(width_)),
                std::clamp((position.y() - imageRect_.top()) * height_ / imageRect_.height(),
                           0.0, static_cast<double>(height_))};
    }

    QImage image_;
    QRect imageRect_;
    std::vector<BallDetectionForestCandidate> candidates_;
    int width_ = 0;
    int height_ = 0;
    QPointF panOffset_;
    QPointF lastPanPosition_;
    QPointF roiStart_;
    QPointF roiEnd_;
    QRect roi_;
    double zoom_ = 1.0;
    bool panning_ = false;
    bool roiSelectionEnabled_ = false;
    bool selectingRoi_ = false;
};

CalibPage::CalibPage(QWidget* parent) : QWidget(parent) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 16, 16, 16);
    root->setSpacing(16);
    auto* frameControls = new QHBoxLayout;
    frameControls->setContentsMargins(0, 0, 0, 0);
    frameControls->setSpacing(8);
    auto* previousFrame = new QPushButton(QStringLiteral("上一帧"), this);
    previousFrame->setObjectName(QStringLiteral("previousProjectionFrame"));
    frameSlider_ = new vg::ui::NoWheelSlider(this);
    frameSlider_->setObjectName(QStringLiteral("calibrationFrameSlider"));
    frameSlider_->setRange(0, 0);
    frameSlider_->setTracking(false);
    frame_ = makeWheelNeutralSpinBox<QSpinBox>(this);
    frame_->setObjectName(QStringLiteral("calibrationFrame"));
    frame_->setRange(1, 1);
    frame_->setKeyboardTracking(false);
    frame_->setFixedWidth(78);
    frameCount_ = new QLabel(this);
    frameCount_->setObjectName(QStringLiteral("calibrationFrameCount"));
    auto* nextFrame = new QPushButton(QStringLiteral("下一帧"), this);
    nextFrame->setObjectName(QStringLiteral("nextProjectionFrame"));
    auto* zoomOut = new QPushButton(QStringLiteral("−"), this);
    auto* zoomIn = new QPushButton(QStringLiteral("+"), this);
    auto* resetZoom = new QPushButton(QStringLiteral("适合窗口"), this);
    resetZoom->setObjectName(QStringLiteral("resetCalibrationPreviewZoom"));
    auto* zoomLevel = new QLabel(QStringLiteral("100%"), this);
    zoomLevel->setObjectName(QStringLiteral("calibrationZoomLevel"));
    zoomOut->setAccessibleName(QStringLiteral("缩小投影预览"));
    zoomIn->setAccessibleName(QStringLiteral("放大投影预览"));
    resetZoom->setAccessibleName(QStringLiteral("重置投影预览缩放"));
    zoomOut->setFixedWidth(38);
    zoomIn->setFixedWidth(38);
    previousFrame->setEnabled(false);
    nextFrame->setEnabled(false);
    frameControls->addWidget(zoomOut);
    frameControls->addWidget(zoomIn);
    frameControls->addWidget(resetZoom);
    frameControls->addWidget(zoomLevel);
    frameControls->addSpacing(8);
    frameControls->addWidget(previousFrame);
    frameControls->addWidget(frameSlider_, 1);
    frameControls->addWidget(new QLabel(QStringLiteral("帧"), this));
    frameControls->addWidget(frame_);
    frameControls->addWidget(frameCount_);
    frameControls->addWidget(nextFrame);
    root->addLayout(frameControls);

    contentLayout_ = new QHBoxLayout;
    contentLayout_->setContentsMargins(0, 0, 0, 0);
    contentLayout_->setSpacing(16);
    canvas_ = new CalibPreviewCanvas(this);
    canvas_->setObjectName(QStringLiteral("calibrationProjectionCanvas"));
    canvas_->setZoom(canvasZoom_);
    canvas_->onZoomChanged = [this](double zoom) { canvasZoom_ = zoom; };
    canvas_->setToolTip(QStringLiteral("滚轮缩放，拖动平移，双击复位。点击“框选 ROI”后左键拖动选择检测区域，Esc 取消。圆环显示拟合半径，十字显示球心。"));
    contentLayout_->addWidget(canvas_, 1);

    auto* optionsPanel = new QWidget(this);
    optionsPanel->setObjectName(QStringLiteral("calibrationDetectionOptionsPanel"));
    optionsPanel->setProperty("vgFluentRole", QStringLiteral("card"));
    optionsPanel->setMinimumWidth(340);
    auto* optionsLayout = new QVBoxLayout(optionsPanel);
    optionsLayout->setContentsMargins(16, 16, 16, 16);
    optionsLayout->setSpacing(8);
    auto* optionsTitle = new QLabel(QStringLiteral("标定 ROI"), optionsPanel);
    QFont optionsTitleFont = optionsTitle->font();
    optionsTitleFont.setBold(true);
    optionsTitle->setFont(optionsTitleFont);
    optionsLayout->addWidget(optionsTitle);

    auto* detectorNote = new QLabel(
        QStringLiteral("检测器使用统一全局参数抓取候选球，ROI 和半径只对检测结果做标定筛选。"),
        optionsPanel);
    detectorNote->setWordWrap(true);
    optionsLayout->addWidget(detectorNote);

    auto* parameterForm = new QFormLayout;
    parameterForm->setContentsMargins(0, 0, 0, 0);
    parameterForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    parameterForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    parameterForm->setHorizontalSpacing(12);
    parameterForm->setVerticalSpacing(8);
    minimumRadius_ = makeWheelNeutralSpinBox<QDoubleSpinBox>(optionsPanel);
    minimumRadius_->setObjectName(QStringLiteral("ballDetectionMinRadius"));
    minimumRadius_->setRange(1.0, 1000.0);
    minimumRadius_->setDecimals(1);
    minimumRadius_->setSingleStep(1.0);
    minimumRadius_->setKeyboardTracking(false);
    minimumRadius_->setValue(20.0);
    parameterForm->addRow(QStringLiteral("最小半径（px）"), minimumRadius_);
    maximumRadius_ = makeWheelNeutralSpinBox<QDoubleSpinBox>(optionsPanel);
    maximumRadius_->setObjectName(QStringLiteral("ballDetectionMaxRadius"));
    maximumRadius_->setRange(2.0, 2000.0);
    maximumRadius_->setDecimals(1);
    maximumRadius_->setSingleStep(1.0);
    maximumRadius_->setKeyboardTracking(false);
    maximumRadius_->setValue(104.0);
    parameterForm->addRow(QStringLiteral("最大半径（px）"), maximumRadius_);
    frameStride_ = makeWheelNeutralSpinBox<QSpinBox>(optionsPanel);
    frameStride_->setObjectName(QStringLiteral("calibrationFrameStride"));
    frameStride_->setRange(1, 1000000);
    frameStride_->setValue(1);
    frameStride_->setKeyboardTracking(false);
    frameStride_->setToolTip(QStringLiteral(
        "每隔 N 帧检测一次，1 表示逐帧检测。跳帧可显著加快全序列检测；标定仍按每帧原始帧号计算旋转角度。"));
    parameterForm->addRow(QStringLiteral("跳帧步长（帧）"), frameStride_);
    optionsLayout->addLayout(parameterForm);

    auto* roiForm = new QFormLayout;
    roiForm->setContentsMargins(0, 0, 0, 0);
    roiForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    roiForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    roiForm->setHorizontalSpacing(12);
    roiForm->setVerticalSpacing(8);
    const auto makeRoiEditor = [optionsPanel](const QString& name) {
        auto* editor = makeWheelNeutralSpinBox<QSpinBox>(optionsPanel);
        editor->setObjectName(name);
        editor->setRange(0, 0);
        editor->setKeyboardTracking(false);
        return editor;
    };
    roiLeft_ = makeRoiEditor(QStringLiteral("ballDetectionRoiLeft"));
    roiTop_ = makeRoiEditor(QStringLiteral("ballDetectionRoiTop"));
    roiWidth_ = makeRoiEditor(QStringLiteral("ballDetectionRoiWidth"));
    roiHeight_ = makeRoiEditor(QStringLiteral("ballDetectionRoiHeight"));
    roiForm->addRow(QStringLiteral("ROI 左边界（px）"), roiLeft_);
    roiForm->addRow(QStringLiteral("ROI 上边界（px）"), roiTop_);
    roiForm->addRow(QStringLiteral("ROI 宽度（px）"), roiWidth_);
    roiForm->addRow(QStringLiteral("ROI 高度（px）"), roiHeight_);
    optionsLayout->addSpacing(16);
    optionsLayout->addLayout(roiForm);
    selectRoi_ = new QPushButton(QStringLiteral("框选 ROI"), optionsPanel);
    selectRoi_->setObjectName(QStringLiteral("selectBallDetectionRoi"));
    selectRoi_->setCheckable(true);
    selectRoi_->setToolTip(QStringLiteral("在图像上按住左键拖动，松开后应用检测区域。Esc 取消框选。"));
    optionsLayout->addWidget(selectRoi_);
    auto* resetRoi = new QPushButton(QStringLiteral("重置 ROI"), optionsPanel);
    resetRoi->setObjectName(QStringLiteral("resetBallDetectionRoi"));
    optionsLayout->addWidget(resetRoi);

    optionsLayout->addSpacing(16);
    auto* calibrationTitle = new QLabel(QStringLiteral("几何标定"), optionsPanel);
    calibrationTitle->setFont(optionsTitleFont);
    optionsLayout->addWidget(calibrationTitle);
    calibrationMode_ = new vg::ui::WheelNeutralEditor<QComboBox>(optionsPanel);
    calibrationMode_->setObjectName(QStringLiteral("calibrationMode"));
    calibrationMode_->addItems({QStringLiteral("双球标定"), QStringLiteral("多球标定")});
    optionsLayout->addWidget(calibrationMode_);
    loadTarget_ = new QPushButton(QStringLiteral("加载球靶 JSON/CSV…"), optionsPanel);
    loadTarget_->setObjectName(QStringLiteral("loadCalibrationTargetJson"));
    optionsLayout->addWidget(loadTarget_);
    targetSummary_ = new QLabel(optionsPanel);
    targetSummary_->setObjectName(QStringLiteral("calibrationTargetSummary"));
    targetSummary_->setWordWrap(true);
    targetSummary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    optionsLayout->addWidget(targetSummary_);
    targetSubset_ = new QLineEdit(optionsPanel);
    targetSubset_->setObjectName(QStringLiteral("calibrationTargetSubset"));
    targetSubset_->setPlaceholderText(QStringLiteral("留空使用全部靶点，例如 1-10"));
    targetSubset_->setClearButtonEnabled(true);
    targetSubset_->setAccessibleName(QStringLiteral("参与标定的球靶编号"));
    optionsLayout->addWidget(targetSubset_);

    optionsLayout->addSpacing(16);
    auto* calibrationOptions = new QFormLayout;
    calibrationOptions->setContentsMargins(0, 0, 0, 0);
    calibrationOptions->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    calibrationOptions->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    calibrationOptions->setHorizontalSpacing(12);
    calibrationOptions->setVerticalSpacing(8);
    pixelSizeX_ = makeWheelNeutralSpinBox<QDoubleSpinBox>(optionsPanel);
    pixelSizeX_->setObjectName(QStringLiteral("calibrationPixelSizeX"));
    pixelSizeX_->setRange(0.0001, 100.0);
    pixelSizeX_->setDecimals(5);
    pixelSizeX_->setValue(0.139);
    calibrationOptions->addRow(QStringLiteral("X 像元间距（mm）"), pixelSizeX_);
    pixelSizeY_ = makeWheelNeutralSpinBox<QDoubleSpinBox>(optionsPanel);
    pixelSizeY_->setObjectName(QStringLiteral("calibrationPixelSizeY"));
    pixelSizeY_->setRange(0.0001, 100.0);
    pixelSizeY_->setDecimals(5);
    pixelSizeY_->setValue(0.139);
    calibrationOptions->addRow(QStringLiteral("Y 像元间距（mm）"), pixelSizeY_);
    ballDistance_ = makeWheelNeutralSpinBox<QDoubleSpinBox>(optionsPanel);
    ballDistance_->setObjectName(QStringLiteral("calibrationBallDistance"));
    ballDistance_->setRange(0.001, 10000.0);
    ballDistance_->setDecimals(4);
    ballDistance_->setValue(5.3839);
    ballDistanceLabel_ = new QLabel(QStringLiteral("两球中心距（mm）"), optionsPanel);
    calibrationOptions->addRow(ballDistanceLabel_, ballDistance_);
    angleExtent_ = makeWheelNeutralSpinBox<QDoubleSpinBox>(optionsPanel);
    angleExtent_->setObjectName(QStringLiteral("calibrationAngleExtent"));
    angleExtent_->setRange(0.001, 3600.0);
    angleExtent_->setDecimals(3);
    angleExtent_->setValue(360.0);
    calibrationOptions->addRow(QStringLiteral("扫描角度范围（°）"), angleExtent_);
    rotationDirection_ = new vg::ui::WheelNeutralEditor<QComboBox>(optionsPanel);
    rotationDirection_->setObjectName(QStringLiteral("calibrationRotationDirection"));
    rotationDirection_->addItems({QStringLiteral("顺时针"), QStringLiteral("逆时针")});
    calibrationOptions->addRow(QStringLiteral("旋转方向"), rotationDirection_);
    optionsLayout->addLayout(calibrationOptions);
    const std::array forms{parameterForm, roiForm, calibrationOptions};
    int labelColumnWidth = 0;
    for (auto* form : forms) {
        for (int row = 0; row < form->rowCount(); ++row) {
            if (auto* item = form->itemAt(row, QFormLayout::LabelRole))
                labelColumnWidth = std::max(labelColumnWidth, item->sizeHint().width());
        }
    }
    for (auto* form : forms) {
        for (int row = 0; row < form->rowCount(); ++row) {
            if (auto* item = form->itemAt(row, QFormLayout::LabelRole))
                if (auto* label = item->widget()) label->setMinimumWidth(labelColumnWidth);
        }
    }
    calibrationSampleSummary_ = new QLabel(optionsPanel);
    calibrationSampleSummary_->setObjectName(QStringLiteral("calibrationSampleSummary"));
    calibrationSampleSummary_->setWordWrap(true);
    optionsLayout->addWidget(calibrationSampleSummary_);
    calibrate_ = new QPushButton(QStringLiteral("检测全序列并运行标定"), optionsPanel);
    calibrate_->setObjectName(QStringLiteral("runDetectionAndCalibration"));
    calibrate_->setEnabled(false);
    optionsLayout->addWidget(calibrate_);
    calibrationProgress_ = new QProgressBar(optionsPanel);
    calibrationProgress_->setObjectName(QStringLiteral("calibrationSolverProgress"));
    calibrationProgress_->setRange(0, 0);
    calibrationProgress_->setTextVisible(true);
    calibrationProgress_->setFormat(QStringLiteral("正在计算标定结果…"));
    calibrationProgress_->hide();
    optionsLayout->addWidget(calibrationProgress_);
    calibrationResultLabel_ = new QLabel(optionsPanel);
    calibrationResultLabel_->setObjectName(QStringLiteral("calibrationResult"));
    calibrationResultLabel_->setWordWrap(true);
    calibrationResultLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    optionsLayout->addWidget(calibrationResultLabel_);
    applyCalibration_ = new QPushButton(QStringLiteral("应用标定结果到重建参数"), optionsPanel);
    applyCalibration_->setObjectName(QStringLiteral("applyCalibrationGeometry"));
    applyCalibration_->setEnabled(false);
    optionsLayout->addWidget(applyCalibration_);
    optionsLayout->addStretch();
    optionsScroll_ = new QScrollArea(this);
    optionsScroll_->setObjectName(QStringLiteral("calibrationOptionsScroll"));
    optionsScroll_->setProperty("vgFluentRole", QStringLiteral("page"));
    optionsScroll_->setWidgetResizable(true);
    optionsScroll_->setFrameShape(QFrame::NoFrame);
    optionsScroll_->viewport()->setAutoFillBackground(false);
    optionsScroll_->setWidget(optionsPanel);
    optionsScroll_->setMinimumWidth(370);
    optionsScroll_->setMaximumWidth(430);
    root->addLayout(contentLayout_, 1);

    connect(zoomOut, &QPushButton::clicked, this, [this] { canvas_->zoomBy(1.0 / 1.2); });
    connect(zoomIn, &QPushButton::clicked, this, [this] { canvas_->zoomBy(1.2); });
    connect(resetZoom, &QPushButton::clicked, canvas_, &CalibPreviewCanvas::resetView);
    canvas_->onZoomChanged = [this, zoomLevel](double zoom) {
        canvasZoom_ = zoom;
        zoomLevel->setText(QStringLiteral("%1%").arg(static_cast<int>(std::lround(zoom * 100.0))));
    };

    showStatusMessage(QStringLiteral("加载 UInt16 投影后显示检测结果。"));
    detectionProgress_ = new QProgressBar(this);
    detectionProgress_->setObjectName(QStringLiteral("ballDetectionProgress"));
    detectionProgress_->setRange(0, 1000);
    detectionProgress_->setValue(0);
    detectionProgress_->setTextVisible(true);
    detectionProgress_->setFormat(QStringLiteral("ForestHybrid 抓球检测… %p%"));
    detectionProgress_->setVisible(false);
    root->addWidget(detectionProgress_);
    detectionProgressTimer_ = new QTimer(this);
    detectionProgressTimer_->setInterval(100);
    connect(detectionProgressTimer_, &QTimer::timeout, this, [this] {
        if (inferenceResult_)
            detectionProgress_->setValue(inferenceResult_->progressPercent.load(std::memory_order_relaxed));
    });

    connect(frame_, &QSpinBox::valueChanged, this, [this](int value) {
        selectRoi_->setChecked(false);
        frameSlider_->setValue(value - 1);
        updateFrame();
    });
    connect(frameSlider_, &QSlider::valueChanged, this, [this](int value) { frame_->setValue(value + 1); });
    connect(previousFrame, &QPushButton::clicked, this, [this] {
        frame_->setValue(std::max(1, frame_->value() - 1));
    });
    connect(nextFrame, &QPushButton::clicked, this, [this] {
        frame_->setValue(std::min(frame_->maximum(), frame_->value() + 1));
    });
    connect(frameStride_, &QSpinBox::valueChanged, this, [this](int) {
        // The stride defines which frames belong to the detection plan. Keep
        // any already evaluated frames but drop the stopped/under-detected
        // state so the summary and readiness are recomputed for the new grid.
        sequenceStoppedFrame_.reset();
        runCalibrationAfterSequence_ = false;
        updateCalibrationSamples();
        updateSequenceControls();
    });
    const auto markCalibrationFiltersDirty = [this] {
        roiState_ = currentDetectionRoi();
        calibrationFiltersDirty_ = true;
        sequenceStoppedFrame_.reset();
        runCalibrationAfterSequence_ = false;
        ++calibrationInputRevision_;
        if (calibrationComputation_)
            calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
        calibrationReady_ = false;
        hasCalibrationResult_ = false;
        applyCalibration_->setEnabled(false);
        calibrationResultLabel_->setText(QStringLiteral("标定 ROI 已修改，重新检查样本后生效。"));
        updateCalibrationSamples();
        updatePrimaryAction();
    };
    connect(selectRoi_, &QPushButton::toggled, this, [this](bool enabled) {
        if (enabled) stopSequenceDetection();
        canvas_->setRoiSelectionEnabled(enabled);
    });
    canvas_->onRoiSelected = [this](QRect selected) {
        selectRoi_->setChecked(false);
        if (selected.isEmpty()) return;
        {
            const QSignalBlocker leftBlocker(roiLeft_);
            const QSignalBlocker topBlocker(roiTop_);
            const QSignalBlocker widthBlocker(roiWidth_);
            const QSignalBlocker heightBlocker(roiHeight_);
            roiLeft_->setValue(selected.left());
            roiTop_->setValue(selected.top());
            updateRoiControls(false);
            roiWidth_->setValue(selected.width());
            roiHeight_->setValue(selected.height());
        }
        updateCalibrationFilters();
    };
    for (auto* editor : {roiLeft_, roiTop_, roiWidth_, roiHeight_}) {
        connect(editor, &QSpinBox::editingFinished, this, [this] {
            updateRoiControls(false);
        });
    }
    connect(roiLeft_, &QSpinBox::valueChanged, this, [this] { updateRoiControls(false); });
    connect(roiTop_, &QSpinBox::valueChanged, this, [this] { updateRoiControls(false); });
    connect(roiWidth_, &QSpinBox::valueChanged, this,
            [markCalibrationFiltersDirty](int) { markCalibrationFiltersDirty(); });
    connect(roiHeight_, &QSpinBox::valueChanged, this,
            [markCalibrationFiltersDirty](int) { markCalibrationFiltersDirty(); });
    connect(roiLeft_, &QSpinBox::valueChanged, this,
            [markCalibrationFiltersDirty](int) { markCalibrationFiltersDirty(); });
    connect(roiTop_, &QSpinBox::valueChanged, this,
            [markCalibrationFiltersDirty](int) { markCalibrationFiltersDirty(); });
    connect(minimumRadius_, &QDoubleSpinBox::editingFinished, this, [this, markCalibrationFiltersDirty] {
        maximumRadius_->setValue(std::max(maximumRadius_->value(), minimumRadius_->value() + 0.1));
        markCalibrationFiltersDirty();
    });
    connect(maximumRadius_, &QDoubleSpinBox::editingFinished, this, [this, markCalibrationFiltersDirty] {
        minimumRadius_->setValue(std::min(minimumRadius_->value(), maximumRadius_->value() - 0.1));
        markCalibrationFiltersDirty();
    });
    connect(minimumRadius_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [markCalibrationFiltersDirty](double) { markCalibrationFiltersDirty(); });
    connect(maximumRadius_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [markCalibrationFiltersDirty](double) { markCalibrationFiltersDirty(); });
    connect(resetRoi, &QPushButton::clicked, this, [this] {
        selectRoi_->setChecked(false);
        roiState_ = {};
        updateRoiControls(true);
        updateCalibrationFilters();
    });
    connect(loadTarget_, &QPushButton::clicked, this, &CalibPage::loadCalibrationTarget);
    connect(targetSubset_, &QLineEdit::textChanged, this, &CalibPage::updateTargetSubset);
    connect(calibrationMode_, &QComboBox::currentIndexChanged, this, &CalibPage::updateCalibrationMode);
    connect(calibrate_, &QPushButton::clicked, this, [this] {
        if (detectingSequence_) {
            stopSequenceDetection();
            updateCalibrationSamples();
            return;
        }
        if (calibrationWorker_) {
            runCalibration();
            return;
        }
        if (!validProjection(projection_)) return;
        if (calibrationMode_->currentIndex() == 1 && !targetSubsetValid_) return;
        if (calibrationFiltersDirty_) updateCalibrationFilters();
        if (calibrationReady_) {
            runCalibration();
            return;
        }
        runCalibrationAfterSequence_ = true;
        toggleSequenceDetection();
    });
    connect(applyCalibration_, &QPushButton::clicked, this, &CalibPage::applyCalibrationResult);
    const auto calibrationParametersChanged = [this] {
        ++calibrationInputRevision_;
        if (calibrationComputation_)
            calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
        hasCalibrationResult_ = false;
        applyCalibration_->setEnabled(false);
        updateCalibrationSamples();
    };
    connect(pixelSizeX_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [calibrationParametersChanged](double) { calibrationParametersChanged(); });
    connect(pixelSizeY_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [calibrationParametersChanged](double) { calibrationParametersChanged(); });
    connect(ballDistance_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [calibrationParametersChanged](double) { calibrationParametersChanged(); });
    connect(angleExtent_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [calibrationParametersChanged](double) { calibrationParametersChanged(); });
    connect(rotationDirection_, qOverload<int>(&QComboBox::currentIndexChanged), this, calibrationParametersChanged);
    updateCalibrationMode();
    updateCalibrationFilters();
}

CalibPage::~CalibPage() {
    if (calibrationComputation_)
        calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    if (calibrationWorker_) {
        calibrationWorker_->disconnect(this);
        calibrationWorker_->wait();
        delete calibrationWorker_;
    }
    if (inferenceResult_) inferenceResult_->cancelled.store(true, std::memory_order_relaxed);
    if (inferenceWorker_) {
        inferenceWorker_->disconnect(this);
        inferenceWorker_->wait();
        delete inferenceWorker_;
    }
}

QScrollArea* CalibPage::takeCalibrationOptionsScroll() {
    if (!optionsScroll_) return nullptr;
    contentLayout_->removeWidget(optionsScroll_);
    optionsScroll_->setParent(nullptr);
    return optionsScroll_;
}

void CalibPage::clearDetectionCache() {
    frameCandidates_.clear();
    frameEvaluated_.clear();
    frameCacheProjection_ = nullptr;
    frameOptionsRevision_ = 0;
}

void CalibPage::setProjection(vg::app::AppProjectionInput::Ptr projection) {
    stopSequenceDetection();
    ++calibrationInputRevision_;
    ++inferenceGeneration_;
    if (calibrationComputation_)
        calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    if (calibrationWorker_) {
        calibrationWorker_->disconnect(this);
        calibrationWorker_->wait();
        delete calibrationWorker_;
        calibrationWorker_ = nullptr;
        calibrationComputation_.reset();
    }
    if (inferenceWorker_) {
        inferenceResult_->cancelled.store(true, std::memory_order_relaxed);
        inferenceWorker_->disconnect(this);
        inferenceWorker_->wait();
        delete inferenceWorker_;
        inferenceWorker_ = nullptr;
        inferenceResult_.reset();
    }
    detectionProgressTimer_->stop();
    detectionProgress_->hide();
    if (projection_ != projection) {
        candidates_.clear();
        displayImage_ = {};
        displayWidth_ = 0;
        displayHeight_ = 0;
        clearDetectionCache();
        calibrationSamples_.clear();
        hasCalibrationResult_ = false;
        calibrationResult_ = {};
    }
    projection_ = projection;
    const QSignalBlocker frameBlocker(frame_);
    const QSignalBlocker sliderBlocker(frameSlider_);
    frame_->setRange(1, validProjection(projection_) ? static_cast<int>(projection_->depth()) : 1);
    frameSlider_->setRange(0, validProjection(projection_)
        ? static_cast<int>(projection_->depth() - 1) : 0);
    frameCount_->setText(validProjection(projection_)
        ? QStringLiteral("/ %1").arg(projection_->depth()) : QString{});
    if (frameStride_) {
        const QSignalBlocker strideBlocker(frameStride_);
        frameStride_->setRange(1, validProjection(projection_)
            ? static_cast<int>(projection_->depth()) : 1);
        frameStride_->setValue(1);
    }
    updateRoiControls(true);
    ++detectionOptionsRevision_;
    clearDetectionCache();
    calibrationResult_ = {};
    hasCalibrationResult_ = false;
    applyCalibration_->setEnabled(false);
    updateCalibrationSamples();
    frame_->setValue(1);
    frameSlider_->setValue(0);
    sequenceStoppedFrame_.reset();
    updateSequenceControls();
    updateFrame();
}

void CalibPage::updateCalibrationFilters() {
    stopSequenceDetection();
    sequenceStoppedFrame_.reset();
    updateRoiControls(false);
    calibrationFiltersDirty_ = false;
    ++calibrationInputRevision_;
    if (calibrationComputation_)
        calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    hasCalibrationResult_ = false;
    applyCalibration_->setEnabled(false);
    updateCalibrationSamples();
    updateFrame();
}

QRect CalibPage::currentDetectionRoi() const {
    return QRect(roiLeft_ ? roiLeft_->value() : 0,
                 roiTop_ ? roiTop_->value() : 0,
                 roiWidth_ ? roiWidth_->value() : 0,
                 roiHeight_ ? roiHeight_->value() : 0);
}

std::vector<BallDetectionForestCandidate> CalibPage::filteredCandidates(
    const std::vector<BallDetectionForestCandidate>& candidates) const {
    return filterCalibrationCandidates(candidates, currentDetectionRoi(),
                                       minimumRadius_->value(), maximumRadius_->value());
}

bool CalibPage::isPlannedFrame(std::size_t frameIndex) const {
    const int stride = frameStride_ ? std::max(1, frameStride_->value()) : 1;
    return stride <= 1 || frameIndex % static_cast<std::size_t>(stride) == 0;
}

std::size_t CalibPage::plannedFrameCount() const {
    if (!validProjection(projection_)) return 0;
    const int stride = frameStride_ ? std::max(1, frameStride_->value()) : 1;
    const std::size_t depth = projection_->depth();
    return (depth + static_cast<std::size_t>(stride) - 1) / static_cast<std::size_t>(stride);
}

void CalibPage::showStatusMessage(const QString& message) {
    Q_EMIT statusMessage(message);
}

void CalibPage::updateFrame() {
    if (!validProjection(projection_)) {
        candidates_.clear();
        displayImage_ = {};
        displayWidth_ = 0;
        displayHeight_ = 0;
        frameCacheProjection_ = nullptr;
        canvas_->setContent({}, 0, 0, {}, {});
        showStatusMessage(QStringLiteral("请加载 UInt16 投影，最大尺寸须能由当前进程寻址。"));
        return;
    }

    const auto frame = static_cast<std::uint32_t>(frame_->value() - 1);
    const auto width = projection_->width();
    const auto height = projection_->height();
    if (frameCacheProjection_ != projection_ ||
        frameOptionsRevision_ != detectionOptionsRevision_ ||
        frameCandidates_.size() != projection_->depth() ||
        frameEvaluated_.size() != projection_->depth()) {
        frameCandidates_.assign(projection_->depth(), {});
        frameEvaluated_.assign(projection_->depth(), false);
        frameCacheProjection_ = projection_;
        frameOptionsRevision_ = detectionOptionsRevision_;
    }
    const bool displayMatchesFrame = !displayImage_.isNull() && displayFrame_ == frame &&
        displayWidth_ == width && displayHeight_ == height;
    // The preview follows the same shared validity, ROI and radius filters as
    // calibration. Keep raw candidates in frameCandidates_ for diagnostics,
    // but do not render candidates below the quality floor or truncated circles
    // as accepted balls.
    candidates_ = frameEvaluated_[frame]
        ? filteredCandidates(frameCandidates_[frame])
        : std::vector<BallDetectionForestCandidate>{};
    if (displayMatchesFrame || displayImage_.isNull()) {
        canvas_->setContent(displayMatchesFrame ? displayImage_ : QImage{},
                            static_cast<int>(width), static_cast<int>(height), candidates_,
                            currentDetectionRoi());
    }
    if (frameEvaluated_[frame]) {
        const auto validCandidates = filteredCandidates(frameCandidates_[frame]).size();
        const bool multiBall = calibrationMode_->currentIndex() == 1;
        const bool sparseTargetPath = multiBall && calibrationTarget_.ballCount() > 4;
        const auto expectedCount = multiBall
            ? static_cast<std::size_t>(selectedTargetIndices_.size()) : 2;
        QStringList countFeedback;
        if (sparseTargetPath)
            countFeedback.push_back(QStringLiteral("所选球按跨帧轨迹关联；缺少任一所选球心时该帧会跳过标定样本。"));
        else if (expectedCount > 0 && validCandidates < expectedCount)
            countFeedback.push_back(sequenceStoppedFrame_ && *sequenceStoppedFrame_ == frame
                ? QStringLiteral("筛选后少 %1 个，序列已停在本帧。调整 ROI 后重新检查。")
                    .arg(expectedCount - validCandidates)
                : QStringLiteral("筛选后少 %1 个，本帧不用于标定。调整 ROI 后重新检查。")
                    .arg(expectedCount - validCandidates));
        else if (!sparseTargetPath && expectedCount > 0 && validCandidates > expectedCount) {
            countFeedback.push_back(multiBall
                ? QStringLiteral("多检 %1 个，标定按 Y 排序对应所选靶点。")
                    .arg(validCandidates - expectedCount).arg(expectedCount)
                : QStringLiteral("多检 %1 个，标定取 Y 最上和最下两个。")
                    .arg(validCandidates - expectedCount));
        }
        if (sequenceStoppedFrame_ && *sequenceStoppedFrame_ == frame)
            countFeedback.push_back(QStringLiteral("序列已暂停在本帧。"));
        showStatusMessage(QStringLiteral("第 %1 帧：ForestHybrid 得到 %2 个候选球心。%3")
            .arg(frame + 1).arg(validCandidates).arg(countFeedback.join(' ')));
    }
    else if (!displayImage_.isNull() && !displayMatchesFrame)
        showStatusMessage(QStringLiteral("正在准备第 %1 帧，当前显示第 %2 帧。")
            .arg(frame + 1).arg(displayFrame_ + 1));
    else
        showStatusMessage(QStringLiteral("第 %1 帧：正在准备 UInt16 预览和 ForestHybrid 检测…")
            .arg(frame + 1));

    if (inferenceWorker_) {
        const bool sameFrameWork = inferenceResult_->frame == frame &&
            inferenceResult_->optionsRevision == detectionOptionsRevision_ &&
            inferenceResult_->projectionIdentity == projection_ &&
            (frameEvaluated_[frame] || inferenceResult_->detectCandidates) &&
            !isCancelled(inferenceResult_->cancelled);
        if (!sameFrameWork)
        {
            inferenceResult_->cancelled.store(true, std::memory_order_relaxed);
            // A cancelled worker may already have queued its preview callback.
            // Invalidate that callback before the next event-loop turn so an
            // old frame/options result cannot be accepted while this worker
            // is still winding down.
            ++inferenceGeneration_;
        }
        if (sameFrameWork)
            showStatusMessage(QStringLiteral("正在处理第 %1 帧…").arg(frame + 1));
        return;
    }
    if (!frameEvaluated_[frame] || !displayMatchesFrame) startInference(frame);
}

void CalibPage::startInference(std::uint32_t frame) {
    const auto projection = projection_;
    auto result = std::make_unique<BallInferenceResult>();
    result->frame = frame;
    result->width = projection->width();
    result->height = projection->height();
    result->projectionIdentity = projection;
    result->optionsRevision = detectionOptionsRevision_;
    result->detectCandidates = frame < frameEvaluated_.size() && !frameEvaluated_[frame];
    const auto generation = ++inferenceGeneration_;
    const auto detectionRoi = currentDetectionRoi();
    const double minimumRadius = minimumRadius_->value();
    const double maximumRadius = maximumRadius_->value();
    const bool displayMatchesFrame = !displayImage_.isNull() && displayFrame_ == frame &&
        displayWidth_ == result->width && displayHeight_ == result->height;
    if (displayMatchesFrame) result->image = displayImage_;
    inferenceResult_ = std::move(result);
    auto* resultPtr = inferenceResult_.get();
    auto* worker = QThread::create([resultPtr, projection, frame, detectionRoi,
                                    minimumRadius, maximumRadius, page = this, generation] {
        const auto cancel = [resultPtr] { return isCancelled(resultPtr->cancelled); };
        try {
            const auto pixels = projection->uint16Pixels();
            if (cancel()) return;
            const auto view = framePixels(projection, frame, pixels);
            if (view.empty()) return;
            bool detectionSucceeded = true;
            if (resultPtr->detectCandidates) {
                resultPtr->progressPercent.store(0, std::memory_order_relaxed);
                resultPtr->candidates.resize(32);
                std::size_t candidateCount = 0;
                std::array<char, 512> errorMessage{};
                const auto status = BallDetection_DetectRoi(
                    view.data(), resultPtr->width, resultPtr->height,
                    static_cast<std::size_t>(resultPtr->width) * sizeof(std::uint16_t),
                    static_cast<std::uint32_t>(detectionRoi.left()),
                    static_cast<std::uint32_t>(detectionRoi.top()),
                    static_cast<std::uint32_t>(detectionRoi.width()),
                    static_cast<std::uint32_t>(detectionRoi.height()),
                    minimumRadius, maximumRadius,
                    resultPtr->candidates.data(), resultPtr->candidates.size(), &candidateCount,
                    [](void* context) -> int32_t {
                        return isCancelled(static_cast<BallInferenceResult*>(context)->cancelled) ? 1 : 0;
                    },
                    [](float progress, void* context) {
                        static_cast<BallInferenceResult*>(context)->progressPercent.store(
                            static_cast<int>(progress * 900.0f), std::memory_order_relaxed);
                    },
                    resultPtr, errorMessage.data(), errorMessage.size());
                if (status != BALL_DETECTION_SUCCESS) {
                    resultPtr->candidates.clear();
                    resultPtr->error = QString::fromUtf8(errorMessage.data());
                    detectionSucceeded = false;
                } else {
                    resultPtr->candidates.resize(candidateCount);
                }
                if (cancel()) return;
            } else {
                resultPtr->progressPercent.store(900, std::memory_order_relaxed);
            }

            // Ball detection consumes the original UInt16 frame. Build the
            // display-only grayscale preview after detection has started.
            if (resultPtr->image.isNull())
                resultPtr->image = makeDisplayImage(view, static_cast<int>(resultPtr->width),
                                                     static_cast<int>(resultPtr->height), cancel);
            if (resultPtr->image.isNull() || cancel()) return;
            const auto image = resultPtr->image;
            const auto width = resultPtr->width;
            const auto height = resultPtr->height;
            QMetaObject::invokeMethod(page, [page, projection, frame, generation, image, width, height] {
                if (page->inferenceGeneration_ != generation ||
                    page->projection_ != projection ||
                    static_cast<std::uint32_t>(page->frame_->value() - 1) != frame ||
                    !page->inferenceWorker_) return;
                page->displayImage_ = image;
                page->displayFrame_ = frame;
                page->displayWidth_ = width;
                page->displayHeight_ = height;
                page->updateFrame();
            }, Qt::QueuedConnection);
            if (!detectionSucceeded) return;
            resultPtr->progressPercent.store(1000, std::memory_order_relaxed);
            resultPtr->completed = true;
        } catch (...) {
            resultPtr->completed = false;
        }
    });
    worker->setParent(this);
    connect(worker, &QThread::finished, this,
        [this, workerGuard = QPointer<QThread>(worker)] {
            if (!workerGuard) return;
            finishInference(workerGuard.data());
            workerGuard->deleteLater();
        }, Qt::QueuedConnection);
    inferenceWorker_ = worker;
    detectionProgress_->setValue(0);
    std::size_t evaluated = 0;
    for (std::size_t index = 0; index < frameEvaluated_.size(); ++index)
        if (isPlannedFrame(index) && frameEvaluated_[index]) ++evaluated;
    detectionProgress_->setFormat(detectingSequence_
        ? QStringLiteral("序列检测 %1 / %2 帧 · 本帧 %p%")
            .arg(evaluated).arg(plannedFrameCount())
        : QStringLiteral("ForestHybrid 抓球检测… %p%"));
    detectionProgress_->setVisible(true);
    detectionProgressTimer_->start();
    showStatusMessage(QStringLiteral("正在后台读取 UInt16 图像并处理第 %1 帧…").arg(frame + 1));
    if (detectingSequence_ && !displayMatchesFrame && !displayImage_.isNull())
        showStatusMessage(QStringLiteral("正在准备第 %1 帧，预览显示第 %2 帧检测结果…")
            .arg(frame + 1).arg(displayFrame_ + 1));
    worker->start();
}

void CalibPage::finishInference(QThread* worker) {
    if (inferenceWorker_ != worker || !inferenceResult_) return;
    auto result = std::move(inferenceResult_);
    inferenceWorker_ = nullptr;
    detectionProgressTimer_->stop();
    detectionProgress_->hide();
    if (isCancelled(result->cancelled) || !validProjection(projection_) ||
        result->projectionIdentity != projection_ ||
        result->optionsRevision != detectionOptionsRevision_) {
        updateFrame();
        return;
    }
    if (!result->completed) {
        const auto failedFrame = static_cast<std::size_t>(result->frame);
        if (validProjection(projection_) && failedFrame < frameCandidates_.size() &&
            failedFrame < frameEvaluated_.size()) {
            frameCandidates_[failedFrame].clear();
            frameEvaluated_[failedFrame] = true;
        }
        sequenceStoppedFrame_ = failedFrame;
        stopSequenceDetection();
        updateCalibrationSamples();
        showStatusMessage(result->error.isEmpty()
            ? QStringLiteral("第 %1 帧少检，已暂停在本帧。修正检测参数并重新检测后再继续。").arg(frame_->value())
            : QStringLiteral("第 %1 帧少检或检测失败，已暂停在本帧。%2").arg(frame_->value()).arg(result->error));
        return;
    }
    if (result->frame == static_cast<std::uint32_t>(frame_->value() - 1)) {
        displayImage_ = std::move(result->image);
        displayFrame_ = result->frame;
        displayWidth_ = result->width;
        displayHeight_ = result->height;
        if (frameCacheProjection_ == projection_ &&
            frameOptionsRevision_ == result->optionsRevision &&
            result->frame < frameCandidates_.size() && result->frame < frameEvaluated_.size()) {
            if (result->detectCandidates)
                frameCandidates_[result->frame] = std::move(result->candidates);
            frameEvaluated_[result->frame] = true;
        }
        updateCalibrationSamples();
        updateFrame();
    }
    if (detectingSequence_) {
        const auto frameIndex = static_cast<std::size_t>(result->frame);
        const bool multiBall = calibrationMode_->currentIndex() == 1;
        const bool sparseMode = multiBall && targetSubsetValid_ &&
            (calibrationTarget_.ballCount() > 4 ||
             selectedTargetIndices_.size() < calibrationTarget_.ballCount());
        const auto expectedCount = multiBall
            ? static_cast<std::size_t>(selectedTargetIndices_.size()) : 2;
        const auto detectedCount = filteredCandidates(frameCandidates_[frameIndex]).size();
        if (!sparseMode && expectedCount > 0 && detectedCount < expectedCount) {
            sequenceStoppedFrame_ = frameIndex;
            runCalibrationAfterSequence_ = false;
            stopSequenceDetection();
            updateCalibrationSamples();
            updateFrame();
            showStatusMessage(QStringLiteral("第 %1 帧仅检出 %2 个球，少检 %3 个，序列已暂停。检查图像或 ROI 后继续标定。")
                .arg(frameIndex + 1).arg(detectedCount).arg(expectedCount - detectedCount));
            return;
        }
        if (!sparseMode && expectedCount > 0 && detectedCount > expectedCount) {
            showStatusMessage(calibrationMode_->currentIndex() == 1
                ? QStringLiteral("第 %1 帧多检 %2 个球，标定按 Y 排序取所选靶点，继续检测。")
                    .arg(frameIndex + 1).arg(detectedCount - expectedCount).arg(expectedCount)
                : QStringLiteral("第 %1 帧多检 %2 个球，标定取 Y 最上和最下两个，继续检测。")
                    .arg(frameIndex + 1).arg(detectedCount - expectedCount));
        }
        auto next = frameEvaluated_.end();
        for (auto frame = frameEvaluated_.begin(); frame != frameEvaluated_.end(); ++frame) {
            const auto index = static_cast<std::size_t>(frame - frameEvaluated_.begin());
            if (!isPlannedFrame(index)) continue;
            if (!*frame) {
                next = frame;
                break;
            }
            const auto count = filteredCandidates(frameCandidates_[index]).size();
            if (!sparseMode && expectedCount > 0 && count < expectedCount) {
                sequenceStoppedFrame_ = index;
                runCalibrationAfterSequence_ = false;
                stopSequenceDetection();
                updateCalibrationSamples();
                frame_->setValue(static_cast<int>(index + 1));
                showStatusMessage(QStringLiteral("第 %1 帧少检，序列已暂停。检查图像或 ROI 后继续标定。")
                    .arg(index + 1));
                return;
            }
        }
        if (next != frameEvaluated_.end()) {
            const int nextFrame = static_cast<int>(next - frameEvaluated_.begin()) + 1;
            if (frame_->value() == nextFrame) updateFrame();
            else frame_->setValue(nextFrame);
            return;
        }
        const bool runCalibrationWhenReady = runCalibrationAfterSequence_;
        detectingSequence_ = false;
        updateCalibrationSamples();
        runCalibrationAfterSequence_ = false;
        updateSequenceControls();
        if (runCalibrationWhenReady && calibrationReady_) runCalibration();
    }
    updateFrame();
}

void CalibPage::updateCalibrationSamples() {
    std::vector<CalibCenterSample> samples;
    const bool multiBall = calibrationMode_->currentIndex() == 1;
    const bool subsetMode = multiBall && targetSubsetValid_ &&
        selectedTargetIndices_.size() < calibrationTarget_.ballCount();
    const auto ballCount = multiBall ? static_cast<std::size_t>(selectedTargetIndices_.size()) : 2;
    std::size_t evaluatedFrames = 0;
    std::size_t acceptedFrames = 0;
    std::size_t underDetectedFrames = 0;
    std::size_t overDetectedFrames = 0;
    std::optional<std::size_t> firstUnderDetectedFrame;
    std::array<std::uint32_t, CALIB_MAX_TARGETS> targetSampleCounts{};
    const auto requiredBallCount = multiBall && calibrationTarget_.distanceBased ? 4u : 3u;
    const std::size_t stride = frameStride_
        ? static_cast<std::size_t>(std::max(1, frameStride_->value())) : 1u;
    const std::size_t plannedTotal = plannedFrameCount();
    std::vector<bool> plannedEvaluated;
    if (validProjection(projection_)) {
        plannedEvaluated.assign(frameCandidates_.size(), false);
        std::vector<std::vector<BallDetectionForestCandidate>> orderedFrames(frameCandidates_.size());
        for (std::size_t frameIndex = 0; frameIndex < frameCandidates_.size(); ++frameIndex) {
            if (!isPlannedFrame(frameIndex) || !frameEvaluated_[frameIndex]) continue;
            plannedEvaluated[frameIndex] = true;
            ++evaluatedFrames;
            orderedFrames[frameIndex] = filteredCandidates(frameCandidates_[frameIndex]);
            if (orderedFrames[frameIndex].size() > ballCount) ++overDetectedFrames;
        }

        if (multiBall && targetSubsetValid_ && ballCount >= requiredBallCount) {
            const bool legacyFullRankTarget = !subsetMode && calibrationTarget_.ballCount() <= 4;
            const auto tracked = trackVisibleTargets(orderedFrames, plannedEvaluated,
                static_cast<std::size_t>(calibrationTarget_.ballCount()), selectedTargetIndices_,
                subsetMode || legacyFullRankTarget, stride);
            samples = tracked.samples;
            targetSampleCounts = tracked.targetSampleCounts;
            acceptedFrames = subsetMode ? tracked.completeFrames : tracked.framesWithSamples;
            underDetectedFrames = subsetMode ? tracked.incompleteFrames : 0;
            if (underDetectedFrames) {
                for (std::size_t frameIndex = tracked.anchorFrame;
                     frameIndex < frameCandidates_.size(); ++frameIndex) {
                    if (!plannedEvaluated[frameIndex]) continue;
                    const auto firstSample = std::lower_bound(samples.begin(), samples.end(), frameIndex,
                        [](const CalibCenterSample& sample, std::size_t index) {
                            return sample.frameIndex < index;
                        });
                    if (firstSample == samples.end() || firstSample->frameIndex != frameIndex) {
                        firstUnderDetectedFrame = frameIndex;
                        break;
                    }
                }
            }
        } else if (!multiBall) {
            for (std::size_t frameIndex = 0; frameIndex < orderedFrames.size(); ++frameIndex) {
                if (!plannedEvaluated[frameIndex]) continue;
                const auto& ordered = orderedFrames[frameIndex];
                if (ordered.size() < ballCount) {
                    ++underDetectedFrames;
                    if (!firstUnderDetectedFrame) firstUnderDetectedFrame = frameIndex;
                    continue;
                }
                ++acceptedFrames;
                const auto& top = ordered.front();
                const auto& bottom = ordered.back();
                samples.push_back({static_cast<std::uint32_t>(frameIndex), 0, top.x, top.y});
                samples.push_back({static_cast<std::uint32_t>(frameIndex), 1, bottom.x, bottom.y});
            }
        }
    }

    const bool changed = samples.size() != calibrationSamples_.size() ||
        !std::equal(samples.begin(), samples.end(), calibrationSamples_.begin(), calibrationSamples_.end(),
            [](const CalibCenterSample& left, const CalibCenterSample& right) {
                return left.frameIndex == right.frameIndex && left.ballIndex == right.ballIndex &&
                    left.centerXpx == right.centerXpx && left.centerYpx == right.centerYpx;
            });
    if (changed) {
        ++calibrationInputRevision_;
        calibrationReady_ = false;
        if (calibrationComputation_)
            calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    }
    calibrationSamples_ = std::move(samples);
    calibrationTargetSampleCounts_ = targetSampleCounts;
    const auto qualifiedTargets = std::count_if(targetSampleCounts.begin(),
        targetSampleCounts.begin() + static_cast<std::ptrdiff_t>(calibrationTarget_.ballCount()),
        [](std::uint32_t count) { return count >= 8; });
    calibrationReady_ = targetSubsetValid_ &&
        (multiBall ? qualifiedTargets >= static_cast<std::ptrdiff_t>(requiredBallCount) : acceptedFrames >= 8) &&
        validProjection(projection_) && !detectingSequence_ &&
        !calibrationFiltersDirty_ &&
        evaluatedFrames == plannedTotal && (!underDetectedFrames || subsetMode) &&
        !sequenceStoppedFrame_.has_value();
    QStringList countWarnings;
    if (multiBall && !targetSubsetValid_)
        countWarnings.push_back(targetSubset_->toolTip());
    if (multiBall && targetSubsetValid_ && ballCount < requiredBallCount)
        countWarnings.push_back(QStringLiteral("当前选择 %1 个球，几何标定至少需要 %2 个靶点。")
            .arg(ballCount).arg(requiredBallCount));
    if (underDetectedFrames && subsetMode)
        countWarnings.push_back(subsetMode
            ? QStringLiteral("%1 帧缺少至少一个所选靶点球心，已从标定样本中跳过；首个缺失帧 %2。")
                .arg(underDetectedFrames).arg(firstUnderDetectedFrame.value_or(0) + 1)
            : QStringLiteral("少检的 %1 帧，第 %2 帧%3等待重新检测。")
                .arg(underDetectedFrames).arg(firstUnderDetectedFrame.value_or(0) + 1)
                .arg(sequenceStoppedFrame_ ? QStringLiteral("已停下，") : QStringLiteral("不纳入标定，")));
    if (overDetectedFrames)
        countWarnings.push_back(QStringLiteral("多检的 %1 帧仍参与标定，额外球心不传入标定模块。")
            .arg(overDetectedFrames));
    const QString countWarning = countWarnings.join('\n');
    QString selectedIds;
    for (const int index : selectedTargetIndices_) {
        if (!selectedIds.isEmpty()) selectedIds += QLatin1Char(',');
        selectedIds += QString::number(index + 1);
    }
    QStringList targetCounts;
    for (int index = 0; index < calibrationTarget_.ballCount(); ++index)
        targetCounts.push_back(QStringLiteral("%1:%2").arg(index + 1)
            .arg(targetSampleCounts[static_cast<std::size_t>(index)]));
    const QString countSummary = multiBall
        ? QStringLiteral("\n完整靶几何 %1 点，所选 ID %2/%1：%3。跨帧稳定轨迹观测数（ID:样本）%4。未观测靶点仍保留在标定几何中。")
            .arg(calibrationTarget_.ballCount()).arg(ballCount).arg(selectedIds)
            .arg(targetCounts.join(QLatin1Char(',')))
        : QStringLiteral("\n球数不足 %1 帧，多检 %2 帧，双球标定取 Y 最上和最下两个。")
            .arg(underDetectedFrames).arg(overDetectedFrames);
    const QString strideNote = stride > 1
        ? QStringLiteral("\n跳帧步长 %1：整序列 %2 帧中每隔 %1 帧检测一次。")
            .arg(stride).arg(validProjection(projection_) ? projection_->depth() : 0)
        : QString();
    calibrationSampleSummary_->setText(QStringLiteral("已检测 %1 / %2 帧，可用于标定 %3 帧，球心 %4 个。%5%6%7")
        .arg(evaluatedFrames).arg(plannedTotal)
        .arg(acceptedFrames).arg(calibrationSamples_.size()).arg(countSummary)
        .arg(countWarning).arg(strideNote));
    if (underDetectedFrames > 0 && !subsetMode && !multiBall) {
        if (hasCalibrationResult_ ||
            (calibrationComputation_ && !calibrationComputation_->cancelled.load(std::memory_order_relaxed)))
            ++calibrationInputRevision_;
        if (calibrationComputation_)
            calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
        hasCalibrationResult_ = false;
        applyCalibration_->setEnabled(false);
        calibrationResultLabel_->setText(QStringLiteral("序列存在少检帧，请检查图像或 ROI 后重新运行标定。"));
    } else if (changed || !hasCalibrationResult_) {
        hasCalibrationResult_ = false;
        applyCalibration_->setEnabled(false);
        calibrationResultLabel_->setText(multiBall
            ? QStringLiteral("加载球靶 JSON/CSV 后，按 Y 排序对应所选编号。ROI 仅筛选传入标定的全图球心，至少需要 8 帧。")
            : QStringLiteral("双球标定从 ROI 内的候选中取 Y 最上和最下两个球心，至少需要 8 帧。"));
    }
    updatePrimaryAction();
}

void CalibPage::loadCalibrationTarget() {
    QFileDialog dialog(this, QStringLiteral("加载多球标定靶"));
    dialog.setObjectName(QStringLiteral("calibrationTargetFileDialog"));
    dialog.setFileMode(QFileDialog::ExistingFile);
    dialog.setNameFilter(QStringLiteral("标靶文件 (*.json *.csv);;JSON 文件 (*.json);;CSV 文件 (*.csv)"));
    if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) return;
    const auto path = dialog.selectedFiles().front();
    vg::calibration::CalibrationTargetConfig target;
    QString error;
    if (!vg::calibration::loadCalibrationTargetConfig(path, target, error)) {
        QMessageBox::warning(this, QStringLiteral("球靶文件无效"), error);
        return;
    }
    calibrationTarget_ = std::move(target);
    calibrationTargetPath_ = path;
    targetSubset_->clear();
    updateTargetSubset();
    ++calibrationInputRevision_;
    if (calibrationComputation_)
        calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    stopSequenceDetection();
    sequenceStoppedFrame_.reset();
    targetSummary_->setToolTip(path);
    updateTargetSummary();
    hasCalibrationResult_ = false;
    updateCalibrationSamples();
}

bool CalibPage::parseTargetSubset(const QString& text, QVector<int>& targetIndices,
                                  QString& error) const {
    targetIndices.clear();
    error.clear();
    const int targetCount = calibrationTarget_.ballCount();
    if (targetCount <= 0) {
        error = QStringLiteral("请先加载球靶文件。");
        return false;
    }
    const QString input = text.trimmed();
    if (input.isEmpty()) {
        targetIndices.reserve(targetCount);
        for (int index = 0; index < targetCount; ++index) targetIndices.push_back(index);
        return true;
    }

    const QStringList groups = input.split(QLatin1Char(','), Qt::KeepEmptyParts);
    const QRegularExpression groupPattern(QStringLiteral("^\\s*(\\d+)\\s*(?:-\\s*(\\d+)\\s*)?$"));
    QVector<bool> included(targetCount, false);
    for (const QString& group : groups) {
        const auto match = groupPattern.match(group);
        if (!match.hasMatch()) {
            error = QStringLiteral("靶点编号格式无效，请使用 1-10 或 1,3,5。");
            return false;
        }
        bool firstOk = false;
        bool lastOk = false;
        const int first = match.captured(1).toInt(&firstOk);
        const int last = match.captured(2).isEmpty()
            ? first : match.captured(2).toInt(&lastOk);
        if (match.captured(2).isEmpty()) lastOk = true;
        if (!firstOk || !lastOk || first < 1 || last < first || last > targetCount) {
            error = QStringLiteral("靶点编号必须在 1 到 %1 之间，范围需从小到大。")
                .arg(targetCount);
            return false;
        }
        for (int id = first; id <= last; ++id) {
            const int index = id - 1;
            if (included[index]) {
                error = QStringLiteral("靶点编号 %1 重复，请检查选择范围。").arg(id);
                return false;
            }
            included[index] = true;
        }
    }
    for (int index = 0; index < targetCount; ++index)
        if (included[index]) targetIndices.push_back(index);
    if (targetIndices.isEmpty()) {
        error = QStringLiteral("至少选择一个靶点编号。");
        return false;
    }
    return true;
}

void CalibPage::updateTargetSubset() {
    QVector<int> nextIndices;
    QString error;
    targetSubsetValid_ = parseTargetSubset(targetSubset_->text(), nextIndices, error);
    selectedTargetIndices_ = std::move(nextIndices);
    stopSequenceDetection();
    ++calibrationInputRevision_;
    if (calibrationComputation_)
        calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    hasCalibrationResult_ = false;
    applyCalibration_->setEnabled(false);
    targetSubset_->setProperty("selectionError", error);
    targetSubset_->setToolTip(error.isEmpty()
        ? QStringLiteral("留空使用全部球靶编号。可用编号 1–%1。").arg(calibrationTarget_.ballCount())
        : error);
    updateTargetSummary();
    updateCalibrationSamples();
}

std::vector<double> CalibPage::distanceMatrixForTargets(
    const vg::calibration::CalibrationTargetConfig& target, const QVector<int>& targetIndices) const {
    const auto originalCount = static_cast<std::size_t>(target.ballCount());
    std::vector<double> distances;
    distances.reserve(static_cast<std::size_t>(targetIndices.size() * targetIndices.size()));
    for (const int row : targetIndices)
        for (const int column : targetIndices)
            distances.push_back(target.distancesMm.at(static_cast<std::size_t>(row) * originalCount +
                static_cast<std::size_t>(column)));
    return distances;
}

void CalibPage::updateTargetSummary() {
    const int targetCount = calibrationTarget_.ballCount();
    if (targetCount == 0) {
        targetSummary_->setText(QStringLiteral("请选择含 XYZ 坐标或球间距离矩阵的 JSON，或三行 XYZ CSV。"));
        return;
    }

    const QString fileName = QFileInfo(calibrationTargetPath_).fileName();
    const QString type = calibrationTarget_.distanceBased
        ? QStringLiteral("球间距离矩阵") : QStringLiteral("三维坐标");
    if (!targetSubsetValid_) {
        targetSummary_->setText(QStringLiteral("%1 个球 · %2\n%3\n编号选择无效：%4")
            .arg(targetCount).arg(type, fileName).arg(targetSubset_->toolTip()));
        return;
    }

    QStringList ids;
    ids.reserve(selectedTargetIndices_.size());
    for (const int index : selectedTargetIndices_) ids.push_back(QString::number(index + 1));
    targetSummary_->setText(QStringLiteral("%1 个球 · %2\n%3\n参与标定 %4/%1 个，靶点 ID：%5。未填写编号时使用全部球靶。")
        .arg(targetCount).arg(type, fileName).arg(selectedTargetIndices_.size()).arg(ids.join(QLatin1Char(','))));
    targetSummary_->setToolTip(QStringLiteral("%1 · %2 selected IDs: %3")
        .arg(fileName).arg(selectedTargetIndices_.size()).arg(ids.join(QLatin1Char(','))));
}

void CalibPage::updateCalibrationMode() {
    ++calibrationInputRevision_;
    if (calibrationComputation_)
        calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    stopSequenceDetection();
    sequenceStoppedFrame_.reset();
    const bool multiBall = calibrationMode_->currentIndex() == 1;
    ballDistance_->setVisible(!multiBall);
    ballDistanceLabel_->setVisible(!multiBall);
    loadTarget_->setVisible(multiBall);
    targetSummary_->setVisible(multiBall);
    targetSubset_->setVisible(multiBall);
    if (calibrationTarget_.ballCount() == 0) {
        targetSummary_->setText(QStringLiteral("请选择包含 CalibBalls 三维坐标、球间距离矩阵或三行 XYZ CSV 的标靶文件。"));
    }
    hasCalibrationResult_ = false;
    updateCalibrationSamples();
}

void CalibPage::updateRoiControls(bool reset) {
    const QSignalBlocker leftBlocker(roiLeft_);
    const QSignalBlocker topBlocker(roiTop_);
    const QSignalBlocker widthBlocker(roiWidth_);
    const QSignalBlocker heightBlocker(roiHeight_);
    const int width = validProjection(projection_) ? static_cast<int>(projection_->width()) : 0;
    const int height = validProjection(projection_) ? static_cast<int>(projection_->height()) : 0;
    const bool valid = width >= 3 && height >= 3;
    selectRoi_->setEnabled(valid);
    if (reset || !valid) selectRoi_->setChecked(false);
    for (auto* editor : {roiLeft_, roiTop_, roiWidth_, roiHeight_}) editor->setEnabled(valid);
    roiLeft_->setRange(0, std::max(0, width - 3));
    roiTop_->setRange(0, std::max(0, height - 3));
    if (!valid) {
        roiState_ = {};
        return;
    }
    QRect state = roiState_;
    if (reset && state.isEmpty()) state = QRect(0, 0, width, height);
    if (state.isEmpty()) state = QRect(0, 0, width, height);
    const int left = std::clamp(state.left(), 0, std::max(0, width - 3));
    const int top = std::clamp(state.top(), 0, std::max(0, height - 3));
    const int right = std::clamp(state.right() + 1, left + 3, width);
    const int bottom = std::clamp(state.bottom() + 1, top + 3, height);
    roiLeft_->setValue(left);
    roiTop_->setValue(top);
    roiWidth_->setRange(3, std::max(3, width - left));
    roiHeight_->setRange(3, std::max(3, height - top));
    roiWidth_->setValue(right - left);
    roiHeight_->setValue(bottom - top);
    roiState_ = QRect(left, top, right - left, bottom - top);
}

void CalibPage::toggleSequenceDetection() {
    if (detectingSequence_) {
        stopSequenceDetection();
        updateCalibrationSamples();
        return;
    }
    if (!validProjection(projection_)) return;
    if (calibrationMode_->currentIndex() == 1 && !targetSubsetValid_) return;
    const bool multiBall = calibrationMode_->currentIndex() == 1;
    const bool sparseMode = multiBall && targetSubsetValid_ &&
        (calibrationTarget_.ballCount() > 4 ||
         selectedTargetIndices_.size() < calibrationTarget_.ballCount());
    const std::size_t expectedCount = multiBall
        ? static_cast<std::size_t>(selectedTargetIndices_.size()) : 2;
    auto next = frameEvaluated_.end();
    sequenceStoppedFrame_.reset();
    for (auto frame = frameEvaluated_.begin(); frame != frameEvaluated_.end(); ++frame) {
        const auto frameIndex = static_cast<std::size_t>(frame - frameEvaluated_.begin());
        if (!isPlannedFrame(frameIndex)) continue;
        if (!*frame) {
            next = frame;
            break;
        }
        const auto detected = filteredCandidates(frameCandidates_[frameIndex]).size();
        if (!sparseMode && expectedCount > 0 && detected < expectedCount) {
            sequenceStoppedFrame_ = frameIndex;
            runCalibrationAfterSequence_ = false;
            updateCalibrationSamples();
            frame_->setValue(static_cast<int>(frameIndex + 1));
            showStatusMessage(QStringLiteral("第 %1 帧筛选后仅有 %2 个球，少 %3 个，序列已暂停。调整 ROI 后重新检查。")
                .arg(frameIndex + 1).arg(detected).arg(expectedCount - detected));
            return;
        }
    }
    if (next == frameEvaluated_.end()) {
        showStatusMessage(QStringLiteral("当前参数下整个序列均已检测。"));
        const bool runCalibrationWhenReady = runCalibrationAfterSequence_;
        detectingSequence_ = false;
        updateCalibrationSamples();
        runCalibrationAfterSequence_ = false;
        updateSequenceControls();
        if (runCalibrationWhenReady && calibrationReady_) runCalibration();
        return;
    }
    detectingSequence_ = true;
    updateSequenceControls();
    updateCalibrationSamples();
    const int nextFrame = static_cast<int>(next - frameEvaluated_.begin()) + 1;
    if (frame_->value() == nextFrame) updateFrame();
    else frame_->setValue(nextFrame);
}

void CalibPage::stopSequenceDetection() {
    detectingSequence_ = false;
    runCalibrationAfterSequence_ = false;
    updateSequenceControls();
}

void CalibPage::updateSequenceControls() {
    const bool valid = validProjection(projection_);
    const bool multipleFrames = valid && projection_->depth() > 1 && !detectingSequence_;
    frame_->setEnabled(valid && !detectingSequence_);
    frameSlider_->setEnabled(multipleFrames);
    frameStride_->setEnabled(valid && !detectingSequence_);
    findChild<QPushButton*>(QStringLiteral("previousProjectionFrame"))->setEnabled(multipleFrames);
    findChild<QPushButton*>(QStringLiteral("nextProjectionFrame"))->setEnabled(multipleFrames);
    updatePrimaryAction();
}

void CalibPage::updatePrimaryAction() {
    const bool valid = validProjection(projection_);
    const bool multiBall = calibrationMode_->currentIndex() == 1;
    const auto minimumTargets = calibrationTarget_.distanceBased ? 4 : 3;
    const bool validTargetSubset = !multiBall || (targetSubsetValid_ &&
        selectedTargetIndices_.size() >= minimumTargets);
    calibrate_->setEnabled(valid && !calibrationWorker_ && validTargetSubset);
    if (detectingSequence_) {
        calibrate_->setText(QStringLiteral("停止检测"));
    } else if (calibrationWorker_) {
        const bool cancelling = calibrationComputation_ &&
            calibrationComputation_->cancelled.load(std::memory_order_relaxed);
        calibrate_->setEnabled(!cancelling);
        calibrate_->setText(cancelling ? QStringLiteral("等待本次计算结束") : QStringLiteral("取消标定"));
    } else if (calibrationReady_ && !calibrationFiltersDirty_) {
        calibrate_->setEnabled(validTargetSubset);
        calibrate_->setText(QStringLiteral("运行几何标定"));
    } else if (calibrationFiltersDirty_) {
        calibrate_->setEnabled(valid && validTargetSubset);
        calibrate_->setText(QStringLiteral("应用 ROI 并运行标定"));
    } else {
        calibrate_->setEnabled(valid && validTargetSubset);
        calibrate_->setText(QStringLiteral("检测全序列并运行标定"));
    }
}

void CalibPage::runCalibration() {
    if (calibrationWorker_) {
        ++calibrationInputRevision_;
        if (calibrationComputation_)
            calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
        calibrate_->setEnabled(false);
        calibrate_->setText(QStringLiteral("等待本次计算结束"));
        calibrationResultLabel_->setText(QStringLiteral("已请求取消本次结果。当前计算结束后可重新运行。"));
        return;
    }
    if (!calibrate_->isEnabled() || !validProjection(projection_) || !calibrationReady_ ||
        calibrationFiltersDirty_) return;
    if (calibrationMode_->currentIndex() == 1 && !targetSubsetValid_) return;
    ++calibrationInputRevision_;
    CalibConfig config{};
    config.PxSize = pixelSizeX_->value();
    config.PySize = pixelSizeY_->value();
    config.ImageWidth = projection_->width();
    config.ImageHeight = projection_->height();
    config.AngleExtent = angleExtent_->value();
    config.ImageQuantity = projection_->depth();
    config.RotateDirection = rotationDirection_->currentIndex();
    calibrationConfig_ = config;

    hasCalibrationResult_ = false;
    applyCalibration_->setEnabled(false);
    calibrate_->setText(QStringLiteral("取消标定"));
    calibrate_->setEnabled(true);
    calibrationProgress_->show();
    calibrationProgress_->setValue(0);
    calibrationResultLabel_->setText(QStringLiteral("正在后台求解几何参数。可取消本次结果，当前计算会运行结束。"));

    auto computation = std::make_unique<CalibrationComputationResult>();
    computation->inputRevision = calibrationInputRevision_;
    computation->config = config;
    const CalibResult initialResult{};
    computation->result = initialResult;
    const bool multiBall = calibrationMode_->currentIndex() == 1;
    const auto target = calibrationTarget_;
    QVector<int> allTargetIndices;
    allTargetIndices.reserve(target.ballCount());
    for (int index = 0; index < target.ballCount(); ++index) allTargetIndices.push_back(index);
    const auto fullDistances = target.distanceBased
        ? distanceMatrixForTargets(target, allTargetIndices) : std::vector<double>{};
    const auto samples = calibrationSamples_;
    const double ballDistance = ballDistance_->value();
    calibrationComputation_ = std::move(computation);
    auto* computationPtr = calibrationComputation_.get();
    activeCalibrationRevision_ = calibrationInputRevision_;
    auto* worker = QThread::create([computationPtr, multiBall, target, fullDistances, samples, ballDistance] {
        if (computationPtr->cancelled.load(std::memory_order_relaxed)) return;
        if (!multiBall) {
            computationPtr->status = Calib_Run(&computationPtr->config, ballDistance, samples.data(),
                                             samples.size(), &computationPtr->result);
        } else {
            CalibSparseMultiResult sparseResult{};
            if (target.distanceBased) {
                computationPtr->status = Calib_RunMultiDistancesSparse(&computationPtr->config,
                    fullDistances.data(), static_cast<std::uint32_t>(target.ballCount()),
                    target.distanceToleranceMm, samples.data(), samples.size(), &sparseResult);
            } else {
                std::vector<CalibTargetPoint> points;
                points.reserve(static_cast<std::size_t>(target.ballCount()));
                for (const auto& point : target.points) {
                    points.push_back({point.xMm, point.yMm, point.zMm});
                }
                computationPtr->status = Calib_RunMultiSparse(&computationPtr->config, points.data(),
                    points.size(), samples.data(), samples.size(), &sparseResult);
            }
            const auto& multiResult = sparseResult.calibration;
            computationPtr->targetSampleCounts = {};
            std::copy(std::begin(sparseResult.targetSampleCounts), std::end(sparseResult.targetSampleCounts),
                computationPtr->targetSampleCounts.begin());
            auto& result = computationPtr->result;
            result.SDD = multiResult.SDD;
            result.SOD = multiResult.SOD;
            result.DetectorOffsetH = multiResult.DetectorOffsetH;
            result.DetectorOffsetV = multiResult.DetectorOffsetV;
            result.AxisRotateX = multiResult.AxisRotateX;
            result.AxisRotateY = multiResult.AxisRotateY;
            result.AxisOffsetH = multiResult.AxisOffsetH;
            result.rmsPx = multiResult.rmsPx;
            result.maxAbsResidualPx = multiResult.maxAbsResidualPx;
            result.sampleCount = multiResult.sampleCount;
        }
        if (computationPtr->status != CALIB_SUCCESS)
            computationPtr->error = QString::fromUtf8(Calib_GetLastError());
    });
    worker->setParent(this);
    connect(worker, &QThread::finished, this,
        [this, workerGuard = QPointer<QThread>(worker)] {
            if (!workerGuard) return;
            finishCalibration(workerGuard.data());
            workerGuard->deleteLater();
        }, Qt::QueuedConnection);
    calibrationWorker_ = worker;
    worker->start();
}

void CalibPage::finishCalibration(QThread* worker) {
    if (calibrationWorker_ != worker || !calibrationComputation_) return;
    auto computation = std::move(calibrationComputation_);
    calibrationWorker_ = nullptr;
    calibrationProgress_->hide();
    calibrate_->setText(calibrationReady_ ? QStringLiteral("运行几何标定")
                                         : QStringLiteral("检测全序列并运行标定"));
    updatePrimaryAction();
    if (computation->cancelled.load(std::memory_order_relaxed) ||
        computation->inputRevision != calibrationInputRevision_ ||
        activeCalibrationRevision_ != computation->inputRevision) {
        updateCalibrationSamples();
        calibrationResultLabel_->setText(QStringLiteral("本次标定已取消，或输入发生变化，未应用旧结果。"));
        return;
    }
    updateCalibrationSamples();
    if (computation->inputRevision != calibrationInputRevision_ ||
        activeCalibrationRevision_ != computation->inputRevision) {
        calibrationResultLabel_->setText(QStringLiteral("输入在标定完成前发生变化，未应用旧结果。"));
        return;
    }
    const bool sparseMode = calibrationMode_->currentIndex() == 1 && targetSubsetValid_ &&
        (calibrationTarget_.ballCount() > 4 ||
         selectedTargetIndices_.size() < calibrationTarget_.ballCount());
    for (std::size_t frameIndex = 0; !sparseMode && frameIndex < frameCandidates_.size(); ++frameIndex) {
        if (!isPlannedFrame(frameIndex) || !frameEvaluated_[frameIndex]) continue;
        const auto expected = calibrationMode_->currentIndex() == 1
            ? static_cast<std::size_t>(calibrationTarget_.ballCount()) : 2;
        const auto detected = filteredCandidates(frameCandidates_[frameIndex]).size();
        if (expected > 0 && detected < expected) {
            hasCalibrationResult_ = false;
            applyCalibration_->setEnabled(false);
            calibrationResultLabel_->setText(QStringLiteral("序列存在少检帧，本次标定结果已丢弃。"));
            return;
        }
    }
    if (computation->status != CALIB_SUCCESS) {
        calibrationResultLabel_->setText(QStringLiteral("标定失败（%1）：%2")
            .arg(static_cast<int>(computation->status)).arg(computation->error));
        return;
    }

    const auto& result = computation->result;
    calibrationResult_ = result;
    calibrationTargetSampleCounts_ = computation->targetSampleCounts;
    calibrationConfig_ = computation->config;
    hasCalibrationResult_ = true;
    applyCalibration_->setEnabled(true);
    calibrationResultLabel_->setText(QStringLiteral(
        "SDD  %1 mm\nSOD  %2 mm\n探测器偏移 H / V  %3 / %4 mm\n转轴旋转 X / Y  %5° / %6°\n转轴水平偏移  %7 mm\n像素 RMS  %8\n最大绝对残差  %9 px\n样本数  %10")
        .arg(result.SDD, 0, 'f', 3).arg(result.SOD, 0, 'f', 3)
        .arg(result.DetectorOffsetH, 0, 'f', 3).arg(result.DetectorOffsetV, 0, 'f', 3)
        .arg(result.AxisRotateX, 0, 'f', 4).arg(result.AxisRotateY, 0, 'f', 4)
        .arg(result.AxisOffsetH, 0, 'f', 3).arg(result.rmsPx, 0, 'f', 4)
        .arg(result.maxAbsResidualPx, 0, 'f', 4).arg(result.sampleCount));
    if (calibrationMode_->currentIndex() == 1) {
        QStringList sampleCounts;
        for (int index = 0; index < calibrationTarget_.ballCount(); ++index)
            sampleCounts.push_back(QStringLiteral("%1:%2").arg(index + 1)
                .arg(calibrationTargetSampleCounts_[static_cast<std::size_t>(index)]));
        calibrationResultLabel_->setText(calibrationResultLabel_->text() +
            QStringLiteral("\n靶点观测数 ID:样本  %1").arg(sampleCounts.join(QLatin1Char(','))));
    }
}

void CalibPage::applyCalibrationResult() {
    if (hasCalibrationResult_) Q_EMIT applyGeometryRequested(calibrationResult_, calibrationConfig_);
}
