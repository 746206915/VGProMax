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
#include <utility>



namespace {

bool isCancelled(const std::atomic_bool& cancelled) {
    return cancelled.load(std::memory_order_relaxed);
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
        setFocusPolicy(Qt::StrongFocus);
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
    std::vector<BallDetectionCandidate> candidates_;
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
    auto* title = new QLabel(QStringLiteral("投影预览与球缘检测"), this);
    title->setProperty("vgFluentRole", QStringLiteral("title"));
    root->addWidget(title);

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
    content->setContentsMargins(0, 0, 0, 0);
    content->setSpacing(16);
    canvas_ = new CalibPreviewCanvas(this);
    canvas_->setObjectName(QStringLiteral("calibrationProjectionCanvas"));
    canvas_->setZoom(canvasZoom_);
    canvas_->onZoomChanged = [this](double zoom) { canvasZoom_ = zoom; };
    canvas_->setToolTip(QStringLiteral("滚轮缩放，拖动平移，双击复位。点击“框选 ROI”后左键拖动选择检测区域，Esc 取消。圆环显示拟合半径，十字显示球心。"));
    content->addWidget(canvas_, 1);

    auto* optionsPanel = new QWidget(this);
    optionsPanel->setObjectName(QStringLiteral("calibrationDetectionOptionsPanel"));
    optionsPanel->setProperty("vgFluentRole", QStringLiteral("card"));
    optionsPanel->setMinimumWidth(340);
    auto* optionsLayout = new QVBoxLayout(optionsPanel);
    optionsLayout->setContentsMargins(16, 16, 16, 16);
    optionsLayout->setSpacing(8);
    auto* optionsTitle = new QLabel(QStringLiteral("球缘检测参数"), optionsPanel);
    QFont optionsTitleFont = optionsTitle->font();
    optionsTitleFont.setBold(true);
    optionsTitle->setFont(optionsTitleFont);
    optionsLayout->addWidget(optionsTitle);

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
    minimumRadius_->setValue(55.0);
    parameterForm->addRow(QStringLiteral("最小半径（px）"), minimumRadius_);

    maximumRadius_ = makeWheelNeutralSpinBox<QDoubleSpinBox>(optionsPanel);
    maximumRadius_->setObjectName(QStringLiteral("ballDetectionMaxRadius"));
    maximumRadius_->setRange(33.0, 2000.0);
    maximumRadius_->setDecimals(1);
    maximumRadius_->setSingleStep(1.0);
    maximumRadius_->setKeyboardTracking(false);
    maximumRadius_->setValue(110.0);
    parameterForm->addRow(QStringLiteral("最大半径（px）"), maximumRadius_);

    maximumEdgeRms_ = makeWheelNeutralSpinBox<QDoubleSpinBox>(optionsPanel);
    maximumEdgeRms_->setObjectName(QStringLiteral("ballDetectionMaxEdgeRms"));
    maximumEdgeRms_->setRange(0.1, 10.0);
    maximumEdgeRms_->setDecimals(2);
    maximumEdgeRms_->setSingleStep(0.1);
    maximumEdgeRms_->setKeyboardTracking(false);
    maximumEdgeRms_->setValue(3.5);
    parameterForm->addRow(QStringLiteral("边缘误差上限（px）"), maximumEdgeRms_);

    maximumCandidates_ = makeWheelNeutralSpinBox<QSpinBox>(optionsPanel);
    maximumCandidates_->setObjectName(QStringLiteral("ballDetectionMaxCandidates"));
    maximumCandidates_->setRange(1, 256);
    maximumCandidates_->setKeyboardTracking(false);
    maximumCandidates_->setValue(32);
    parameterForm->addRow(QStringLiteral("候选上限"), maximumCandidates_);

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
    loadTarget_ = new QPushButton(QStringLiteral("加载球靶 JSON…"), optionsPanel);
    loadTarget_->setObjectName(QStringLiteral("loadCalibrationTargetJson"));
    optionsLayout->addWidget(loadTarget_);
    targetSummary_ = new QLabel(optionsPanel);
    targetSummary_->setObjectName(QStringLiteral("calibrationTargetSummary"));
    targetSummary_->setWordWrap(true);
    targetSummary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    optionsLayout->addWidget(targetSummary_);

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
    auto* optionsScroll = new QScrollArea(this);
    optionsScroll->setObjectName(QStringLiteral("calibrationOptionsScroll"));
    optionsScroll->setProperty("vgFluentRole", QStringLiteral("page"));
    optionsScroll->setWidgetResizable(true);
    optionsScroll->setFrameShape(QFrame::NoFrame);
    optionsScroll->viewport()->setAutoFillBackground(false);
    optionsScroll->setWidget(optionsPanel);
    optionsScroll->setMinimumWidth(370);
    optionsScroll->setMaximumWidth(430);
    content->addWidget(optionsScroll);
    root->addLayout(content, 1);

    auto* zoomControls = new QHBoxLayout;
    zoomControls->setContentsMargins(0, 0, 0, 0);
    zoomControls->setSpacing(8);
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
    zoomControls->addWidget(zoomOut);
    zoomControls->addWidget(zoomIn);
    zoomControls->addWidget(resetZoom);
    zoomControls->addWidget(zoomLevel);
    zoomControls->addStretch();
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
    const auto markDetectionOptionsDirty = [this] {
        detectionOptionsDirty_ = true;
        runCalibrationAfterSequence_ = false;
        ++calibrationInputRevision_;
        if (calibrationComputation_)
            calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
        calibrationReady_ = false;
        hasCalibrationResult_ = false;
        applyCalibration_->setEnabled(false);
        calibrationResultLabel_->setText(QStringLiteral("检测参数已修改，重新运行检测与标定后生效。"));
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
        updateDetectionOptions();
    };
    connect(minimumRadius_, &QDoubleSpinBox::editingFinished, this, [this] {
        maximumRadius_->setValue(std::max(maximumRadius_->value(), minimumRadius_->value() + 1.0));
    });
    connect(maximumRadius_, &QDoubleSpinBox::editingFinished, this, [this] {
        minimumRadius_->setValue(std::min(minimumRadius_->value(), maximumRadius_->value() - 1.0));
    });
    connect(minimumRadius_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [markDetectionOptionsDirty](double) { markDetectionOptionsDirty(); });
    connect(maximumRadius_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [markDetectionOptionsDirty](double) { markDetectionOptionsDirty(); });
    connect(maximumEdgeRms_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [markDetectionOptionsDirty](double) { markDetectionOptionsDirty(); });
    connect(maximumCandidates_, &QSpinBox::valueChanged, this,
            [markDetectionOptionsDirty](int) { markDetectionOptionsDirty(); });
    for (auto* editor : {roiLeft_, roiTop_, roiWidth_, roiHeight_}) {
        connect(editor, &QSpinBox::editingFinished, this, [this] {
            updateRoiControls(false);
        });
    }
    connect(roiLeft_, &QSpinBox::valueChanged, this, [this] { updateRoiControls(false); });
    connect(roiTop_, &QSpinBox::valueChanged, this, [this] { updateRoiControls(false); });
    connect(roiWidth_, &QSpinBox::valueChanged, this,
            [markDetectionOptionsDirty](int) { markDetectionOptionsDirty(); });
    connect(roiHeight_, &QSpinBox::valueChanged, this,
            [markDetectionOptionsDirty](int) { markDetectionOptionsDirty(); });
    connect(roiLeft_, &QSpinBox::valueChanged, this,
            [markDetectionOptionsDirty](int) { markDetectionOptionsDirty(); });
    connect(roiTop_, &QSpinBox::valueChanged, this,
            [markDetectionOptionsDirty](int) { markDetectionOptionsDirty(); });
    connect(resetRoi, &QPushButton::clicked, this, [this] {
        selectRoi_->setChecked(false);
        updateRoiControls(true);
        updateDetectionOptions();
    });
    connect(loadTarget_, &QPushButton::clicked, this, &CalibPage::loadCalibrationTarget);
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
        if (detectionOptionsDirty_) updateDetectionOptions();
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
    if (inferenceResult_) inferenceResult_->cancelled.store(true, std::memory_order_relaxed);
    if (inferenceWorker_) {
        inferenceWorker_->disconnect(this);
        inferenceWorker_->wait();
        delete inferenceWorker_;
    }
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
    detectionOptionsDirty_ = false;
    ++detectionOptionsRevision_;
    ++calibrationInputRevision_;
    if (calibrationComputation_)
        calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    candidates_.clear();
    clearDetectionCache();
    hasCalibrationResult_ = false;
    applyCalibration_->setEnabled(false);
    updateCalibrationSamples();
    updateFrame();
}

void CalibPage::updateFrame() {
    if (!validProjection(projection_)) {
        candidates_.clear();
        displayImage_ = {};
        displayWidth_ = 0;
        displayHeight_ = 0;
        frameCacheProjection_ = nullptr;
        canvas_->setContent({}, 0, 0, {}, {});
        status_->setText(QStringLiteral("请加载 UInt16 投影，最大尺寸须能由当前进程寻址。"));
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
            status_->setText(QStringLiteral("正在处理第 %1 帧…").arg(frame + 1));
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
    const auto detectionOptions = detectionOptions_;
    const auto generation = ++inferenceGeneration_;
    const bool displayMatchesFrame = !displayImage_.isNull() && displayFrame_ == frame &&
        displayWidth_ == result->width && displayHeight_ == result->height;
    if (displayMatchesFrame) result->image = displayImage_;
    inferenceResult_ = std::move(result);
    auto* resultPtr = inferenceResult_.get();
    auto* worker = QThread::create([resultPtr, projection, frame, detectionOptions, page = this, generation] {
        const auto cancel = [resultPtr] { return isCancelled(resultPtr->cancelled); };
        try {
            const auto pixels = projection->uint16Pixels();
            if (cancel()) return;
            const auto view = framePixels(projection, frame, pixels);
            if (view.empty()) return;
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
            if (resultPtr->detectCandidates) {
                resultPtr->progressPercent.store(400, std::memory_order_relaxed);
                resultPtr->candidates.resize(detectionOptions.maximumCandidates);
                std::size_t candidateCount = 0;
                std::array<char, 512> errorMessage{};
                const auto status = BallDetection_DetectUInt16(
                    view.data(), view.size(), resultPtr->width, resultPtr->height, &detectionOptions,
                    resultPtr->candidates.data(), resultPtr->candidates.size(), &candidateCount,
                    [](void* context) -> int32_t {
                        return isCancelled(static_cast<BallInferenceResult*>(context)->cancelled) ? 1 : 0;
                    },
                    [](float progress, void* context) {
                        static_cast<BallInferenceResult*>(context)->progressPercent.store(
                            400 + static_cast<int>(progress * 600.0f), std::memory_order_relaxed);
                    },
                    resultPtr, errorMessage.data(), errorMessage.size());
                if (status != BALL_DETECTION_SUCCESS) {
                    resultPtr->candidates.clear();
                    resultPtr->error = QString::fromUtf8(errorMessage.data());
                    return;
                }
                resultPtr->candidates.resize(candidateCount);
                if (cancel()) return;
            }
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
        if (frameCacheProjection_ == projection_ &&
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
            runCalibrationAfterSequence_ = false;
            stopSequenceDetection();
            updateCalibrationSamples();
            updateFrame();
            status_->setText(QStringLiteral("第 %1 帧仅检出 %2 个球，少检 %3 个，序列已暂停在本帧。调整参数后重新运行检测与标定。")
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
                runCalibrationAfterSequence_ = false;
                stopSequenceDetection();
                updateCalibrationSamples();
                frame_->setValue(static_cast<int>(index + 1));
                status_->setText(QStringLiteral("第 %1 帧少检，序列已暂停在本帧。调整参数后重新运行检测与标定。")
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
                    return left.y < right.y;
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
        calibrationReady_ = false;
        if (calibrationComputation_)
            calibrationComputation_->cancelled.store(true, std::memory_order_relaxed);
    }
    calibrationSamples_ = std::move(samples);
    calibrationReady_ = acceptedFrames >= 8 && validProjection(projection_) && !detectingSequence_ &&
        !detectionOptionsDirty_ &&
        evaluatedFrames == frameEvaluated_.size() && underDetectedFrames == 0 &&
        !sequenceStoppedFrame_.has_value();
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
        calibrationResultLabel_->setText(QStringLiteral("序列存在少检帧，请调整参数后重新运行检测与标定。"));
    } else if (changed || !hasCalibrationResult_) {
        hasCalibrationResult_ = false;
        applyCalibration_->setEnabled(false);
        calibrationResultLabel_->setText(multiBall
            ? QStringLiteral("加载球靶 JSON 后，按 Y 排序对应编号。多检时只使用排序前 N 个球心，至少需要 8 帧。")
            : QStringLiteral("双球标定取检测结果中 Y 最上和最下两个球心，至少需要 8 帧。"));
    }
    updatePrimaryAction();
}

void CalibPage::loadCalibrationTarget() {
    QFileDialog dialog(this, QStringLiteral("加载多球标定靶"));
    dialog.setObjectName(QStringLiteral("calibrationTargetFileDialog"));
    dialog.setFileMode(QFileDialog::ExistingFile);
    dialog.setNameFilter(QStringLiteral("JSON 文件 (*.json)"));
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
    selectRoi_->setEnabled(valid);
    if (reset || !valid) selectRoi_->setChecked(false);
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
        status_->setText(QStringLiteral("当前参数下整个序列均已检测。"));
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
    runCalibrationAfterSequence_ = false;
    updateSequenceControls();
}

void CalibPage::updateSequenceControls() {
    const bool valid = validProjection(projection_);
    const bool multipleFrames = valid && projection_->depth() > 1 && !detectingSequence_;
    frame_->setEnabled(valid && !detectingSequence_);
    frameSlider_->setEnabled(multipleFrames);
    findChild<QPushButton*>(QStringLiteral("previousProjectionFrame"))->setEnabled(multipleFrames);
    findChild<QPushButton*>(QStringLiteral("nextProjectionFrame"))->setEnabled(multipleFrames);
    updatePrimaryAction();
}

void CalibPage::updatePrimaryAction() {
    const bool valid = validProjection(projection_);
    calibrate_->setEnabled(valid && !calibrationWorker_);
    if (detectingSequence_) {
        calibrate_->setText(QStringLiteral("停止检测"));
    } else if (calibrationWorker_) {
        const bool cancelling = calibrationComputation_ &&
            calibrationComputation_->cancelled.load(std::memory_order_relaxed);
        calibrate_->setEnabled(!cancelling);
        calibrate_->setText(cancelling ? QStringLiteral("等待本次计算结束") : QStringLiteral("取消标定"));
    } else if (calibrationReady_ && !detectionOptionsDirty_) {
        calibrate_->setEnabled(true);
        calibrate_->setText(QStringLiteral("运行几何标定"));
    } else if (detectionOptionsDirty_) {
        calibrate_->setEnabled(valid);
        calibrate_->setText(QStringLiteral("应用参数、检测全序列并运行标定"));
    } else {
        calibrate_->setEnabled(valid);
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
        detectionOptionsDirty_) return;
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
    const auto samples = calibrationSamples_;
    const double ballDistance = ballDistance_->value();
    calibrationComputation_ = std::move(computation);
    auto* computationPtr = calibrationComputation_.get();
    activeCalibrationRevision_ = calibrationInputRevision_;
    auto* worker = QThread::create([computationPtr, multiBall, target, samples, ballDistance] {
        if (computationPtr->cancelled.load(std::memory_order_relaxed)) return;
        if (!multiBall) {
            computationPtr->status = Calib_Run(&computationPtr->config, ballDistance, samples.data(),
                                             samples.size(), &computationPtr->result);
        } else {
            CalibMultiResult multiResult{};
            if (target.distanceBased) {
                computationPtr->status = Calib_RunMultiDistances(&computationPtr->config,
                    target.distancesMm.constData(), static_cast<std::uint32_t>(target.ballCount()),
                    target.distanceToleranceMm, samples.data(), samples.size(), &multiResult);
            } else {
                std::vector<CalibTargetPoint> points;
                for (const auto& point : target.points)
                    points.push_back({point.xMm, point.yMm, point.zMm});
                computationPtr->status = Calib_RunMulti(&computationPtr->config, points.data(), points.size(),
                                                     samples.data(), samples.size(), &multiResult);
            }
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
