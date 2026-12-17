#include "CalibPage.h"

#include <QDoubleSpinBox>
#include <QComboBox>
#include <QFrame>
#include <QFormLayout>
#include <QSlider>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSignalBlocker>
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
#include <utility>



namespace {

bool isCancelled(const std::shared_ptr<std::atomic_bool>& cancelled) {
    return cancelled->load(std::memory_order_relaxed);
}

QImage makeDisplayImage(std::span<const std::uint16_t> pixels, int width, int height,
                        const std::function<bool()>& cancelled) {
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

} // namespace

struct BallInferenceResult {
    std::atomic<int> progressPercent{0};
    std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
    const vg::app::AppProjectionInput* projectionIdentity = nullptr;
    std::uint32_t frame = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint64_t optionsRevision = 0;
    bool detectCandidates = true;
    bool completed = false;
    QString error;
    QImage image;
    std::vector<BallDetectionCandidate> candidates;
};

struct CalibrationComputationResult {
    std::atomic_bool cancelled = false;
    std::uint64_t inputRevision = 0;
    CalibConfig config{};
    CalibResult result{};
    CalibStatus status = CALIB_INVALID_ARGUMENT;
    QString error;
};

class CalibPreviewCanvas final : public QWidget {
public:
    explicit CalibPreviewCanvas(QWidget* parent = nullptr) : QWidget(parent) {
        setMinimumSize(480, 360);
        setMouseTracking(true);
    }

    void setContent(QImage image, int width, int height,
                    std::vector<BallDetectionCandidate> candidates, QRect roi) {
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

    std::function<void(double)> onZoomChanged;

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(QStringLiteral("#101722")));
        if (image_.isNull()) {
            painter.setPen(QColor(QStringLiteral("#c8d2df")));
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
        painter.drawImage(imageRect_, image_);
        const double sx = static_cast<double>(imageRect_.width()) / width_;
        const double sy = static_cast<double>(imageRect_.height()) / height_;
        if (!roi_.isEmpty() && roi_ != QRect(0, 0, width_, height_)) {
            painter.setPen(QPen(QColor(QStringLiteral("#73baff")), 1.5, Qt::DashLine));
            painter.drawRect(QRectF(imageRect_.left() + roi_.left() * sx,
                                    imageRect_.top() + roi_.top() * sy,
                                    roi_.width() * sx, roi_.height() * sy));
        }
        for (std::size_t index = 0; index < candidates_.size(); ++index) {
            const auto& candidate = candidates_[index];
            const QPointF point(imageRect_.left() + (candidate.x + 0.5) * sx,
                                imageRect_.top() + (candidate.y + 0.5) * sy);
            painter.setPen(QPen(QColor(QStringLiteral("#61e59d")), 2));
            painter.drawEllipse(point, candidate.radius * sx, candidate.radius * sy);
            painter.drawLine(point + QPointF(-6, 0), point + QPointF(6, 0));
            painter.drawLine(point + QPointF(0, -6), point + QPointF(0, 6));
            painter.drawText(point + QPointF(9, -9), QStringLiteral("R %1 px")
                .arg(candidate.radius, 0, 'f', 2));
        }
    }

    void mousePressEvent(QMouseEvent* event) override {
        if ((event->button() != Qt::LeftButton && event->button() != Qt::MiddleButton) ||
            image_.isNull()) return;
        panning_ = true;
        lastPanPosition_ = event->position();
        setCursor(Qt::ClosedHandCursor);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (!panning_) return;
        panOffset_ += event->position() - lastPanPosition_;
        lastPanPosition_ = event->position();
        update();
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (panning_ && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
            panning_ = false;
            unsetCursor();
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
        if (event->button() == Qt::LeftButton) resetView();
    }

private:
    QImage image_;
    QRect imageRect_;
    std::vector<BallDetectionCandidate> candidates_;
    int width_ = 0;
    int height_ = 0;
    QPointF panOffset_;
    QPointF lastPanPosition_;
    QRect roi_;
    double zoom_ = 1.0;
    bool panning_ = false;
};

CalibPage::CalibPage(QWidget* parent) : QWidget(parent) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 12, 16, 12);
    auto* title = new QLabel(QStringLiteral("投影预览与球缘检测"), this);
    title->setProperty("vgFluentRole", QStringLiteral("title"));
    root->addWidget(title);

    auto* frameControls = new QHBoxLayout;
    auto* previousFrame = new QPushButton(QStringLiteral("上一帧"), this);
    previousFrame->setObjectName(QStringLiteral("previousProjectionFrame"));
    frameSlider_ = new QSlider(Qt::Horizontal, this);
    frameSlider_->setObjectName(QStringLiteral("calibrationFrameSlider"));
    frameSlider_->setRange(0, 0);
    frameSlider_->setTracking(false);
    frame_ = new QSpinBox(this);
    frame_->setObjectName(QStringLiteral("calibrationFrame"));
    frame_->setRange(1, 1);
    frame_->setKeyboardTracking(false);
    frame_->setFixedWidth(78);
    frameCount_ = new QLabel(this);
    frameCount_->setObjectName(QStringLiteral("calibrationFrameCount"));
    auto* nextFrame = new QPushButton(QStringLiteral("下一帧"), this);
    nextFrame->setObjectName(QStringLiteral("nextProjectionFrame"));
    previousFrame->setEnabled(false);
    nextFrame->setEnabled(false);
    frameControls->addWidget(previousFrame);
    frameControls->addWidget(frameSlider_, 1);
    frameControls->addWidget(new QLabel(QStringLiteral("帧"), this));
    frameControls->addWidget(frame_);
    frameControls->addWidget(frameCount_);
    frameControls->addWidget(nextFrame);
    root->addLayout(frameControls);

    auto* content = new QHBoxLayout;
    canvas_ = new CalibPreviewCanvas(this);
    canvas_->setObjectName(QStringLiteral("calibrationProjectionCanvas"));
    canvas_->setZoom(canvasZoom_);
    canvas_->onZoomChanged = [this](double zoom) { canvasZoom_ = zoom; };
    canvas_->setToolTip(QStringLiteral("滚轮缩放，拖动平移，双击复位。圆环显示拟合半径，十字显示球心。"));
    content->addWidget(canvas_, 1);

    auto* optionsPanel = new QWidget(this);
    optionsPanel->setObjectName(QStringLiteral("calibrationDetectionOptionsPanel"));
    optionsPanel->setMinimumWidth(340);
    auto* optionsLayout = new QVBoxLayout(optionsPanel);
    auto* optionsTitle = new QLabel(QStringLiteral("球缘检测参数"), optionsPanel);
    QFont optionsTitleFont = optionsTitle->font();
    optionsTitleFont.setBold(true);
    optionsTitle->setFont(optionsTitleFont);
    optionsLayout->addWidget(optionsTitle);

    auto* parameterForm = new QFormLayout;
    minimumRadius_ = new QDoubleSpinBox(optionsPanel);
    minimumRadius_->setObjectName(QStringLiteral("ballDetectionMinRadius"));
    minimumRadius_->setRange(32.0, 1000.0);
    minimumRadius_->setDecimals(1);
    minimumRadius_->setSingleStep(1.0);
    minimumRadius_->setKeyboardTracking(false);
    minimumRadius_->setValue(55.0);
    parameterForm->addRow(QStringLiteral("最小半径（px）"), minimumRadius_);

    maximumRadius_ = new QDoubleSpinBox(optionsPanel);
    maximumRadius_->setObjectName(QStringLiteral("ballDetectionMaxRadius"));
    maximumRadius_->setRange(33.0, 2000.0);
    maximumRadius_->setDecimals(1);
    maximumRadius_->setSingleStep(1.0);
    maximumRadius_->setKeyboardTracking(false);
    maximumRadius_->setValue(110.0);
    parameterForm->addRow(QStringLiteral("最大半径（px）"), maximumRadius_);

    maximumEdgeRms_ = new QDoubleSpinBox(optionsPanel);
    maximumEdgeRms_->setObjectName(QStringLiteral("ballDetectionMaxEdgeRms"));
    maximumEdgeRms_->setRange(0.1, 10.0);
    maximumEdgeRms_->setDecimals(2);
    maximumEdgeRms_->setSingleStep(0.1);
    maximumEdgeRms_->setKeyboardTracking(false);
    maximumEdgeRms_->setValue(3.5);
    parameterForm->addRow(QStringLiteral("边缘误差上限（px）"), maximumEdgeRms_);

    maximumCandidates_ = new QSpinBox(optionsPanel);
    maximumCandidates_->setObjectName(QStringLiteral("ballDetectionMaxCandidates"));
    maximumCandidates_->setRange(1, 256);
    maximumCandidates_->setKeyboardTracking(false);
    maximumCandidates_->setValue(32);
    parameterForm->addRow(QStringLiteral("候选上限"), maximumCandidates_);

    optionsLayout->addLayout(parameterForm);

    auto* roiForm = new QFormLayout;
    const auto makeRoiEditor = [optionsPanel](const QString& name) {
        auto* editor = new QSpinBox(optionsPanel);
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
    optionsLayout->addLayout(roiForm);
    auto* resetRoi = new QPushButton(QStringLiteral("ROI 恢复整帧"), optionsPanel);
    resetRoi->setObjectName(QStringLiteral("resetBallDetectionRoi"));
    optionsLayout->addWidget(resetRoi);
    auto* applyOptions = new QPushButton(QStringLiteral("应用参数并重新检测"), optionsPanel);
    applyOptions->setObjectName(QStringLiteral("applyBallDetectionOptions"));
    optionsLayout->addWidget(applyOptions);
    detectSequence_ = new QPushButton(QStringLiteral("检测整个序列"), optionsPanel);
    detectSequence_->setObjectName(QStringLiteral("detectCalibrationSequence"));
    detectSequence_->setEnabled(false);
    optionsLayout->addWidget(detectSequence_);

    auto* calibrationTitle = new QLabel(QStringLiteral("几何标定"), optionsPanel);
    calibrationTitle->setFont(optionsTitleFont);
    optionsLayout->addWidget(calibrationTitle);
    calibrationMode_ = new QComboBox(optionsPanel);
    calibrationMode_->setObjectName(QStringLiteral("calibrationMode"));
    calibrationMode_->addItems({QStringLiteral("双球标定"), QStringLiteral("多球标定")});
    optionsLayout->addWidget(calibrationMode_);
    loadTarget_ = new QPushButton(QStringLiteral("加载球靶 JSON…"), optionsPanel);
    loadTarget_->setObjectName(QStringLiteral("loadCalibrationTargetJson"));
    optionsLayout->addWidget(loadTarget_);
    targetSummary_ = new QLabel(optionsPanel);
    targetSummary_->setObjectName(QStringLiteral("calibrationTargetSummary"));
    targetSummary_->setWordWrap(true);
    targetSummary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    optionsLayout->addWidget(targetSummary_);

    auto* calibrationOptions = new QFormLayout;
    pixelSizeX_ = new QDoubleSpinBox(optionsPanel);
    pixelSizeX_->setObjectName(QStringLiteral("calibrationPixelSizeX"));
    pixelSizeX_->setRange(0.0001, 100.0);
    pixelSizeX_->setDecimals(5);
    pixelSizeX_->setValue(0.139);
    calibrationOptions->addRow(QStringLiteral("X 像元间距（mm）"), pixelSizeX_);
    pixelSizeY_ = new QDoubleSpinBox(optionsPanel);
    pixelSizeY_->setObjectName(QStringLiteral("calibrationPixelSizeY"));
    pixelSizeY_->setRange(0.0001, 100.0);
    pixelSizeY_->setDecimals(5);
    pixelSizeY_->setValue(0.139);
    calibrationOptions->addRow(QStringLiteral("Y 像元间距（mm）"), pixelSizeY_);
    ballDistance_ = new QDoubleSpinBox(optionsPanel);
    ballDistance_->setObjectName(QStringLiteral("calibrationBallDistance"));
    ballDistance_->setRange(0.001, 10000.0);
    ballDistance_->setDecimals(4);
    ballDistance_->setValue(5.3839);
    ballDistanceLabel_ = new QLabel(QStringLiteral("两球中心距（mm）"), optionsPanel);
    calibrationOptions->addRow(ballDistanceLabel_, ballDistance_);
    angleExtent_ = new QDoubleSpinBox(optionsPanel);
    angleExtent_->setObjectName(QStringLiteral("calibrationAngleExtent"));
    angleExtent_->setRange(0.001, 3600.0);
    angleExtent_->setDecimals(3);
    angleExtent_->setValue(360.0);
    calibrationOptions->addRow(QStringLiteral("扫描角度范围（°）"), angleExtent_);
    rotationDirection_ = new QComboBox(optionsPanel);
    rotationDirection_->setObjectName(QStringLiteral("calibrationRotationDirection"));
    rotationDirection_->addItems({QStringLiteral("顺时针"), QStringLiteral("逆时针")});
    calibrationOptions->addRow(QStringLiteral("旋转方向"), rotationDirection_);
    optionsLayout->addLayout(calibrationOptions);
    calibrationSampleSummary_ = new QLabel(optionsPanel);
    calibrationSampleSummary_->setObjectName(QStringLiteral("calibrationSampleSummary"));
    calibrationSampleSummary_->setWordWrap(true);
    optionsLayout->addWidget(calibrationSampleSummary_);
    calibrate_ = new QPushButton(QStringLiteral("运行几何标定"), optionsPanel);
    calibrate_->setObjectName(QStringLiteral("runCalibration"));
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
    auto* optionsScroll = new QScrollArea(this);
    optionsScroll->setObjectName(QStringLiteral("calibrationOptionsScroll"));
    optionsScroll->setWidgetResizable(true);
    optionsScroll->setFrameShape(QFrame::NoFrame);
    optionsScroll->setWidget(optionsPanel);
    optionsScroll->setMinimumWidth(370);
    optionsScroll->setMaximumWidth(430);
    content->addWidget(optionsScroll);
    root->addLayout(content, 1);

    auto* zoomControls = new QHBoxLayout;
    auto* zoomOut = new QPushButton(QStringLiteral("−"), this);
    auto* zoomIn = new QPushButton(QStringLiteral("+"), this);
    auto* resetZoom = new QPushButton(QStringLiteral("适合窗口"), this);
    auto* zoomLevel = new QLabel(QStringLiteral("100%"), this);
    zoomLevel->setObjectName(QStringLiteral("calibrationZoomLevel"));
    zoomOut->setAccessibleName(QStringLiteral("缩小投影预览"));
    zoomIn->setAccessibleName(QStringLiteral("放大投影预览"));
    resetZoom->setAccessibleName(QStringLiteral("重置投影预览缩放"));
    zoomOut->setFixedWidth(38);
    zoomIn->setFixedWidth(38);
    zoomControls->addWidget(zoomOut);
    zoomControls->addWidget(zoomIn);
    zoomControls->addWidget(resetZoom);
    zoomControls->addWidget(zoomLevel);
    zoomControls->addStretch();
    exportCandidates_ = new QPushButton(QStringLiteral("导出本帧球心 CSV…"), this);
    exportCandidates_->setObjectName(QStringLiteral("exportDetectedCentersCsv"));
    exportCandidates_->setEnabled(false);
    zoomControls->addWidget(exportCandidates_);
    root->addLayout(zoomControls);
    connect(zoomOut, &QPushButton::clicked, this, [this] { canvas_->zoomBy(1.0 / 1.2); });
    connect(zoomIn, &QPushButton::clicked, this, [this] { canvas_->zoomBy(1.2); });
        connect(resetZoom, &QPushButton::clicked, canvas_, &CalibPreviewCanvas::resetView);
    canvas_->onZoomChanged = [this, zoomLevel](double zoom) {
        canvasZoom_ = zoom;
        zoomLevel->setText(QStringLiteral("%1%").arg(static_cast<int>(std::lround(zoom * 100.0))));
    };

    status_ = new QLabel(QStringLiteral("加载 UInt16 投影后显示检测结果。"), this);
    status_->setObjectName(QStringLiteral("calibrationDetectionStatus"));
    status_->setWordWrap(true);
    root->addWidget(status_);
    detectionProgress_ = new QProgressBar(this);
    detectionProgress_->setObjectName(QStringLiteral("ballDetectionProgress"));
    detectionProgress_->setRange(0, 1000);
    detectionProgress_->setValue(0);
    detectionProgress_->setTextVisible(true);
    detectionProgress_->setFormat(QStringLiteral("UInt16 原始边缘检测… %p%"));
    detectionProgress_->setVisible(false);
    root->addWidget(detectionProgress_);
    detectionProgressTimer_ = new QTimer(this);
    detectionProgressTimer_->setInterval(100);
    connect(detectionProgressTimer_, &QTimer::timeout, this, [this] {
        if (inferenceResult_)
            detectionProgress_->setValue(inferenceResult_->progressPercent.load(std::memory_order_relaxed));
    });

    connect(frame_, &QSpinBox::valueChanged, this, [this](int value) {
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
    const auto applyCurrentDetectionOptions = [this] { updateDetectionOptions(); };
    connect(applyOptions, &QPushButton::clicked, this, applyCurrentDetectionOptions);
    connect(minimumRadius_, &QDoubleSpinBox::editingFinished, this, [this, applyCurrentDetectionOptions] {
        maximumRadius_->setValue(std::max(maximumRadius_->value(), minimumRadius_->value() + 1.0));
        applyCurrentDetectionOptions();
    });
    connect(maximumRadius_, &QDoubleSpinBox::editingFinished, this, [this, applyCurrentDetectionOptions] {
        minimumRadius_->setValue(std::min(minimumRadius_->value(), maximumRadius_->value() - 1.0));
        applyCurrentDetectionOptions();
    });
    connect(maximumEdgeRms_, &QDoubleSpinBox::editingFinished, this, applyCurrentDetectionOptions);
    connect(maximumCandidates_, &QSpinBox::editingFinished, this, applyCurrentDetectionOptions);
    for (auto* editor : {roiLeft_, roiTop_, roiWidth_, roiHeight_}) {
        connect(editor, &QSpinBox::editingFinished, this, [this, applyCurrentDetectionOptions] {
            updateRoiControls(false);
            applyCurrentDetectionOptions();
        });
    }
    connect(roiLeft_, &QSpinBox::valueChanged, this, [this] { updateRoiControls(false); });
    connect(roiTop_, &QSpinBox::valueChanged, this, [this] { updateRoiControls(false); });
    connect(resetRoi, &QPushButton::clicked, this, [this, applyCurrentDetectionOptions] {
        updateRoiControls(true);
        applyCurrentDetectionOptions();
    });
    connect(exportCandidates_, &QPushButton::clicked, this, &CalibPage::exportCandidates);
    connect(detectSequence_, &QPushButton::clicked, this, &CalibPage::toggleSequenceDetection);
    connect(loadTarget_, &QPushButton::clicked, this, &CalibPage::loadCalibrationTarget);
    connect(calibrationMode_, &QComboBox::currentIndexChanged, this, &CalibPage::updateCalibrationMode);
    connect(calibrate_, &QPushButton::clicked, this, &CalibPage::runCalibration);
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
    updateDetectionOptions();
}

CalibPage::~CalibPage() {
    if (calibrationComputation_)
        calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    if (calibrationWorker_) {
        calibrationWorker_->disconnect(this);
        calibrationWorker_->wait();
        delete calibrationWorker_;
    }
    if (inferenceResult_) inferenceResult_->cancelled->store(true, std::memory_order_relaxed);
    if (inferenceWorker_) {
        inferenceWorker_->disconnect(this);
        inferenceWorker_->wait();
        delete inferenceWorker_;
    }
}

void CalibPage::clearDetectionCache() {
    frameCandidates_.clear();
    frameEvaluated_.clear();
    frameCacheProjection_.reset();
    frameOptionsRevision_ = 0;
}

void CalibPage::setProjection(vg::app::AppProjectionInput::Ptr projection) {
    stopSequenceDetection();
    ++calibrationInputRevision_;
    if (calibrationComputation_)
        calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    if (inferenceWorker_) {
        inferenceResult_->cancelled->store(true, std::memory_order_relaxed);
        inferenceWorker_->disconnect(this);
        inferenceWorker_->wait();
        delete inferenceWorker_;
        inferenceWorker_ = nullptr;
        inferenceResult_.reset();
    }
    detectionProgressTimer_->stop();
    detectionProgress_->hide();
    if (projection_.get() != projection.get()) {
        candidates_.clear();
        displayImage_ = {};
        displayWidth_ = 0;
        displayHeight_ = 0;
        clearDetectionCache();
        calibrationSamples_.clear();
        hasCalibrationResult_ = false;
        calibrationResult_ = {};
    }
    projection_ = std::move(projection);
    const QSignalBlocker frameBlocker(frame_);
    const QSignalBlocker sliderBlocker(frameSlider_);
    frame_->setRange(1, validProjection(projection_) ? static_cast<int>(projection_->depth()) : 1);
    frameSlider_->setRange(0, validProjection(projection_)
        ? static_cast<int>(projection_->depth() - 1) : 0);
    frameCount_->setText(validProjection(projection_)
        ? QStringLiteral("/ %1").arg(projection_->depth()) : QString{});
    updateRoiControls(true);
    detectionOptions_.roiLeft = 0;
    detectionOptions_.roiTop = 0;
    detectionOptions_.roiWidth = static_cast<std::uint32_t>(roiWidth_->value());
    detectionOptions_.roiHeight = static_cast<std::uint32_t>(roiHeight_->value());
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

void CalibPage::updateDetectionOptions() {
    stopSequenceDetection();
    sequenceStoppedFrame_.reset();
    updateRoiControls(false);
    detectionOptions_.roiLeft = static_cast<std::uint32_t>(roiLeft_->value());
    detectionOptions_.roiTop = static_cast<std::uint32_t>(roiTop_->value());
    detectionOptions_.roiWidth = static_cast<std::uint32_t>(roiWidth_->value());
    detectionOptions_.roiHeight = static_cast<std::uint32_t>(roiHeight_->value());
    detectionOptions_.minimumRadiusPx = minimumRadius_->value();
    detectionOptions_.maximumRadiusPx = maximumRadius_->value();
    detectionOptions_.maximumEdgeFitRmsPx = maximumEdgeRms_->value();
    detectionOptions_.maximumCandidates = static_cast<std::uint32_t>(maximumCandidates_->value());
    ++detectionOptionsRevision_;
    ++calibrationInputRevision_;
    if (calibrationComputation_)
        calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    candidates_.clear();
    clearDetectionCache();
    hasCalibrationResult_ = false;
    applyCalibration_->setEnabled(false);
    updateCalibrationSamples();
    exportCandidates_->setEnabled(false);
    updateFrame();
}

void CalibPage::updateFrame() {
    if (!validProjection(projection_)) {
        candidates_.clear();
        displayImage_ = {};
        displayWidth_ = 0;
        displayHeight_ = 0;
        frameCacheProjection_.reset();
        canvas_->setContent({}, 0, 0, {}, {});
        exportCandidates_->setEnabled(false);
        status_->setText(QStringLiteral("请加载 UInt16 投影，最大尺寸须能由当前进程寻址。"));
        return;
    }

    const auto frame = static_cast<std::uint32_t>(frame_->value() - 1);
    const auto width = projection_->width();
    const auto height = projection_->height();
    if (frameCacheProjection_.get() != projection_.get() ||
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
    candidates_ = frameEvaluated_[frame]
        ? frameCandidates_[frame] : std::vector<BallDetectionCandidate>{};
    if (displayMatchesFrame || !detectingSequence_ || displayImage_.isNull()) {
        canvas_->setContent(displayMatchesFrame ? displayImage_ : QImage{},
                            static_cast<int>(width), static_cast<int>(height), candidates_,
                            QRect(static_cast<int>(detectionOptions_.roiLeft),
                                  static_cast<int>(detectionOptions_.roiTop),
                                  static_cast<int>(detectionOptions_.roiWidth),
                                  static_cast<int>(detectionOptions_.roiHeight)));
    }
    exportCandidates_->setEnabled(displayMatchesFrame && !candidates_.empty());
    if (frameEvaluated_[frame]) {
        const auto validCandidates = static_cast<std::size_t>(std::count_if(
            candidates_.begin(), candidates_.end(), [](const auto& candidate) {
                return candidate.edgeRefined != 0;
            }));
        const auto expectedCount = calibrationMode_->currentIndex() == 1
            ? static_cast<std::size_t>(calibrationTarget_.ballCount()) : 2;
        QStringList countFeedback;
        if (expectedCount > 0 && validCandidates < expectedCount)
            countFeedback.push_back(sequenceStoppedFrame_ && *sequenceStoppedFrame_ == frame
                ? QStringLiteral("少检 %1 个，序列已停在本帧。调整参数后重新检测。")
                    .arg(expectedCount - validCandidates)
                : QStringLiteral("少检 %1 个，本帧不用于标定。调整参数后可重新检测。")
                    .arg(expectedCount - validCandidates));
        else if (expectedCount > 0 && validCandidates > expectedCount) {
            countFeedback.push_back(calibrationMode_->currentIndex() == 1
                ? QStringLiteral("多检 %1 个，标定按 Y 排序取前 %2 个。")
                    .arg(validCandidates - expectedCount).arg(expectedCount)
                : QStringLiteral("多检 %1 个，标定取 Y 最上和最下两个。")
                    .arg(validCandidates - expectedCount));
        }
        if (sequenceStoppedFrame_ && *sequenceStoppedFrame_ == frame)
            countFeedback.push_back(QStringLiteral("序列已暂停在本帧。"));
        status_->setText(QStringLiteral("第 %1 帧：原生 UInt16 边缘检测得到 %2 个候选球心。%3")
            .arg(frame + 1).arg(validCandidates).arg(countFeedback.join(' ')));
    }
    else
        status_->setText(QStringLiteral("第 %1 帧：正在准备 UInt16 预览和边缘检测…")
            .arg(frame + 1));

    if (inferenceWorker_) {
        const bool sameFrameWork = inferenceResult_->frame == frame &&
            inferenceResult_->optionsRevision == detectionOptionsRevision_ &&
            inferenceResult_->projectionIdentity == projection_.get() &&
            (frameEvaluated_[frame] || inferenceResult_->detectCandidates) &&
            !isCancelled(inferenceResult_->cancelled);
        if (!sameFrameWork)
            inferenceResult_->cancelled->store(true, std::memory_order_relaxed);
        if (sameFrameWork)
            status_->setText(QStringLiteral("正在处理第 %1 帧…").arg(frame + 1));
        return;
    }
    if (!frameEvaluated_[frame] || !displayMatchesFrame) startInference(frame);
}

void CalibPage::startInference(std::uint32_t frame) {
    const auto projection = projection_;
    auto result = std::make_shared<BallInferenceResult>();
    result->frame = frame;
    result->width = projection->width();
    result->height = projection->height();
    result->projectionIdentity = projection.get();
    result->optionsRevision = detectionOptionsRevision_;
    result->detectCandidates = frame < frameEvaluated_.size() && !frameEvaluated_[frame];
    const auto detectionOptions = detectionOptions_;
    const bool displayMatchesFrame = !displayImage_.isNull() && displayFrame_ == frame &&
        displayWidth_ == result->width && displayHeight_ == result->height;
    if (displayMatchesFrame) result->image = displayImage_;
    inferenceResult_ = result;
    auto* worker = QThread::create([result, projection, frame, detectionOptions, page = this] {
        const auto cancel = [result] { return isCancelled(result->cancelled); };
        try {
            const auto pixels = projection->uint16Pixels();
            if (cancel()) return;
            const auto view = framePixels(projection, frame, pixels);
            if (view.empty()) return;
            if (result->image.isNull())
                result->image = makeDisplayImage(view, static_cast<int>(result->width),
                                                 static_cast<int>(result->height), cancel);
            if (result->image.isNull() || cancel()) return;
            QMetaObject::invokeMethod(page, [page, result, projection, frame] {
                if (page->inferenceResult_ != result ||
                    page->projection_.get() != projection.get() ||
                    page->detectionOptionsRevision_ != result->optionsRevision ||
                    static_cast<std::uint32_t>(page->frame_->value() - 1) != frame ||
                    isCancelled(result->cancelled)) return;
                page->displayImage_ = result->image;
                page->displayFrame_ = frame;
                page->displayWidth_ = result->width;
                page->displayHeight_ = result->height;
                page->updateFrame();
            }, Qt::QueuedConnection);
            if (result->detectCandidates) {
                result->progressPercent.store(400, std::memory_order_relaxed);
                result->candidates.resize(detectionOptions.maximumCandidates);
                std::size_t candidateCount = 0;
                std::array<char, 512> errorMessage{};
                const auto status = BallDetection_DetectUInt16(
                    view.data(), view.size(), result->width, result->height, &detectionOptions,
                    result->candidates.data(), result->candidates.size(), &candidateCount,
                    [](void* context) -> int32_t {
                        return isCancelled(static_cast<BallInferenceResult*>(context)->cancelled) ? 1 : 0;
                    },
                    [](float progress, void* context) {
                        static_cast<BallInferenceResult*>(context)->progressPercent.store(
                            400 + static_cast<int>(progress * 600.0f), std::memory_order_relaxed);
                    },
                    result.get(), errorMessage.data(), errorMessage.size());
                if (status != BALL_DETECTION_SUCCESS) {
                    result->candidates.clear();
                    result->error = QString::fromUtf8(errorMessage.data());
                    return;
                }
                result->candidates.resize(candidateCount);
                if (cancel()) return;
            }
            result->progressPercent.store(1000, std::memory_order_relaxed);
            result->completed = true;
        } catch (...) {
            result->completed = false;
        }
    });
    worker->setParent(this);
    connect(worker, &QThread::finished, this,
        [this, workerGuard = QPointer<QThread>(worker), result] {
            if (!workerGuard) return;
            finishInference(workerGuard.data(), result);
            workerGuard->deleteLater();
        }, Qt::QueuedConnection);
    inferenceWorker_ = worker;
    detectionProgress_->setValue(0);
    const auto evaluated = std::count(frameEvaluated_.begin(), frameEvaluated_.end(), true);
    detectionProgress_->setFormat(detectingSequence_
        ? QStringLiteral("序列检测 %1 / %2 帧 · 本帧 %p%")
            .arg(evaluated).arg(projection_->depth())
        : QStringLiteral("UInt16 原始边缘检测… %p%"));
    detectionProgress_->setVisible(true);
    detectionProgressTimer_->start();
    status_->setText(QStringLiteral("正在后台读取 UInt16 图像并处理第 %1 帧…").arg(frame + 1));
    if (detectingSequence_ && !displayMatchesFrame && !displayImage_.isNull())
        status_->setText(QStringLiteral("正在准备第 %1 帧，预览显示第 %2 帧检测结果…")
            .arg(frame + 1).arg(displayFrame_ + 1));
    worker->start();
}

void CalibPage::finishInference(QThread* worker, const std::shared_ptr<BallInferenceResult>& result) {
    if (inferenceWorker_ != worker) return;
    inferenceWorker_ = nullptr;
    inferenceResult_.reset();
    detectionProgressTimer_->stop();
    detectionProgress_->hide();
    if (isCancelled(result->cancelled) || !validProjection(projection_) ||
        result->projectionIdentity != projection_.get() ||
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
        status_->setText(result->error.isEmpty()
            ? QStringLiteral("第 %1 帧少检，已暂停在本帧。修正检测参数并重新检测后再继续。").arg(frame_->value())
            : QStringLiteral("第 %1 帧少检或检测失败，已暂停在本帧。%2").arg(frame_->value()).arg(result->error));
        return;
    }
    if (result->frame == static_cast<std::uint32_t>(frame_->value() - 1)) {
        displayImage_ = std::move(result->image);
        displayFrame_ = result->frame;
        displayWidth_ = result->width;
        displayHeight_ = result->height;
        if (frameCacheProjection_.get() == projection_.get() &&
            frameOptionsRevision_ == result->optionsRevision &&
            result->frame < frameCandidates_.size() && result->frame < frameEvaluated_.size()) {
            if (result->detectCandidates)
                frameCandidates_[result->frame] = std::move(result->candidates);
            frameEvaluated_[result->frame] = true;
        }
        updateCalibrationSamples();
        updateFrame();
        if (detectingSequence_ && canvas_->isVisible())
            canvas_->repaint();
    }
    if (detectingSequence_) {
        const auto frameIndex = static_cast<std::size_t>(result->frame);
        const auto detectedCount = static_cast<std::size_t>(std::count_if(
            frameCandidates_[frameIndex].begin(), frameCandidates_[frameIndex].end(),
            [](const auto& candidate) { return candidate.edgeRefined != 0; }));
        const auto expectedCount = calibrationMode_->currentIndex() == 1
            ? static_cast<std::size_t>(calibrationTarget_.ballCount()) : 2;
        if (expectedCount > 0 && detectedCount < expectedCount) {
            sequenceStoppedFrame_ = frameIndex;
            stopSequenceDetection();
            updateCalibrationSamples();
            updateFrame();
            status_->setText(QStringLiteral("第 %1 帧仅检出 %2 个球，少检 %3 个，序列已暂停在本帧。调整参数后点‘检测整个序列’重试。")
                .arg(frameIndex + 1).arg(detectedCount).arg(expectedCount - detectedCount));
            return;
        }
        if (expectedCount > 0 && detectedCount > expectedCount) {
            status_->setText(calibrationMode_->currentIndex() == 1
                ? QStringLiteral("第 %1 帧多检 %2 个球，标定按 Y 排序取前 %3 个，继续检测。")
                    .arg(frameIndex + 1).arg(detectedCount - expectedCount).arg(expectedCount)
                : QStringLiteral("第 %1 帧多检 %2 个球，标定取 Y 最上和最下两个，继续检测。")
                    .arg(frameIndex + 1).arg(detectedCount - expectedCount));
        }
        auto next = frameEvaluated_.end();
        for (auto frame = frameEvaluated_.begin(); frame != frameEvaluated_.end(); ++frame) {
            const auto index = static_cast<std::size_t>(frame - frameEvaluated_.begin());
            if (!*frame) {
                next = frame;
                break;
            }
            const auto count = static_cast<std::size_t>(std::count_if(
                frameCandidates_[index].begin(), frameCandidates_[index].end(),
                [](const auto& candidate) { return candidate.edgeRefined != 0; }));
            if (expectedCount > 0 && count < expectedCount) {
                sequenceStoppedFrame_ = index;
                stopSequenceDetection();
                updateCalibrationSamples();
                frame_->setValue(static_cast<int>(index + 1));
                status_->setText(QStringLiteral("第 %1 帧少检，序列已暂停在本帧。调整参数后重新检测。")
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
        stopSequenceDetection();
        updateCalibrationSamples();
    }
    updateFrame();
}

void CalibPage::exportCandidates() {
    if (displayFrame_ != static_cast<std::uint32_t>(frame_->value() - 1) ||
        std::none_of(candidates_.begin(), candidates_.end(),
            [](const BallDetectionCandidate& candidate) { return candidate.edgeRefined; })) return;
    const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("导出当前帧圆心"),
        QStringLiteral("detected_ball_centers.csv"), QStringLiteral("CSV 文件 (*.csv)"));
    if (path.isEmpty()) return;
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, QStringLiteral("导出失败"), QStringLiteral("无法创建圆心 CSV。"));
        return;
    }
    QByteArray csv("frame,x_px,y_px,radius_px,frame_edge_fit_rms_px,frame_edge_coverage,confidence_uncalibrated\n");
    for (const auto& candidate : candidates_) {
        if (!candidate.edgeRefined) continue;
        csv += QByteArray::number(displayFrame_) + ',' + QByteArray::number(candidate.x, 'f', 3) + ',' +
               QByteArray::number(candidate.y, 'f', 3) + ',' + QByteArray::number(candidate.radius, 'f', 3) + ',' +
               QByteArray::number(candidate.edgeRmsPx, 'f', 4) + ',' +
               QByteArray::number(candidate.edgeCoverage, 'f', 5) + ',' +
               QByteArray::number(candidate.score, 'f', 5) + '\n';
    }
    if (output.write(csv) != csv.size() || !output.commit())
        QMessageBox::warning(this, QStringLiteral("导出失败"), QStringLiteral("无法完整写入圆心 CSV。"));
}

void CalibPage::updateCalibrationSamples() {
    std::vector<CalibCenterSample> samples;
    const bool multiBall = calibrationMode_->currentIndex() == 1;
    const auto ballCount = multiBall ? static_cast<std::size_t>(calibrationTarget_.ballCount()) : 2;
    std::size_t evaluatedFrames = 0;
    std::size_t acceptedFrames = 0;
    std::size_t underDetectedFrames = 0;
    std::size_t overDetectedFrames = 0;
    std::optional<std::size_t> firstUnderDetectedFrame;
    const auto requiredBallCount = calibrationTarget_.distanceBased ? 4u : 3u;
    if (validProjection(projection_)) {
        for (std::size_t frameIndex = 0; frameIndex < frameCandidates_.size(); ++frameIndex) {
            if (!frameEvaluated_[frameIndex]) continue;
            ++evaluatedFrames;
            auto ordered = frameCandidates_[frameIndex];
            std::erase_if(ordered, [](const BallDetectionCandidate& candidate) {
                return !candidate.edgeRefined;
            });
            std::sort(ordered.begin(), ordered.end(),
                [](const BallDetectionCandidate& left, const BallDetectionCandidate& right) {
                    return left.y == right.y ? left.x < right.x : left.y < right.y;
                });
            if (multiBall && ballCount < requiredBallCount) continue;
            const bool tooFew = ordered.size() < ballCount;
            if (tooFew) {
                ++underDetectedFrames;
                if (!firstUnderDetectedFrame) firstUnderDetectedFrame = frameIndex;
                continue;
            }
            const bool tooMany = ballCount > 0 && ordered.size() > ballCount;
            if (tooMany) ++overDetectedFrames;
            ++acceptedFrames;
            for (std::size_t ballIndex = 0; ballIndex < ballCount; ++ballIndex) {
                const auto candidateIndex = multiBall || ballIndex == 0
                    ? ballIndex : ordered.size() - 1;
                const auto& candidate = ordered[candidateIndex];
                samples.push_back({static_cast<std::uint32_t>(frameIndex),
                    static_cast<std::uint32_t>(ballIndex), candidate.x, candidate.y});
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
        if (calibrationComputation_)
            calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    }
    calibrationSamples_ = std::move(samples);
    calibrate_->setEnabled(acceptedFrames >= 8 && validProjection(projection_) && !detectingSequence_ &&
                           underDetectedFrames == 0 && !sequenceStoppedFrame_.has_value());
    QStringList countWarnings;
    if (multiBall && ballCount < requiredBallCount)
        countWarnings.push_back(QStringLiteral("请先加载至少 %1 个球的多球靶 JSON。").arg(requiredBallCount));
    if (underDetectedFrames)
        countWarnings.push_back(QStringLiteral("少检的 %1 帧，第 %2 帧%3等待重新检测。")
            .arg(underDetectedFrames).arg(firstUnderDetectedFrame.value_or(0) + 1)
            .arg(sequenceStoppedFrame_ ? QStringLiteral("已停下，") : QStringLiteral("不纳入标定，")));
    if (overDetectedFrames)
        countWarnings.push_back(QStringLiteral("多检的 %1 帧仍参与标定，额外球心不传入标定模块。")
            .arg(overDetectedFrames));
    const QString countWarning = countWarnings.join('\n');
    const QString countSummary = multiBall
        ? QStringLiteral("\n球数不足 %1 帧，多检 %2 帧，按 Y 排序选取前 %3 个球。")
            .arg(underDetectedFrames).arg(overDetectedFrames).arg(ballCount)
        : QStringLiteral("\n球数不足 %1 帧，多检 %2 帧，双球标定取 Y 最上和最下两个。")
            .arg(underDetectedFrames).arg(overDetectedFrames);
    calibrationSampleSummary_->setText(QStringLiteral("已检测 %1 / %2 帧，可用于标定 %3 帧，球心 %4 个。%5%6")
        .arg(evaluatedFrames).arg(validProjection(projection_) ? projection_->depth() : 0)
        .arg(acceptedFrames).arg(calibrationSamples_.size()).arg(countSummary)
        .arg(countWarning));
    if (underDetectedFrames > 0) {
        if (hasCalibrationResult_ ||
            (calibrationComputation_ && !calibrationComputation_->cancelled.load(std::memory_order_relaxed)))
            ++calibrationInputRevision_;
        if (calibrationComputation_)
            calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
        hasCalibrationResult_ = false;
        applyCalibration_->setEnabled(false);
        calibrationResultLabel_->setText(QStringLiteral("序列存在少检帧，请调整参数后重新检测，再运行标定。"));
    } else if (changed || !hasCalibrationResult_) {
        hasCalibrationResult_ = false;
        applyCalibration_->setEnabled(false);
        calibrationResultLabel_->setText(multiBall
            ? QStringLiteral("加载球靶 JSON 后，按 Y 排序对应编号。多检时只使用排序前 N 个球心，至少需要 8 帧。")
            : QStringLiteral("双球标定取检测结果中 Y 最上和最下两个球心，至少需要 8 帧。"));
    }
    if (calibrationWorker_) {
        const bool cancelling = calibrationComputation_ &&
            calibrationComputation_->cancelled.load(std::memory_order_relaxed);
        calibrate_->setEnabled(!cancelling);
        calibrate_->setText(cancelling ? QStringLiteral("等待本次计算结束")
                                       : QStringLiteral("取消标定结果"));
    } else {
        calibrate_->setText(QStringLiteral("运行几何标定"));
    }
}

void CalibPage::loadCalibrationTarget() {
    QFileDialog dialog(this, QStringLiteral("加载多球标定靶"));
    dialog.setObjectName(QStringLiteral("calibrationTargetFileDialog"));
    dialog.setFileMode(QFileDialog::ExistingFile);
    dialog.setNameFilter(QStringLiteral("JSON 文件 (*.json)"));
    dialog.setOption(QFileDialog::DontUseNativeDialog);
    if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) return;
    const auto path = dialog.selectedFiles().front();
    vg::calibration::CalibrationTargetConfig target;
    QString error;
    if (!vg::calibration::loadCalibrationTargetConfig(path, target, error)) {
        QMessageBox::warning(this, QStringLiteral("球靶文件无效"), error);
        return;
    }
    calibrationTarget_ = std::move(target);
    ++calibrationInputRevision_;
    if (calibrationComputation_)
        calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    stopSequenceDetection();
    sequenceStoppedFrame_.reset();
    targetSummary_->setText(QStringLiteral("%1 个球 · %2\n%3\n编号顺序为图像从上到下，长度单位 mm。")
        .arg(calibrationTarget_.ballCount())
        .arg(calibrationTarget_.distanceBased ? QStringLiteral("球间距离矩阵") : QStringLiteral("三维坐标"))
        .arg(QFileInfo(path).fileName()));
    targetSummary_->setToolTip(path);
    hasCalibrationResult_ = false;
    updateCalibrationSamples();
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
    if (calibrationTarget_.ballCount() == 0) {
        targetSummary_->setText(QStringLiteral("请选择包含 CalibBalls 三维坐标或球间距离矩阵的 JSON。"));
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
    for (auto* editor : {roiLeft_, roiTop_, roiWidth_, roiHeight_}) editor->setEnabled(valid);
    roiLeft_->setRange(0, std::max(0, width - 3));
    roiTop_->setRange(0, std::max(0, height - 3));
    if (reset) {
        roiLeft_->setValue(0);
        roiTop_->setValue(0);
    }
    roiWidth_->setRange(valid ? 3 : 0, std::max(0, width - roiLeft_->value()));
    roiHeight_->setRange(valid ? 3 : 0, std::max(0, height - roiTop_->value()));
    if (reset) {
        roiWidth_->setValue(width);
        roiHeight_->setValue(height);
    }
}

void CalibPage::toggleSequenceDetection() {
    if (detectingSequence_) {
        stopSequenceDetection();
        updateCalibrationSamples();
        return;
    }
    if (!validProjection(projection_)) return;
    const std::size_t expectedCount = calibrationMode_->currentIndex() == 1
        ? static_cast<std::size_t>(calibrationTarget_.ballCount()) : 2;
    auto next = frameEvaluated_.end();
    if (sequenceStoppedFrame_ && *sequenceStoppedFrame_ < frameEvaluated_.size()) {
        next = frameEvaluated_.begin() + static_cast<std::ptrdiff_t>(
            *sequenceStoppedFrame_);
    } else {
        sequenceStoppedFrame_.reset();
        for (auto frame = frameEvaluated_.begin(); frame != frameEvaluated_.end(); ++frame) {
            const auto frameIndex = static_cast<std::size_t>(frame - frameEvaluated_.begin());
            if (!*frame) {
                next = frame;
                break;
            }
            const auto detected = static_cast<std::size_t>(std::count_if(
                frameCandidates_[frameIndex].begin(), frameCandidates_[frameIndex].end(),
                [](const auto& candidate) { return candidate.edgeRefined != 0; }));
            if (expectedCount > 0 && detected < expectedCount) {
                sequenceStoppedFrame_ = frameIndex;
                next = frame;
                break;
            }
        }
    }
    if (next == frameEvaluated_.end()) {
        status_->setText(QStringLiteral("当前参数下整个序列均已检测，可运行几何标定。"));
        return;
    }
    detectingSequence_ = true;
    updateSequenceControls();
    if (sequenceStoppedFrame_ && *sequenceStoppedFrame_ < frameEvaluated_.size() &&
        static_cast<std::size_t>(next - frameEvaluated_.begin()) == *sequenceStoppedFrame_) {
        frameCandidates_[*sequenceStoppedFrame_].clear();
        frameEvaluated_[*sequenceStoppedFrame_] = false;
        sequenceStoppedFrame_.reset();
    }
    updateCalibrationSamples();
    const int nextFrame = static_cast<int>(next - frameEvaluated_.begin()) + 1;
    if (frame_->value() == nextFrame) updateFrame();
    else frame_->setValue(nextFrame);
}

void CalibPage::stopSequenceDetection() {
    detectingSequence_ = false;
    updateSequenceControls();
}

void CalibPage::updateSequenceControls() {
    const bool valid = validProjection(projection_);
    const bool multipleFrames = valid && projection_->depth() > 1 && !detectingSequence_;
    frame_->setEnabled(valid && !detectingSequence_);
    frameSlider_->setEnabled(multipleFrames);
    findChild<QPushButton*>(QStringLiteral("previousProjectionFrame"))->setEnabled(multipleFrames);
    findChild<QPushButton*>(QStringLiteral("nextProjectionFrame"))->setEnabled(multipleFrames);
    detectSequence_->setEnabled(valid);
    detectSequence_->setText(detectingSequence_ ? QStringLiteral("停止序列检测") : QStringLiteral("检测整个序列"));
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
    if (!calibrate_->isEnabled() || !validProjection(projection_)) return;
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
    calibrate_->setText(QStringLiteral("取消标定结果"));
    calibrate_->setEnabled(true);
    calibrationProgress_->show();
    calibrationProgress_->setValue(0);
    calibrationResultLabel_->setText(QStringLiteral("正在后台求解几何参数。可取消本次结果，当前计算会运行结束。"));

    auto computation = std::make_shared<CalibrationComputationResult>();
    computation->inputRevision = calibrationInputRevision_;
    computation->config = config;
    const CalibResult initialResult{};
    computation->result = initialResult;
    const bool multiBall = calibrationMode_->currentIndex() == 1;
    const auto target = calibrationTarget_;
    const auto samples = calibrationSamples_;
    const double ballDistance = ballDistance_->value();
    calibrationComputation_ = computation;
    activeCalibrationRevision_ = calibrationInputRevision_;
    auto* worker = QThread::create([computation, multiBall, target, samples, ballDistance] {
        if (computation->cancelled.load(std::memory_order_relaxed)) return;
        if (!multiBall) {
            computation->status = Calib_Run(&computation->config, ballDistance, samples.data(),
                                             samples.size(), &computation->result);
        } else {
            CalibMultiResult multiResult{};
            if (target.distanceBased) {
                computation->status = Calib_RunMultiDistances(&computation->config,
                    target.distancesMm.constData(), static_cast<std::uint32_t>(target.ballCount()),
                    target.distanceToleranceMm, samples.data(), samples.size(), &multiResult);
            } else {
                std::vector<CalibTargetPoint> points;
                for (const auto& point : target.points)
                    points.push_back({point.xMm, point.yMm, point.zMm});
                computation->status = Calib_RunMulti(&computation->config, points.data(), points.size(),
                                                     samples.data(), samples.size(), &multiResult);
            }
            auto& result = computation->result;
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
        if (computation->status != CALIB_SUCCESS)
            computation->error = QString::fromUtf8(Calib_GetLastError());
    });
    worker->setParent(this);
    connect(worker, &QThread::finished, this,
        [this, workerGuard = QPointer<QThread>(worker), computation] {
            if (!workerGuard) return;
            finishCalibration(workerGuard.data(), computation);
            workerGuard->deleteLater();
        }, Qt::QueuedConnection);
    calibrationWorker_ = worker;
    worker->start();
}

void CalibPage::finishCalibration(
    QThread* worker, const std::shared_ptr<CalibrationComputationResult>& computation) {
    if (calibrationWorker_ != worker) return;
    calibrationWorker_ = nullptr;
    calibrationComputation_.reset();
    calibrationProgress_->hide();
    calibrate_->setText(QStringLiteral("运行几何标定"));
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
    for (std::size_t frameIndex = 0; frameIndex < frameCandidates_.size(); ++frameIndex) {
        if (!frameEvaluated_[frameIndex]) continue;
        const auto detected = static_cast<std::size_t>(std::count_if(
            frameCandidates_[frameIndex].begin(), frameCandidates_[frameIndex].end(),
            [](const auto& candidate) { return candidate.edgeRefined != 0; }));
        const auto expected = calibrationMode_->currentIndex() == 1
            ? static_cast<std::size_t>(calibrationTarget_.ballCount()) : 2;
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
}

void CalibPage::applyCalibrationResult() {
    if (hasCalibrationResult_) Q_EMIT applyGeometryRequested(calibrationResult_, calibrationConfig_);
}
