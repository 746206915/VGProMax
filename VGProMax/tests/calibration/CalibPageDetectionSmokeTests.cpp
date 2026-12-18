#include "../../ui/calibration/CalibPage.h"
#include "../../ui/reconstruction/ReconPanel.h"

#include <QApplication>
#include <QAbstractSpinBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <vector>

struct CalibPageDetectionSmokeAccess {
    static const std::vector<CalibCenterSample>& samples(const CalibPage& page) {
        return page.calibrationSamples_;
    }

    static const std::vector<BallDetectionCandidate>& candidates(const CalibPage& page, std::size_t frame) {
        return page.frameCandidates_.at(frame);
    }

    static std::size_t evaluatedCount(const CalibPage& page) {
        return static_cast<std::size_t>(std::count(page.frameEvaluated_.begin(), page.frameEvaluated_.end(), true));
    }
    static std::size_t evaluatedCount(const CalibPage* page) {
        return static_cast<std::size_t>(std::count(page->frameEvaluated_.begin(), page->frameEvaluated_.end(), true));
    }

    static bool idle(const CalibPage& page) { return page.inferenceWorker_ == nullptr; }
    static bool idle(const CalibPage* page) { return page->inferenceWorker_ == nullptr; }
    static bool inferenceRunning(const CalibPage& page) {
        return page.inferenceWorker_ && page.inferenceWorker_->isRunning();
    }
    static bool frameEvaluated(const CalibPage& page, std::size_t frame) {
        return page.frameEvaluated_.at(frame);
    }
    static QThread* calibrationWorker(const CalibPage& page) { return page.calibrationWorker_; }
    static QThread* calibrationWorker(const CalibPage* page) { return page->calibrationWorker_; }
    static std::uint64_t calibrationRevision(const CalibPage& page) { return page.calibrationInputRevision_; }
    static bool hasCalibrationResult(const CalibPage& page) { return page.hasCalibrationResult_; }
    static bool detectingSequence(const CalibPage& page) { return page.detectingSequence_; }
    static bool detectingSequence(const CalibPage* page) { return page->detectingSequence_; }
    static bool calibrationReady(const CalibPage& page) { return page.calibrationReady_; }
    static bool calibrationReady(const CalibPage* page) { return page->calibrationReady_; }
    static bool autoCalibrationPending(const CalibPage& page) { return page.runCalibrationAfterSequence_; }
    static bool detectionOptionsDirty(const CalibPage& page) { return page.detectionOptionsDirty_; }
    static std::uint64_t optionsRevision(const CalibPage& page) { return page.detectionOptionsRevision_; }
    static const vg::calibration::CalibrationTargetConfig& target(const CalibPage& page) {
        return page.calibrationTarget_;
    }
    static void setTarget(CalibPage& page, const vg::calibration::CalibrationTargetConfig& target) {
        page.calibrationTarget_ = target;
        page.updateCalibrationSamples();
    }
    static void setMode(CalibPage& page, int mode) { page.calibrationMode_->setCurrentIndex(mode); }
    static void applyDetectionOptions(CalibPage& page) { page.updateDetectionOptions(); }
    static void applyDetectionOptions(CalibPage* page) { page->updateDetectionOptions(); }
    static void toggleSequence(CalibPage& page) { page.toggleSequenceDetection(); }
    static void toggleSequence(CalibPage* page) { page->toggleSequenceDetection(); }
    static void runCalibration(CalibPage& page) { page.runCalibration(); }
    static std::optional<std::size_t> sequenceStoppedFrame(const CalibPage& page) {
        return page.sequenceStoppedFrame_;
    }
    static void simulateRecoverableFrameFailure(CalibPage& page, std::size_t frame) {
        page.frameCandidates_.at(frame).clear();
        page.frameEvaluated_.at(frame) = true;
        page.sequenceStoppedFrame_ = frame;
        page.updateCalibrationSamples();
        page.updateFrame();
    }
    static QLabel* sampleSummaryLabel(CalibPage& page) { return page.calibrationSampleSummary_; }
};

struct ReconPanelCalibrationSmokeAccess {
    static bool apply(ReconPanel& panel, const CalibResult& result, const CalibConfig& config) {
        return panel.applyCalibration(result, config);
    }
    static void setLoadedProjectionDimensions(ReconPanel& panel, unsigned int width,
                                              unsigned int height, unsigned int quantity) {
        panel.loadedProjectionDimensions_ = {width, height, quantity};
    }
    static void setRunning(ReconPanel& panel, bool running) { panel.running_ = running; }
};

namespace {

class Checks {
public:
    void require(bool condition, const char* description) {
        if (condition) {
            std::cout << "PASS " << description << '\n';
        } else {
            std::cerr << "FAIL " << description << '\n';
            ++failures;
        }
    }

    int failures = 0;
};

using ProjectionOwner = vg::app::AppProjectionInput::Owner;

// The page borrows its projection. Keep the fixture owner alive for the page's
// lifetime, and replace it only after setProjection has joined the old worker.
std::unordered_map<CalibPage*, ProjectionOwner> projectionOwners;

void installProjection(CalibPage& page, ProjectionOwner projection) {
    if (!projection) throw std::runtime_error("projection fixture allocation failed");
    const auto found = projectionOwners.find(&page);
    if (found == projectionOwners.end()) {
        auto [position, inserted] = projectionOwners.try_emplace(&page, std::move(projection));
        if (inserted) {
            QObject::connect(&page, &QObject::destroyed, [](QObject* object) {
                projectionOwners.erase(static_cast<CalibPage*>(object));
            });
        }
        page.setProjection(position->second.get());
        return;
    }

    auto incoming = std::move(projection);
    const auto* borrowed = incoming.get();
    const auto* previous = found->second.get();
    try {
        // Keep the previous owner in the map until setProjection has joined
        // every worker that may still borrow it.
        page.setProjection(borrowed);
    } catch (...) {
        // The incoming owner remains alive while restoring the old borrow.
        page.setProjection(previous);
        throw;
    }
    found->second = std::move(incoming);
}

void installProjection(CalibPage* page, ProjectionOwner projection) {
    installProjection(*page, std::move(projection));
}

ProjectionOwner makeProjection(double horizontalOffset = 0.0) {
    RawVolumeData data;
    data.width = 320;
    data.height = 320;
    data.depth = 2;
    data.type = RawScalarType::UInt16;
    data.bytes = QByteArray(static_cast<qsizetype>(data.width) * data.height * data.depth * 2, '\0');
    constexpr std::array<double, 2> centersX{{132.0, 188.0}};
    for (std::uint32_t frame = 0; frame < data.depth; ++frame) {
        for (std::uint32_t y = 0; y < data.height; ++y) {
            for (std::uint32_t x = 0; x < data.width; ++x) {
                const double dx = x - centersX[frame] - horizontalOffset;
                const double dy = y - 160.0;
                const std::uint16_t value = dx * dx + dy * dy < 86.0 * 86.0 ? 12000 : 48000;
                const auto offset = (static_cast<std::size_t>(frame) * data.height + y) * data.width + x;
                std::memcpy(data.bytes.data() + offset * sizeof(value), &value, sizeof(value));
            }
        }
    }
    return vg::app::AppProjectionInput::fromOwned(std::move(data));
}

struct SyntheticBall {
    double x;
    double y;
    double radius;
};

using SyntheticFrames = std::vector<std::vector<SyntheticBall>>;

const std::array<SyntheticBall, 5> separatedBalls{{
    {250.35, 140.65, 64.3}, {720.35, 360.65, 64.3}, {310.35, 580.65, 64.3},
    {680.35, 800.65, 64.3}, {300.35, 1020.65, 64.3}
}};

ProjectionOwner makeMultiBallProjection(const SyntheticFrames& frames,
                                        std::uint32_t width = 1000,
                                        std::uint32_t height = 1160) {
    RawVolumeData data;
    data.width = width;
    data.height = height;
    data.depth = static_cast<std::uint32_t>(frames.size());
    data.type = RawScalarType::UInt16;
    const auto pixelCount = static_cast<std::size_t>(data.width) * data.height * data.depth;
    data.bytes = QByteArray(static_cast<qsizetype>(pixelCount * sizeof(std::uint16_t)), '\0');
    const std::uint16_t background = 48000;
    const std::uint16_t foreground = 12000;
    for (std::size_t index = 0; index < pixelCount; ++index)
        std::memcpy(data.bytes.data() + index * sizeof(background), &background, sizeof(background));
    for (std::size_t frame = 0; frame < frames.size(); ++frame) {
        for (const auto& ball : frames[frame]) {
            const int left = std::max(0, static_cast<int>(std::floor(ball.x - ball.radius - 1)));
            const int right = std::min(static_cast<int>(data.width) - 1,
                static_cast<int>(std::ceil(ball.x + ball.radius + 1)));
            const int top = std::max(0, static_cast<int>(std::floor(ball.y - ball.radius - 1)));
            const int bottom = std::min(static_cast<int>(data.height) - 1,
                static_cast<int>(std::ceil(ball.y + ball.radius + 1)));
            for (int y = top; y <= bottom; ++y) {
                for (int x = left; x <= right; ++x) {
                    if (std::hypot(x - ball.x, y - ball.y) > ball.radius) continue;
                    const auto index = (frame * data.height + y) * data.width + x;
                    std::memcpy(data.bytes.data() + index * sizeof(foreground), &foreground, sizeof(foreground));
                }
            }
        }
    }
    return vg::app::AppProjectionInput::fromOwned(std::move(data));
}

ProjectionOwner makeCalibrationProjection(bool addUnderDetectedFrame = false) {
    constexpr double pi = 3.14159265358979323846;
    constexpr std::uint32_t completeFrameCount = 9;
    const auto totalFrameCount = completeFrameCount + (addUnderDetectedFrame ? 1u : 0u);
    SyntheticFrames frames(totalFrameCount);
    for (std::uint32_t frame = 0; frame < completeFrameCount; ++frame) {
        const double angle = -2.0 * pi * frame / totalFrameCount;
        const double worldX = 30.0 * std::cos(angle);
        const double worldZ = 400.0 - 30.0 * std::sin(angle);
        const double magnification = 800.0 / (800.0 - worldZ);
        const double centerX = 499.5 - magnification * worldX / 0.2;
        for (double worldY : {20.0, -20.0}) {
            const double centerY = 579.5 - magnification * worldY / 0.2;
            frames[frame].push_back({centerX, centerY, 64.3});
        }
    }
    if (addUnderDetectedFrame) frames.back() = {separatedBalls[0]};
    return makeMultiBallProjection(frames);
}

template<typename Predicate>
bool waitUntil(Predicate condition, int timeoutMs = 20000) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (elapsed.elapsed() < timeoutMs) {
        QApplication::processEvents();
        if (condition()) return true;
        QThread::msleep(10);
    }
    return condition();
}

class Harness {
public:
    explicit Harness(CalibPage& page) {
        canvas = page.findChild<QWidget*>(QStringLiteral("calibrationProjectionCanvas"));
        frame = page.findChild<QSpinBox*>(QStringLiteral("calibrationFrame"));
        slider = page.findChild<QSlider*>(QStringLiteral("calibrationFrameSlider"));
        frameCount = page.findChild<QLabel*>(QStringLiteral("calibrationFrameCount"));
        minRadius = page.findChild<QDoubleSpinBox*>(QStringLiteral("ballDetectionMinRadius"));
        maxRadius = page.findChild<QDoubleSpinBox*>(QStringLiteral("ballDetectionMaxRadius"));
        maxRms = page.findChild<QDoubleSpinBox*>(QStringLiteral("ballDetectionMaxEdgeRms"));
        maxCandidates = page.findChild<QSpinBox*>(QStringLiteral("ballDetectionMaxCandidates"));
        optionsPanel = page.findChild<QWidget*>(QStringLiteral("calibrationDetectionOptionsPanel"));
        optionsScroll = page.findChild<QScrollArea*>(QStringLiteral("calibrationOptionsScroll"));
        mode = page.findChild<QComboBox*>(QStringLiteral("calibrationMode"));
        loadTarget = page.findChild<QPushButton*>(QStringLiteral("loadCalibrationTargetJson"));
        targetSummary = page.findChild<QLabel*>(QStringLiteral("calibrationTargetSummary"));
        sampleSummary = page.findChild<QLabel*>(QStringLiteral("calibrationSampleSummary"));
        ballDistance = page.findChild<QDoubleSpinBox*>(QStringLiteral("calibrationBallDistance"));
        roiLeft = page.findChild<QSpinBox*>(QStringLiteral("ballDetectionRoiLeft"));
        roiTop = page.findChild<QSpinBox*>(QStringLiteral("ballDetectionRoiTop"));
        roiWidth = page.findChild<QSpinBox*>(QStringLiteral("ballDetectionRoiWidth"));
        roiHeight = page.findChild<QSpinBox*>(QStringLiteral("ballDetectionRoiHeight"));
        selectRoi = page.findChild<QPushButton*>(QStringLiteral("selectBallDetectionRoi"));
        resetRoi = page.findChild<QPushButton*>(QStringLiteral("resetBallDetectionRoi"));
        primaryAction = page.findChild<QPushButton*>(QStringLiteral("runDetectionAndCalibration"));
        calibrationResult = page.findChild<QLabel*>(QStringLiteral("calibrationResult"));
        calibrationProgress = page.findChild<QProgressBar*>(QStringLiteral("calibrationSolverProgress"));
        pixelSizeX = page.findChild<QDoubleSpinBox*>(QStringLiteral("calibrationPixelSizeX"));
        pixelSizeY = page.findChild<QDoubleSpinBox*>(QStringLiteral("calibrationPixelSizeY"));
        angleExtent = page.findChild<QDoubleSpinBox*>(QStringLiteral("calibrationAngleExtent"));
        rotationDirection = page.findChild<QComboBox*>(QStringLiteral("calibrationRotationDirection"));
        applyCalibration = page.findChild<QPushButton*>(QStringLiteral("applyCalibrationGeometry"));
        status = page.findChild<QLabel*>(QStringLiteral("calibrationDetectionStatus"));
        progress = page.findChild<QProgressBar*>(QStringLiteral("ballDetectionProgress"));
        previous = page.findChild<QPushButton*>(QStringLiteral("previousProjectionFrame"));
        next = page.findChild<QPushButton*>(QStringLiteral("nextProjectionFrame"));
        zoomLevel = page.findChild<QLabel*>(QStringLiteral("calibrationZoomLevel"));
    }

    bool valid() const {
        return canvas && frame && slider && frameCount && minRadius && maxRadius && maxRms &&
            maxCandidates && optionsPanel && optionsScroll && mode && loadTarget && targetSummary &&
            sampleSummary && ballDistance && roiLeft && roiTop && roiWidth && roiHeight &&
            selectRoi && resetRoi &&
            primaryAction && calibrationResult && calibrationProgress && pixelSizeX &&
            pixelSizeY && angleExtent && rotationDirection && applyCalibration && status && progress &&
            previous && next && zoomLevel;
    }

    int candidateCount() const {
        const auto match = QRegularExpression(QStringLiteral(R"(得到\s+(\d+)\s+个候选球心)"))
                               .match(status->text());
        return match.hasMatch() ? match.captured(1).toInt() : -1;
    }

    bool waitForFrame(int number, int expectedCandidateCount = 1) const {
        const auto detectionText = QStringLiteral("第 %1 帧：原生 UInt16 边缘检测得到").arg(number);
        for (int attempt = 0; attempt < 1000; ++attempt) {
            QApplication::processEvents();
            if (frame->value() == number && status->text().contains(detectionText) &&
                candidateCount() == expectedCandidateCount && !progress->isVisible() &&
                canvas->property("sourcePixelDepth").toInt() == 16 &&
                canvas->property("sourceImageFormat").toInt() ==
                    static_cast<int>(QImage::Format_Grayscale16)) return true;
            QThread::msleep(10);
        }
        std::cerr << "WAIT TIMEOUT frame=" << number << " status="
                  << status->text().toStdString() << " candidates=" << candidateCount()
                  << " progress=" << progress->value() << '\n';
        return false;
    }

    QWidget* canvas = nullptr;
    QSpinBox* frame = nullptr;
    QSlider* slider = nullptr;
    QLabel* frameCount = nullptr;
    QDoubleSpinBox* minRadius = nullptr;
    QDoubleSpinBox* maxRadius = nullptr;
    QDoubleSpinBox* maxRms = nullptr;
    QSpinBox* maxCandidates = nullptr;
    QWidget* optionsPanel = nullptr;
    QScrollArea* optionsScroll = nullptr;
    QComboBox* mode = nullptr;
    QPushButton* loadTarget = nullptr;
    QLabel* targetSummary = nullptr;
    QLabel* sampleSummary = nullptr;
    QDoubleSpinBox* ballDistance = nullptr;
    QSpinBox* roiLeft = nullptr;
    QSpinBox* roiTop = nullptr;
    QSpinBox* roiWidth = nullptr;
    QSpinBox* roiHeight = nullptr;
    QPushButton* selectRoi = nullptr;
    QPushButton* resetRoi = nullptr;
    QPushButton* primaryAction = nullptr;
    QLabel* calibrationResult = nullptr;
    QProgressBar* calibrationProgress = nullptr;
    QDoubleSpinBox* pixelSizeX = nullptr;
    QDoubleSpinBox* pixelSizeY = nullptr;
    QDoubleSpinBox* angleExtent = nullptr;
    QComboBox* rotationDirection = nullptr;
    QPushButton* applyCalibration = nullptr;
    QLabel* status = nullptr;
    QProgressBar* progress = nullptr;
    QPushButton* previous = nullptr;
    QPushButton* next = nullptr;
    QLabel* zoomLevel = nullptr;
};

bool hasPreviewDialog(const QWidget& parent) {
    if (!parent.findChildren<QDialog*>().empty()) return true;
    const auto topLevels = QApplication::topLevelWidgets();
    return std::any_of(topLevels.begin(), topLevels.end(), [](QWidget* widget) {
        return qobject_cast<QDialog*>(widget) != nullptr;
    });
}

bool loadTargetJson(QPushButton* button, CalibPage& page, const QString& path) {
    QTimer dialogResponder;
    dialogResponder.setInterval(50);
    QString diagnostics;
    QObject::connect(&dialogResponder, &QTimer::timeout, [path, &page, &diagnostics] {
        if (CalibPageDetectionSmokeAccess::target(page).ballCount() > 0) return;
        auto* dialog = page.findChild<QFileDialog*>(QStringLiteral("calibrationTargetFileDialog"));
        if (!dialog) {
            diagnostics = QStringLiteral("no child QFileDialog, activeModal=%1 topLevels=%2")
                .arg(QApplication::activeModalWidget() ? QApplication::activeModalWidget()->metaObject()->className() : "none")
                .arg(QApplication::topLevelWidgets().size());
            return;
        }
        auto* fileName = dialog->findChild<QLineEdit*>();
        dialog->setDirectory(QFileInfo(path).absolutePath());
        dialog->selectFile(path);
        if (fileName) fileName->setText(path);
        diagnostics = QStringLiteral("dialog visible=%1 modal=%2 selected=%3 current=%4 edit=%5 exists=%6")
            .arg(dialog->isVisible()).arg(dialog->isModal())
            .arg(dialog->selectedFiles().join('|'), dialog->directory().absolutePath(),
                 fileName ? fileName->text() : QStringLiteral("none"))
            .arg(QFileInfo(path).exists());
        QMetaObject::invokeMethod(dialog, "accept", Qt::DirectConnection);
    });
    dialogResponder.start();
    QTimer::singleShot(5000, &dialogResponder, [] {
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) dialog->reject();
    });
    button->click();
    dialogResponder.stop();
    if (CalibPageDetectionSmokeAccess::target(page).ballCount() == 0)
        std::cerr << "DIALOG_DIAGNOSTIC " << diagnostics.toStdString() << '\n';
    return CalibPageDetectionSmokeAccess::target(page).ballCount() > 0;
}

QImage renderCanvas(QWidget& canvas) {
    QApplication::processEvents();
    QImage image(canvas.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    canvas.render(&image);
    return image;
}

struct OverlayCenter {
    QPointF position;
    std::size_t pixels = 0;
};

OverlayCenter overlayCenter(const QImage& image) {
    double xSum = 0.0;
    double ySum = 0.0;
    std::size_t count = 0;
    for (int y = 0; y < image.height(); ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            if (row[x] != qRgb(97, 229, 157) && row[x] != qRgb(255, 180, 84)) continue;
            xSum += x;
            ySum += y;
            ++count;
        }
    }
    return {count ? QPointF(xSum / count, ySum / count) : QPointF{}, count};
}

std::size_t overlayPixelCount(const QImage& image, const QRect& region) {
    std::size_t count = 0;
    const auto clipped = region.intersected(image.rect());
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        for (int x = clipped.left(); x <= clipped.right(); ++x) {
            if (image.pixel(x, y) == qRgb(97, 229, 157)) ++count;
        }
    }
    return count;
}

bool showsCircleAndRadius(const QImage& image) {
    const QSize fitted = QSize(320, 320).scaled(image.size(), Qt::KeepAspectRatio);
    const QPoint origin((image.width() - fitted.width()) / 2, (image.height() - fitted.height()) / 2);
    const double scale = fitted.width() / 320.0;
    const QPoint center = origin + QPoint(static_cast<int>(std::lround(132.5 * scale)),
                                          static_cast<int>(std::lround(160.5 * scale)));
    const int radius = static_cast<int>(std::lround(86.0 * scale));
    const auto leftEdge = QRect(center + QPoint(-radius - 3, -3), QSize(7, 7));
    const auto rightEdge = QRect(center + QPoint(radius - 3, -3), QSize(7, 7));
    const auto radiusText = QRect(center + QPoint(9, -30), QSize(100, 24));
    return overlayPixelCount(image, leftEdge) > 0 && overlayPixelCount(image, rightEdge) > 0 &&
        overlayPixelCount(image, radiusText) > 15;
}

void wheelZoom(QWidget& canvas) {
    const QPointF local(canvas.width() * 0.5, canvas.height() * 0.5);
    const QPointF global = canvas.mapToGlobal(local.toPoint());
    QWheelEvent event(local, global, QPoint(), QPoint(0, 120), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&canvas, &event);
}

void sendWheel(QWidget& widget, int delta) {
    const QPointF local(widget.width() * 0.5, widget.height() * 0.5);
    const QPointF global = widget.mapToGlobal(local.toPoint());
    QWheelEvent event(local, global, QPoint(), QPoint(0, delta), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&widget, &event);
}

void dragCanvas(QWidget& canvas, const QPointF& delta) {
    const QPointF start(canvas.width() * 0.5, canvas.height() * 0.5);
    const QPointF end = start + delta;
    QMouseEvent pressed(QEvent::MouseButtonPress, start, canvas.mapToGlobal(start.toPoint()),
                        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &pressed);
    QMouseEvent moved(QEvent::MouseMove, end, canvas.mapToGlobal(end.toPoint()),
                      Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &moved);
    QMouseEvent released(QEvent::MouseButtonRelease, end, canvas.mapToGlobal(end.toPoint()),
                         Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &released);
}

void drawRoi(QWidget& canvas, const QPointF& start, const QPointF& end) {
    QMouseEvent pressed(QEvent::MouseButtonPress, start, canvas.mapToGlobal(start.toPoint()),
                        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &pressed);
    QMouseEvent moved(QEvent::MouseMove, end, canvas.mapToGlobal(end.toPoint()),
                      Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &moved);
    QMouseEvent released(QEvent::MouseButtonRelease, end, canvas.mapToGlobal(end.toPoint()),
                         Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &released);
    QApplication::processEvents();
}

QPointer<QThread> completedWorker(CalibPage& page, QPushButton& apply) {
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    apply.click();
    QPointer<QThread> worker = page.findChild<QThread*>();
    if (!worker || !worker->wait(10000)) return {};
    return worker;
}

bool sampleMatches(const CalibCenterSample& sample, std::uint32_t frame,
                   std::uint32_t ballIndex, const SyntheticBall& expected) {
    return sample.frameIndex == frame && sample.ballIndex == ballIndex &&
        std::hypot(sample.centerXpx - expected.x, sample.centerYpx - expected.y) < 1.0;
}

void testCalibrationParametersReachReconstruction(Checks& checks) {
    ReconPanel panel;
    panel.setProjectionDimensions(320, 240, 320, 240, 24);
    ReconPanelCalibrationSmokeAccess::setLoadedProjectionDimensions(panel, 320, 240, 24);
    CalibConfig config{};
    config.PxSize = 0.1234;
    config.PySize = 0.2345;
    config.ImageWidth = 320;
    config.ImageHeight = 240;
    config.ImageQuantity = 24;
    config.AngleExtent = 315.0;
    config.RotateDirection = 1;

    CalibResult result{};
    result.SDD = 1040.0;
    result.SOD = 725.0;
    result.DetectorOffsetH = 1.25;
    result.DetectorOffsetV = -2.5;
    result.AxisRotateX = 0.75;
    result.AxisRotateY = -0.5;
    result.AxisOffsetH = 3.0;
    const bool applied = ReconPanelCalibrationSmokeAccess::apply(panel, result, config);
    const auto geometry = panel.reconstructionParameters();
    checks.require(applied && std::abs(geometry.PxSize - config.PxSize) < 1e-6 &&
                       std::abs(geometry.PySize - config.PySize) < 1e-6 &&
                       std::abs(geometry.AngleExtent - config.AngleExtent) < 1e-6 &&
                       geometry.RotateDirection == config.RotateDirection,
                   "accepted calibration transfers pixel spacing, scan range and direction to reconstruction");
    checks.require(std::abs(geometry.SDD - result.SDD) < 1e-3 &&
                       std::abs(geometry.SOD - result.SOD) < 1e-3 &&
                       std::abs(geometry.DetectorOffsetH - result.DetectorOffsetH) < 1e-4 &&
                       std::abs(geometry.DetectorOffsetV - result.DetectorOffsetV) < 1e-4 &&
                       std::abs(geometry.AxisRotateX - result.AxisRotateX) < 1e-4 &&
                       std::abs(geometry.AxisRotateY - result.AxisRotateY) < 1e-4 &&
                       std::abs(geometry.AxisOffsetH - result.AxisOffsetH) < 1e-4,
                   "accepted calibration transfers all seven geometry values");

    auto mismatched = config;
    mismatched.ImageWidth += 1;
    const bool rejected = !ReconPanelCalibrationSmokeAccess::apply(panel, result, mismatched);
    const auto afterRejection = panel.reconstructionParameters();
    const bool unchanged = afterRejection.PxSize == geometry.PxSize &&
                       afterRejection.PySize == geometry.PySize &&
                       afterRejection.AngleExtent == geometry.AngleExtent &&
                       afterRejection.RotateDirection == geometry.RotateDirection &&
                       afterRejection.SDD == geometry.SDD && afterRejection.SOD == geometry.SOD &&
                       afterRejection.DetectorOffsetH == geometry.DetectorOffsetH &&
                       afterRejection.DetectorOffsetV == geometry.DetectorOffsetV &&
                       afterRejection.AxisRotateX == geometry.AxisRotateX &&
                       afterRejection.AxisRotateY == geometry.AxisRotateY &&
                       afterRejection.AxisOffsetH == geometry.AxisOffsetH;
    if (!rejected || !unchanged) {
        std::cerr << "RECON_REJECT_DIAGNOSTIC rejected=" << rejected << " unchanged=" << unchanged
                  << " px=" << geometry.PxSize << '/' << afterRejection.PxSize
                  << " py=" << geometry.PySize << '/' << afterRejection.PySize
                  << " angle=" << geometry.AngleExtent << '/' << afterRejection.AngleExtent
                  << " dir=" << geometry.RotateDirection << '/' << afterRejection.RotateDirection
                  << " SDD=" << geometry.SDD << '/' << afterRejection.SDD
                  << " SOD=" << geometry.SOD << '/' << afterRejection.SOD
                  << " offsets=" << geometry.DetectorOffsetH << '/' << afterRejection.DetectorOffsetH
                  << ',' << geometry.DetectorOffsetV << '/' << afterRejection.DetectorOffsetV
                  << " axes=" << geometry.AxisRotateX << '/' << afterRejection.AxisRotateX
                  << ',' << geometry.AxisRotateY << '/' << afterRejection.AxisRotateY
                  << ',' << geometry.AxisOffsetH << '/' << afterRejection.AxisOffsetH << '\n';
    }
    checks.require(rejected && unchanged,
                   "rejected calibration with mismatched image dimensions leaves reconstruction parameters unchanged");

    ReconPanelCalibrationSmokeAccess::setRunning(panel, true);
    const bool rejectedDuringReconstruction = !ReconPanelCalibrationSmokeAccess::apply(panel, result, config);
    const auto duringRun = panel.reconstructionParameters();
    ReconPanelCalibrationSmokeAccess::setRunning(panel, false);
    checks.require(rejectedDuringReconstruction && duringRun.PxSize == geometry.PxSize &&
                       duringRun.SDD == geometry.SDD && duringRun.SOD == geometry.SOD,
                   "calibration cannot update reconstruction geometry while reconstruction is running");
}

void testInputEditorsIgnoreWheel(Checks& checks, CalibPage& page) {
    const auto editors = page.findChildren<QAbstractSpinBox*>();
    const auto comboBoxes = page.findChildren<QComboBox*>();
    bool valuesUnchanged = editors.size() == 13 && comboBoxes.size() == 2;
    for (auto* editor : editors) {
        const QString editorName = editor->objectName();
        const auto initialValue = editor->property("value");
        for (const int delta : {120, -120}) {
            editor->clearFocus();
            sendWheel(*editor, delta);
            valuesUnchanged = valuesUnchanged && editor->property("value") == initialValue;
            editor->setFocus(Qt::OtherFocusReason);
            sendWheel(*editor, delta);
            valuesUnchanged = valuesUnchanged && editor->property("value") == initialValue;
            if (auto* lineEdit = editor->findChild<QLineEdit*>()) {
                sendWheel(*lineEdit, delta);
                valuesUnchanged = valuesUnchanged && editor->property("value") == initialValue;
            } else {
                valuesUnchanged = false;
            }
        }
        if (!valuesUnchanged)
            std::cerr << "WHEEL_CHANGED_SPINBOX " << editorName.toStdString() << '\n';
    }

    bool selectionsUnchanged = true;
    for (auto* comboBox : comboBoxes) {
        const int initialIndex = comboBox->currentIndex();
        for (const int delta : {120, -120}) {
            comboBox->clearFocus();
            sendWheel(*comboBox, delta);
            selectionsUnchanged = selectionsUnchanged && comboBox->currentIndex() == initialIndex;
            comboBox->setFocus(Qt::OtherFocusReason);
            sendWheel(*comboBox, delta);
            selectionsUnchanged = selectionsUnchanged && comboBox->currentIndex() == initialIndex;
        }
    }

    auto* frameSlider = page.findChild<QSlider*>(QStringLiteral("calibrationFrameSlider"));
    bool sliderUnchanged = frameSlider != nullptr;
    if (frameSlider) {
        const int initialFrame = frameSlider->value();
        sendWheel(*frameSlider, 120);
        sendWheel(*frameSlider, -120);
        sliderUnchanged = frameSlider->value() == initialFrame;
    }
    checks.require(valuesUnchanged && selectionsUnchanged && sliderUnchanged,
                   "all numeric editors, dropdowns and the frame slider ignore positive and negative wheel steps");
}

QPointF sourceToCanvas(QWidget& canvas, const QPoint& sourcePosition) {
    const QRect imageRect = canvas.property("sourceImageRect").toRect();
    return {imageRect.left() + (static_cast<double>(sourcePosition.x()) + 0.25) * imageRect.width() / 1000.0,
            imageRect.top() + (static_cast<double>(sourcePosition.y()) + 0.25) * imageRect.height() / 1160.0};
}

void testRoiDrawing(Checks& checks, CalibPage& page, Harness& controls) {
    const std::vector<SyntheticBall> fourBalls(separatedBalls.begin(), separatedBalls.begin() + 4);
    installProjection(page, makeMultiBallProjection({fourBalls, fourBalls}));
    checks.require(controls.waitForFrame(1, 4),
                   "ROI drawing fixture displays the full-resolution multi-ball projection");
    if (auto* resetZoom = page.findChild<QPushButton*>(QStringLiteral("resetCalibrationPreviewZoom")))
        resetZoom->click();
    QApplication::processEvents();

    const auto initialRevision = CalibPageDetectionSmokeAccess::optionsRevision(page);
    controls.selectRoi->click();
    QApplication::processEvents();
    controls.canvas->repaint();
    const QRect displayedImage = controls.canvas->property("sourceImageRect").toRect();
    checks.require(controls.selectRoi->isChecked() && !displayedImage.isEmpty(),
                   "ROI selection mode activates on the projection canvas");

    const QPointF start = sourceToCanvas(*controls.canvas, QPoint(600, 200));
    const QPointF end = sourceToCanvas(*controls.canvas, QPoint(899, 499));
    drawRoi(*controls.canvas, end, start);
    const bool reverseSelection = !controls.selectRoi->isChecked() &&
        controls.roiLeft->value() == 600 && controls.roiTop->value() == 200 &&
        controls.roiWidth->value() == 300 && controls.roiHeight->value() == 300 &&
        CalibPageDetectionSmokeAccess::optionsRevision(page) > initialRevision;
    if (!reverseSelection)
        std::cerr << "ROI_REVERSE_DIAGNOSTIC frame=" << controls.frame->value()
                  << " roi=" << controls.roiLeft->value() << ',' << controls.roiTop->value()
                  << ',' << controls.roiWidth->value() << ',' << controls.roiHeight->value()
                  << " checked=" << controls.selectRoi->isChecked()
                  << " revision=" << CalibPageDetectionSmokeAccess::optionsRevision(page)
                  << " initial=" << initialRevision << '\n';
    checks.require(reverseSelection,
                   "reverse-direction drawing maps the selected ROI to native image pixels and applies it");
    checks.require(controls.waitForFrame(1, 1),
                   "a drawn ROI immediately reruns detection and excludes balls outside the selected region");

    const auto preservedRoi = std::array<int, 4>{controls.roiLeft->value(), controls.roiTop->value(),
        controls.roiWidth->value(), controls.roiHeight->value()};
    controls.selectRoi->click();
    QApplication::processEvents();
    controls.canvas->repaint();
    const QPointF undersizedStart = sourceToCanvas(*controls.canvas, QPoint(150, 150));
    const QPointF undersizedEnd = sourceToCanvas(*controls.canvas, QPoint(151, 151));
    drawRoi(*controls.canvas, undersizedStart, undersizedEnd);
    checks.require(!controls.selectRoi->isChecked() &&
                       controls.roiLeft->value() == preservedRoi[0] &&
                       controls.roiTop->value() == preservedRoi[1] &&
                       controls.roiWidth->value() == preservedRoi[2] &&
                       controls.roiHeight->value() == preservedRoi[3],
                   "a drawn region smaller than the detector minimum is rejected without changing the current ROI");

    controls.resetRoi->click();
    checks.require(controls.waitForFrame(1, 4), "restoring the ROI before boundary drawing restores all candidates");
    wheelZoom(*controls.canvas);
    const QPointF viewDrag(35.0, 22.0);
    dragCanvas(*controls.canvas, viewDrag);
    controls.canvas->repaint();
    controls.selectRoi->click();
    QApplication::processEvents();
    controls.canvas->repaint();
    const QPointF zoomedStart = sourceToCanvas(*controls.canvas, QPoint(610, 250));
    const QPointF zoomedEnd = sourceToCanvas(*controls.canvas, QPoint(829, 469));
    drawRoi(*controls.canvas, zoomedStart, zoomedEnd);
    checks.require(controls.roiLeft->value() == 610 && controls.roiTop->value() == 250 &&
                       controls.roiWidth->value() == 220 && controls.roiHeight->value() == 220,
                   "ROI source-pixel mapping remains accurate after preview zoom and pan");
    checks.require(controls.waitForFrame(1, 1), "zoomed and panned ROI still detects its enclosed ball");

    if (auto* resetZoom = page.findChild<QPushButton*>(QStringLiteral("resetCalibrationPreviewZoom")))
        resetZoom->click();
    controls.resetRoi->click();
    checks.require(controls.waitForFrame(1, 4), "the full-frame boundary fixture is restored before clipping");
    controls.selectRoi->click();
    QApplication::processEvents();
    controls.canvas->repaint();
    const QPointF boundaryStart = sourceToCanvas(*controls.canvas, QPoint(500, 200));
    const QPointF outsideEnd = sourceToCanvas(*controls.canvas, QPoint(1100, 1300));
    drawRoi(*controls.canvas, boundaryStart, outsideEnd);
    checks.require(!controls.selectRoi->isChecked() && controls.roiLeft->value() == 500 &&
                       controls.roiTop->value() == 200 && controls.roiWidth->value() == 500 &&
                       controls.roiHeight->value() == 960,
                   "dragging past the image bounds clips the ROI to the UInt16 image extent");
    checks.require(controls.waitForFrame(1, 2), "the clipped ROI is passed to the detector");
}

void testRoiAndAutomaticSamples(Checks& checks, CalibPage& page, Harness& controls,
                                const QTemporaryDir& output) {
    const std::vector<SyntheticBall> fourBalls(separatedBalls.begin(), separatedBalls.begin() + 4);
    const std::vector<SyntheticBall> fiveBalls(separatedBalls.begin(), separatedBalls.end());
    installProjection(page, makeMultiBallProjection({fourBalls, fourBalls, fiveBalls,
                                                {separatedBalls[0]},
                                                {separatedBalls[0], separatedBalls[3]}}));
    checks.require(controls.waitForFrame(1, 4), "synthetic four-ball frame is detected through the projection entry point");
    const auto& doubleSamplesForFirstOverCount = CalibPageDetectionSmokeAccess::samples(page);
    const auto firstOverCountSamples = std::count_if(doubleSamplesForFirstOverCount.begin(),
        doubleSamplesForFirstOverCount.end(), [](const auto& sample) { return sample.frameIndex == 0; });
    checks.require(firstOverCountSamples == 2 &&
                       std::any_of(doubleSamplesForFirstOverCount.begin(), doubleSamplesForFirstOverCount.end(),
                           [](const auto& sample) {
                               return sample.frameIndex == 0 && sample.ballIndex == 0 &&
                                   std::hypot(sample.centerXpx - separatedBalls[0].x,
                                              sample.centerYpx - separatedBalls[0].y) < 1.0;
                           }) &&
                       std::any_of(doubleSamplesForFirstOverCount.begin(), doubleSamplesForFirstOverCount.end(),
                           [](const auto& sample) {
                               return sample.frameIndex == 0 && sample.ballIndex == 1 &&
                                   std::hypot(sample.centerXpx - separatedBalls[3].x,
                                              sample.centerYpx - separatedBalls[3].y) < 1.0;
                           }) &&
                       controls.status->text().contains(QStringLiteral("多检")),
                   "double-ball mode uses the topmost and bottommost candidates from an over-count frame");

    controls.roiLeft->setValue(500);
    controls.roiTop->setValue(200);
    controls.roiWidth->setValue(430);
    controls.roiHeight->setValue(320);
    CalibPageDetectionSmokeAccess::applyDetectionOptions(page);
    checks.require(controls.waitForFrame(1, 1), "ROI search excludes all circles outside its selected image region");
    const auto& roiCandidates = CalibPageDetectionSmokeAccess::candidates(page, 0);
    checks.require(roiCandidates.size() == 1 &&
                       std::hypot(roiCandidates[0].x - separatedBalls[1].x,
                                  roiCandidates[0].y - separatedBalls[1].y) < 1.0,
                   "ROI detection preserves the original full-image circle coordinates");
    checks.require(std::none_of(CalibPageDetectionSmokeAccess::samples(page).begin(),
                                CalibPageDetectionSmokeAccess::samples(page).end(),
                                [](const CalibCenterSample& sample) { return sample.frameIndex == 0; }),
                   "one detected ball cannot be duplicated into two calibration samples");
    checks.require(controls.roiWidth->maximum() == 500 && controls.roiHeight->maximum() == 960,
                   "ROI size editors track the remaining source image extent");
    controls.roiLeft->setValue(100000);
    controls.roiTop->setValue(100000);
    controls.roiWidth->setValue(100000);
    controls.roiHeight->setValue(100000);
    checks.require(controls.roiLeft->value() == 997 && controls.roiTop->value() == 1157 &&
                       controls.roiWidth->value() == 3 && controls.roiHeight->value() == 3,
                   "ROI coordinates and extents are clamped inside the image boundary");
    controls.resetRoi->click();
    const bool restoredRoiReady = controls.waitForFrame(1, 4) && controls.roiLeft->value() == 0 &&
        controls.roiTop->value() == 0 && controls.roiWidth->value() == 1000 &&
        controls.roiHeight->value() == 1160;
    const auto& restoredRoiSamples = CalibPageDetectionSmokeAccess::samples(page);
    const auto restoredRoiSampleCount = std::count_if(restoredRoiSamples.begin(), restoredRoiSamples.end(),
        [](const auto& sample) { return sample.frameIndex == 0; });
    checks.require(restoredRoiReady && restoredRoiSampleCount == 2 &&
                       std::any_of(restoredRoiSamples.begin(), restoredRoiSamples.end(), [](const auto& sample) {
                           return sample.frameIndex == 0 && sample.ballIndex == 0 &&
                               std::hypot(sample.centerXpx - separatedBalls[0].x,
                                          sample.centerYpx - separatedBalls[0].y) < 1.0;
                       }) &&
                       std::any_of(restoredRoiSamples.begin(), restoredRoiSamples.end(), [](const auto& sample) {
                           return sample.frameIndex == 0 && sample.ballIndex == 1 &&
                               std::hypot(sample.centerXpx - separatedBalls[3].x,
                                          sample.centerYpx - separatedBalls[3].y) < 1.0;
                       }),
                   "restoring full-frame ROI redetects all circles and keeps the double-ball Y extremes");

    controls.frame->setValue(2);
    checks.require(controls.waitForFrame(2, 4), "second synthetic frame also detects four separated circles");
    const auto& secondDoubleSamples = CalibPageDetectionSmokeAccess::samples(page);
    const auto secondOverCountSamples = std::count_if(secondDoubleSamples.begin(), secondDoubleSamples.end(),
        [](const auto& sample) { return sample.frameIndex == 1; });
    checks.require(secondOverCountSamples == 2 &&
                       std::any_of(secondDoubleSamples.begin(), secondDoubleSamples.end(), [](const auto& sample) {
                           return sample.frameIndex == 1 && sample.ballIndex == 0 &&
                               std::hypot(sample.centerXpx - separatedBalls[0].x,
                                          sample.centerYpx - separatedBalls[0].y) < 1.0;
                       }) &&
                       std::any_of(secondDoubleSamples.begin(), secondDoubleSamples.end(), [](const auto& sample) {
                           return sample.frameIndex == 1 && sample.ballIndex == 1 &&
                               std::hypot(sample.centerXpx - separatedBalls[3].x,
                                          sample.centerYpx - separatedBalls[3].y) < 1.0;
                       }) &&
                       controls.status->text().contains(QStringLiteral("多检")),
                   "double-ball calibration includes another over-count frame using its Y extremes");
    controls.frame->setValue(5);
    checks.require(controls.waitForFrame(5, 2), "fifth synthetic frame detects exactly two separated circles");
    const auto& exactDoubleSamples = CalibPageDetectionSmokeAccess::samples(page);
    const auto exactPairSampleCount = std::count_if(exactDoubleSamples.begin(), exactDoubleSamples.end(),
        [](const CalibCenterSample& sample) { return sample.frameIndex == 4; });
    checks.require(exactPairSampleCount == 2 &&
                       std::any_of(exactDoubleSamples.begin(), exactDoubleSamples.end(), [](const auto& sample) {
                           return sample.frameIndex == 4 && sample.ballIndex == 0 &&
                               std::hypot(sample.centerXpx - separatedBalls[0].x,
                                          sample.centerYpx - separatedBalls[0].y) < 1.0;
                       }) &&
                       std::any_of(exactDoubleSamples.begin(), exactDoubleSamples.end(), [](const auto& sample) {
                           return sample.frameIndex == 4 && sample.ballIndex == 1 &&
                               std::hypot(sample.centerXpx - separatedBalls[3].x,
                                          sample.centerYpx - separatedBalls[3].y) < 1.0;
                       }),
                   "double-ball calibration samples map an exact pair by top-to-bottom image order");

    controls.mode->setCurrentIndex(1);
    checks.require(controls.ballDistance->isHidden() && !controls.loadTarget->isHidden() &&
                       !controls.targetSummary->isHidden() && CalibPageDetectionSmokeAccess::samples(page).empty(),
                   "multi-ball mode exposes the JSON target input and waits for a target definition");
    controls.frame->setValue(3);
    checks.require(controls.waitForFrame(3, 5), "multi-ball fixture retains all five candidates on an over-detected frame");
    controls.frame->setValue(4);
    checks.require(controls.waitForFrame(4, 1), "multi-ball fixture retains a one-candidate under-detected frame");
    controls.frame->setValue(1);
    checks.require(controls.waitForFrame(1, 4), "returning to the exact four-ball frame uses the detection cache");
    const auto targetPath = output.filePath(QStringLiteral("four-ball-target.json"));
    QFile targetFile(targetPath);
    const QByteArray targetJson(R"({"CalibBalls":[[0,2.9903,3.2406,5.3839],
        [2.9903,0,3.4462,3.2260],[3.2406,3.4462,0,3.3418],
        [5.3839,3.2260,3.3418,0]]})");
    const bool targetWritten = targetFile.open(QIODevice::WriteOnly) && targetFile.write(targetJson) == targetJson.size();
    targetFile.close();
    checks.require(targetWritten, "temporary four-ball target JSON is available for the normal load action");
    const bool targetLoaded = targetWritten && loadTargetJson(controls.loadTarget, page, targetPath);
    checks.require(targetLoaded, "the normal JSON load button accepts the selected target file");
    if (!targetLoaded) {
        vg::calibration::CalibrationTargetConfig parsedTarget;
        QString error;
        if (vg::calibration::parseCalibrationTargetJson(targetJson, parsedTarget, error))
            CalibPageDetectionSmokeAccess::setTarget(page, parsedTarget);
    }
    const auto& target = CalibPageDetectionSmokeAccess::target(page);
    checks.require(target.ballCount() == 4 && target.distanceBased &&
                       target.distancesMm.at(1) == 2.9903 && target.distancesMm.at(11) == 3.3418 &&
                       controls.targetSummary->text().contains(QStringLiteral("4 个球")),
                   "JSON target loading preserves distance-matrix row order and reports the ball count");
    // Keep diagnostics local to failing assertions in requireLabel so normal runs stay quiet.
    const auto& multiSamples = CalibPageDetectionSmokeAccess::samples(page);
    const auto samplesForFrame = [&multiSamples](std::uint32_t frame) {
        std::vector<CalibCenterSample> result;
        std::copy_if(multiSamples.begin(), multiSamples.end(), std::back_inserter(result),
            [frame](const auto& sample) { return sample.frameIndex == frame; });
        std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
            return left.ballIndex < right.ballIndex;
        });
        return result;
    };
    const auto frameZeroSamples = samplesForFrame(0);
    const auto frameOneSamples = samplesForFrame(1);
    const auto frameTwoSamples = samplesForFrame(2);
    bool ordered = multiSamples.size() == 12 && frameZeroSamples.size() == 4 &&
        frameOneSamples.size() == 4 && frameTwoSamples.size() == 4;
    for (std::size_t ballIndex = 0; ballIndex < fourBalls.size() && ordered; ++ballIndex) {
        ordered = sampleMatches(frameZeroSamples[ballIndex], 0, static_cast<std::uint32_t>(ballIndex),
                                separatedBalls[ballIndex]) &&
            sampleMatches(frameOneSamples[ballIndex], 1, static_cast<std::uint32_t>(ballIndex),
                          separatedBalls[ballIndex]) &&
            sampleMatches(frameTwoSamples[ballIndex], 2, static_cast<std::uint32_t>(ballIndex),
                          separatedBalls[ballIndex]);
    }
    checks.require(ordered, "multi-ball samples map image-Y order to JSON target indices on complete frames");
    checks.require(controls.sampleSummary->text().contains(QStringLiteral("球数不足")) &&
                       controls.sampleSummary->text().contains(QStringLiteral("多检")) &&
                       controls.sampleSummary->text().contains(QStringLiteral("少检")) &&
                       controls.sampleSummary->text().contains(QStringLiteral("仍参与标定")),
                   "multi-ball summary reports under-counts and included over-count frames");
    controls.frame->setValue(3);
    const bool overFrameReady = controls.waitForFrame(3, 5);
    const auto& multiOverSamples = CalibPageDetectionSmokeAccess::samples(page);
    const auto multiOverFrameSamples = std::count_if(multiOverSamples.begin(), multiOverSamples.end(),
        [](const CalibCenterSample& sample) { return sample.frameIndex == 2; });
    bool firstTargetBallsSelected = multiOverFrameSamples == 4;
    for (std::size_t ballIndex = 0; ballIndex < fourBalls.size() && firstTargetBallsSelected; ++ballIndex) {
        const auto matching = std::count_if(multiOverSamples.begin(), multiOverSamples.end(),
            [ballIndex](const CalibCenterSample& sample) {
                return sample.frameIndex == 2 && sample.ballIndex == ballIndex;
            });
        firstTargetBallsSelected = matching == 1 &&
            std::any_of(multiOverSamples.begin(), multiOverSamples.end(), [ballIndex](const auto& sample) {
                return sample.frameIndex == 2 && sample.ballIndex == ballIndex &&
                    std::hypot(sample.centerXpx - separatedBalls[ballIndex].x,
                               sample.centerYpx - separatedBalls[ballIndex].y) < 1.0;
            });
    }
    checks.require(overFrameReady && firstTargetBallsSelected &&
                       std::none_of(multiOverSamples.begin(), multiOverSamples.end(), [](const auto& sample) {
                           return sample.frameIndex == 2 && sample.ballIndex >= 4;
                       }) &&
                       controls.status->text().contains(QStringLiteral("多检")),
                   "multi-ball calibration keeps the Y-sorted first target-count candidates from an over-count frame");
    controls.frame->setValue(4);
    const auto sampleCountBeforeUnderFrame = CalibPageDetectionSmokeAccess::samples(page).size();
    checks.require(controls.waitForFrame(4, 1) &&
                       CalibPageDetectionSmokeAccess::samples(page).size() == sampleCountBeforeUnderFrame &&
                       controls.sampleSummary->text().contains(QStringLiteral("少检")),
                   "single-ball frame is skipped without duplicating any multi-ball target");
    controls.frame->setValue(5);
    checks.require(controls.waitForFrame(5, 2) &&
                       CalibPageDetectionSmokeAccess::samples(page).size() == sampleCountBeforeUnderFrame,
                   "an exact two-ball frame is excluded from the four-ball target sample set");
    controls.mode->setCurrentIndex(0);
    const auto& restoredSamples = CalibPageDetectionSmokeAccess::samples(page);
    const auto restoredOverFrameSamples = std::count_if(restoredSamples.begin(), restoredSamples.end(),
        [](const CalibCenterSample& sample) { return sample.frameIndex == 2; });
    checks.require(restoredOverFrameSamples == 2 &&
                       std::any_of(restoredSamples.begin(), restoredSamples.end(), [](const auto& sample) {
                           return sample.frameIndex == 2 && sample.ballIndex == 0 &&
                               std::hypot(sample.centerXpx - separatedBalls[0].x,
                                          sample.centerYpx - separatedBalls[0].y) < 1.0;
                       }) &&
                       std::any_of(restoredSamples.begin(), restoredSamples.end(), [](const auto& sample) {
                           return sample.frameIndex == 2 && sample.ballIndex == 1 &&
                               std::hypot(sample.centerXpx - separatedBalls[4].x,
                                          sample.centerYpx - separatedBalls[4].y) < 1.0;
                       }),
                   "switching to double-ball mode retains the cached five-candidate frame's Y extremes");
}

void testSequenceDetection(Checks& checks, CalibPage& page, Harness& controls) {
    const std::vector<SyntheticBall> exactPair{separatedBalls[0], separatedBalls[3]};
    SyntheticFrames frames(9, exactPair);
    frames[3] = {separatedBalls[0], separatedBalls[1], separatedBalls[3]};
    frames[4][1].radius = 42.0;
    CalibPageDetectionSmokeAccess::setMode(page, 0);
    controls.minRadius->setValue(55.0);
    installProjection(page, makeMultiBallProjection(frames));
    checks.require(controls.waitForFrame(1, 2) && controls.primaryAction->isEnabled() &&
                       CalibPageDetectionSmokeAccess::evaluatedCount(page) == 1,
                   "sequence detection starts with only the previewed frame cached");
    CalibPageDetectionSmokeAccess::applyDetectionOptions(page);
    checks.require(controls.waitForFrame(1, 2),
                   "applying unchanged detector parameters refreshes the selected frame before a sequence scan");
    controls.primaryAction->click();
    checks.require(CalibPageDetectionSmokeAccess::detectingSequence(page) &&
                       CalibPageDetectionSmokeAccess::autoCalibrationPending(page) &&
                       controls.primaryAction->text() == QStringLiteral("停止检测") &&
                       !controls.frame->isEnabled() && !controls.slider->isEnabled() &&
                       !controls.previous->isEnabled() && !controls.next->isEnabled() && controls.primaryAction->isEnabled(),
                   "running sequence detection exposes Stop on the primary action and locks navigation");
    QImage retainedFramePreview(controls.canvas->size(), QImage::Format_ARGB32_Premultiplied);
    retainedFramePreview.fill(Qt::transparent);
    controls.canvas->render(&retainedFramePreview);
    checks.require(controls.frame->value() == 2 && !CalibPageDetectionSmokeAccess::idle(page) &&
                       CalibPageDetectionSmokeAccess::evaluatedCount(page) == 1 &&
                       !CalibPageDetectionSmokeAccess::frameEvaluated(page, 1) && controls.progress->isVisible() &&
                       controls.canvas->property("sourcePixelDepth").toInt() == 16 &&
                       controls.canvas->property("sourceImageFormat").toInt() ==
                           static_cast<int>(QImage::Format_Grayscale16) &&
                       overlayPixelCount(retainedFramePreview, retainedFramePreview.rect()) > 100,
                   "sequence detection retains the completed UInt16 frame and circle markers while the next frame is pending");
    const auto runningOptionsRevision = CalibPageDetectionSmokeAccess::optionsRevision(page);
    controls.maxCandidates->setValue(controls.maxCandidates->value() + 1);
    checks.require(CalibPageDetectionSmokeAccess::detectingSequence(page) &&
                       controls.primaryAction->text() == QStringLiteral("停止检测") &&
                       CalibPageDetectionSmokeAccess::detectionOptionsDirty(page) &&
                       !CalibPageDetectionSmokeAccess::autoCalibrationPending(page) &&
                       CalibPageDetectionSmokeAccess::optionsRevision(page) == runningOptionsRevision &&
                       !controls.applyCalibration->isEnabled(),
                   "editing detector parameters during detection keeps Stop active and cancels the pending automatic solve");
    controls.primaryAction->click();
    checks.require(!CalibPageDetectionSmokeAccess::detectingSequence(page) && controls.frame->isEnabled() &&
                       controls.slider->isEnabled() &&
                       CalibPageDetectionSmokeAccess::detectionOptionsDirty(page) &&
                       CalibPageDetectionSmokeAccess::optionsRevision(page) == runningOptionsRevision &&
                       controls.primaryAction->text() == QStringLiteral("应用参数、检测全序列并运行标定"),
                   "clicking Stop with edited parameters stops detection without applying parameters or restarting");
    checks.require(waitUntil([&page] { return CalibPageDetectionSmokeAccess::idle(page); }) &&
                       CalibPageDetectionSmokeAccess::evaluatedCount(page) == 2,
                   "sequence Stop finishes its active frame and retains exactly the completed frame cache");
    QElapsedTimer stoppedCallbacks;
    stoppedCallbacks.start();
    checks.require(waitUntil([&stoppedCallbacks] { return stoppedCallbacks.elapsed() >= 250; }, 1000) &&
                       !CalibPageDetectionSmokeAccess::detectingSequence(page) &&
                       CalibPageDetectionSmokeAccess::idle(page) &&
                       CalibPageDetectionSmokeAccess::evaluatedCount(page) == 2 &&
                       !CalibPageDetectionSmokeAccess::autoCalibrationPending(page) &&
                       !CalibPageDetectionSmokeAccess::calibrationWorker(page),
                   "queued completion callbacks cannot restart a stopped dirty sequence or launch its automatic solve");
    class CompletedFramePaintObserver final : public QObject {
    public:
        CompletedFramePaintObserver(CalibPage& observedPage, Harness& observedControls)
            : page(observedPage), controls(observedControls) {}

        bool thirdFramePainted = false;
        bool fourthFramePainted = false;

    protected:
        bool eventFilter(QObject* watched, QEvent* event) override {
            const int frame = controls.frame->value();
            if (watched == controls.canvas && event->type() == QEvent::Paint &&
                (frame == 3 || frame == 4) && CalibPageDetectionSmokeAccess::detectingSequence(page) &&
                CalibPageDetectionSmokeAccess::idle(page) && !controls.progress->isVisible() &&
                CalibPageDetectionSmokeAccess::frameEvaluated(page, static_cast<std::size_t>(frame - 1)) &&
                controls.canvas->property("sourcePixelDepth").toInt() == 16 &&
                controls.canvas->property("sourceImageFormat").toInt() ==
                    static_cast<int>(QImage::Format_Grayscale16)) {
                if (frame == 3) thirdFramePainted = true;
                else fourthFramePainted = true;
            }
            return QObject::eventFilter(watched, event);
        }

    private:
        CalibPage& page;
        Harness& controls;
    } completedFramePaint(page, controls);
    controls.canvas->installEventFilter(&completedFramePaint);
    CalibPageDetectionSmokeAccess::applyDetectionOptions(page);
    CalibPageDetectionSmokeAccess::toggleSequence(page);
    checks.require(waitUntil([&page] { return CalibPageDetectionSmokeAccess::idle(page); }) &&
                       !CalibPageDetectionSmokeAccess::detectingSequence(page) &&
                       CalibPageDetectionSmokeAccess::sequenceStoppedFrame(page) == 4 &&
                       controls.frame->value() == 5 && CalibPageDetectionSmokeAccess::evaluatedCount(page) == 5 &&
                       controls.primaryAction->text() == QStringLiteral("检测全序列并运行标定") &&
                       controls.canvas->property("sourcePixelDepth").toInt() == 16,
                   "sequence pauses on an under-detected frame and disables calibration");
    controls.canvas->removeEventFilter(&completedFramePaint);
    checks.require(completedFramePaint.thirdFramePainted && completedFramePaint.fourthFramePainted,
                   "sequence completion paints each finished frame before navigating to the next frame");
    CalibPageDetectionSmokeAccess::toggleSequence(page);
    checks.require(waitUntil([&page] {
                       return !CalibPageDetectionSmokeAccess::detectingSequence(page) &&
                           CalibPageDetectionSmokeAccess::idle(page) &&
                           CalibPageDetectionSmokeAccess::sequenceStoppedFrame(page) == 4;
                   }) && controls.frame->value() == 5 && CalibPageDetectionSmokeAccess::evaluatedCount(page) == 5,
                   "resuming unchanged settings retries the under-detected frame without skipping ahead");
    controls.minRadius->setValue(32.0);
    CalibPageDetectionSmokeAccess::applyDetectionOptions(page);
    checks.require(CalibPageDetectionSmokeAccess::sequenceStoppedFrame(page) == std::nullopt,
                   "the primary action applies revised detector parameters and clears the under-detected-frame retry latch");
    CalibPageDetectionSmokeAccess::toggleSequence(page);
    const bool sequenceCompletedAfterRetry = waitUntil([&page] {
                       return !CalibPageDetectionSmokeAccess::detectingSequence(page) &&
                           CalibPageDetectionSmokeAccess::idle(page) &&
                           CalibPageDetectionSmokeAccess::evaluatedCount(page) == 9;
                   }, 60000);
    if (!sequenceCompletedAfterRetry || CalibPageDetectionSmokeAccess::samples(page).size() != 18 ||
        !CalibPageDetectionSmokeAccess::calibrationReady(page)) {
        std::cerr << "SEQUENCE_RETRY_DIAGNOSTIC completed=" << sequenceCompletedAfterRetry
                  << " evaluated=" << CalibPageDetectionSmokeAccess::evaluatedCount(page)
                  << " samples=" << CalibPageDetectionSmokeAccess::samples(page).size()
                  << " calibrationReady=" << CalibPageDetectionSmokeAccess::calibrationReady(page)
                  << " stopped=" << (CalibPageDetectionSmokeAccess::sequenceStoppedFrame(page).has_value()
                        ? static_cast<int>(*CalibPageDetectionSmokeAccess::sequenceStoppedFrame(page)) : -1)
                  << " frame=" << controls.frame->value()
                  << " summary=" << controls.sampleSummary->text().toStdString()
                  << " status=" << controls.status->text().toStdString() << '\n';
    }
    checks.require(sequenceCompletedAfterRetry && CalibPageDetectionSmokeAccess::samples(page).size() == 18 &&
                       CalibPageDetectionSmokeAccess::calibrationReady(page) &&
                       controls.primaryAction->text() == QStringLiteral("运行几何标定"),
                   "lowering minimum radius resumes through the under-detected frame and accepts complete over-count frames");
    const auto& sequenceSamples = CalibPageDetectionSmokeAccess::samples(page);
    const auto overDetectedSequenceSamples = std::count_if(sequenceSamples.begin(), sequenceSamples.end(),
        [](const CalibCenterSample& sample) { return sample.frameIndex == 3; });
    const bool overDetectedExtremesUsed = overDetectedSequenceSamples == 2 &&
        std::any_of(sequenceSamples.begin(), sequenceSamples.end(), [](const auto& sample) {
            return sample.frameIndex == 3 && sample.ballIndex == 0 &&
                std::hypot(sample.centerXpx - separatedBalls[0].x,
                           sample.centerYpx - separatedBalls[0].y) < 1.0;
        }) && std::any_of(sequenceSamples.begin(), sequenceSamples.end(), [](const auto& sample) {
            return sample.frameIndex == 3 && sample.ballIndex == 1 &&
                std::hypot(sample.centerXpx - separatedBalls[3].x,
                           sample.centerYpx - separatedBalls[3].y) < 1.0;
        });
    checks.require(overDetectedExtremesUsed &&
                       controls.sampleSummary->text().contains(QStringLiteral("仍参与标定")),
                   "sequence sample summary confirms an over-count frame contributes its double-ball Y extremes");
    const auto completedCount = CalibPageDetectionSmokeAccess::evaluatedCount(page);
    CalibPageDetectionSmokeAccess::toggleSequence(page);
    checks.require(!CalibPageDetectionSmokeAccess::detectingSequence(page) &&
                       CalibPageDetectionSmokeAccess::evaluatedCount(page) == completedCount &&
                       CalibPageDetectionSmokeAccess::idle(page),
                   "requesting an already completed sequence preserves its cached detections");
    const auto previousRevision = CalibPageDetectionSmokeAccess::optionsRevision(page);
    controls.minRadius->setValue(70.0);
    controls.primaryAction->click();
    checks.require(CalibPageDetectionSmokeAccess::optionsRevision(page) > previousRevision &&
                       CalibPageDetectionSmokeAccess::samples(page).empty() &&
                       !CalibPageDetectionSmokeAccess::calibrationReady(page) &&
                       !controls.applyCalibration->isEnabled(),
                   "changing detection parameters invalidates cached calibration samples and stale actions immediately");
    const bool stricterParametersCompleted = waitUntil([&page] {
        return !CalibPageDetectionSmokeAccess::detectingSequence(page) &&
            CalibPageDetectionSmokeAccess::idle(page) &&
            CalibPageDetectionSmokeAccess::sequenceStoppedFrame(page) == 0;
    }, 60000);
    if (!stricterParametersCompleted || CalibPageDetectionSmokeAccess::evaluatedCount(page) != 1)
        std::cerr << "STRICT_SEQUENCE_DIAGNOSTIC stopped="
                  << (CalibPageDetectionSmokeAccess::sequenceStoppedFrame(page).has_value()
                          ? static_cast<int>(*CalibPageDetectionSmokeAccess::sequenceStoppedFrame(page)) : -1)
                  << " evaluated=" << CalibPageDetectionSmokeAccess::evaluatedCount(page)
                  << " frame=" << controls.frame->value()
                  << " status=" << controls.status->text().toStdString()
                  << " primary=" << controls.primaryAction->text().toStdString() << '\n';
    checks.require(stricterParametersCompleted && CalibPageDetectionSmokeAccess::samples(page).empty() &&
                       !CalibPageDetectionSmokeAccess::calibrationReady(page) &&
                       CalibPageDetectionSmokeAccess::evaluatedCount(page) == 1,
                   "the primary action reapplies stricter parameters across the full sequence without calibrating incomplete frames");
    checks.require(controls.status->text().contains(QStringLiteral("少检")) && controls.frame->value() == 1,
                   "stricter parameters pause the unified workflow at the first under-detected frame");

    controls.minRadius->setValue(32.0);
    controls.primaryAction->click();
    const bool restoredSequenceCompleted = waitUntil([&page] {
        return !CalibPageDetectionSmokeAccess::detectingSequence(page) &&
            CalibPageDetectionSmokeAccess::idle(page) &&
            CalibPageDetectionSmokeAccess::evaluatedCount(page) == 9;
    }, 60000);
    if (!restoredSequenceCompleted)
        std::cerr << "RESTORED_SEQUENCE_DIAGNOSTIC stopped="
                  << (CalibPageDetectionSmokeAccess::sequenceStoppedFrame(page).has_value()
                          ? static_cast<int>(*CalibPageDetectionSmokeAccess::sequenceStoppedFrame(page)) : -1)
                  << " evaluated=" << CalibPageDetectionSmokeAccess::evaluatedCount(page)
                  << " frame=" << controls.frame->value()
                  << " status=" << controls.status->text().toStdString()
                  << " primary=" << controls.primaryAction->text().toStdString() << '\n';
    checks.require(restoredSequenceCompleted && CalibPageDetectionSmokeAccess::samples(page).size() == 18 &&
                       CalibPageDetectionSmokeAccess::calibrationReady(page),
                   "restored detector parameters resume sequence detection and prepare geometry calibration");
    checks.require(waitUntil([&page] {
                       return !CalibPageDetectionSmokeAccess::calibrationWorker(page);
                   }, 20000),
                   "the restored-parameter workflow finishes its automatic solve before the next parameter edit");
    const auto restoredOptionsRevision = CalibPageDetectionSmokeAccess::optionsRevision(page);
    controls.maxRms->setValue(2.5);
    controls.primaryAction->click();
    checks.require(CalibPageDetectionSmokeAccess::optionsRevision(page) > restoredOptionsRevision &&
                       !CalibPageDetectionSmokeAccess::detectionOptionsDirty(page) &&
                       CalibPageDetectionSmokeAccess::detectingSequence(page) &&
                       controls.primaryAction->text() == QStringLiteral("停止检测"),
                   "the idle primary action applies the next detector edit and starts a fresh full-sequence run");
    checks.require(waitUntil([&page] {
                       return !CalibPageDetectionSmokeAccess::detectingSequence(page) &&
                           CalibPageDetectionSmokeAccess::idle(page) &&
                           CalibPageDetectionSmokeAccess::evaluatedCount(page) == 9 &&
                           !CalibPageDetectionSmokeAccess::calibrationWorker(page);
                   }, 60000) && CalibPageDetectionSmokeAccess::samples(page).size() == 18,
                   "the revised full sequence and its automatic solve finish before lifecycle regressions continue");
}

void testCachedUnderDetectedSequence(Checks& checks) {
    auto host = std::make_unique<QStackedWidget>();
    auto* page = new CalibPage(host.get());
    host->addWidget(page);
    host->resize(1320, 880);
    host->show();
    Harness controls(*page);

    const std::vector<SyntheticBall> exactPair{separatedBalls[0], separatedBalls[3]};
    SyntheticFrames frames(9, exactPair);
    frames[1] = {separatedBalls[0], separatedBalls[1], separatedBalls[3]};
    frames[3] = {separatedBalls[0]};
    frames[6] = {separatedBalls[3]};
    installProjection(page, makeMultiBallProjection(frames));
    checks.require(controls.waitForFrame(1, 2), "cached-under fixture starts with an exact pair on frame 0");
    controls.frame->setValue(7);
    checks.require(controls.waitForFrame(7, 1), "cached-under fixture previews the later under-count on frame 6");
    controls.frame->setValue(4);
    checks.require(controls.waitForFrame(4, 1), "cached-under fixture previews the earlier under-count on frame 3");
    controls.frame->setValue(1);
    checks.require(controls.waitForFrame(1, 2), "cached-under fixture returns to frame 0 before sequence scan");
    checks.require(CalibPageDetectionSmokeAccess::evaluatedCount(*page) == 3,
                   "cached-under fixture leaves the preceding over-count and exact frames unevaluated");

    bool retriedPreviewWorker = false;
    const auto retryConnection = QObject::connect(controls.frame, qOverload<int>(&QSpinBox::valueChanged), page,
        [page, &controls, &retriedPreviewWorker](int frame) {
            if (retriedPreviewWorker || frame != 4 ||
                CalibPageDetectionSmokeAccess::sequenceStoppedFrame(*page) != 3 ||
                CalibPageDetectionSmokeAccess::detectingSequence(*page) ||
                CalibPageDetectionSmokeAccess::idle(*page)) return;
            retriedPreviewWorker = true;
            CalibPageDetectionSmokeAccess::toggleSequence(page);
        });
    controls.primaryAction->click();
    const bool pausedOnCachedUnderCount = waitUntil([page] {
        return !CalibPageDetectionSmokeAccess::detectingSequence(*page) &&
            CalibPageDetectionSmokeAccess::idle(*page) &&
            CalibPageDetectionSmokeAccess::sequenceStoppedFrame(*page) == 3;
    });
    QObject::disconnect(retryConnection);
    const QString summary = controls.sampleSummary->text();
    checks.require(pausedOnCachedUnderCount && controls.frame->value() == 4 &&
                       CalibPageDetectionSmokeAccess::evaluatedCount(*page) == 5,
                   "sequence fills earlier detection gaps and pauses on the first of multiple cached under-counts");
    checks.require(CalibPageDetectionSmokeAccess::candidates(*page, 1).size() == 3 &&
                       CalibPageDetectionSmokeAccess::candidates(*page, 2).size() == 2,
                   "sequence discovers the preceding over-count and complete frame through normal detection");
    checks.require(retriedPreviewWorker && CalibPageDetectionSmokeAccess::candidates(*page, 3).size() == 1,
                   "retrying while a cached frame preview worker is pending performs a fresh candidate detection");
    checks.require(CalibPageDetectionSmokeAccess::samples(*page).size() == 6 &&
                       !CalibPageDetectionSmokeAccess::calibrationReady(page) && !controls.applyCalibration->isEnabled(),
                   "under-count pause keeps completed samples and disables calibration actions");
    checks.require(controls.canvas->property("sourcePixelDepth").toInt() == 16 &&
                       controls.canvas->property("sourceImageFormat").toInt() ==
                           static_cast<int>(QImage::Format_Grayscale16) &&
                       overlayPixelCount(renderCanvas(*controls.canvas), controls.canvas->rect()) > 100,
                   "the paused under-count frame displays its UInt16 image and fitted circle");
    checks.require(summary.contains(QStringLiteral("少检的 2 帧")) &&
                       summary.contains(QStringLiteral("仍参与标定")),
                   "sequence summary reports under-count pauses and included over-count frames");

    installProjection(page, makeMultiBallProjection(SyntheticFrames(9, exactPair)));
    const bool firstFrameReady = controls.waitForFrame(1, 2);
    controls.frame->setValue(7);
    const bool laterFrameReady = controls.waitForFrame(7, 2);
    const bool earlierGapPresent = CalibPageDetectionSmokeAccess::evaluatedCount(*page) == 2;
    CalibPageDetectionSmokeAccess::simulateRecoverableFrameFailure(*page, 6);
    CalibPageDetectionSmokeAccess::toggleSequence(*page);
    const bool recoveredSequence = waitUntil([page] {
        return !CalibPageDetectionSmokeAccess::detectingSequence(*page) &&
            CalibPageDetectionSmokeAccess::idle(*page);
    });
    checks.require(firstFrameReady && laterFrameReady && earlierGapPresent && recoveredSequence &&
                       CalibPageDetectionSmokeAccess::evaluatedCount(*page) == 9 &&
                       CalibPageDetectionSmokeAccess::samples(*page).size() == 18 &&
                       CalibPageDetectionSmokeAccess::candidates(*page, 1).size() == 2 &&
                       CalibPageDetectionSmokeAccess::sequenceStoppedFrame(*page) == std::nullopt,
                   "a successful retry of a later recoverable failure backfills all earlier unevaluated frames");
}

void testLivePreviewDuringDetection(Checks& checks) {
    auto host = std::make_unique<QStackedWidget>();
    auto* page = new CalibPage(host.get());
    host->addWidget(page);
    host->resize(1320, 880);
    host->show();
    Harness controls(*page);

    constexpr std::uint32_t imageWidth = 2000;
    constexpr std::uint32_t imageHeight = 2320;
    const std::vector<SyntheticBall> firstBalls(separatedBalls.begin(), separatedBalls.end());
    auto secondBalls = firstBalls;
    for (auto& ball : secondBalls) {
        ball.x += 800.0;
        ball.y += 1000.0;
    }
    installProjection(page, makeMultiBallProjection({firstBalls, secondBalls}, imageWidth, imageHeight));
    checks.require(controls.waitForFrame(1, 5),
                   "live-preview fixture first detects five circles on a large UInt16 frame");
    checks.require(CalibPageDetectionSmokeAccess::evaluatedCount(*page) == 1 &&
                       !CalibPageDetectionSmokeAccess::frameEvaluated(*page, 1),
                   "live-preview navigation starts with its next frame unevaluated");

    controls.frame->setValue(2);
    bool visibleWhileDetecting = false;
    QImage livePreview;
    QElapsedTimer previewTime;
    previewTime.start();
    while (previewTime.elapsed() < 10000 &&
           !CalibPageDetectionSmokeAccess::frameEvaluated(*page, 1)) {
        QApplication::processEvents();
        if (CalibPageDetectionSmokeAccess::inferenceRunning(*page) &&
            !CalibPageDetectionSmokeAccess::frameEvaluated(*page, 1) &&
            controls.progress->isVisible() &&
            controls.canvas->property("sourcePixelDepth").toInt() == 16 &&
            controls.canvas->property("sourceImageFormat").toInt() ==
                static_cast<int>(QImage::Format_Grayscale16)) {
            // Render without processing more events so completion cannot replace the observed live state.
            QImage preview(controls.canvas->size(), QImage::Format_ARGB32_Premultiplied);
            preview.fill(Qt::transparent);
            controls.canvas->render(&preview);
            const QSize fitted = QSize(static_cast<int>(imageWidth), static_cast<int>(imageHeight))
                                     .scaled(preview.size(), Qt::KeepAspectRatio);
            const QPoint origin((preview.width() - fitted.width()) / 2,
                                (preview.height() - fitted.height()) / 2);
            const auto sourcePoint = [origin, fitted](const SyntheticBall& ball) {
                return origin + QPoint(
                    static_cast<int>(std::lround((ball.x + 0.5) * fitted.width() / imageWidth)),
                    static_cast<int>(std::lround((ball.y + 0.5) * fitted.height() / imageHeight)));
            };
            const int newBallGray = qGray(preview.pixel(sourcePoint(secondBalls.front())));
            const int previousBallGray = qGray(preview.pixel(sourcePoint(firstBalls.front())));
            visibleWhileDetecting = newBallGray < 32 && previousBallGray > 220 &&
                CalibPageDetectionSmokeAccess::inferenceRunning(*page) &&
                controls.progress->isVisible() &&
                !CalibPageDetectionSmokeAccess::frameEvaluated(*page, 1);
            if (visibleWhileDetecting) {
                livePreview = std::move(preview);
                break;
            }
        }
        if (CalibPageDetectionSmokeAccess::idle(*page)) break;
        QThread::msleep(1);
    }
    if (!visibleWhileDetecting) {
        std::cerr << "LIVE_PREVIEW_DIAGNOSTIC evaluated="
                  << CalibPageDetectionSmokeAccess::frameEvaluated(*page, 1)
                  << " workerRunning=" << CalibPageDetectionSmokeAccess::inferenceRunning(*page)
                  << " progressVisible=" << controls.progress->isVisible()
                  << " sourceDepth=" << controls.canvas->property("sourcePixelDepth").toInt()
                  << " sourceFormat=" << controls.canvas->property("sourceImageFormat").toInt()
                  << " elapsedMs=" << previewTime.elapsed()
                  << " status=" << controls.status->text().toStdString() << '\n';
    }
    checks.require(visibleWhileDetecting,
                   "an uncached UInt16 frame is drawn while its detector is still running and before evaluation completes");
    const auto artifactDirectory = qEnvironmentVariable("VGPRO_SMOKE_OUTPUT");
    checks.require(!artifactDirectory.isEmpty() && !livePreview.isNull() &&
                       livePreview.save(QDir(artifactDirectory).filePath(QStringLiteral("live-detection-preview.png"))),
                   "the live detection preview screenshot is saved while the worker is still active");

    const bool completed = controls.waitForFrame(2, 5);
    const auto& candidates = CalibPageDetectionSmokeAccess::candidates(*page, 1);
    const bool centersMatch = std::all_of(secondBalls.begin(), secondBalls.end(), [&candidates](const auto& ball) {
        return std::any_of(candidates.begin(), candidates.end(), [&ball](const auto& candidate) {
            return std::hypot(candidate.x - ball.x, candidate.y - ball.y) < 1.0;
        });
    });
    const auto resultImage = renderCanvas(*controls.canvas);
    checks.require(completed && centersMatch && overlayPixelCount(resultImage, controls.canvas->rect()) > 100,
                   "live-preview detection finishes with the new frame's fitted centers and visible circle markers");
    checks.require(!artifactDirectory.isEmpty() &&
                       resultImage.save(QDir(artifactDirectory).filePath(QStringLiteral("live-detection-result.png"))),
                   "the completed detection screenshot is saved with its fitted circle markers");
}

bool sameSamples(const std::vector<CalibCenterSample>& left,
                 const std::vector<CalibCenterSample>& right) {
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(),
        [](const CalibCenterSample& a, const CalibCenterSample& b) {
            return a.frameIndex == b.frameIndex && a.ballIndex == b.ballIndex &&
                a.centerXpx == b.centerXpx && a.centerYpx == b.centerYpx;
        });
}

void testBackgroundCalibration(Checks& checks) {
    auto host = std::make_unique<QStackedWidget>();
    auto* page = new CalibPage(host.get());
    host->addWidget(page);
    host->resize(1320, 880);
    host->show();
    Harness controls(*page);
    controls.pixelSizeX->setValue(0.2);
    auto* pixelSizeY = page->findChild<QDoubleSpinBox*>(QStringLiteral("calibrationPixelSizeY"));
    pixelSizeY->setValue(0.2);
    controls.ballDistance->setValue(40.0);
    installProjection(page, makeCalibrationProjection());
    checks.require(controls.waitForFrame(1, 2),
                   "physical nine-frame calibration fixture detects its first exact pair");
    QElapsedTimer launchTime;
    launchTime.start();
    controls.primaryAction->click();
    const bool automaticSequenceLaunched = CalibPageDetectionSmokeAccess::detectingSequence(*page) &&
        controls.primaryAction->text() == QStringLiteral("停止检测") && launchTime.elapsed() < 1000;
    bool solverLaunchedAfterDetection = false;
    const bool completeAutoRun = waitUntil([page, &solverLaunchedAfterDetection] {
        const bool sequenceFinished = !CalibPageDetectionSmokeAccess::detectingSequence(page) &&
            CalibPageDetectionSmokeAccess::idle(page) &&
            CalibPageDetectionSmokeAccess::evaluatedCount(page) == 9;
        solverLaunchedAfterDetection = sequenceFinished &&
            CalibPageDetectionSmokeAccess::calibrationWorker(page) != nullptr;
        return solverLaunchedAfterDetection;
    }, 60000);
    checks.require(automaticSequenceLaunched && completeAutoRun && solverLaunchedAfterDetection &&
                       CalibPageDetectionSmokeAccess::samples(*page).size() == 18 &&
                       controls.calibrationProgress->isVisible() &&
                       !controls.applyCalibration->isEnabled() && controls.frame->isEnabled(),
                   "one primary click applies parameters, detects the full sequence and starts geometry solving");
    const auto sampleSnapshot = CalibPageDetectionSmokeAccess::samples(*page);
    bool eventProcessed = false;
    QTimer::singleShot(0, page, [&eventProcessed] { eventProcessed = true; });
    controls.frame->setValue(1);
    const bool responsive = waitUntil([&eventProcessed] { return eventProcessed; }, 1000);
    checks.require(responsive && controls.frame->value() == 1 &&
                       sameSamples(sampleSnapshot, CalibPageDetectionSmokeAccess::samples(*page)),
                   "the page processes queued UI events and frame navigation without changing solver samples");
    const bool finished = waitUntil([page] {
        return CalibPageDetectionSmokeAccess::calibrationWorker(*page) == nullptr;
    }, 20000);
    if (!finished || !controls.applyCalibration->isEnabled())
        std::cerr << "ASYNC_CALIBRATION_DIAGNOSTIC " << controls.calibrationResult->text().toStdString() << '\n';
    checks.require(finished && !controls.calibrationProgress->isVisible() &&
                       controls.applyCalibration->isEnabled() &&
                       CalibPageDetectionSmokeAccess::hasCalibrationResult(*page) &&
                       controls.calibrationResult->text().contains(QStringLiteral("像素 RMS")),
                   "completed background calibration hides progress and exposes the computed geometry for Apply");

    const auto completedResultRevision = CalibPageDetectionSmokeAccess::calibrationRevision(*page);
    const auto completedDetectionRevision = CalibPageDetectionSmokeAccess::optionsRevision(*page);
    controls.maxCandidates->setValue(controls.maxCandidates->value() + 1);
    checks.require(CalibPageDetectionSmokeAccess::detectionOptionsDirty(*page) &&
                       CalibPageDetectionSmokeAccess::calibrationRevision(*page) > completedResultRevision &&
                       CalibPageDetectionSmokeAccess::optionsRevision(*page) == completedDetectionRevision &&
                       !CalibPageDetectionSmokeAccess::calibrationReady(*page) &&
                       !controls.applyCalibration->isEnabled() &&
                       !CalibPageDetectionSmokeAccess::hasCalibrationResult(*page),
                   "editing a detector parameter immediately invalidates a completed geometry result and Apply");
    controls.primaryAction->click();
    const bool recalibratedAfterDetectorEdit = waitUntil([page] {
        return !CalibPageDetectionSmokeAccess::detectingSequence(page) &&
            CalibPageDetectionSmokeAccess::idle(page) &&
            !CalibPageDetectionSmokeAccess::calibrationWorker(page) &&
            CalibPageDetectionSmokeAccess::hasCalibrationResult(*page);
    }, 60000);
    checks.require(recalibratedAfterDetectorEdit && controls.applyCalibration->isEnabled() &&
                       !CalibPageDetectionSmokeAccess::detectionOptionsDirty(*page),
                   "the primary action reapplies edited detector parameters and computes a fresh applicable geometry result");

    CalibPageDetectionSmokeAccess::runCalibration(*page);
    QPointer<QThread> cancelledWorker = CalibPageDetectionSmokeAccess::calibrationWorker(*page);
    const bool cancellationLaunched = !cancelledWorker.isNull();
    controls.primaryAction->click();
    const bool cancellationRequested = !controls.primaryAction->isEnabled() &&
        controls.primaryAction->text() == QStringLiteral("等待本次计算结束") &&
        controls.calibrationResult->text().contains(QStringLiteral("已请求取消本次结果"));
    const bool cancelled = waitUntil([page] {
        return CalibPageDetectionSmokeAccess::calibrationWorker(*page) == nullptr;
    }, 20000);
    checks.require(cancellationLaunched && cancellationRequested && cancelled &&
                       !controls.calibrationProgress->isVisible() &&
                       !controls.applyCalibration->isEnabled() &&
                       !CalibPageDetectionSmokeAccess::hasCalibrationResult(*page) &&
                       controls.calibrationResult->text().contains(QStringLiteral("已取消")),
                   "cancelling the calibration result lets the running solve finish without exposing it");

    CalibPageDetectionSmokeAccess::runCalibration(*page);
    const auto launchedRevision = CalibPageDetectionSmokeAccess::calibrationRevision(*page);
    controls.pixelSizeX->setValue(0.2001);
    const bool revised = waitUntil([page] {
        return CalibPageDetectionSmokeAccess::calibrationWorker(*page) == nullptr;
    }, 20000);
    checks.require(revised && CalibPageDetectionSmokeAccess::calibrationRevision(*page) > launchedRevision &&
                       !controls.applyCalibration->isEnabled() &&
                       !CalibPageDetectionSmokeAccess::hasCalibrationResult(*page) &&
                       controls.calibrationResult->text().contains(QStringLiteral("未应用旧结果")),
                   "calibration input revision changes prevent a completed old solve from enabling Apply");

    controls.pixelSizeX->setValue(0.2);
    CalibPageDetectionSmokeAccess::runCalibration(*page);
    const bool detectorEditSolverLaunched = CalibPageDetectionSmokeAccess::calibrationWorker(*page) != nullptr;
    const auto detectorEditSolverRevision = CalibPageDetectionSmokeAccess::calibrationRevision(*page);
    controls.maxRms->setValue(3.4);
    checks.require(detectorEditSolverLaunched && CalibPageDetectionSmokeAccess::detectionOptionsDirty(*page) &&
                       CalibPageDetectionSmokeAccess::calibrationRevision(*page) > detectorEditSolverRevision &&
                       !controls.applyCalibration->isEnabled() &&
                       !CalibPageDetectionSmokeAccess::hasCalibrationResult(*page),
                   "editing detector parameters during a solve immediately invalidates that pending geometry result");
    const bool detectorEditSolverFinished = waitUntil([page] {
        return !CalibPageDetectionSmokeAccess::calibrationWorker(*page);
    }, 20000);
    checks.require(detectorEditSolverFinished && !controls.calibrationProgress->isVisible() &&
                       !controls.applyCalibration->isEnabled() &&
                       !CalibPageDetectionSmokeAccess::hasCalibrationResult(*page) &&
                       controls.calibrationResult->text().contains(QStringLiteral("未应用旧结果")),
                   "a solve completed after detector parameters change cannot enable Apply or accept its old geometry");
    controls.primaryAction->click();
    const bool refreshedResult = waitUntil([page] {
        return !CalibPageDetectionSmokeAccess::detectingSequence(page) &&
            CalibPageDetectionSmokeAccess::idle(page) &&
            !CalibPageDetectionSmokeAccess::calibrationWorker(page) &&
            CalibPageDetectionSmokeAccess::hasCalibrationResult(*page);
    }, 60000);
    checks.require(refreshedResult && controls.applyCalibration->isEnabled() &&
                       CalibPageDetectionSmokeAccess::hasCalibrationResult(*page),
                    "a fresh automatic-sequence solve can be applied to reconstruction");
    bool applyRequested = false;
    QObject::connect(page, &CalibPage::applyGeometryRequested, page,
                     [&applyRequested](const CalibResult&, const CalibConfig&) { applyRequested = true; });
    controls.applyCalibration->click();
    checks.require(applyRequested, "the valid geometry result reaches the reconstruction apply signal");

    checks.require(CalibPageDetectionSmokeAccess::hasCalibrationResult(*page),
                   "automatic sequence calibration keeps the successful result available after Apply");
}

void testCalibrationDestruction(Checks& checks) {
    auto host = std::make_unique<QStackedWidget>();
    auto* page = new CalibPage(host.get());
    host->addWidget(page);
    host->resize(1320, 880);
    host->show();
    Harness controls(*page);
    controls.pixelSizeX->setValue(0.2);
    auto* pixelSizeY = page->findChild<QDoubleSpinBox*>(QStringLiteral("calibrationPixelSizeY"));
    pixelSizeY->setValue(0.2);
    controls.ballDistance->setValue(40.0);
    installProjection(page, makeCalibrationProjection());
    bool completeFrames = controls.waitForFrame(1, 2);
    for (int frame = 2; frame <= 9; ++frame) {
        controls.frame->setValue(frame);
        completeFrames = controls.waitForFrame(frame, 2) && completeFrames;
    }
    checks.require(completeFrames && controls.primaryAction->isEnabled(),
                   "destruction fixture prepares a valid background geometry solve");
    if (!completeFrames || !controls.primaryAction->isEnabled()) return;

    CalibPageDetectionSmokeAccess::runCalibration(*page);
    QPointer<QThread> worker = CalibPageDetectionSmokeAccess::calibrationWorker(*page);
    QPointer<CalibPage> destroyedPage = page;
    checks.require(!worker.isNull(), "destruction fixture launches its geometry worker");
    host.reset();
    QApplication::processEvents();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    checks.require(worker.isNull() && destroyedPage.isNull(),
                   "destroying a page during background calibration safely consumes its worker and queued completion");
}

} // namespace

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication application(argc, argv);
    const auto chineseFont = QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/msyh.ttc"));
    if (chineseFont >= 0) {
        const auto families = QFontDatabase::applicationFontFamilies(chineseFont);
        if (!families.isEmpty()) QApplication::setFont(QFont(families.front(), 10));
    }
    Checks checks;
    QTemporaryDir output;
    checks.require(output.isValid(), "temporary calibration test directory is available");
    if (!output.isValid()) return 1;
    testCalibrationParametersReachReconstruction(checks);
    testBackgroundCalibration(checks);
    testCalibrationDestruction(checks);
    testCachedUnderDetectedSequence(checks);
    testLivePreviewDuringDetection(checks);

    auto host = std::make_unique<QStackedWidget>();
    auto* page = new CalibPage(host.get());
    host->addWidget(page);
    host->setCurrentWidget(page);
    host->resize(1320, 880);
    Harness controls(*page);
    checks.require(controls.valid(), "calibration page contains preview, frame navigation and detection parameter controls");
    checks.require(!page->findChild<QPushButton*>(QStringLiteral("exportDetectedCentersCsv")),
                   "the calibration page does not expose a per-frame center CSV export");
    if (!controls.valid()) return 1;
    checks.require(!page->isWindow() && page->parentWidget() == host.get() &&
                       host->currentWidget() == page,
                   "detection preview is an embedded calibration workspace page");
    checks.require(!page->findChild<QRadioButton*>(QStringLiteral("calibrationTopBall")) &&
                       !page->findChild<QRadioButton*>(QStringLiteral("calibrationBottomBall")) &&
                       !page->findChild<QWidget*>(QStringLiteral("ballDetectionDiscardOverlaps")),
                   "manual upper/lower sampling and overlap-suppression controls are removed");
    checks.require(!page->findChild<QComboBox*>(QStringLiteral("calibrationTrackAssignment")) &&
                       !page->findChild<QComboBox*>(QStringLiteral("calibrationCandidateSelection")) &&
                       !page->findChild<QPushButton*>(QStringLiteral("assignCalibrationCandidate")) &&
                       !page->findChild<QPushButton*>(QStringLiteral("clearCalibrationCandidate")) &&
                       !page->findChild<QLabel*>(QStringLiteral("calibrationTrackSummary")),
                   "track ownership, current-frame candidate selection and manual assignment controls are removed");
    checks.require(controls.primaryAction && controls.applyCalibration && !controls.primaryAction->isEnabled() &&
                       !controls.applyCalibration->isEnabled() && controls.mode->count() == 2 &&
                       controls.mode->currentText() == QStringLiteral("双球标定") &&
                       controls.primaryAction->text() == QStringLiteral("检测全序列并运行标定"),
                   "double-ball and multi-ball calibration modes are available before a projection is loaded");
    checks.require(controls.minRadius->value() == 55.0 && controls.maxRadius->value() == 110.0 &&
                       controls.maxRms->value() == 3.5 && controls.maxCandidates->value() == 32,
                   "embedded detector exposes the expected radius, fit and candidate defaults");
    const auto spinBoxes = page->findChildren<QAbstractSpinBox*>();
    checks.require(spinBoxes.size() == 13 && std::all_of(spinBoxes.begin(), spinBoxes.end(),
                       [](QAbstractSpinBox* editor) {
                           return editor->buttonSymbols() == QAbstractSpinBox::NoButtons;
                       }),
                   "all calibration numeric fields hide the left and right stepper arrows");

    installProjection(page, makeProjection());
    host->show();
    QApplication::processEvents();
    testInputEditorsIgnoreWheel(checks, *page);
    checks.require(controls.waitForFrame(1), "first native UInt16 frame displays its fitted circle on the page");
    checks.require(!hasPreviewDialog(*host), "loading and detecting projections creates no preview dialog");
    checks.require(controls.optionsScroll->isVisible() &&
                       controls.optionsScroll->x() > controls.canvas->x(),
                   "detection parameters are visible to the right of the preview");
    checks.require(controls.frameCount->text() == QStringLiteral("/ 2") &&
                       controls.frame->minimum() == 1 && controls.frame->maximum() == 2 &&
                       controls.slider->minimum() == 0 && controls.slider->maximum() == 1 &&
                       !controls.frame->keyboardTracking(),
                   "frame controls show total frame count and commit a frame after editing");
    checks.require(!controls.minRadius->keyboardTracking() && !controls.maxRadius->keyboardTracking() &&
                       !controls.maxRms->keyboardTracking() && !controls.maxCandidates->keyboardTracking(),
                   "numeric detection parameters wait until editing completes");
    checks.require(controls.canvas->property("sourcePixelDepth").toInt() == 16 &&
                       controls.canvas->property("sourceImageFormat").toInt() ==
                           static_cast<int>(QImage::Format_Grayscale16),
                   "embedded preview retains the UInt16 grayscale image format");
    checks.require(CalibPageDetectionSmokeAccess::samples(*page).empty() &&
                       !CalibPageDetectionSmokeAccess::calibrationReady(*page),
                   "a single previewed candidate does not produce a duplicated double-ball calibration pair");
    const auto artifactDirectory = qEnvironmentVariable("VGPRO_SMOKE_OUTPUT");
    const auto previewPath = QDir(artifactDirectory).filePath(QStringLiteral("integrated-calibration-page.png"));
    checks.require(!artifactDirectory.isEmpty() && host->grab().save(previewPath),
                   "integrated page screenshot is saved beside the smoke logs");
    checks.require(controls.optionsScroll->width() >= 370 && controls.mode->width() > 200 &&
                       !controls.ballDistance->isHidden() && controls.loadTarget->isHidden(),
                   "right panel exposes double-ball parameters and hides the multi-ball JSON input in double-ball mode");
    checks.require(page->findChild<QPushButton*>(QStringLiteral("resetBallDetectionRoi"))->text() ==
                       QStringLiteral("重置 ROI"),
                   "ROI reset uses a concise label");
    checks.require(!page->findChild<QPushButton*>(QStringLiteral("applyBallDetectionOptions")) &&
                       !page->findChild<QPushButton*>(QStringLiteral("detectCalibrationSequence")) &&
                       !page->findChild<QPushButton*>(QStringLiteral("runCalibration")),
                   "detection, sequence scanning and geometry solve share one primary action");
    const auto previewImage = renderCanvas(*controls.canvas);
    checks.require(previewImage.pixelColor(20, 20) == QColor(QStringLiteral("#101722")),
                   "preview instruction text does not cover the fitted candidate region");
    checks.require(showsCircleAndRadius(previewImage),
                   "preview draws the fitted circle boundary, center cross and radius text beside the circle");

    controls.slider->setValue(1);
    checks.require(controls.waitForFrame(2) && controls.frame->value() == 2,
                   "frame slider changes the preview and detector together");
    controls.previous->click();
    checks.require(controls.waitForFrame(1) && controls.slider->value() == 0,
                   "previous-frame navigation restores the first frame's candidate cache");
    controls.next->click();
    checks.require(controls.waitForFrame(2) && controls.slider->value() == 1,
                   "next-frame navigation keeps frame editor and slider synchronized");
    controls.frame->setValue(1);
    checks.require(controls.waitForFrame(1), "frame editor returns the selected first frame");

    wheelZoom(*controls.canvas);
    const auto beforeDrag = overlayCenter(renderCanvas(*controls.canvas));
    checks.require(controls.zoomLevel->text() == QStringLiteral("120%") && beforeDrag.pixels > 100,
                   "mouse-wheel zoom updates the visible scale and fitted-circle overlay");
    const QPointF dragOffset(37.0, 23.0);
    dragCanvas(*controls.canvas, dragOffset);
    const auto afterDrag = overlayCenter(renderCanvas(*controls.canvas));
    const QPointF actualOffset = afterDrag.position - beforeDrag.position;
    checks.require(beforeDrag.pixels > 100 && afterDrag.pixels == beforeDrag.pixels &&
                       std::abs(actualOffset.x() - dragOffset.x()) < 1.0 &&
                       std::abs(actualOffset.y() - dragOffset.y()) < 1.0,
                   "left-button dragging translates the projection and fitted-circle overlay together");
    const auto draggedPath = QDir(artifactDirectory).filePath(QStringLiteral("zoomed-dragged-calibration-page.png"));
    checks.require(host->grab().save(draggedPath),
                   "zoomed and dragged page screenshot is saved for visual verification");

    controls.minRadius->setValue(90.0);
    CalibPageDetectionSmokeAccess::applyDetectionOptions(*page);
    checks.require(controls.progress->isVisible(), "applying detection parameters starts an in-page progress indicator");
    checks.require(controls.waitForFrame(1, 0),
                   "minimum radius 90 removes the smaller circle");
    controls.minRadius->setValue(55.0);
    controls.maxRms->setValue(2.0);
    CalibPageDetectionSmokeAccess::applyDetectionOptions(*page);
    checks.require(controls.waitForFrame(1),
                   "restored radius and updated edge-fit limits rerun the selected frame");

    CalibPageDetectionSmokeAccess::applyDetectionOptions(*page);
    controls.frame->setValue(2);
    controls.frame->setValue(1);
    controls.frame->setValue(2);
    checks.require(controls.waitForFrame(2), "rapid frame changes cancel superseded work and finish the last selected frame");
    checks.require(CalibPageDetectionSmokeAccess::candidates(*page, 1).size() == 1 &&
                       std::abs(CalibPageDetectionSmokeAccess::candidates(*page, 1).front().x - 188.0) < 1.0,
                   "rapid frame changes leave only the final frame's fitted center in the cache");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    checks.require(!hasPreviewDialog(*host), "navigation and parameter reruns keep detection inside the workspace");

    testRoiDrawing(checks, *page, controls);
    testRoiAndAutomaticSamples(checks, *page, controls, output);
    testSequenceDetection(checks, *page, controls);
    installProjection(page, makeProjection());
    checks.require(controls.waitForFrame(1), "lifecycle regressions return to the original two-frame projection");

    QPointer<QThread> replacementWorker = completedWorker(*page, *controls.primaryAction);
    checks.require(!replacementWorker.isNull(),
                   "projection replacement regression reaches a completed worker with its callback queued");
    if (replacementWorker) {
        installProjection(page, makeProjection(12.0));
        checks.require(replacementWorker.isNull(), "projection replacement destroys the previous finished worker safely");
        checks.require(controls.waitForFrame(1), "replacement projection completes after the old callback is consumed");
        const auto& replacedCandidates = CalibPageDetectionSmokeAccess::candidates(*page, 0);
        checks.require(replacedCandidates.size() == 1 &&
                           std::abs(replacedCandidates.front().x - 144.0) < 1.0,
                       "replacement projection clears cached centers from the previous input");
    }

    QPointer<QThread> destructionWorker = completedWorker(*page, *controls.primaryAction);
    checks.require(!destructionWorker.isNull(),
                   "parent destruction regression reaches a completed worker with its callback queued");
    QPointer<CalibPage> destroyedPage = page;
    host.reset();
    checks.require(destroyedPage.isNull() && destructionWorker.isNull(),
                   "destroying the workspace parent destroys its page and detection worker exactly once");
    QApplication::processEvents();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    checks.require(destroyedPage.isNull(), "consuming queued callbacks after parent destruction remains safe");

    std::cout << "CalibPageDetectionSmokeTests failures=" << checks.failures << '\n';
    return checks.failures == 0 ? 0 : 1;
}
