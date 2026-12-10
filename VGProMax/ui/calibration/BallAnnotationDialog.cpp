#include "BallAnnotationDialog.h"
#include "../widgets/FluentControlsStyle.h"
#include "../widgets/WheelNeutralEditors.h"

#include <QCloseEvent>
#include <QComboBox>
#include <QDataStream>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QSaveFile>
#include <QShowEvent>
#include <QSpinBox>
#include <QStyle>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <tiffio.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <utility>
#include <unordered_set>

using namespace vg::calibration::ball;

namespace {

constexpr quint32 modelFileMagic = 0x31425356; // "VSB1" in little-endian output.
constexpr quint32 modelFileVersion = 1;
constexpr qint64 maximumImportBytes = 1024 * 1024;
constexpr qint64 modelHeaderBytes = 24;

struct FrameAnnotation {
    std::uint32_t frame = 0;
    std::vector<PointLabel> labels;
    std::vector<LabelRegion> regions;
};

bool isCancelled(const std::shared_ptr<std::atomic_bool>& cancelled) {
    return cancelled->load(std::memory_order_relaxed);
}

QImage makeDisplayImage(std::span<const std::uint16_t> pixels, int width, int height,
                        const Cancel& cancelled) {
    if (pixels.empty() || width <= 0 || height <= 0 || cancelled()) return {};

    try {
        std::array<std::uint64_t, 65536> histogram{};
        for (std::uint32_t y = 0; y < static_cast<std::uint32_t>(height); ++y) {
            if ((y & 31u) == 0 && cancelled()) return {};
            const auto row = static_cast<std::size_t>(y) * width;
            for (int x = 0; x < width; ++x) ++histogram[pixels[row + x]];
        }

        const auto percentileValue = [&histogram, pixels](double percentile) {
            const auto target = static_cast<std::uint64_t>((pixels.size() - 1) * percentile);
            std::uint64_t sum = 0;
            for (std::size_t value = 0; value < histogram.size(); ++value) {
                sum += histogram[value];
                if (sum > target) return static_cast<int>(value);
            }
            return 65535;
        };

        const int low = percentileValue(0.005);
        const int high = std::max(low + 1, percentileValue(0.995));
        QImage image(width, height, QImage::Format_Grayscale8);
        if (image.isNull()) return {};
        const double scale = 255.0 / (high - low);
        for (int y = 0; y < height; ++y) {
            if ((y & 31) == 0 && cancelled()) return {};
            auto* row = image.scanLine(y);
            const auto source = static_cast<std::size_t>(y) * width;
            for (int x = 0; x < width; ++x) {
                const int value = pixels[source + x];
                row[x] = static_cast<uchar>(std::clamp((value - low) * scale, 0.0, 255.0));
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

FrameView frameView(const vg::app::AppProjectionInput::Ptr& projection,
                    std::uint32_t frame, std::span<const std::uint16_t> pixels) {
    if (!validProjection(projection) || frame >= projection->depth()) return {};
    const auto width = projection->width();
    const auto height = projection->height();
    const auto frameSize = static_cast<std::size_t>(width) * height;
    const auto start = static_cast<std::size_t>(frame) * frameSize;
    if (frameSize > pixels.size() || start > pixels.size() - frameSize) return {};
    return {pixels.subspan(start, frameSize), width, height};
}

std::vector<FrameAnnotation> annotationsByFrame(const std::vector<BallFrameLabel>& annotations,
                                                 std::uint32_t width, std::uint32_t height,
                                                 std::uint32_t depth) {
    std::vector<FrameAnnotation> grouped;
    for (const auto& annotation : annotations) {
        if (annotation.frame >= depth) continue;
        if (annotation.regionLabel) {
            if (annotation.region.left >= width || annotation.region.top >= height ||
                annotation.region.right > width || annotation.region.bottom > height ||
                annotation.region.right <= annotation.region.left ||
                annotation.region.bottom <= annotation.region.top) continue;
        } else if (annotation.point.x >= width || annotation.point.y >= height) continue;
        auto frame = std::find_if(grouped.begin(), grouped.end(), [&annotation](const auto& item) {
            return item.frame == annotation.frame;
        });
        if (frame == grouped.end()) {
            grouped.push_back({annotation.frame, {}, {}});
            frame = std::prev(grouped.end());
        }
        if (annotation.regionLabel) frame->regions.push_back(annotation.region);
        else
            frame->labels.push_back(annotation.point);
    }
    std::sort(grouped.begin(), grouped.end(), [](const auto& left, const auto& right) {
        return left.frame < right.frame;
    });
    return grouped;
}

struct IndexedBallOverlay {
    double centerX = 0.0;
    double centerY = 0.0;
    double radius = 0.0;
    std::size_t area = 0;
};

std::optional<std::uint8_t> paletteIndex(std::uint16_t* red, std::uint16_t* green,
                                        std::uint16_t* blue, int entryCount,
                                        std::array<int, 3> color) {
    int bestDistance = std::numeric_limits<int>::max();
    int bestIndex = -1;
    for (int index = 0; index < entryCount; ++index) {
        const int dr = std::abs(static_cast<int>(red[index] / 257) - color[0]);
        const int dg = std::abs(static_cast<int>(green[index] / 257) - color[1]);
        const int db = std::abs(static_cast<int>(blue[index] / 257) - color[2]);
        const int distance = dr + dg + db;
        if (distance < bestDistance) {
            bestDistance = distance;
            bestIndex = index;
        }
    }
    if (bestIndex < 0 || bestDistance > 3) return std::nullopt;
    return static_cast<std::uint8_t>(bestIndex);
}

std::array<std::optional<IndexedBallOverlay>, 2> indexedBallCircles(
    std::span<const std::uint8_t> pixels, std::uint32_t width, std::uint32_t height,
    std::uint8_t brightIndex, std::uint8_t darkIndex, const Cancel& cancelled) {
    std::array<std::optional<IndexedBallOverlay>, 2> best;
    if (!width || !height || pixels.size() != static_cast<std::size_t>(width) * height) return best;
    try {
        const std::array colors{brightIndex, darkIndex};
        std::array<std::unordered_set<std::size_t>, 2> remaining;
        remaining[0].reserve(12000);
        remaining[1].reserve(12000);
        for (std::size_t index = 0; index < pixels.size(); ++index) {
            if ((index & 0x3ffff) == 0 && cancelled && cancelled()) return {};
            if (pixels[index] == colors[0]) remaining[0].insert(index);
            else if (pixels[index] == colors[1]) remaining[1].insert(index);
        }

        std::vector<std::size_t> pending;
        for (int colorIndex = 0; colorIndex < 2; ++colorIndex) {
            auto& pixelsToVisit = remaining[colorIndex];
            auto& selected = best[colorIndex];
            while (!pixelsToVisit.empty()) {
                pending.clear();
                const auto start = *pixelsToVisit.begin();
                pixelsToVisit.erase(start);
                pending.push_back(start);
                std::size_t area = 0;
                std::uint32_t minimumX = width, minimumY = height, maximumX = 0, maximumY = 0;
                double sumX = 0.0;
                double sumY = 0.0;
                while (!pending.empty()) {
                    if ((area & 0x3ff) == 0 && cancelled && cancelled()) return {};
                    const auto current = pending.back();
                    pending.pop_back();
                    const auto x = static_cast<std::uint32_t>(current % width);
                    const auto y = static_cast<std::uint32_t>(current / width);
                    ++area;
                    sumX += x;
                    sumY += y;
                    minimumX = std::min(minimumX, x);
                    minimumY = std::min(minimumY, y);
                    maximumX = std::max(maximumX, x);
                    maximumY = std::max(maximumY, y);
                    const int minimumNeighborY = std::max(0, static_cast<int>(y) - 1);
                    const int maximumNeighborY = std::min(static_cast<int>(height) - 1, static_cast<int>(y) + 1);
                    const int minimumNeighborX = std::max(0, static_cast<int>(x) - 1);
                    const int maximumNeighborX = std::min(static_cast<int>(width) - 1, static_cast<int>(x) + 1);
                    for (int neighborY = minimumNeighborY; neighborY <= maximumNeighborY; ++neighborY) {
                        for (int neighborX = minimumNeighborX; neighborX <= maximumNeighborX; ++neighborX) {
                            const auto neighbor = static_cast<std::size_t>(neighborY) * width + neighborX;
                            if (pixelsToVisit.erase(neighbor)) {
                                pending.push_back(neighbor);
                            }
                        }
                    }
                }
                const auto boundingWidth = maximumX - minimumX + 1;
                const auto boundingHeight = maximumY - minimumY + 1;
                const double aspect = static_cast<double>(std::min(boundingWidth, boundingHeight)) /
                                      std::max(boundingWidth, boundingHeight);
                if (area < 1000 || area > 10000 || boundingWidth < 120 || boundingHeight < 120 ||
                    boundingWidth > 240 || boundingHeight > 240 || aspect < 0.75) continue;
                if (!selected || area > selected->area) {
                    selected = IndexedBallOverlay{
                        sumX / area, sumY / area,
                        (static_cast<double>(boundingWidth) + boundingHeight - 2.0) / 4.0, area};
                }
            }
        }
        return best;
    } catch (...) {
        return {};
    }
}

std::uint32_t floatBitsChecksum(std::span<const float> values) noexcept {
    std::uint32_t hash = 2166136261u;
    for (const float value : values) {
        std::uint32_t bits = 0;
        static_assert(sizeof(bits) == sizeof(value));
        std::memcpy(&bits, &value, sizeof(bits));
        for (int byte = 0; byte < 4; ++byte) {
            hash ^= (bits >> (byte * 8)) & 0xffu;
            hash *= 16777619u;
        }
    }
    return hash;
}

bool readModelFile(const QString& path, Network& network, std::uint32_t& width, std::uint32_t& height) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() < modelHeaderBytes || file.size() > maximumImportBytes) return false;
    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
    quint32 magic = 0;
    quint32 version = 0;
    quint32 weightCount = 0;
    quint32 checksum = 0;
    quint32 modelWidth = 0;
    quint32 modelHeight = 0;
    stream >> magic >> version >> modelWidth >> modelHeight >> weightCount >> checksum;
    if (stream.status() != QDataStream::Ok ||
        magic != modelFileMagic || version != modelFileVersion ||
        weightCount != static_cast<quint32>(kNetworkWeightCount) ||
        modelWidth == 0 || modelHeight == 0 ||
        file.size() != static_cast<qint64>(modelHeaderBytes) + static_cast<qint64>(weightCount) * 4)
        return false;

    Network candidate;
    candidate.weights.resize(weightCount);
    for (auto& weight : candidate.weights) {
        stream >> weight;
        if (stream.status() != QDataStream::Ok || !std::isfinite(weight)) return false;
    }
    if (floatBitsChecksum(candidate.weights) != checksum || !candidate.trained()) return false;
    network = std::move(candidate);
    width = modelWidth;
    height = modelHeight;
    return true;
}

bool writeModelFile(const QString& path, const Network& network, std::uint32_t width, std::uint32_t height) {
    if (!network.trained() || width == 0 || height == 0) return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
    stream << modelFileMagic << modelFileVersion << width << height
           << static_cast<quint32>(network.weights.size()) << floatBitsChecksum(network.weights);
    for (const auto weight : network.weights) stream << weight;
    return stream.status() == QDataStream::Ok && file.commit();
}

double labeledLoss(const Network& network, FrameView frame, std::span<const PointLabel> labels,
                   const Cancel& cancel, const Progress& progress = {}) {
    if (!network.trained() || labels.empty()) return std::numeric_limits<double>::infinity();
    const auto input = prepare(frame, cancel, [progress](float value) {
        if (progress) progress(value * 0.5f);
    });
    if (input.features.empty() || cancel()) return std::numeric_limits<double>::infinity();
    const auto scores = predict(network, input, cancel, [progress](float value) {
        if (progress) progress(0.5f + value * 0.5f);
    });
    if (scores.scores.empty() || cancel()) return std::numeric_limits<double>::infinity();

    std::array<double, 2> totalLoss{};
    std::array<std::size_t, 2> counts{};
    const auto gridIndex = [step = scores.step](std::uint32_t pixel, std::uint32_t extent) {
        return static_cast<std::uint32_t>(std::min<std::uint64_t>(
            (static_cast<std::uint64_t>(pixel) + step / 2) / step, extent - 1));
    };
    const auto accumulate = [&](std::uint32_t x, std::uint32_t y, bool foreground) {
        const auto index = static_cast<std::size_t>(y) * scores.width + x;
        const double probability = std::clamp(static_cast<double>(scores.scores[index]), 1.0e-6, 1.0 - 1.0e-6);
        const auto classIndex = foreground ? std::size_t{1} : std::size_t{0};
        totalLoss[classIndex] += foreground ? -std::log(probability) : -std::log1p(-probability);
        ++counts[classIndex];
    };
    for (const auto& label : labels) {
        if (cancel()) return std::numeric_limits<double>::infinity();
        if (label.x >= frame.width || label.y >= frame.height) continue;
        accumulate(gridIndex(label.x, scores.width), gridIndex(label.y, scores.height), label.foreground);
    }
    if (cancel() || (!counts[0] && !counts[1])) return std::numeric_limits<double>::infinity();
    double loss = 0.0;
    std::size_t classCount = 0;
    for (std::size_t index = 0; index < counts.size(); ++index) {
        if (!counts[index]) continue;
        loss += totalLoss[index] / counts[index];
        ++classCount;
    }
    return loss / classCount;
}

std::vector<PointLabel> resampleTrainingPoints(std::span<const PointLabel> labels,
                                               std::uint32_t width, std::uint32_t height,
                                               std::uint32_t maximumPerClass) {
    std::array<std::vector<PointLabel>, 2> byClass;
    for (const auto& label : labels) {
        if (label.x >= width || label.y >= height) continue;
        byClass[label.foreground ? 1 : 0].push_back(label);
    }
    std::vector<PointLabel> balanced;
    for (const auto& classLabels : byClass) {
        const auto count = std::min<std::size_t>(classLabels.size(), maximumPerClass);
        for (std::size_t index = 0; index < count; ++index)
            balanced.push_back(classLabels[index * classLabels.size() / count]);
    }
    return balanced;
}

std::vector<TrainingSample> interleaveTrainingSamples(std::vector<TrainingSample> regionSamples,
                                                       std::vector<TrainingSample> pointSamples) {
    std::array<std::vector<TrainingSample>, 2> bySourceAndClass[2];
    for (auto& sample : regionSamples)
        bySourceAndClass[0][sample.foreground ? 1 : 0].push_back(std::move(sample));
    for (auto& sample : pointSamples)
        bySourceAndClass[1][sample.foreground ? 1 : 0].push_back(std::move(sample));

    std::vector<TrainingSample> combined;
    combined.reserve(bySourceAndClass[0][0].size() + bySourceAndClass[0][1].size() +
                     bySourceAndClass[1][0].size() + bySourceAndClass[1][1].size());
    for (std::size_t classIndex = 0; classIndex < 2; ++classIndex) {
        const auto count = std::max(bySourceAndClass[0][classIndex].size(),
                                    bySourceAndClass[1][classIndex].size());
        for (std::size_t index = 0; index < count; ++index) {
            if (index < bySourceAndClass[0][classIndex].size())
                combined.push_back(std::move(bySourceAndClass[0][classIndex][index]));
            if (index < bySourceAndClass[1][classIndex].size())
                combined.push_back(std::move(bySourceAndClass[1][classIndex][index]));
        }
    }
    return combined;
}

std::vector<PointLabel> backgroundPointsForFrame(std::uint32_t width, std::uint32_t height,
                                                 std::uint32_t frame) {
    constexpr std::uint32_t gridSize = 8;
    std::vector<PointLabel> background;
    background.reserve(gridSize * gridSize);
    const auto sampleMarginX = std::min<std::uint32_t>(width / 10, 64);
    const auto sampleMarginY = std::min<std::uint32_t>(height / 10, 64);
    const auto usableWidth = width > 2 * sampleMarginX ? width - 2 * sampleMarginX : width;
    const auto usableHeight = height > 2 * sampleMarginY ? height - 2 * sampleMarginY : height;
    const auto phaseX = frame % 4;
    const auto phaseY = (frame / 4) % 4;
    for (std::uint32_t row = 0; row < gridSize; ++row) {
        for (std::uint32_t column = 0; column < gridSize; ++column) {
            const auto jitterX = (column * 13 + phaseX * 5) % 17;
            const auto jitterY = (row * 11 + phaseY * 7) % 19;
            const auto x = sampleMarginX + (usableWidth * (column + 1)) / (gridSize + 1) +
                           jitterX - 8;
            const auto y = sampleMarginY + (usableHeight * (row + 1)) / (gridSize + 1) +
                           jitterY - 9;
            background.push_back({std::min(x, width - 1), std::min(y, height - 1), false});
        }
    }
    return background;
}

} // namespace

struct BallInferenceResult {
    std::uint64_t generation = 0;
    std::uint64_t annotationRevision = 0;
    std::uint32_t frame = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::size_t seedCount = 0;
    bool trainingChanged = false;
    bool trainingSucceeded = false;
    bool trainingAttempted = false;
    bool validationRejected = false;
    bool trainingFailed = false;
    std::atomic<int> progressPercent{0};
    std::shared_ptr<std::atomic_bool> cancelled;
    Network model;
    QImage image;
    std::vector<Candidate> candidates;
};

struct IndexedBallImportResult {
    std::uint64_t generation = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t frameCount = 0;
    std::size_t totalFrames = 0;
    std::vector<BallFrameLabel> seeds;
    std::vector<std::uint32_t> missingBright;
    std::vector<std::uint32_t> missingDark;
    std::atomic<std::uint32_t> processedFrames{0};
    QString error;
    std::shared_ptr<std::atomic_bool> cancelled;
};

class BallAnnotationCanvas final : public QWidget {
public:
    explicit BallAnnotationCanvas(QWidget* parent = nullptr) : QWidget(parent) {
        setMinimumSize(480, 360);
        setMouseTracking(true);
    }

    void setContent(QImage image, int width, int height, std::uint32_t frame,
                    std::vector<BallFrameLabel> seeds, std::vector<Candidate> candidates,
                    bool ballMode) {
        image_ = std::move(image);
        width_ = width;
        height_ = height;
        frame_ = frame;
        seeds_ = std::move(seeds);
        candidates_ = std::move(candidates);
        ballMode_ = ballMode;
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

    std::function<void(double, double, double, double, bool)> onRegion;
    std::function<void(double)> onZoomChanged;

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(QStringLiteral("#101722")));
        if (image_.isNull()) {
            painter.setPen(QColor(QStringLiteral("#c8d2df")));
            painter.drawText(rect(), Qt::AlignCenter,
                QStringLiteral("加载 UInt16 投影后，在球内纯区域和纯背景区域拖框标注"));
            return;
        }
        const QSize fitted = image_.size().scaled(size(), Qt::KeepAspectRatio);
        const auto scaledWidth = static_cast<int>(std::lround(fitted.width() * zoom_));
        const auto scaledHeight = static_cast<int>(std::lround(fitted.height() * zoom_));
        imageRect_ = QRect((width() - scaledWidth) / 2 + static_cast<int>(std::lround(panOffset_.x())),
                           (height() - scaledHeight) / 2 + static_cast<int>(std::lround(panOffset_.y())),
                           scaledWidth, scaledHeight);
        painter.drawImage(imageRect_, image_);
        const double sx = static_cast<double>(imageRect_.width()) / width_;
        const double sy = static_cast<double>(imageRect_.height()) / height_;

        const QString scoreLabel = QStringLiteral("支持分数（未校准）");
        for (const auto& candidate : candidates_) {
            const QPointF point(imageRect_.left() + candidate.x * sx, imageRect_.top() + candidate.y * sy);
            painter.setPen(QPen(QColor(QStringLiteral("#61e59d")), 2));
            painter.drawEllipse(point, candidate.radius * sx, candidate.radius * sy);
            painter.drawLine(point + QPointF(-6, 0), point + QPointF(6, 0));
            painter.drawLine(point + QPointF(0, -6), point + QPointF(0, 6));
            painter.drawText(point + QPointF(candidate.radius * sx + 5, -5),
                QStringLiteral("(%1, %2) %3 %4")
                    .arg(candidate.x, 0, 'f', 1).arg(candidate.y, 0, 'f', 1)
                    .arg(scoreLabel).arg(candidate.score, 0, 'f', 2));
        }

        for (const auto& seed : seeds_) {
            if (seed.frame != frame_ || !seed.showMarker) continue;
            painter.setPen(QPen(seed.foreground() ? QColor(QStringLiteral("#ff6868"))
                                                  : QColor(QStringLiteral("#59b5ff")), 2));
            if (seed.regionLabel) {
                const QRectF region(imageRect_.left() + seed.region.left * sx,
                                    imageRect_.top() + seed.region.top * sy,
                                    (seed.region.right - seed.region.left) * sx,
                                    (seed.region.bottom - seed.region.top) * sy);
                painter.fillRect(region, seed.foreground()
                    ? QColor(255, 104, 104, 42) : QColor(89, 181, 255, 42));
                painter.drawRect(region);
            } else {
                const auto pointX = imageRect_.left() + seed.point.x * sx;
                const auto pointY = imageRect_.top() + seed.point.y * sy;
                const QPointF point(pointX, pointY);
                painter.drawEllipse(point, 6, 6);
                painter.drawLine(point + QPointF(-9, 0), point + QPointF(9, 0));
                painter.drawLine(point + QPointF(0, -9), point + QPointF(0, 9));
            }
        }
        painter.setPen(ballMode_ ? QColor(QStringLiteral("#ff7777")) : QColor(QStringLiteral("#65baff")));
        painter.drawText(12, 24, ballMode_
            ? QStringLiteral("左键拖框：球内纯区域，右键拖框：背景纯区域")
            : QStringLiteral("右键拖框：球内纯区域，左键拖框：背景纯区域"));
        painter.setPen(QColor(QStringLiteral("#c8d2df")));
        painter.drawText(12, 44, QStringLiteral("滚轮缩放 %1%　中键拖动　双击复位")
            .arg(static_cast<int>(std::lround(zoom_ * 100.0))));
        if (selectingRegion_) {
            painter.setPen(QPen(dragForeground_ ? QColor(QStringLiteral("#ff6868"))
                                                : QColor(QStringLiteral("#59b5ff")), 2, Qt::DashLine));
            const auto region = normalizedDragRect();
            painter.fillRect(region, dragForeground_ ? QColor(255, 104, 104, 35) : QColor(89, 181, 255, 35));
            painter.drawRect(region);
            const auto sourceWidth = static_cast<int>(std::lround(region.width() * width_ / imageRect_.width()));
            const auto sourceHeight = static_cast<int>(std::lround(region.height() * height_ / imageRect_.height()));
            const auto label = QStringLiteral("%1 × %2 px").arg(sourceWidth).arg(sourceHeight);
            const QRect labelRect(static_cast<int>(region.left()),
                                  static_cast<int>(std::max<double>(imageRect_.top(), region.top() - 24.0)), 120, 20);
            painter.fillRect(labelRect, QColor(12, 18, 27, 210));
            painter.setPen(QColor(QStringLiteral("#ffffff")));
            painter.drawText(labelRect.adjusted(5, 0, 0, 0), Qt::AlignVCenter, label);
        }
    }

    void mousePressEvent(QMouseEvent* event) override {
        const auto position = event->position();
        if (event->button() == Qt::MiddleButton && !image_.isNull()) {
            panning_ = true;
            lastPanPosition_ = position;
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (image_.isNull() || !imageRect_.contains(position.toPoint()) || !onRegion ||
            (event->button() != Qt::LeftButton && event->button() != Qt::RightButton)) return;
        selectingRegion_ = true;
        dragStart_ = dragEnd_ = position;
        dragForeground_ = event->button() == Qt::LeftButton ? ballMode_ : !ballMode_;
        update();
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (panning_) {
            panOffset_ += event->position() - lastPanPosition_;
            lastPanPosition_ = event->position();
            update();
            return;
        }
        if (!selectingRegion_) return;
        dragEnd_ = clampedToImage(event->position());
        update();
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (panning_ && event->button() == Qt::MiddleButton) {
            panning_ = false;
            unsetCursor();
            return;
        }
        if (!selectingRegion_ || (event->button() != Qt::LeftButton && event->button() != Qt::RightButton)) return;
        dragEnd_ = clampedToImage(event->position());
        selectingRegion_ = false;
        const auto rectangle = normalizedDragRect();
        if (rectangle.width() >= 6.0 && rectangle.height() >= 6.0 && onRegion) {
            const auto left = (rectangle.left() - imageRect_.left()) * width_ / imageRect_.width();
            const auto top = (rectangle.top() - imageRect_.top()) * height_ / imageRect_.height();
            const auto right = (rectangle.right() - imageRect_.left()) * width_ / imageRect_.width();
            const auto bottom = (rectangle.bottom() - imageRect_.top()) * height_ / imageRect_.height();
            onRegion(left, top, right, bottom, dragForeground_);
        }
        update();
    }

    void wheelEvent(QWheelEvent* event) override {
        if (image_.isNull() || event->angleDelta().y() == 0) return;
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
        if (event->button() != Qt::LeftButton) return;
        panOffset_ = {};
        setZoom(1.0);
        if (onZoomChanged) onZoomChanged(zoom_);
    }

private:
    [[nodiscard]] QPointF clampedToImage(const QPointF& point) const {
        return {std::clamp(point.x(), static_cast<double>(imageRect_.left()),
                            static_cast<double>(imageRect_.right())),
                std::clamp(point.y(), static_cast<double>(imageRect_.top()),
                            static_cast<double>(imageRect_.bottom()))};
    }

    [[nodiscard]] QRectF normalizedDragRect() const {
        return QRectF(dragStart_, dragEnd_).normalized().intersected(QRectF(imageRect_));
    }

    QImage image_;
    QRect imageRect_;
    std::vector<BallFrameLabel> seeds_;
    std::vector<Candidate> candidates_;
    std::uint32_t frame_ = 0;
    int width_ = 0;
    int height_ = 0;
    bool ballMode_ = true;
    bool selectingRegion_ = false;
    bool dragForeground_ = true;
    QPointF dragStart_;
    QPointF dragEnd_;
    QPointF panOffset_;
    QPointF lastPanPosition_;
    double zoom_ = 1.0;
    bool panning_ = false;
};

BallAnnotationDialog::BallAnnotationDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(QStringLiteral("UInt16 球标注与在线分割"));
    resize(1200, 800);
    auto* root = new QVBoxLayout(this);
    canvas_ = new BallAnnotationCanvas(this);
    canvas_->setZoom(canvasZoom_);
    canvas_->onZoomChanged = [this](double zoom) { canvasZoom_ = zoom; };
    root->addWidget(canvas_, 1);

    auto* controls = new QHBoxLayout;
    frame_ = new QSpinBox(this);
    frame_->setRange(1, 1);
    labelMode_ = new vg::ui::ParameterComboBox(this);
    labelMode_->addItems({QStringLiteral("左键球内框 / 右键背景框"),
                          QStringLiteral("左键背景框 / 右键球内框")});
    undo_ = new QPushButton(QStringLiteral("撤销标注"), this);
    importSeeds_ = new QPushButton(QStringLiteral("导入标注 JSON…"), this);
    importIndexedCenters_ = new QPushButton(QStringLiteral("导入索引色中心 TIFF…"), this);
    exportSeeds_ = new QPushButton(QStringLiteral("导出标注 JSON…"), this);
    importModel_ = new QPushButton(QStringLiteral("载入模型…"), this);
    exportModel_ = new QPushButton(QStringLiteral("保存模型…"), this);
    revertModel_ = new QPushButton(QStringLiteral("回退上次模型"), this);
    exportCandidates_ = new QPushButton(QStringLiteral("导出圆心 CSV…"), this);
    const auto useIconAction = [this](QPushButton* button, const QString& icon,
                                      const QString& accessibleName, const QString& toolTip) {
        vg::ui::fluent_detail::setFontAwesomeIcon(*button, icon);
        button->setIconSize(QSize(18, 18));
        button->setAccessibleName(accessibleName);
        button->setToolTip(toolTip);
        button->setText({});
    };
    useIconAction(undo_, QStringLiteral("undo-alt"), QStringLiteral("撤销标注"), QStringLiteral("撤销最近一次球内或背景标注"));
    useIconAction(importSeeds_, QStringLiteral("file-import"), QStringLiteral("导入标注 JSON"), QStringLiteral("导入球内和背景标注 JSON"));
    useIconAction(importIndexedCenters_, QStringLiteral("file-image"), QStringLiteral("导入索引色中心 TIFF"), QStringLiteral("导入索引色中心 TIFF 标注"));
    useIconAction(exportSeeds_, QStringLiteral("file-export"), QStringLiteral("导出标注 JSON"), QStringLiteral("导出球内和背景标注 JSON"));
    useIconAction(importModel_, QStringLiteral("cube"), QStringLiteral("载入分割模型"), QStringLiteral("载入分割模型文件"));
    useIconAction(exportModel_, QStringLiteral("save"), QStringLiteral("保存分割模型"), QStringLiteral("保存当前分割模型"));
    useIconAction(revertModel_, QStringLiteral("history"), QStringLiteral("回退上次模型"), QStringLiteral("恢复训练前的上一个分割模型"));
    useIconAction(exportCandidates_, QStringLiteral("file-export"), QStringLiteral("导出圆心 CSV"), QStringLiteral("导出检测到的圆心坐标 CSV"));
    exportModel_->setEnabled(false);
    revertModel_->setEnabled(false);
    exportCandidates_->setEnabled(false);
    auto* frameControls = new QHBoxLayout;
    frameControls->addWidget(new QLabel(QStringLiteral("帧"), this));
    frameControls->addWidget(frame_);
    frameControls->addWidget(labelMode_, 1);
    frameControls->addWidget(undo_);
    controls->addLayout(frameControls);

    auto* annotationControls = new QHBoxLayout;
    annotationControls->addWidget(importSeeds_);
    annotationControls->addWidget(importIndexedCenters_);
    annotationControls->addWidget(exportSeeds_);
    controls->addLayout(annotationControls);

    auto* modelControls = new QHBoxLayout;
    modelControls->addWidget(importModel_);
    modelControls->addWidget(exportModel_);
    modelControls->addWidget(revertModel_);
    controls->addLayout(modelControls);
    root->addLayout(controls);

    auto* exportControls = new QHBoxLayout;
    exportControls->addWidget(exportCandidates_);
    auto* zoomOut = new QPushButton(QStringLiteral("−"), this);
    auto* zoomIn = new QPushButton(QStringLiteral("+"), this);
    auto* resetZoom = new QPushButton(QStringLiteral("适合窗口"), this);
    zoomOut->setAccessibleName(QStringLiteral("缩小标注画布"));
    zoomIn->setAccessibleName(QStringLiteral("放大标注画布"));
    resetZoom->setAccessibleName(QStringLiteral("重置标注画布缩放"));
    zoomOut->setToolTip(QStringLiteral("缩小画布"));
    zoomIn->setToolTip(QStringLiteral("放大画布"));
    resetZoom->setToolTip(QStringLiteral("缩放到适合窗口并居中"));
    zoomOut->setFixedWidth(38);
    zoomIn->setFixedWidth(38);
    exportControls->addWidget(zoomOut);
    exportControls->addWidget(zoomIn);
    exportControls->addWidget(resetZoom);
    exportControls->addStretch();
    root->addLayout(exportControls);
    connect(zoomOut, &QPushButton::clicked, this, [this] { canvas_->zoomBy(1.0 / 1.2); });
    connect(zoomIn, &QPushButton::clicked, this, [this] { canvas_->zoomBy(1.2); });
    connect(resetZoom, &QPushButton::clicked, canvas_, &BallAnnotationCanvas::resetView);

    status_ = new QLabel(QStringLiteral(
        "在球内部和纯背景分别拖框，框内区域会作为同一类别。不要框球轮廓或跨入另一类别。"), this);
    status_->setWordWrap(true);
    root->addWidget(status_);
    trainingProgress_ = new QProgressBar(this);
    trainingProgress_->setRange(0, 1000);
    trainingProgress_->setValue(0);
    trainingProgress_->setTextVisible(true);
    trainingProgress_->setFormat(QStringLiteral("就绪"));
    trainingProgress_->setVisible(false);
    root->addWidget(trainingProgress_);
    trainingProgressTimer_ = new QTimer(this);
    trainingProgressTimer_->setInterval(100);
    connect(trainingProgressTimer_, &QTimer::timeout, this, [this] {
        if (!trainingProgress_ || !inferenceWorker_ || !inferenceWorker_->isRunning() || !inferenceResult_) return;
        trainingProgress_->setValue(inferenceResult_->progressPercent.load(std::memory_order_relaxed));
    });
    indexedImportProgress_ = new QProgressDialog(QStringLiteral("识别索引色中心十字…"),
        QStringLiteral("取消"), 0, 360, this);
    indexedImportProgress_->setWindowTitle(QStringLiteral("导入球心参考标注"));
    indexedImportProgress_->setWindowModality(Qt::WindowModal);
    indexedImportProgress_->setMinimumDuration(250);
    indexedImportProgress_->setAutoClose(false);
    indexedImportProgress_->setAutoReset(false);
    indexedImportProgress_->hide();
    indexedImportTimer_ = new QTimer(this);
    indexedImportTimer_->setInterval(250);
    connect(indexedImportProgress_, &QProgressDialog::canceled, this, [this] {
        if (indexedImportResult_ && indexedImportResult_->cancelled)
            indexedImportResult_->cancelled->store(true, std::memory_order_relaxed);
        indexedImportProgress_->setLabelText(QStringLiteral("正在取消 TIFF 标注导入…"));
    });
    connect(indexedImportTimer_, &QTimer::timeout, this, [this] {
        if (!indexedImportResult_ || !indexedImportWorker_) return;
        const bool cancelled = indexedImportResult_->cancelled->load(std::memory_order_relaxed);
        const auto completed = indexedImportResult_->processedFrames.load(std::memory_order_relaxed);
        indexedImportProgress_->setLabelText(cancelled
            ? QStringLiteral("正在取消 TIFF 标注导入…")
            : QStringLiteral("已读取并检查 %1 / %2 帧…")
                .arg(completed).arg(indexedImportResult_->frameCount));
        indexedImportProgress_->setValue(static_cast<int>(completed));
    });
    indexedImportProgress_->setLabelText(QStringLiteral("索引色中心十字导入就绪。"));

    connect(frame_, &QSpinBox::valueChanged, this, [this] { updateFrame(); });
    connect(labelMode_, &QComboBox::currentIndexChanged, this, [this] { updateFrame(); });
    connect(undo_, &QPushButton::clicked, this, &BallAnnotationDialog::undoSeed);
    connect(importSeeds_, &QPushButton::clicked, this, &BallAnnotationDialog::importAnnotations);
    connect(importIndexedCenters_, &QPushButton::clicked, this, &BallAnnotationDialog::importIndexedCenterAnnotations);
    connect(exportSeeds_, &QPushButton::clicked, this, &BallAnnotationDialog::exportAnnotations);
    connect(importModel_, &QPushButton::clicked, this, &BallAnnotationDialog::importModel);
    connect(exportModel_, &QPushButton::clicked, this, &BallAnnotationDialog::exportModel);
    connect(revertModel_, &QPushButton::clicked, this, &BallAnnotationDialog::revertModel);
    connect(exportCandidates_, &QPushButton::clicked, this, &BallAnnotationDialog::exportCandidates);
    canvas_->onRegion = [this](double left, double top, double right, double bottom, bool foreground) {
        addRegion(left, top, right, bottom, foreground);
    };
}

BallAnnotationDialog::~BallAnnotationDialog() {
    ++inferenceGeneration_;
    indexedImportTimer_->stop();
    if (indexedImportWorker_) indexedImportWorker_->disconnect(this);
    if (indexedImportWorker_ && indexedImportWorker_->isRunning()) {
        if (indexedImportResult_ && indexedImportResult_->cancelled)
            indexedImportResult_->cancelled->store(true, std::memory_order_relaxed);
        indexedImportWorker_->wait();
    }
    delete indexedImportWorker_;
    indexedImportWorker_ = nullptr;
    if (inferenceWorker_) inferenceWorker_->disconnect(this);
    if (inferenceWorker_ && inferenceWorker_->isRunning()) {
        if (inferenceResult_ && inferenceResult_->cancelled)
            inferenceResult_->cancelled->store(true, std::memory_order_relaxed);
        inferenceWorker_->wait();
    }
    delete inferenceWorker_;
    inferenceWorker_ = nullptr;
}

void BallAnnotationDialog::setProjection(vg::app::AppProjectionInput::Ptr projection) {
    if (inferenceWorker_ && inferenceWorker_->isRunning()) {
        ++inferenceGeneration_;
        if (inferenceResult_ && inferenceResult_->cancelled)
            inferenceResult_->cancelled->store(true, std::memory_order_relaxed);
        inferenceWorker_->disconnect(this);
        inferenceWorker_->wait();
        delete inferenceWorker_;
        inferenceWorker_ = nullptr;
        inferenceResult_.reset();
    }
    const bool isDifferentProjection = projection_.get() != projection.get();
    projection_ = std::move(projection);
    if (isDifferentProjection) {
        seeds_.clear();
        candidates_.clear();
        previousModel_ = {};
        annotationRevision_ = 0;
        trainedRevision_ = 0;
        failedTrainingRevision_ = 0;
    }
    if (model_.trained() && validProjection(projection_) &&
        (modelWidth_ != projection_->width() || modelHeight_ != projection_->height())) {
        model_ = {};
        previousModel_ = {};
        modelWidth_ = 0;
        modelHeight_ = 0;
        modelProjectionIdentity_ = nullptr;
        exportModel_->setEnabled(false);
        revertModel_->setEnabled(false);
    }
    frame_->setRange(1, validProjection(projection_) ? static_cast<int>(projection_->depth()) : 1);
    frame_->setValue(1);
    updateFrame();
}

void BallAnnotationDialog::updateFrame() {
    const auto generation = ++inferenceGeneration_;
    if (indexedImportWorker_ && indexedImportWorker_->isRunning()) {
        if (indexedImportResult_ && indexedImportResult_->cancelled)
            indexedImportResult_->cancelled->store(true, std::memory_order_relaxed);
        indexedImportWorker_->disconnect(this);
        indexedImportWorker_->wait();
        delete indexedImportWorker_;
        indexedImportWorker_ = nullptr;
        indexedImportResult_.reset();
        indexedImportTimer_->stop();
        indexedImportProgress_->hide();
    }
    if (!validProjection(projection_)) {
        candidates_.clear();
        exportCandidates_->setEnabled(false);
        displayImage_ = {};
        displayWidth_ = 0;
        displayHeight_ = 0;
        canvas_->setContent({}, 0, 0, 0, {}, {}, true);
        status_->setText(QStringLiteral("请加载 UInt16 投影，最大尺寸须能由当前进程寻址。"));
        exportCandidates_->setEnabled(false);
        return;
    }

    const auto frame = static_cast<std::uint32_t>(frame_->value() - 1);
    const auto width = projection_->width();
    const auto height = projection_->height();

    inferenceFrame_ = frame;
    const bool ballMode = labelMode_->currentIndex() == 0;
    const bool displayMatchesFrame = !displayImage_.isNull() && displayFrame_ == frame &&
        displayWidth_ == width && displayHeight_ == height;
    const bool hasForegroundLabels = std::any_of(seeds_.begin(), seeds_.end(), [](const auto& seed) {
        return seed.regionLabel ? seed.region.foreground : seed.point.foreground;
    });
    const bool hasBackgroundLabels = std::any_of(seeds_.begin(), seeds_.end(), [](const auto& seed) {
        return seed.regionLabel ? !seed.region.foreground : !seed.point.foreground;
    });
    const bool needsTraining = hasForegroundLabels && hasBackgroundLabels &&
        annotationRevision_ != trainedRevision_ && annotationRevision_ != failedTrainingRevision_;
    if (!displayMatchesFrame || needsTraining) {
        candidates_.clear();
        exportCandidates_->setEnabled(false);
    } else {
        exportCandidates_->setEnabled(!candidates_.empty());
    }
    if (displayMatchesFrame) {
        canvas_->setContent(displayImage_, static_cast<int>(displayWidth_), static_cast<int>(displayHeight_),
                            displayFrame_, seeds_, candidates_, ballMode);
    } else {
        canvas_->setContent({}, 0, 0, frame, seeds_, {}, ballMode);
    }

    const auto foregroundLabelCount = std::count_if(seeds_.begin(), seeds_.end(), [frame](const auto& seed) {
        return seed.frame == frame && (seed.regionLabel ? seed.region.foreground : seed.point.foreground);
    });
    const auto backgroundLabelCount = std::count_if(seeds_.begin(), seeds_.end(), [frame](const auto& seed) {
        return seed.frame == frame && (seed.regionLabel ? !seed.region.foreground : !seed.point.foreground);
    });
    if (!model_.trained()) {
        status_->setText(QStringLiteral("第 %1 帧球内 %2 项、背景 %3 项。可在不同帧继续框选，类别纯净并避开轮廓。")
            .arg(frame + 1).arg(foregroundLabelCount).arg(backgroundLabelCount));
    }
    if (inferenceWorker_ && inferenceWorker_->isRunning()) {
        if (inferenceResult_ && inferenceResult_->cancelled)
            inferenceResult_->cancelled->store(true, std::memory_order_relaxed);
        status_->setText(QStringLiteral("取消上一帧任务并处理第 %1 帧…").arg(frame + 1));
        return;
    }
    if (inferenceWorker_ && !inferenceWorker_->isRunning()) {
        inferenceWorker_->disconnect(this);
        delete inferenceWorker_;
        inferenceWorker_ = nullptr;
        inferenceResult_.reset();
    }
    if (needsTraining || !displayMatchesFrame)
        startInference(generation, frame);
}

void BallAnnotationDialog::startInference(std::uint64_t generation, std::uint32_t frame) {
    const auto width = projection_->width();
    const auto height = projection_->height();
    const auto projectionPixels = projection_->uint16Pixels();
    const auto seeds = seeds_;
    const auto groupedSeeds = annotationsByFrame(seeds, width, height, projection_->depth());
    std::array<std::size_t, 2> totalClassLabels{};
    for (const auto& annotationFrame : groupedSeeds) {
        for (const auto& label : annotationFrame.labels) ++totalClassLabels[label.foreground ? 1u : 0u];
        for (const auto& region : annotationFrame.regions) ++totalClassLabels[region.foreground ? 1u : 0u];
    }
    const bool hasBothLabels = totalClassLabels[0] && totalClassLabels[1];
    const auto projection = projection_;
    auto result = std::make_shared<BallInferenceResult>();
    result->generation = generation;
    result->annotationRevision = annotationRevision_;
    result->frame = frame;
    result->width = width;
    result->height = height;
    result->seedCount = seeds.size();
    result->trainingChanged = annotationRevision_ != trainedRevision_ &&
        annotationRevision_ != failedTrainingRevision_ && hasBothLabels;
    result->model = model_;
    result->cancelled = std::make_shared<std::atomic_bool>(false);
    const bool displayMatchesFrame = !displayImage_.isNull() && displayFrame_ == frame &&
        displayWidth_ == width && displayHeight_ == height;
    result->image = displayMatchesFrame ? displayImage_ : QImage{};
    inferenceResult_ = result;
    auto* worker = QThread::create([result, frame, width, height, projectionPixels, groupedSeeds, projection] {
        const auto cancel = [result] { return isCancelled(result->cancelled); };
        auto view = frameView(projection, frame, projectionPixels);
        if (view.pixels.empty() || cancel()) return;
        if (result->image.isNull())
            result->image = makeDisplayImage(view.pixels, static_cast<int>(view.width),
                                             static_cast<int>(view.height), cancel);
        if (result->image.isNull() || cancel()) return;
        QImage displayImage = result->image;

        if (result->trainingChanged) {
            result->trainingAttempted = true;
            constexpr std::size_t maximumHistoricalTrainingFrames = 16;
            std::vector<TrainingSample> combinedSamples;
            std::vector<std::pair<std::uint32_t, std::vector<PointLabel>>> validatedFrames;
            std::vector<bool> includedFrames(groupedSeeds.size(), false);
            const auto collectFrameSamples = [&](std::size_t frameIndex, float frameBase, float frameScale) {
                if (frameIndex >= groupedSeeds.size() || includedFrames[frameIndex]) return false;
                const auto& annotationFrame = groupedSeeds[frameIndex];
                const auto trainingView = frameView(projection, annotationFrame.frame, projectionPixels);
                if (trainingView.pixels.empty()) return false;
                const auto frameProgress = [result, frameBase, frameScale](float value) {
                    result->progressPercent.store(static_cast<int>(
                        (frameBase + value * frameScale * 0.8f) * 250.0f),
                                                  std::memory_order_relaxed);
                };
                auto preparedTraining = prepare(trainingView, cancel, frameProgress);
                if (preparedTraining.features.empty() || cancel()) return false;
                const auto trainingPoints = resampleTrainingPoints(annotationFrame.labels, width, height, 32);
                const bool hasRegions = !annotationFrame.regions.empty();
                const bool hasTrainingPoints = !trainingPoints.empty();
                RegionTrainingData regionData;
                std::vector<TrainingSample> regionSamples;
                std::vector<TrainingSample> pointSamples;
                const auto reportSampleProgress = [result, frameBase, frameScale](float phase) {
                    result->progressPercent.store(static_cast<int>(
                        (frameBase + frameScale * phase) * 250.0f),
                                                  std::memory_order_relaxed);
                };
                if (hasRegions) {
                    const auto regionProgress = [reportSampleProgress, hasTrainingPoints](float value) {
                        reportSampleProgress(0.8f + value * (hasTrainingPoints ? 0.1f : 0.2f));
                    };
                    regionData = makeSamples(preparedTraining, annotationFrame.regions, cancel, regionProgress);
                    regionSamples = std::move(regionData.samples);
                }
                if (!trainingPoints.empty()) {
                    const auto pointProgress = [reportSampleProgress, hasRegions](float value) {
                        reportSampleProgress((hasRegions ? 0.9f : 0.8f) + value * 0.1f);
                    };
                    pointSamples = makeSamples(preparedTraining, trainingPoints, cancel, pointProgress);
                }
                auto trainingSamples = interleaveTrainingSamples(std::move(regionSamples), std::move(pointSamples));
                if (cancel() || trainingSamples.empty()) return false;
                auto validationLabels = std::move(regionData.validationLabels);
                if (!hasRegions)
                    validationLabels.insert(validationLabels.end(), trainingPoints.begin(), trainingPoints.end());
                if (!validationLabels.empty())
                    validatedFrames.emplace_back(annotationFrame.frame, std::move(validationLabels));
                combinedSamples.insert(combinedSamples.end(),
                    std::make_move_iterator(trainingSamples.begin()),
                    std::make_move_iterator(trainingSamples.end()));
                includedFrames[frameIndex] = true;
                return true;
            };
            const auto firstFrameToTrain = groupedSeeds.size() > maximumHistoricalTrainingFrames
                ? groupedSeeds.size() - maximumHistoricalTrainingFrames : 0;
            const auto recentFrameCount = groupedSeeds.size() - firstFrameToTrain;
            for (std::size_t index = firstFrameToTrain; index < groupedSeeds.size(); ++index) {
                if (cancel()) return;
                const float base = recentFrameCount > 0
                    ? static_cast<float>(index - firstFrameToTrain) / static_cast<float>(recentFrameCount) : 0.0f;
                const float scale = recentFrameCount > 0 ? 1.0f / static_cast<float>(recentFrameCount) : 1.0f;
                collectFrameSamples(index, base, scale);
            }

            auto updatedModel = result->model;
            auto hasBothClasses = std::any_of(combinedSamples.begin(), combinedSamples.end(),
                [](const auto& sample) { return sample.foreground; }) &&
                std::any_of(combinedSamples.begin(), combinedSamples.end(),
                [](const auto& sample) { return !sample.foreground; });
            for (std::size_t index = 0; !hasBothClasses && index < firstFrameToTrain; ++index) {
                if (cancel()) return;
                collectFrameSamples(index, 1.0f, 0.0f);
                hasBothClasses = std::any_of(combinedSamples.begin(), combinedSamples.end(),
                    [](const auto& sample) { return sample.foreground; }) &&
                    std::any_of(combinedSamples.begin(), combinedSamples.end(),
                    [](const auto& sample) { return !sample.foreground; });
            }
            bool trainingAccepted = hasBothClasses && train(updatedModel, combinedSamples, cancel,
                [result](float progress) {
                    result->progressPercent.store(300 + static_cast<int>(progress * 500.0f),
                                                  std::memory_order_relaxed);
                });
            if (cancel()) return;
            if (!hasBothClasses || !trainingAccepted) result->trainingFailed = true;

            if (trainingAccepted) {
                double previousLoss = 0.0;
                double updatedLoss = 0.0;
                std::size_t frameCount = 0;
                std::size_t validationIndex = 0;
                for (const auto& [validationFrame, validationLabels] : validatedFrames) {
                    if (cancel()) return;
                    const auto validationView = frameView(projection, validationFrame, projectionPixels);
                    if (result->model.trained())
                        previousLoss += labeledLoss(result->model, validationView, validationLabels, cancel);
                    updatedLoss += labeledLoss(updatedModel, validationView, validationLabels, cancel);
                    ++frameCount;
                    ++validationIndex;
                    result->progressPercent.store(800 + static_cast<int>(
                        100.0f * static_cast<float>(validationIndex) /
                        static_cast<float>(validatedFrames.size())), std::memory_order_relaxed);
                }
                if (result->model.trained() && frameCount && updatedLoss / frameCount > previousLoss / frameCount + 0.08) {
                    trainingAccepted = false;
                    result->validationRejected = true;
                }
            }
            result->trainingSucceeded = trainingAccepted && updatedModel.trained() && !validatedFrames.empty();
            if (result->trainingSucceeded) result->model = std::move(updatedModel);
        }
        const Network inferenceModel = result->model;

        if (view.width != width || view.height != height) return;
        auto prepared = prepare(view, cancel, [result](float progress) {
            const int base = result->trainingChanged ? 900 : 0;
            const int scale = result->trainingChanged ? 40 : 600;
            result->progressPercent.store(base + static_cast<int>(progress * scale),
                                          std::memory_order_relaxed);
        });
        if (prepared.features.empty() || cancel()) return;
        const auto scores = predict(inferenceModel, prepared, cancel, [result](float progress) {
            const int base = result->trainingChanged ? 940 : 600;
            const int scale = result->trainingChanged ? 40 : 350;
            result->progressPercent.store(base + static_cast<int>(progress * scale),
                                          std::memory_order_relaxed);
        });
        if (scores.scores.empty() || cancel()) return;
        std::vector<PointLabel> centerLabels;
        const auto currentLabels = std::find_if(groupedSeeds.begin(), groupedSeeds.end(), [frame](const auto& item) {
            return item.frame == frame;
        });
        if (currentLabels != groupedSeeds.end()) {
            centerLabels = currentLabels->labels;
            for (const auto& region : currentLabels->regions) {
                if (!region.foreground) continue;
                centerLabels.push_back({
                    region.left + (region.right - region.left) / 2,
                    region.top + (region.bottom - region.top) / 2,
                    true
                });
            }
        }
        auto candidates = centerLabels.empty()
            ? findCircles(view, scores, {}, cancel)
            : findCirclesWithHints(view, scores, centerLabels, cancel);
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
        std::vector<Candidate> isolatedCandidates;
        isolatedCandidates.reserve(candidates.size());
        for (std::size_t index = 0; index < candidates.size(); ++index)
            if (!overlapping[index]) isolatedCandidates.push_back(candidates[index]);
        candidates = std::move(isolatedCandidates);
        if (cancel()) return;
        result->progressPercent.store(1000, std::memory_order_relaxed);
        result->image = std::move(displayImage);
        result->candidates = std::move(candidates);
    });

    connect(worker, &QThread::finished, this, [this, worker, result] {
        if (!closed_) finishInference(worker, result);
        else if (inferenceWorker_ == worker) {
            inferenceWorker_ = nullptr;
            inferenceResult_.reset();
        }
        worker->deleteLater();
    }, Qt::QueuedConnection);
    inferenceWorker_ = worker;
    result->progressPercent.store(0, std::memory_order_relaxed);
    const auto foregroundCount = std::count_if(seeds.begin(), seeds.end(), [frame](const auto& seed) {
        return seed.frame == frame && (seed.regionLabel ? seed.region.foreground : seed.point.foreground);
    });
    const auto backgroundCount = std::count_if(seeds.begin(), seeds.end(), [frame](const auto& seed) {
        return seed.frame == frame && (seed.regionLabel ? !seed.region.foreground : !seed.point.foreground);
    });
    trainingProgress_->setValue(0);
    trainingProgress_->setFormat(result->trainingChanged
        ? QStringLiteral("准备训练样本… %p%") : QStringLiteral("分析当前帧… %p%"));
    trainingProgress_->setVisible(result->trainingChanged);
    trainingProgressTimer_->start();
        status_->setText(QStringLiteral("第 %1 帧球内 %2 项、背景 %3 项；训练和候选分析在后台运行…")
        .arg(frame + 1).arg(foregroundCount).arg(backgroundCount));
    worker->start();
}

void BallAnnotationDialog::finishInference(QThread* worker, const std::shared_ptr<BallInferenceResult>& result) {
    if (inferenceWorker_ != worker) {
        return;
    }
    inferenceWorker_ = nullptr;
    trainingProgressTimer_->stop();
    if (trainingProgress_) {
        trainingProgress_->setVisible(false);
        if (result && !isCancelled(result->cancelled)) trainingProgress_->setValue(1000);
    }

    inferenceResult_.reset();
    if (closed_ || !result || isCancelled(result->cancelled) || result->generation != inferenceGeneration_ ||
        result->frame != static_cast<std::uint32_t>(frame_->value() - 1) ||
        !validProjection(projection_) || result->width != projection_->width() ||
        result->height != projection_->height() || result->seedCount != seeds_.size() ||
        result->annotationRevision != annotationRevision_) {
        if (result->trainingAttempted && result->trainingFailed &&
            result->generation == inferenceGeneration_ && result->annotationRevision == annotationRevision_) {
            failedTrainingRevision_ = annotationRevision_;
            if (model_.trained()) {
                if (result->image.isNull()) {
                    result->candidates.clear();
                    startInference(result->generation, result->frame);
                    return;
                }
                candidates_.clear();
                displayImage_ = std::move(result->image);
                displayFrame_ = result->frame;
                displayWidth_ = result->width;
                displayHeight_ = result->height;
                canvas_->setContent(displayImage_, static_cast<int>(displayWidth_), static_cast<int>(displayHeight_),
                                    displayFrame_, seeds_, {}, labelMode_->currentIndex() == 0);
                status_->setText(QStringLiteral("第 %1 帧：新模型未通过标签损失检查，已回退。")
                    .arg(displayFrame_ + 1));
                exportCandidates_->setEnabled(false);
                return;
            }
            if (result->image.isNull()) {
                startInference(result->generation, result->frame);
                return;
            }
            displayImage_ = std::move(result->image);
            displayFrame_ = result->frame;
            displayWidth_ = result->width;
            displayHeight_ = result->height;
            canvas_->setContent(displayImage_, static_cast<int>(displayWidth_), static_cast<int>(displayHeight_),
                                displayFrame_, seeds_, {}, labelMode_->currentIndex() == 0);
            status_->setText(QStringLiteral("第 %1 帧：人工标签训练未通过效果检查，已回退旧模型。")
                .arg(displayFrame_ + 1));
            return;
        }
        if (validProjection(projection_) && !closed_ && !indexedImportWorker_) updateFrame();
        return;
    }
    if (!result->model.trained()) {
        displayImage_ = std::move(result->image);
        displayFrame_ = result->frame;
        displayWidth_ = result->width;
        displayHeight_ = result->height;
        canvas_->setContent(displayImage_, static_cast<int>(displayWidth_), static_cast<int>(displayHeight_),
                            displayFrame_, seeds_, {}, labelMode_->currentIndex() == 0);
        status_->setText(result->trainingFailed
            ? QStringLiteral("训练未完成：请确认球内框和背景框都足够大且有效后重试。")
            : QStringLiteral("第 %1 帧已加载。至少标一个球内纯区域框和一个背景纯区域框即可训练。")
                .arg(displayFrame_ + 1));
        return;
    }
    if (result->trainingAttempted && !result->trainingSucceeded) {
        if (!model_.trained() && result->model.trained()) {
            displayImage_ = std::move(result->image);
            displayFrame_ = result->frame;
            displayWidth_ = result->width;
            displayHeight_ = result->height;
            canvas_->setContent(displayImage_, static_cast<int>(displayWidth_), static_cast<int>(displayHeight_),
                                displayFrame_, seeds_, {}, labelMode_->currentIndex() == 0);
            status_->setText(QStringLiteral("第 %1 帧已加载。请补充球内纯区域框和背景纯区域框。")
                .arg(displayFrame_ + 1));
            return;
        }
        if (result->trainingAttempted && result->trainingSucceeded && result->model.trained()) {
            if (result->trainingChanged) {
                previousModel_ = model_;
                model_ = std::move(result->model);
                trainedRevision_ = result->annotationRevision;
                modelWidth_ = result->width;
                modelHeight_ = result->height;
                modelProjectionIdentity_ = projection_.get();
                exportModel_->setEnabled(true);
                revertModel_->setEnabled(previousModel_.trained());
            }
            if (validProjection(projection_) && !closed_) updateFrame();
            return;
        }
        return;
    }
    if (!result->model.trained()) {
        status_->setText(QStringLiteral("模型推理尚未返回有效结果。"));
        return;
    }

    if (result->trainingChanged) {
        previousModel_ = model_;
        model_ = std::move(result->model);
    } else if (!model_.trained()) {
        model_ = std::move(result->model);
    }
    modelWidth_ = result->width;
    modelHeight_ = result->height;
    modelProjectionIdentity_ = projection_.get();
    if (result->trainingChanged) trainedRevision_ = result->annotationRevision;
    candidates_ = std::move(result->candidates);
    displayImage_ = std::move(result->image);
    displayFrame_ = result->frame;
    displayWidth_ = result->width;
    displayHeight_ = result->height;
    canvas_->setContent(displayImage_, static_cast<int>(displayWidth_), static_cast<int>(displayHeight_),
                        displayFrame_, seeds_, candidates_, labelMode_->currentIndex() == 0);
    exportModel_->setEnabled(true);
    revertModel_->setEnabled(previousModel_.trained());
    exportCandidates_->setEnabled(true);
    const auto foregroundCount = std::count_if(seeds_.begin(), seeds_.end(), [this](const auto& seed) {
        return seed.frame == inferenceFrame_ && seed.foreground();
    });
    const auto backgroundCount = std::count_if(seeds_.begin(), seeds_.end(), [this](const auto& seed) {
        return seed.frame == inferenceFrame_ && !seed.foreground();
    });
    const QString updateStatus = result->validationRejected
        ? QStringLiteral("新模型未通过人工标签损失检查，已回退到上一个模型。")
        : QStringLiteral("新标注已更新模型。Score 未校准。");
    status_->setText(QStringLiteral("第 %1 帧：球内 %2 项、背景 %3 项，检出 %4 个候选。按 Y 排列。%5")
        .arg(displayFrame_ + 1).arg(foregroundCount).arg(backgroundCount).arg(candidates_.size()).arg(updateStatus));
    if (result->trainingFailed)
        status_->setText(QStringLiteral("模型训练未通过检查，保留上一个模型。可继续标注后重试。"));
}

void BallAnnotationDialog::addRegion(double left, double top, double right, double bottom, bool foreground) {
    if (!validProjection(projection_) || displayImage_.isNull() ||
        displayFrame_ != static_cast<std::uint32_t>(frame_->value() - 1)) return;
    const double maximumX = static_cast<double>(projection_->width());
    const double maximumY = static_cast<double>(projection_->height());
    const auto leftPixel = static_cast<std::uint32_t>(std::clamp(std::floor(left), 0.0, maximumX - 1));
    const auto topPixel = static_cast<std::uint32_t>(std::clamp(std::floor(top), 0.0, maximumY - 1));
    const auto rightPixel = static_cast<std::uint32_t>(std::clamp(std::ceil(right), 0.0, maximumX));
    const auto bottomPixel = static_cast<std::uint32_t>(std::clamp(std::ceil(bottom), 0.0, maximumY));
    if (rightPixel <= leftPixel || bottomPixel <= topPixel) return;
    auto region = LabelRegion{leftPixel, topPixel, rightPixel, bottomPixel, foreground};
    const auto displayFrame = displayFrame_;
    const bool overlaps = std::any_of(seeds_.begin(), seeds_.end(), [displayFrame, &region](const auto& seed) {
        if (seed.frame != displayFrame || !seed.regionLabel) return false;
        const bool intersects = region.left < seed.region.right && seed.region.left < region.right &&
            region.top < seed.region.bottom && seed.region.top < region.bottom;
        return intersects && seed.region.foreground != region.foreground;
    });
    if (overlaps) {
        status_->setText(QStringLiteral("这个框与相反类别的框重叠了。请缩小新框或撤销旧框。"));
        return;
    }
    const auto step = static_cast<std::uint32_t>(std::clamp<std::uint64_t>(
        (static_cast<std::uint64_t>(std::max(projection_->width(), projection_->height())) +
         kTargetGridDimension - 1) / kTargetGridDimension, 1, 4));
    constexpr std::uint32_t minimumGridWidth = 12;
    constexpr std::uint32_t minimumGridHeight = 10;
    const auto minimumPixelWidth = minimumGridWidth * step;
    const auto minimumPixelHeight = minimumGridHeight * step;
    const auto gridLeft = (static_cast<std::uint64_t>(region.left) + step - 1) / step;
    const auto gridTop = (static_cast<std::uint64_t>(region.top) + step - 1) / step;
    const auto gridRight = (static_cast<std::uint64_t>(region.right) - 1) / step;
    const auto gridBottom = (static_cast<std::uint64_t>(region.bottom) - 1) / step;
    if (gridRight < gridLeft || gridBottom < gridTop ||
        gridRight - gridLeft + 1 < minimumGridWidth || gridBottom - gridTop + 1 < minimumGridHeight) {
        status_->setText(QStringLiteral("框太小。当前最小约为 %1 × %2 像素，放大后在类别纯净区域内框选。")
            .arg(minimumPixelWidth).arg(minimumPixelHeight));
        return;
    }
    BallFrameLabel annotation;
    annotation.frame = displayFrame_;
    annotation.region = region;
    annotation.point = {leftPixel + (rightPixel - leftPixel) / 2,
                        topPixel + (bottomPixel - topPixel) / 2, foreground};
    annotation.regionLabel = true;
    seeds_.push_back(annotation);
    ++annotationRevision_;
    failedTrainingRevision_ = 0;
    updateFrame();
}

void BallAnnotationDialog::undoSeed() {
    if (seeds_.empty()) return;
    const auto frame = static_cast<std::uint32_t>(frame_->value() - 1);
    const auto last = std::find_if(seeds_.rbegin(), seeds_.rend(), [frame](const auto& seed) {
        return seed.frame == frame;
    });
    if (last == seeds_.rend()) return;
    seeds_.erase(std::prev(last.base()));
    ++annotationRevision_;
    failedTrainingRevision_ = 0;
    updateFrame();
}

void BallAnnotationDialog::importAnnotations() {
    const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("导入球内/背景标注"), {},
                                                   QStringLiteral("JSON 文件 (*.json)"));
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > maximumImportBytes) {
        QMessageBox::warning(this, QStringLiteral("导入失败"), QStringLiteral("标注文件无法读取或超出大小限制。"));
        return;
    }
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        QMessageBox::warning(this, QStringLiteral("导入失败"), QStringLiteral("标注 JSON 格式无效。"));
        return;
    }
    const auto object = document.object();
    const auto annotationVersion = object.value(QStringLiteral("version")).toInt(-1);
    if (!validProjection(projection_) || (annotationVersion != 1 && annotationVersion != 2) ||
        object.value(QStringLiteral("pixelType")).toString() != QStringLiteral("UInt16") ||
        object.value(QStringLiteral("width")).toInteger(-1) != projection_->width() ||
        object.value(QStringLiteral("height")).toInteger(-1) != projection_->height() ||
        object.value(QStringLiteral("frameCount")).toInteger(-1) != projection_->depth() ||
        !object.value(QStringLiteral("annotations")).isArray()) {
        QMessageBox::warning(this, QStringLiteral("导入失败"),
                             QStringLiteral("标注尺寸、帧数、像素类型或版本与当前 UInt16 投影不一致。"));
        return;
    }

    std::vector<BallFrameLabel> imported;
    const auto items = object.value(QStringLiteral("annotations")).toArray();
    if (items.size() > 100000) {
        QMessageBox::warning(this, QStringLiteral("导入失败"), QStringLiteral("标注项数量超出限制。"));
        return;
    }
    imported.reserve(static_cast<std::size_t>(items.size()));
    for (const auto value : items) {
        if (!value.isObject()) continue;
        const auto item = value.toObject();
        const auto frame = item.value(QStringLiteral("frameIndex")).toInteger(-1);
        const auto label = item.value(QStringLiteral("label")).toString();
        const auto kind = item.value(QStringLiteral("kind")).toString();
        if (frame < 0 || frame >= projection_->depth() ||
            (label != QStringLiteral("ball") && label != QStringLiteral("background")) ||
            (annotationVersion == 2 && kind != QStringLiteral("point") && kind != QStringLiteral("region"))) continue;
        BallFrameLabel annotation;
        annotation.frame = static_cast<std::uint32_t>(frame);
        const bool foreground = label == QStringLiteral("ball");
        const auto left = item.value(QStringLiteral("left")).toInteger(-1);
        const auto top = item.value(QStringLiteral("top")).toInteger(-1);
        const auto right = item.value(QStringLiteral("right")).toInteger(-1);
        const auto bottom = item.value(QStringLiteral("bottom")).toInteger(-1);
        const bool hasRegionCoordinates = left >= 0 && top >= 0 && right > left && bottom > top &&
            right <= projection_->width() && bottom <= projection_->height();
        const bool isRegion = annotationVersion == 2 ? kind == QStringLiteral("region")
                                                      : hasRegionCoordinates;
        if (isRegion && hasRegionCoordinates &&
            right <= projection_->width() && bottom <= projection_->height()) {
            annotation.region = {static_cast<std::uint32_t>(left), static_cast<std::uint32_t>(top),
                                 static_cast<std::uint32_t>(right), static_cast<std::uint32_t>(bottom), foreground};
            annotation.point = {static_cast<std::uint32_t>(left + (right - left) / 2),
                                static_cast<std::uint32_t>(top + (bottom - top) / 2), foreground};
            annotation.regionLabel = true;
        } else if (!isRegion) {
            const auto x = item.value(QStringLiteral("x")).toDouble(-1.0);
            const auto y = item.value(QStringLiteral("y")).toDouble(-1.0);
            if (!std::isfinite(x) || !std::isfinite(y) || x < 0.0 || y < 0.0 ||
                x >= projection_->width() || y >= projection_->height()) continue;
            annotation.point = {static_cast<std::uint32_t>(std::lround(x)),
                                static_cast<std::uint32_t>(std::lround(y)), foreground};
        } else continue;
        imported.push_back(annotation);
    }
    if (imported.empty()) {
        QMessageBox::warning(this, QStringLiteral("导入失败"), QStringLiteral("文件中没有有效的人工标注。"));
        return;
    }
    seeds_ = std::move(imported);
    ++annotationRevision_;
    failedTrainingRevision_ = 0;
    updateFrame();
}

void BallAnnotationDialog::exportAnnotations() {
    if (!validProjection(projection_) || seeds_.empty()) return;
    const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("导出球内/背景标注"),
        QStringLiteral("ball_seed_annotations.json"), QStringLiteral("JSON 文件 (*.json)"));
    if (path.isEmpty()) return;

    QJsonArray annotations;
    for (const auto& seed : seeds_) {
        QJsonObject item;
        item.insert(QStringLiteral("frameIndex"), static_cast<qint64>(seed.frame));
        item.insert(QStringLiteral("label"), seed.foreground()
            ? QStringLiteral("ball") : QStringLiteral("background"));
        if (seed.regionLabel) {
            item.insert(QStringLiteral("kind"), QStringLiteral("region"));
            item.insert(QStringLiteral("left"), static_cast<qint64>(seed.region.left));
            item.insert(QStringLiteral("top"), static_cast<qint64>(seed.region.top));
            item.insert(QStringLiteral("right"), static_cast<qint64>(seed.region.right));
            item.insert(QStringLiteral("bottom"), static_cast<qint64>(seed.region.bottom));
        } else {
            item.insert(QStringLiteral("kind"), QStringLiteral("point"));
            item.insert(QStringLiteral("x"), static_cast<qint64>(seed.point.x));
            item.insert(QStringLiteral("y"), static_cast<qint64>(seed.point.y));
        }
        annotations.append(item);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 2);
    root.insert(QStringLiteral("width"), static_cast<qint64>(projection_->width()));
    root.insert(QStringLiteral("height"), static_cast<qint64>(projection_->height()));
    root.insert(QStringLiteral("frameCount"), static_cast<qint64>(projection_->depth()));
    root.insert(QStringLiteral("pixelType"), QStringLiteral("UInt16"));
    root.insert(QStringLiteral("annotations"), annotations);

    QSaveFile output(path);
    const auto bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit())
        QMessageBox::warning(this, QStringLiteral("导出失败"), QStringLiteral("无法完整写入点标注文件。"));
}

void BallAnnotationDialog::importIndexedCenterAnnotations() {
    if (!validProjection(projection_)) return;
    if (indexedImportWorker_) {
        QMessageBox::information(this, QStringLiteral("正在导入"),
            QStringLiteral("请等待当前标注 TIFF 读取完成或先取消导入。"));
        return;
    }
    const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("选择索引色圆心标注 TIFF"), {},
        QStringLiteral("TIFF 图像 (*.tif *.tiff)"));
    if (path.isEmpty()) return;

    const auto error = TIFFOpenW(path.toStdWString().c_str(), "r");
    if (!error) {
        QMessageBox::warning(this, QStringLiteral("导入失败"), QStringLiteral("无法打开 TIFF 标注图。"));
        return;
    }
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff(error, TIFFClose);
    const auto targetWidth = projection_->width();
    const auto targetHeight = projection_->height();
    const auto targetFrames = projection_->depth();
    std::uint32_t firstPageWidth = 0;
    std::uint32_t firstPageHeight = 0;
    std::uint16_t firstPageBits = 0;
    std::uint16_t firstPageSamples = 0;
    std::uint16_t firstPagePlanar = 0;
    std::uint16_t firstPagePhotometric = 0;
    if (!TIFFSetDirectory(tiff.get(), 0) ||
        !TIFFGetField(tiff.get(), TIFFTAG_IMAGEWIDTH, &firstPageWidth) ||
        !TIFFGetField(tiff.get(), TIFFTAG_IMAGELENGTH, &firstPageHeight) ||
        !TIFFGetFieldDefaulted(tiff.get(), TIFFTAG_BITSPERSAMPLE, &firstPageBits) ||
        !TIFFGetFieldDefaulted(tiff.get(), TIFFTAG_SAMPLESPERPIXEL, &firstPageSamples) ||
        !TIFFGetFieldDefaulted(tiff.get(), TIFFTAG_PLANARCONFIG, &firstPagePlanar) ||
        !TIFFGetFieldDefaulted(tiff.get(), TIFFTAG_PHOTOMETRIC, &firstPagePhotometric) ||
        firstPageWidth != targetWidth || firstPageHeight != targetHeight || firstPageBits != 8 ||
        firstPageSamples != 1 || firstPagePlanar != PLANARCONFIG_CONTIG ||
        firstPagePhotometric != PHOTOMETRIC_PALETTE || TIFFIsTiled(tiff.get())) {
        QMessageBox::warning(this, QStringLiteral("导入失败"),
            QStringLiteral("TIFF 首页必须是尺寸匹配的 8 位、单样本索引色图像。"));
        return;
    }
    const auto overlayIndices = [&]() -> std::optional<std::pair<std::uint8_t, std::uint8_t>> {
        uint16_t* red = nullptr;
        uint16_t* green = nullptr;
        uint16_t* blue = nullptr;
        if (!TIFFGetField(tiff.get(), TIFFTAG_COLORMAP, &red, &green, &blue)) return std::nullopt;
        const auto paletteEntries = static_cast<int>(1u << firstPageBits);
        const auto bright = paletteIndex(red, green, blue, paletteEntries, {0, 255, 0});
        const auto dark = paletteIndex(red, green, blue, paletteEntries, {255, 64, 32});
        if (!bright || !dark) return std::nullopt;
        return std::pair{*bright, *dark};
    }();
    if (!overlayIndices) {
        QMessageBox::warning(this, QStringLiteral("导入失败"), QStringLiteral("TIFF 调色板中缺少预期的上球或下球颜色。"));
        return;
    }
    bool valid = true;
    std::uint32_t frameCount = 0;
    for (;;) {
        uint32_t imageWidth = 0;
        uint32_t imageHeight = 0;
        uint16_t bitsPerSample = 0;
        uint16_t samplesPerPixel = 0;
        uint16_t planarConfiguration = 0;
        uint16_t photometric = 0;
        if (!TIFFGetField(tiff.get(), TIFFTAG_IMAGEWIDTH, &imageWidth) ||
            !TIFFGetField(tiff.get(), TIFFTAG_IMAGELENGTH, &imageHeight) ||
            !TIFFGetFieldDefaulted(tiff.get(), TIFFTAG_BITSPERSAMPLE, &bitsPerSample) ||
            !TIFFGetFieldDefaulted(tiff.get(), TIFFTAG_SAMPLESPERPIXEL, &samplesPerPixel) ||
            !TIFFGetFieldDefaulted(tiff.get(), TIFFTAG_PLANARCONFIG, &planarConfiguration) ||
            !TIFFGetFieldDefaulted(tiff.get(), TIFFTAG_PHOTOMETRIC, &photometric) ||
            imageWidth != targetWidth || imageHeight != targetHeight || bitsPerSample != 8 ||
            samplesPerPixel != 1 || planarConfiguration != PLANARCONFIG_CONTIG ||
            photometric != PHOTOMETRIC_PALETTE ||
            TIFFIsTiled(tiff.get())) {
            valid = false;
            break;
        }
        if (frameCount == std::numeric_limits<std::uint32_t>::max()) { valid = false; break; }
        ++frameCount;
        if (TIFFLastDirectory(tiff.get())) break;
        if (!TIFFReadDirectory(tiff.get())) { valid = false; break; }
    }
    if (!valid || frameCount != targetFrames) {
        QMessageBox::warning(this, QStringLiteral("导入失败"),
            QStringLiteral("TIFF 必须包含与投影尺寸、帧数相同的索引色圆心标注页。"));
        return;
    }

    if (inferenceWorker_ && inferenceWorker_->isRunning()) {
        if (inferenceResult_ && inferenceResult_->cancelled)
            inferenceResult_->cancelled->store(true, std::memory_order_relaxed);
        inferenceWorker_->disconnect(this);
        inferenceWorker_->wait();
        delete inferenceWorker_;
        inferenceWorker_ = nullptr;
        inferenceResult_.reset();
        trainingProgressTimer_->stop();
        trainingProgress_->hide();
    }

    tiff.reset();
    indexedImportProgress_->setRange(0, static_cast<int>(frameCount));
    indexedImportProgress_->setValue(0);
    indexedImportProgress_->setLabelText(QStringLiteral("正在读取 TIFF 中的中心十字，0 / %1 帧…").arg(frameCount));
    indexedImportProgress_->show();

    auto result = std::make_shared<IndexedBallImportResult>();
    result->generation = ++inferenceGeneration_;
    result->width = targetWidth;
    result->height = targetHeight;
    result->frameCount = frameCount;
    result->totalFrames = targetFrames;
    result->cancelled = std::make_shared<std::atomic_bool>(false);
    indexedImportResult_ = result;
    const auto annotationPath = path;
    const auto colors = *overlayIndices;
    auto* worker = QThread::create([result, annotationPath, colors] {
        const auto cancelled = [result] {
            return result->cancelled->load(std::memory_order_relaxed);
        };
        const auto source = TIFFOpenW(annotationPath.toStdWString().c_str(), "r");
        if (!source) {
            result->error = QStringLiteral("无法重新打开 TIFF 标注图。");
            return;
        }
        std::unique_ptr<TIFF, decltype(&TIFFClose)> image(source, TIFFClose);
        const auto imageSize = static_cast<std::size_t>(result->width) * result->height;
        std::vector<std::uint8_t> plane(imageSize);
        for (std::uint32_t frameIndex = 0; frameIndex < result->frameCount; ++frameIndex) {
            if (cancelled() || !TIFFSetDirectory(image.get(), static_cast<tdir_t>(frameIndex))) return;
            for (std::uint32_t y = 0; y < result->height; ++y) {
                if (cancelled()) return;
                auto* row = plane.data() + static_cast<std::size_t>(y) * result->width;
                if (TIFFReadScanline(image.get(), row, y, 0) != 1) {
                    result->error = QStringLiteral("读取 TIFF 第 %1 页的像素失败。").arg(frameIndex + 1);
                    return;
                }
            }
            const auto overlays = indexedBallCircles(plane, result->width, result->height,
                                                      colors.first, colors.second, cancelled);
            if (cancelled()) return;
            for (const auto& overlay : overlays) {
                if (!overlay) continue;
                BallFrameLabel annotation;
                annotation.frame = frameIndex;
                const auto centerX = static_cast<std::uint32_t>(std::clamp(
                    std::lround(overlay->centerX), 0l, static_cast<long>(result->width - 1)));
                const auto centerY = static_cast<std::uint32_t>(std::clamp(
                    std::lround(overlay->centerY), 0l, static_cast<long>(result->height - 1)));
                annotation.point = {centerX, centerY, true};
                annotation.showMarker = false;
                result->seeds.push_back(annotation);
            }
            result->processedFrames.store(frameIndex + 1, std::memory_order_relaxed);
        }
    });
    connect(worker, &QThread::finished, this, [this, worker, result] {
        finishIndexedCenterImport(worker, result);
    }, Qt::QueuedConnection);
    indexedImportWorker_ = worker;
    indexedImportTimer_->start();
    worker->start();
}

void BallAnnotationDialog::finishIndexedCenterImport(
    QThread* worker, const std::shared_ptr<IndexedBallImportResult>& result) {
    if (indexedImportWorker_ != worker) return;
    indexedImportWorker_ = nullptr;
    indexedImportTimer_->stop();
    worker->deleteLater();
    indexedImportProgress_->hide();
    indexedImportResult_.reset();

    if (!result || result->cancelled->load(std::memory_order_relaxed)) {
        status_->setText(QStringLiteral("TIFF 标注导入已取消。"));
        return;
    }
    if (!result->error.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("导入失败"), result->error);
        return;
    }

    std::size_t validFrames = 0;
    std::uint32_t topCount = 0;
    std::uint32_t bottomCount = 0;
    result->totalFrames = 0;
    for (std::uint32_t frameIndex = 0; frameIndex < result->frameCount; ++frameIndex) {
        if (std::any_of(result->seeds.begin(), result->seeds.end(), [frameIndex](const auto& seed) {
            return seed.frame == frameIndex;
        })) ++result->totalFrames;
    }
    for (std::uint32_t frameIndex = 0; frameIndex < result->frameCount; ++frameIndex) {
        const bool hasTop = std::any_of(result->seeds.begin(), result->seeds.end(), [frameIndex, result](const auto& seed) {
            return seed.frame == frameIndex && seed.point.y < result->height / 2;
        });
        const bool hasBottom = std::any_of(result->seeds.begin(), result->seeds.end(), [frameIndex, result](const auto& seed) {
            return seed.frame == frameIndex && seed.point.y >= result->height / 2;
        });
        if (hasTop && hasBottom) ++validFrames;
        topCount += static_cast<std::uint32_t>(hasTop);
        bottomCount += static_cast<std::uint32_t>(hasBottom);
    }
    const auto requiredBallFrames = static_cast<std::uint64_t>(result->frameCount) * 4;
    if (static_cast<std::uint64_t>(topCount) * 5 < requiredBallFrames ||
        static_cast<std::uint64_t>(bottomCount) * 5 < requiredBallFrames) {
        QMessageBox::warning(this, QStringLiteral("导入失败"),
            QStringLiteral("识别到的上球或下球中心覆盖少于 80%，导入已取消。"));
        return;
    }

    seeds_ = std::move(result->seeds);
    const std::array<std::uint32_t, 16> negativeFrames{{
        0, 24, 48, 72, 96, 120, 144, 168, 192, 216, 240, 264, 288, 312, 336, 359}};
    for (const auto frameIndex : negativeFrames) {
        const auto background = backgroundPointsForFrame(projection_->width(), projection_->height(), frameIndex);
        for (const auto& point : background) {
            BallFrameLabel annotation;
            annotation.frame = frameIndex;
            annotation.point = point;
            seeds_.push_back(annotation);
        }
    }
    ++annotationRevision_;
    trainedRevision_ = 0;
    failedTrainingRevision_ = 0;
    model_ = {};
    previousModel_ = {};
    modelWidth_ = projection_->width();
    modelHeight_ = projection_->height();
    candidates_.clear();
    displayImage_ = {};
    displayFrame_ = std::numeric_limits<std::uint32_t>::max();
    exportCandidates_->setEnabled(false);
    status_->setText(QStringLiteral("已导入 %1 个上球、%2 个下球中心标注，%3 帧同时含两球，%4 个帧序含球心。正在由已标注帧训练…")
        .arg(topCount).arg(bottomCount).arg(validFrames).arg(result->totalFrames));
    updateFrame();
}

void BallAnnotationDialog::importModel() {
    const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("载入在线分割模型"), {},
                                                   QStringLiteral("VGProMax 球分割模型 (*.vgball)"));
    if (path.isEmpty()) return;
    Network candidate;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    if (!readModelFile(path, candidate, width, height)) {
        QMessageBox::warning(this, QStringLiteral("载入失败"), QStringLiteral("模型文件版本、校验和或权重无效。"));
        return;
    }
    if (validProjection(projection_) &&
        (width != projection_->width() || height != projection_->height())) {
        QMessageBox::warning(this, QStringLiteral("载入失败"), QStringLiteral("模型训练图像尺寸与当前投影不一致。"));
        return;
    }
    model_ = std::move(candidate);
    previousModel_ = {};
    modelWidth_ = width;
    modelHeight_ = height;
    modelProjectionIdentity_ = projection_.get();
    trainedRevision_ = annotationRevision_;
    failedTrainingRevision_ = 0;
    exportModel_->setEnabled(true);
    candidates_.clear();
    displayImage_ = {};
    displayFrame_ = std::numeric_limits<std::uint32_t>::max();
    exportCandidates_->setEnabled(false);
    updateFrame();
}

void BallAnnotationDialog::exportModel() {
    if (!model_.trained()) return;
    const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("保存在线分割模型"),
        QStringLiteral("ball_segmenter.vgball"), QStringLiteral("VGProMax 球分割模型 (*.vgball)"));
    if (path.isEmpty()) return;
    if (!writeModelFile(path, model_, modelWidth_, modelHeight_))
        QMessageBox::warning(this, QStringLiteral("保存失败"), QStringLiteral("无法完整保存模型权重。"));
}

void BallAnnotationDialog::revertModel() {
    if (!previousModel_.trained()) return;
    model_ = previousModel_;
    previousModel_ = {};
    candidates_.clear();
    exportCandidates_->setEnabled(false);
    revertModel_->setEnabled(previousModel_.trained());
    ++inferenceGeneration_;
    updateFrame();
}

void BallAnnotationDialog::exportCandidates() {
    if (candidates_.empty() || displayFrame_ != static_cast<std::uint32_t>(frame_->value() - 1)) return;
    const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("导出当前帧圆心"),
        QStringLiteral("ball_centers.csv"), QStringLiteral("CSV 文件 (*.csv)"));
    if (path.isEmpty()) return;
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, QStringLiteral("导出失败"), QStringLiteral("无法创建圆心 CSV。"));
        return;
    }
    QByteArray csv("frame,x_px,y_px,confidence_uncalibrated\n");
    for (const auto& candidate : candidates_)
        csv += QByteArray::number(displayFrame_) + ',' + QByteArray::number(candidate.x, 'f', 3) + ',' +
               QByteArray::number(candidate.y, 'f', 3) + ',' + QByteArray::number(candidate.score, 'f', 5) + '\n';
    if (output.write(csv) != csv.size() || !output.commit())
        QMessageBox::warning(this, QStringLiteral("导出失败"), QStringLiteral("无法完整写入圆心 CSV。"));
}

void BallAnnotationDialog::closeEvent(QCloseEvent* event) {
    closed_ = true;
    trainingProgressTimer_->stop();
    trainingProgress_->hide();
    ++inferenceGeneration_;
    if (indexedImportResult_ && indexedImportResult_->cancelled)
        indexedImportResult_->cancelled->store(true, std::memory_order_relaxed);
    if (indexedImportWorker_ && indexedImportWorker_->isRunning()) {
        indexedImportWorker_->disconnect(this);
        indexedImportWorker_->wait();
        delete indexedImportWorker_;
        indexedImportWorker_ = nullptr;
        indexedImportResult_.reset();
    }
    indexedImportTimer_->stop();
    indexedImportProgress_->hide();
    if (inferenceResult_ && inferenceResult_->cancelled)
        inferenceResult_->cancelled->store(true, std::memory_order_relaxed);
    if (inferenceWorker_ && inferenceWorker_->isRunning()) {
        inferenceWorker_->disconnect(this);
        inferenceWorker_->wait();
        delete inferenceWorker_;
        inferenceWorker_ = nullptr;
        inferenceResult_.reset();
    }
    candidates_.clear();
    displayImage_ = {};
    exportCandidates_->setEnabled(false);
    QDialog::closeEvent(event);
}


void BallAnnotationDialog::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    if (!closed_) return;
    closed_ = false;
    updateFrame();
}
