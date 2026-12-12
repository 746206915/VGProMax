#include "CalibPage.h"
#include "BallAnnotationDialog.h"
#include "../widgets/FluentControlsStyle.h"

#include "../widgets/WheelNeutralEditors.h"
#include "../../app/AppProjectionInput.h"

#include <QComboBox>
#include <QApplication>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSaveFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QMessageBox>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {
QDoubleSpinBox* makeDouble(double minimum, double maximum, int decimals, double value, QWidget* parent) {
    auto* box = new vg::ui::ParameterDoubleSpinBox(parent);
    box->setRange(minimum, maximum);
    box->setDecimals(decimals);
    box->setValue(value);
    box->setKeyboardTracking(false);
    return box;
}

QLabel* label(const QString& text, QWidget* parent) {
    auto* value = new QLabel(text, parent);
    value->setProperty("vgFluentRole", QStringLiteral("caption"));
    value->setWordWrap(true);
    return value;
}
}

class ProjectionCanvas final : public QWidget {
public:
    explicit ProjectionCanvas(QWidget* parent = nullptr) : QWidget(parent) {
        setObjectName(QStringLiteral("calibrationProjectionCanvas"));
        setMinimumSize(420, 320);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
    }

    void setFrame(QImage image, int width, int height, const std::vector<CalibCenterSample>& samples,
                  uint32_t frame, bool topBall, std::function<void(double, double)> onClick) {
        image_ = std::move(image);
        imageWidth_ = width;
        imageHeight_ = height;
        samples_ = &samples;
        frame_ = frame;
        topBall_ = topBall;
        onCenterChanged = std::move(onClick);
        setProperty("calibrationPreviewImageFormat", static_cast<int>(image_.format()));
        update();
    }

    double zoom() const noexcept { return zoom_; }

    void zoomAt(double factor, QPointF anchor) {
        if (image_.isNull()) return;
        const QRectF oldImageRect = imageRect_;
        if (oldImageRect.isEmpty()) {
            update();
            return;
        }
        const QPointF sourceFraction((anchor.x() - oldImageRect.left()) / oldImageRect.width(),
                                     (anchor.y() - oldImageRect.top()) / oldImageRect.height());
        const double nextZoom = std::clamp(zoom_ * factor, 1.0, 12.0);
        if (nextZoom == zoom_) return;
        zoom_ = nextZoom;

        const QSizeF base = image_.size().scaled(size(), Qt::KeepAspectRatio);
        const QSizeF scaled(base.width() * zoom_, base.height() * zoom_);
        const QPointF baseTopLeft((width() - scaled.width()) / 2.0,
                                  (height() - scaled.height()) / 2.0);
        panOffset_ = anchor - baseTopLeft - QPointF(sourceFraction.x() * scaled.width(),
                                                    sourceFraction.y() * scaled.height());
        update();
        if (onZoomChanged) onZoomChanged(zoom_);
    }

    void zoomBy(double factor) {
        if (image_.isNull()) return;
        const double nextZoom = std::clamp(zoom_ * factor, 1.0, 12.0);
        if (nextZoom == zoom_) return;
        zoom_ = nextZoom;
        update();
        if (onZoomChanged) onZoomChanged(zoom_);
    }

    void fitToWindow() {
        zoom_ = 1.0;
        panOffset_ = {};
        update();
        if (onZoomChanged) onZoomChanged(zoom_);
    }

    std::function<void(double)> onZoomChanged;
    std::function<void(double, double)> onCenterChanged;

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(QStringLiteral("#101722")));
        if (image_.isNull()) {
            painter.setPen(QColor(QStringLiteral("#a9b7c9")));
            painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("加载 UInt16 投影后可在图像上依次点击球心"));
            return;
        }
        const QSizeF fitted = image_.size().scaled(size(), Qt::KeepAspectRatio);
        const QSizeF scaled(fitted.width() * zoom_, fitted.height() * zoom_);
        imageRect_ = QRectF((width() - scaled.width()) / 2.0 + panOffset_.x(),
                            (height() - scaled.height()) / 2.0 + panOffset_.y(),
                            scaled.width(), scaled.height());
        painter.drawImage(imageRect_, image_);
        if (samples_ && imageWidth_ > 0 && imageHeight_ > 0) {
            for (const auto& sample : *samples_) {
                if (sample.frameIndex != frame_) continue;
                const QPointF point(imageRect_.left() + (sample.centerXpx + 0.5) * imageRect_.width() / imageWidth_,
                                    imageRect_.top() + (sample.centerYpx + 0.5) * imageRect_.height() / imageHeight_);
                painter.setPen(QPen(sample.ballIndex == 0 ? QColor(QStringLiteral("#ff6f6f"))
                                                            : QColor(QStringLiteral("#66d9a5")), 2));
                painter.drawEllipse(point, 8, 8);
                painter.drawLine(point + QPointF(-12, 0), point + QPointF(12, 0));
                painter.drawLine(point + QPointF(0, -12), point + QPointF(0, 12));
            }
        }
        if (hasHoverPosition_ && imageRect_.contains(hoverPosition_)) {
            const QPointF point = hoverPosition_;
            painter.setPen(QPen(QColor(QStringLiteral("#ffffff")), 1));
            painter.drawLine(QPointF(imageRect_.left(), point.y()), QPointF(imageRect_.right(), point.y()));
            painter.drawLine(QPointF(point.x(), imageRect_.top()), QPointF(point.x(), imageRect_.bottom()));
        }
        painter.setPen(QColor(QStringLiteral("#c8d2df")));
        const QString coordinates = hasHoverPosition_ && imageRect_.contains(hoverPosition_)
            ? QStringLiteral("　X %1　Y %2 px")
                .arg((hoverPosition_.x() - imageRect_.left()) * imageWidth_ / imageRect_.width() - 0.5, 0, 'f', 2)
                .arg((hoverPosition_.y() - imageRect_.top()) * imageHeight_ / imageRect_.height() - 0.5, 0, 'f', 2)
            : QString{};
        painter.drawText(12, 24, QStringLiteral("点选：%1　缩放 %2%　滚轮放大　中键拖动　方向键微调")
            .arg(topBall_ ? QStringLiteral("上球") : QStringLiteral("下球"))
            .arg(static_cast<int>(std::lround(zoom_ * 100.0))) + coordinates);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::MiddleButton && !image_.isNull()) {
            panning_ = true;
            lastPanPosition_ = event->position();
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (event->button() != Qt::LeftButton || image_.isNull() || !imageRect_.contains(event->position())) return;
        setFocus(Qt::MouseFocusReason);
        const double x = (event->position().x() - imageRect_.left()) * imageWidth_ / imageRect_.width() - 0.5;
        const double y = (event->position().y() - imageRect_.top()) * imageHeight_ / imageRect_.height() - 0.5;
        if (onCenterChanged) onCenterChanged(std::clamp(x, 0.0, static_cast<double>(imageWidth_ - 1)),
                                             std::clamp(y, 0.0, static_cast<double>(imageHeight_ - 1)));
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (panning_) {
            panOffset_ += event->position() - lastPanPosition_;
            lastPanPosition_ = event->position();
        } else {
            hoverPosition_ = event->position();
            hasHoverPosition_ = true;
        }
        update();
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (!panning_ || event->button() != Qt::MiddleButton) return;
        panning_ = false;
        unsetCursor();
    }

    void leaveEvent(QEvent* event) override {
        hasHoverPosition_ = false;
        update();
        QWidget::leaveEvent(event);
    }

    void keyPressEvent(QKeyEvent* event) override {
        if (image_.isNull() || !samples_ || !onCenterChanged) {
            QWidget::keyPressEvent(event);
            return;
        }
        const double increment = event->modifiers().testFlag(Qt::ShiftModifier) ? 0.1 : 1.0;
        double deltaX = 0.0;
        double deltaY = 0.0;
        switch (event->key()) {
        case Qt::Key_Left: deltaX = -increment; break;
        case Qt::Key_Right: deltaX = increment; break;
        case Qt::Key_Up: deltaY = -increment; break;
        case Qt::Key_Down: deltaY = increment; break;
        default:
            QWidget::keyPressEvent(event);
            return;
        }
        const auto selectedBall = topBall_ ? 0u : 1u;
        const auto sample = std::find_if(samples_->begin(), samples_->end(), [this, selectedBall](const auto& candidate) {
            return candidate.frameIndex == frame_ && candidate.ballIndex == selectedBall;
        });
        if (sample == samples_->end()) {
            QWidget::keyPressEvent(event);
            return;
        }
        onCenterChanged(std::clamp(sample->centerXpx + deltaX, 0.0, static_cast<double>(imageWidth_ - 1)),
                        std::clamp(sample->centerYpx + deltaY, 0.0, static_cast<double>(imageHeight_ - 1)));
        event->accept();
    }

    void wheelEvent(QWheelEvent* event) override {
        if (image_.isNull() || event->angleDelta().y() == 0) {
            event->ignore();
            return;
        }
        if (imageRect_.contains(event->position()))
            zoomAt(event->angleDelta().y() > 0 ? 1.2 : 1.0 / 1.2, event->position());
        else
            zoomBy(event->angleDelta().y() > 0 ? 1.2 : 1.0 / 1.2);
        event->accept();
    }

private:
    QImage image_;
    QRectF imageRect_;
    const std::vector<CalibCenterSample>* samples_ = nullptr;
    int imageWidth_ = 0;
    int imageHeight_ = 0;
    uint32_t frame_ = 0;
    bool topBall_ = true;
    double zoom_ = 1.0;
    QPointF panOffset_;
    QPointF lastPanPosition_;
    QPointF hoverPosition_;
    bool panning_ = false;
    bool hasHoverPosition_ = false;
};

CalibPage::CalibPage(QWidget* parent) : QWidget(parent) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 12, 16, 12);
    auto* title = label(QStringLiteral("双球几何标定"), this);
    title->setProperty("vgFluentRole", QStringLiteral("title"));
    root->addWidget(title);
    root->addWidget(label(QStringLiteral("加载 UInt16 投影后，选上球或下球，再在放大图像上点击球心。滚轮放大，按住中键拖动画面，使用适合窗口恢复全图。重叠帧可以跳过。每颗球至少标注 8 帧，尽量分散到整圈。"), this));

    auto* frameControls = new QWidget(this);
    frameControls->setObjectName(QStringLiteral("calibrationFrameControls"));
    frameControls->setProperty("vgFluentRole", QStringLiteral("command"));
    auto* frameLayout = new QHBoxLayout(frameControls);
    frameLayout->setContentsMargins(10, 5, 10, 5);
    frameLayout->setSpacing(6);
    auto* frameLabel = label(QStringLiteral("投影帧"), frameControls);
    previousFrame_ = new QToolButton(frameControls);
    previousFrame_->setObjectName(QStringLiteral("previousCalibrationFrame"));
    previousFrame_->setProperty("vgFluentRole", QStringLiteral("nav"));
    previousFrame_->setAccessibleName(QStringLiteral("上一帧"));
    previousFrame_->setToolTip(QStringLiteral("上一帧"));
    vg::ui::fluent_detail::setFontAwesomeIcon(*previousFrame_, QStringLiteral("angle-left"));
    previousFrame_->setIconSize(QSize(18, 18));
    previousFrame_->setAutoRaise(true);
    frame_ = new vg::ui::ParameterSpinBox(frameControls);
    frame_->setObjectName(QStringLiteral("calibrationFrame"));
    frame_->setAccessibleName(QStringLiteral("标定投影帧"));
    frame_->setToolTip(QStringLiteral("输入要标注的投影帧号"));
    frame_->setRange(1, 1);
    frame_->setEnabled(false);
    frame_->setKeyboardTracking(false);
    frame_->setFixedWidth(78);
    frameLabel->setBuddy(frame_);
    frameCount_ = new QLabel(frameControls);
    frameCount_->setObjectName(QStringLiteral("calibrationFrameCount"));
    frameCount_->setProperty("vgFluentRole", QStringLiteral("caption"));
    frameCount_->setAccessibleName(QStringLiteral("投影总帧数"));
    frameCount_->hide();
    nextFrame_ = new QToolButton(frameControls);
    nextFrame_->setObjectName(QStringLiteral("nextCalibrationFrame"));
    nextFrame_->setProperty("vgFluentRole", QStringLiteral("nav"));
    nextFrame_->setAccessibleName(QStringLiteral("下一帧"));
    nextFrame_->setToolTip(QStringLiteral("下一帧"));
    vg::ui::fluent_detail::setFontAwesomeIcon(*nextFrame_, QStringLiteral("angle-right"));
    nextFrame_->setIconSize(QSize(18, 18));
    nextFrame_->setAutoRaise(true);
    frameSlider_ = new QSlider(Qt::Horizontal, frameControls);
    frameSlider_->setObjectName(QStringLiteral("calibrationFrameSlider"));
    frameSlider_->setAccessibleName(QStringLiteral("标定投影帧位置"));
    frameSlider_->setToolTip(QStringLiteral("拖动切换标定投影帧"));
    frameSlider_->setRange(1, 1);
    frameSlider_->setEnabled(false);
    frameSlider_->setTracking(false);
    frameSlider_->setMinimumWidth(180);
    frameLayout->addWidget(frameLabel);
    frameLayout->addWidget(frame_);
    frameLayout->addWidget(frameCount_);
    frameLayout->addSpacing(12);
    frameLayout->addWidget(previousFrame_);
    frameLayout->addWidget(frameSlider_, 1);
    frameLayout->addWidget(nextFrame_);
    root->addWidget(frameControls);

    auto* body = new QHBoxLayout;
    canvas_ = new ProjectionCanvas(this);
    body->addWidget(canvas_, 1);
    auto* settings = new QWidget(this);
    settings->setMaximumWidth(340);
    auto* settingsLayout = new QVBoxLayout(settings);
    annotate_ = new QPushButton(QStringLiteral("球内 / 背景点标注…"), settings);
    vg::ui::fluent_detail::setFontAwesomeIcon(*annotate_, QStringLiteral("edit"));
    annotate_->setToolTip(QStringLiteral("打开 UInt16 球点标注与实时分割工具；保留原双球标定流程。"));
    settingsLayout->addWidget(annotate_);
    auto* form = new QFormLayout;
    pixelX_ = makeDouble(0.0001, 100.0, 5, 0.139, settings);
    pixelY_ = makeDouble(0.0001, 100.0, 5, 0.139, settings);
    distance_ = makeDouble(0.001, 10000.0, 4, 5.3839, settings);
    angle_ = makeDouble(0.001, 3600.0, 3, 360.0, settings);
    direction_ = new vg::ui::ParameterComboBox(settings);
    direction_->addItems({QStringLiteral("顺时针"), QStringLiteral("逆时针")});
    form->addRow(QStringLiteral("X 像元间距（mm）"), pixelX_);
    form->addRow(QStringLiteral("Y 像元间距（mm）"), pixelY_);
    form->addRow(QStringLiteral("两球中心距（mm）"), distance_);
    form->addRow(QStringLiteral("扫描角度范围（°）"), angle_);
    form->addRow(QStringLiteral("旋转方向"), direction_);
    settingsLayout->addLayout(form);
    auto* ballRow = new QHBoxLayout;
    topBall_ = new QRadioButton(QStringLiteral("上球"), settings);
    topBall_->setObjectName(QStringLiteral("calibrationTopBall"));
    auto* bottomBall = new QRadioButton(QStringLiteral("下球"), settings);
    bottomBall->setObjectName(QStringLiteral("calibrationBottomBall"));
    topBall_->setChecked(true);
    ballRow->addWidget(topBall_);
    ballRow->addWidget(bottomBall);
    settingsLayout->addLayout(ballRow);
    summary_ = label(QStringLiteral("尚未记录球心"), settings);
    summary_->setObjectName(QStringLiteral("calibrationSampleSummary"));
    settingsLayout->addWidget(summary_);
    run_ = new QPushButton(QStringLiteral("运行标定"), settings);
    run_->setObjectName(QStringLiteral("runCalibration"));
    vg::ui::fluent_detail::setFontAwesomeIcon(*run_, QStringLiteral("play-circle"));
    run_->setProperty("vgPrimaryAction", true);
    run_->setEnabled(false);
    run_->setToolTip(QStringLiteral("上球和下球各至少标注 8 帧，再运行标定。"));
    settingsLayout->addWidget(run_);
    export_ = new QPushButton(QStringLiteral("导出人工圆心标注…"), settings);
    vg::ui::fluent_detail::setFontAwesomeIcon(*export_, QStringLiteral("file-export"));
    export_->setEnabled(false);
    settingsLayout->addWidget(export_);
    result_ = label(QStringLiteral("标定结果将在此显示。"), settings);
    result_->setObjectName(QStringLiteral("calibrationResult"));
    result_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    settingsLayout->addWidget(result_);
    apply_ = new QPushButton(QStringLiteral("应用到重建参数"), settings);
    apply_->setObjectName(QStringLiteral("applyCalibrationGeometry"));
    apply_->setEnabled(false);
    settingsLayout->addWidget(apply_);
    settingsLayout->addStretch();
    body->addWidget(settings);
    root->addLayout(body, 1);

    auto* zoomControls = new QWidget(this);
    zoomControls->setObjectName(QStringLiteral("calibrationZoomControls"));
    auto* zoomLayout = new QHBoxLayout(zoomControls);
    zoomLayout->setContentsMargins(0, 0, 0, 0);
    auto* zoomOut = new QToolButton(zoomControls);
    zoomOut->setObjectName(QStringLiteral("calibrationZoomOut"));
    zoomOut->setText(QStringLiteral("−"));
    zoomOut->setAccessibleName(QStringLiteral("缩小标定图像"));
    auto* zoomIn = new QToolButton(zoomControls);
    zoomIn->setObjectName(QStringLiteral("calibrationZoomIn"));
    zoomIn->setText(QStringLiteral("+"));
    zoomIn->setAccessibleName(QStringLiteral("放大标定图像"));
    auto* zoomFit = new QPushButton(QStringLiteral("适合窗口"), zoomControls);
    zoomFit->setObjectName(QStringLiteral("calibrationZoomFit"));
    auto* zoomLevel = new QLabel(QStringLiteral("100%"), zoomControls);
    zoomLevel->setObjectName(QStringLiteral("calibrationZoomLevel"));
    zoomLevel->setMinimumWidth(50);
    zoomLevel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    zoomLayout->addWidget(new QLabel(QStringLiteral("球心定位"), zoomControls));
    zoomLayout->addWidget(zoomOut);
    zoomLayout->addWidget(zoomIn);
    zoomLayout->addWidget(zoomFit);
    zoomLayout->addWidget(zoomLevel);
    zoomLevel->setText(QStringLiteral("100%"));
    zoomLayout->addStretch();
    root->addWidget(zoomControls);
    canvas_->onZoomChanged = [zoomLevel](double zoom) {
        zoomLevel->setText(QStringLiteral("%1%").arg(static_cast<int>(std::lround(zoom * 100.0))));
    };
    connect(zoomOut, &QToolButton::clicked, this, [this] { canvas_->zoomBy(1.0 / 1.2); });
    connect(zoomIn, &QToolButton::clicked, this, [this] { canvas_->zoomBy(1.2); });
    connect(zoomFit, &QPushButton::clicked, canvas_, &ProjectionCanvas::fitToWindow);

    connect(frame_, &QSpinBox::valueChanged, this, [this] {
        updateFrame();
        updateSampleSummary();
    });
    connect(frameSlider_, &QSlider::valueChanged, this, [this](int value) {
        if (frameSlider_->isSliderDown()) frame_->setValue(value);
    });
    connect(frameSlider_, &QSlider::sliderReleased, this, [this] {
        if (frameSlider_->value() != frame_->value()) frame_->setValue(frameSlider_->value());
    });
    connect(previousFrame_, &QToolButton::clicked, this, [this] {
        frame_->setValue(frame_->value() - 1);
    });
    connect(nextFrame_, &QToolButton::clicked, this, [this] {
        frame_->setValue(frame_->value() + 1);
    });
    connect(topBall_, &QRadioButton::toggled, this, [this] { updateFrame(); });
    connect(bottomBall, &QRadioButton::toggled, this, [this] { updateFrame(); });
    connect(run_, &QPushButton::clicked, this, &CalibPage::runCalibration);
    connect(export_, &QPushButton::clicked, this, &CalibPage::exportAnnotations);
    connect(apply_, &QPushButton::clicked, this, [this] {
        if (hasResult_) Q_EMIT applyGeometryRequested(lastResult_);
    });
    connect(annotate_, &QPushButton::clicked, this, [this] {
        if (!annotationDialog_) annotationDialog_ = new BallAnnotationDialog(this);
        auto* dialog = static_cast<BallAnnotationDialog*>(annotationDialog_);
        dialog->setProjection(projection_);
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
    });
    canvas_->onCenterChanged = [this](double x, double y) { recordCenter(x, y); };
}

void CalibPage::setProjection(vg::app::AppProjectionInput::Ptr projection) {
    projection_ = std::move(projection);
    if (annotationDialog_)
        static_cast<BallAnnotationDialog*>(annotationDialog_)->setProjection(projection_);
    canvas_->fitToWindow();
    previewProjectionIdentity_ = nullptr;
    previewFrameIndex_ = std::numeric_limits<std::size_t>::max();
    previewImage_ = {};
    samples_.clear();
    hasResult_ = false;
    apply_->setEnabled(false);
    const auto pixels = projection_ ? projection_->uint16Pixels() : std::span<const std::uint16_t>{};
    const std::size_t framePixelCount = projection_
        ? static_cast<std::size_t>(projection_->width()) * projection_->height() : 0;
    const bool hasFrames = projection_ && framePixelCount > 0 && projection_->depth() > 0 &&
                           pixels.size() / framePixelCount >= projection_->depth();
    const bool usable = projection_ && projection_->type() == RawScalarType::UInt16 && hasFrames &&
                        projection_->width() <= static_cast<std::uint32_t>(std::numeric_limits<int>::max()) &&
                        projection_->height() <= static_cast<std::uint32_t>(std::numeric_limits<int>::max()) &&
                        projection_->depth() <= static_cast<std::uint32_t>(std::numeric_limits<int>::max());
    frame_->setEnabled(usable);
    {
        const QSignalBlocker blocker(frame_);
        frame_->setRange(1, usable ? static_cast<int>(projection_->depth()) : 1);
        frame_->setValue(1);
    }
    {
        const QSignalBlocker blocker(frameSlider_);
        frameSlider_->setRange(1, usable ? static_cast<int>(projection_->depth()) : 1);
        frameSlider_->setValue(1);
    }
    frameSlider_->setEnabled(usable && projection_->depth() > 1);
    previousFrame_->setEnabled(usable && projection_->depth() > 1);
    nextFrame_->setEnabled(usable && projection_->depth() > 1);
    if (usable) {
        frameCount_->setText(QStringLiteral("/ %1").arg(projection_->depth()));
        frameCount_->show();
    } else {
        frameCount_->clear();
        frameCount_->hide();
    }
    run_->setEnabled(false);
    export_->setEnabled(usable && !samples_.empty());
    if (projection_ && !usable)
        result_->setText(QStringLiteral("标定要求可寻址帧数范围内的 UInt16 投影。"));
    else
        result_->setText(usable ? QStringLiteral("在图像上按帧记录两颗球心。") : QStringLiteral("请先加载 UInt16 投影数据。"));
    updateFrame();
    updateSampleSummary();
}

void CalibPage::updateFrame() {
    {
        const QSignalBlocker blocker(frameSlider_);
        frameSlider_->setValue(frame_->value());
    }
    if (!projection_ || projection_->type() != RawScalarType::UInt16) {
        canvas_->setFrame({}, 0, 0, samples_, 0, topBall_->isChecked(), {});
        return;
    }
    const auto pixels = projection_->uint16Pixels();
    const std::size_t frameSize = static_cast<std::size_t>(projection_->width()) * projection_->height();
    const std::size_t frameIndex = static_cast<std::size_t>(frame_->value() - 1);
    if (pixels.empty() || frameSize == 0 || frameSize > pixels.size() ||
        projection_->depth() > pixels.size() / frameSize || frameIndex >= projection_->depth()) {
        canvas_->setFrame({}, 0, 0, samples_, 0, topBall_->isChecked(), {});
        return;
    }
    const auto framePixels = pixels.subspan(frameIndex * frameSize, frameSize);
    if (previewProjectionIdentity_ != projection_.get() || previewFrameIndex_ != frameIndex || previewImage_.isNull()) {
        const auto [minimum, maximum] = std::minmax_element(framePixels.begin(), framePixels.end());
        previewImage_ = QImage(static_cast<int>(projection_->width()), static_cast<int>(projection_->height()),
                               QImage::Format_Grayscale16);
        if (previewImage_.isNull()) {
            previewProjectionIdentity_ = nullptr;
            previewFrameIndex_ = std::numeric_limits<std::size_t>::max();
            canvas_->setFrame({}, 0, 0, samples_, 0, topBall_->isChecked(), {});
            result_->setText(QStringLiteral("无法为当前 UInt16 帧分配显示图像。"));
            return;
        }
        const double scale = *maximum > *minimum ? 65535.0 / (*maximum - *minimum) : 0.0;
        for (uint32_t y = 0; y < projection_->height(); ++y) {
            auto* row = reinterpret_cast<std::uint16_t*>(previewImage_.scanLine(static_cast<int>(y)));
            const auto* source = framePixels.data() + static_cast<std::size_t>(y) * projection_->width();
            for (uint32_t x = 0; x < projection_->width(); ++x)
                row[x] = static_cast<std::uint16_t>(std::lround(
                    std::clamp((source[x] - *minimum) * scale, 0.0, 65535.0)));
        }
        previewProjectionIdentity_ = projection_.get();
        previewFrameIndex_ = frameIndex;
    }
    canvas_->setFrame(previewImage_, static_cast<int>(projection_->width()), static_cast<int>(projection_->height()),
                      samples_, static_cast<uint32_t>(frameIndex), topBall_->isChecked(),
                      [this](double x, double y) { recordCenter(x, y); });
    canvas_->setFocusPolicy(Qt::StrongFocus);
}

void CalibPage::recordCenter(double x, double y) {
    if (!projection_) return;
    const uint32_t ball = topBall_->isChecked() ? 0u : 1u;
    const uint32_t frame = static_cast<uint32_t>(frame_->value() - 1);
    const auto it = std::find_if(samples_.begin(), samples_.end(), [frame, ball](const auto& sample) {
        return sample.frameIndex == frame && sample.ballIndex == ball;
    });
    const CalibCenterSample sample{frame, ball, x, y};
    if (it == samples_.end()) samples_.push_back(sample);
    else *it = sample;
    hasResult_ = false;
    apply_->setEnabled(false);
    canvas_->update();
    updateSampleSummary();
}

void CalibPage::updateSampleSummary() {
    std::array<unsigned, 2> counts{};
    for (const auto& sample : samples_) ++counts[sample.ballIndex];
    const uint32_t currentFrame = frame_->value() > 0 ? static_cast<uint32_t>(frame_->value() - 1) : 0;
    const auto top = std::find_if(samples_.begin(), samples_.end(), [currentFrame](const auto& sample) {
        return sample.frameIndex == currentFrame && sample.ballIndex == 0;
    });
    const auto bottom = std::find_if(samples_.begin(), samples_.end(), [currentFrame](const auto& sample) {
        return sample.frameIndex == currentFrame && sample.ballIndex == 1;
    });
    const QString topText = top == samples_.end()
        ? QStringLiteral("上球：未标注")
        : QStringLiteral("上球：X %1，Y %2 px").arg(top->centerXpx, 0, 'f', 2).arg(top->centerYpx, 0, 'f', 2);
    const QString bottomText = bottom == samples_.end()
        ? QStringLiteral("下球：未标注")
        : QStringLiteral("下球：X %1，Y %2 px").arg(bottom->centerXpx, 0, 'f', 2).arg(bottom->centerYpx, 0, 'f', 2);
    summary_->setText(QStringLiteral("当前帧 %1\n%2\n%3\n已标注帧数：上球 %4 / 8，下球 %5 / 8。")
                          .arg(currentFrame + 1).arg(topText).arg(bottomText).arg(counts[0]).arg(counts[1]));
    setSampleCoverageEnabled();
    export_->setEnabled(projection_ && !samples_.empty());
}

void CalibPage::setSampleCoverageEnabled() {
    const unsigned counts[2] = {
        static_cast<unsigned>(std::count_if(samples_.begin(), samples_.end(),
            [](const auto& sample) { return sample.ballIndex == 0; })),
        static_cast<unsigned>(std::count_if(samples_.begin(), samples_.end(),
            [](const auto& sample) { return sample.ballIndex == 1; }))
    };
    const bool ready = projection_ && counts[0] >= 8 && counts[1] >= 8;
    run_->setEnabled(ready);
    if (!projection_) return;
    if (ready) {
        run_->setToolTip(QStringLiteral("上球和下球均已记录至少 8 帧。检查角度覆盖与拟合残差后再应用结果。"));
    } else {
        run_->setToolTip(QStringLiteral("上球已标 %1 / 8 帧，下球已标 %2 / 8 帧。两颗球分别记录满 8 帧后才能运行标定。")
                             .arg(counts[0]).arg(counts[1]));
    }
}

void CalibPage::exportAnnotations() {
    if (!projection_ || samples_.empty()) return;
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("导出人工圆心标注"), QStringLiteral("two_ball_center_annotations.json"),
        QStringLiteral("JSON 文件 (*.json)"));
    if (path.isEmpty()) return;

    QJsonArray annotations;
    for (const auto& sample : samples_) {
        QJsonObject item;
        item.insert(QStringLiteral("frameIndex"), static_cast<qint64>(sample.frameIndex));
        item.insert(QStringLiteral("ballIndex"), static_cast<int>(sample.ballIndex));
        item.insert(QStringLiteral("centerXpx"), sample.centerXpx);
        item.insert(QStringLiteral("centerYpx"), sample.centerYpx);
        item.insert(QStringLiteral("labelSource"), QStringLiteral("manual_click"));
        annotations.append(item);
    }

    QJsonObject document;
    document.insert(QStringLiteral("version"), 1);
    document.insert(QStringLiteral("width"), static_cast<qint64>(projection_->width()));
    document.insert(QStringLiteral("height"), static_cast<qint64>(projection_->height()));
    document.insert(QStringLiteral("frameCount"), static_cast<qint64>(projection_->depth()));
    document.insert(QStringLiteral("pixelType"), QStringLiteral("UInt16"));
    document.insert(QStringLiteral("coordinates"), QStringLiteral("pixel centers, zero-based, subpixel"));
    document.insert(QStringLiteral("annotations"), annotations);

    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly) ||
        output.write(QJsonDocument(document).toJson(QJsonDocument::Indented)) < 0 || !output.commit()) {
        QMessageBox::warning(this, QStringLiteral("导出失败"),
                             QStringLiteral("无法写入人工标注文件。"));
        return;
    }
    result_->setText(QStringLiteral("已导出 %1 个人工圆心标注。帧号为原始投影零起始序号。")
                         .arg(samples_.size()));
}

void CalibPage::runCalibration() {
    if (!projection_) return;
    CalibConfig config{};
    config.PxSize = pixelX_->value();
    config.PySize = pixelY_->value();
    config.ImageWidth = projection_->width();
    config.ImageHeight = projection_->height();
    config.AngleExtent = angle_->value();
    config.ImageQuantity = projection_->depth();
    config.RotateDirection = direction_->currentIndex();
    CalibResult result{};
    const auto status = Calib_Run(&config, distance_->value(), samples_.data(), samples_.size(), &result);
    if (status != CALIB_SUCCESS) {
        hasResult_ = false;
        apply_->setEnabled(false);
        result_->setText(QStringLiteral("标定失败（%1）：%2")
            .arg(static_cast<int>(status)).arg(QString::fromUtf8(Calib_GetLastError())));
        return;
    }
    lastResult_ = result;
    hasResult_ = true;
    apply_->setEnabled(true);
    result_->setText(QStringLiteral("SDD  %1 mm\nSOD  %2 mm\n探测器偏移 H / V  %3 / %4 mm\n转轴旋转 X / Y  %5° / %6°\n转轴水平偏移  %7 mm\n像素 RMS  %8\n最大绝对残差  %9 px\n样本数  %10")
        .arg(result.SDD, 0, 'f', 3).arg(result.SOD, 0, 'f', 3)
        .arg(result.DetectorOffsetH, 0, 'f', 3).arg(result.DetectorOffsetV, 0, 'f', 3)
        .arg(result.AxisRotateX, 0, 'f', 4).arg(result.AxisRotateY, 0, 'f', 4)
        .arg(result.AxisOffsetH, 0, 'f', 3).arg(result.rmsPx, 0, 'f', 4)
        .arg(result.maxAbsResidualPx, 0, 'f', 4).arg(result.sampleCount));
}
