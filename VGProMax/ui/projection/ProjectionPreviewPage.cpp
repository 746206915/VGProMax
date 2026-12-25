#include "ProjectionPreviewPage.h"

#include "../../app/StartupLog.h"
#include "../mpr/MprCanvas.h"
#include "../widgets/FluentControlsStyle.h"
#include "../widgets/WheelNeutralEditors.h"

#include <QHBoxLayout>
#include <QFileInfo>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include <cstring>
#include <cmath>
#include <functional>
#include <limits>
#include <utility>

namespace vg::ui {
namespace {

template <typename T>
void copyProjectionAsFloat(const char* source, imaging::SliceBuffer& slice) {
    const std::size_t count = slice.byteSize() / sizeof(float);
    for (std::size_t pixel = 0; pixel < count; ++pixel) {
        T scalar;
        std::memcpy(&scalar, source + pixel * sizeof(T), sizeof(T));
        const float value = static_cast<float>(scalar);
        std::memcpy(slice.data() + pixel * sizeof(value), &value, sizeof(value));
    }
}

bool makeProjectionSlice(const app::AppProjectionInput& projection, std::size_t frameIndex,
                         imaging::SliceBuffer& slice) {
    const auto frame = projection.frame(frameIndex);
    if (frame.empty()) return false;
    const auto outputType = projection.type() == RawScalarType::UInt16
        ? RawScalarType::UInt16 : RawScalarType::Float32;
    if (!slice.Reset(projection.width(), projection.height(), outputType)) return false;
    const char* source = frame.data();
    switch (projection.type()) {
    case RawScalarType::UInt16:
    case RawScalarType::Float32: std::memcpy(slice.data(), source, frame.size()); break;
    case RawScalarType::Float16: {
        const auto count = frame.size() / sizeof(std::uint16_t);
        for (std::size_t pixel = 0; pixel < count; ++pixel) {
            std::uint16_t bits;
            float value;
            std::memcpy(&bits, source + pixel * sizeof(bits), sizeof(bits));
            value = imaging::Float16ToFloat(bits);
            std::memcpy(slice.data() + pixel * sizeof(value), &value, sizeof(value));
        }
        break;
    }
    case RawScalarType::UInt8: copyProjectionAsFloat<std::uint8_t>(source, slice); break;
    case RawScalarType::Int8: copyProjectionAsFloat<std::int8_t>(source, slice); break;
    case RawScalarType::Int16: copyProjectionAsFloat<std::int16_t>(source, slice); break;
    case RawScalarType::UInt32:
    case RawScalarType::Int32:
        return false;
    }
    return true;
}

} // namespace

ProjectionPreviewPage::ProjectionPreviewPage(QVulkanInstance* instance, QStatusBar& statusBar, QWidget* parent)
    : QWidget(parent), statusBar_(statusBar) {
    setProperty("vgFluentRole", QStringLiteral("page"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(16);
    auto* commands = new QWidget(this);
    commands->setObjectName(QStringLiteral("projectionFrameCommands"));
    commands->setProperty("vgFluentRole", QStringLiteral("command"));
    commands->setStyleSheet(QStringLiteral("#projectionFrameCommands { border-bottom: none; }"));
    auto* frameControls = new QHBoxLayout(commands);
    frameControls->setContentsMargins(0, 0, 0, 0);
    frameControls->setSpacing(8);
    auto* zoomOut = new QToolButton(commands);
    zoomOut->setText(QStringLiteral("−"));
    zoomOut->setFixedWidth(38);
    zoomOut->setAccessibleName(QStringLiteral("缩小投影预览"));
    auto* zoomIn = new QToolButton(commands);
    zoomIn->setText(QStringLiteral("+"));
    zoomIn->setFixedWidth(38);
    zoomIn->setAccessibleName(QStringLiteral("放大投影预览"));
    auto* resetZoom = new QPushButton(QStringLiteral("适合窗口"), commands);
    resetZoom->setAccessibleName(QStringLiteral("重置投影预览缩放"));
    zoomLevel_ = new QLabel(QStringLiteral("100%"), commands);
    zoomLevel_->setObjectName(QStringLiteral("projectionZoomLevel"));
    previousFrame_ = new QToolButton(commands);
    previousFrame_->setObjectName(QStringLiteral("previousProjectionFrame"));
    previousFrame_->setProperty("vgFluentRole", QStringLiteral("nav"));
    previousFrame_->setAccessibleName(QStringLiteral("上一帧"));
    previousFrame_->setToolTip(QStringLiteral("上一帧"));
    fluent_detail::setLineIcon(*previousFrame_, QStringLiteral("angle-left"));
    previousFrame_->setIconSize(QSize(18, 18));
    previousFrame_->setAutoRaise(true);
    frame_ = new ParameterSpinBox(commands);
    frame_->setObjectName(QStringLiteral("projectionFrame"));
    frame_->setAccessibleName(QStringLiteral("投影帧"));
    frame_->setToolTip(QStringLiteral("输入要预览的投影帧号"));
    frame_->setRange(1, 1);
    frame_->setEnabled(false);
    frame_->setKeyboardTracking(false);
    frame_->setFixedWidth(78);
    frameCount_ = inputUnitLabel({});
    frameCount_->hide();
    nextFrame_ = new QToolButton(commands);
    nextFrame_->setObjectName(QStringLiteral("nextProjectionFrame"));
    nextFrame_->setProperty("vgFluentRole", QStringLiteral("nav"));
    nextFrame_->setAccessibleName(QStringLiteral("下一帧"));
    nextFrame_->setToolTip(QStringLiteral("下一帧"));
    fluent_detail::setLineIcon(*nextFrame_, QStringLiteral("angle-right"));
    nextFrame_->setIconSize(QSize(18, 18));
    nextFrame_->setAutoRaise(true);
    frameSlider_ = new NoWheelSlider(commands);
    frameSlider_->setObjectName(QStringLiteral("projectionFrameSlider"));
    frameSlider_->setAccessibleName(QStringLiteral("投影帧位置"));
    frameSlider_->setToolTip(QStringLiteral("拖动切换投影帧"));
    frameSlider_->setRange(1, 1);
    frameSlider_->setEnabled(false);
    frameSlider_->setTracking(false);
    frameSlider_->setMinimumWidth(180);
    info_ = new QLabel(commands);
    info_->setProperty("vgFluentRole", QStringLiteral("caption"));
    info_->setWordWrap(true);
    info_->hide();
    error_ = new QLabel(this);
    error_->setWordWrap(true);
    error_->hide();
    frameControls->addWidget(zoomOut);
    frameControls->addWidget(zoomIn);
    frameControls->addWidget(resetZoom);
    frameControls->addWidget(zoomLevel_);
    frameControls->addSpacing(8);
    frameControls->addWidget(previousFrame_);
    frameControls->addWidget(frameSlider_, 1);
    frameControls->addWidget(new QLabel(QStringLiteral("帧"), commands));
    frameControls->addWidget(frame_);
    frameControls->addWidget(frameCount_);
    frameControls->addWidget(nextFrame_);
    frameControls->addSpacing(8);
    frameControls->addWidget(info_);
    layout->addWidget(commands);
    layout->addWidget(error_);

    canvas_ = new MprCanvas(QColor(QString::fromLatin1(fluent_detail::canvasAccent)), instance);
    canvas_->setObjectName(QStringLiteral("projectionCanvas"));
    canvas_->setDisplayPlane(MprCanvas::DisplayPlane::XY);
    canvas_->setWheelZoomEnabled(true);
    canvas_->setTitle(QStringLiteral("投影预览"));
    auto* surface = QWidget::createWindowContainer(canvas_, this);
    surface->setObjectName(QStringLiteral("projectionCanvasSurface"));
    surface->setAccessibleName(QStringLiteral("投影预览画布"));
    surface->setToolTip(QStringLiteral("滚轮缩放，左键拖动画布"));
    surface->setMinimumSize(230, 140);
    layout->addWidget(surface, 1);

    connect(frame_, &QSpinBox::valueChanged, this, &ProjectionPreviewPage::changeFrame);
    connect(frameSlider_, &QSlider::valueChanged, frame_, &QSpinBox::setValue);
    connect(previousFrame_, &QToolButton::clicked, this, [this] {
        frame_->setValue(frame_->value() - 1);
    });
    connect(nextFrame_, &QToolButton::clicked, this, [this] {
        frame_->setValue(frame_->value() + 1);
    });
    connect(zoomOut, &QToolButton::clicked, this, [this] { canvas_->zoomBy(1.0 / 1.2); });
    connect(zoomIn, &QToolButton::clicked, this, [this] { canvas_->zoomBy(1.2); });
    connect(resetZoom, &QPushButton::clicked, canvas_, &MprCanvas::resetZoomToFit);
    canvas_->onZoomChanged = [this](double) { updateZoomLevel(); };
    canvas_->setVulkanFailureHandler(std::bind_front(&ProjectionPreviewPage::showRendererError, this));
}

void ProjectionPreviewPage::updateZoomLevel() {
    if (zoomLevel_) zoomLevel_->setText(QStringLiteral("%1%").arg(
        static_cast<int>(std::lround(canvas_->zoomFactor() * 100.0))));
}

ProjectionPreviewPage::~ProjectionPreviewPage() {
    canvas_->setVulkanFailureHandler({});
}

bool ProjectionPreviewPage::setProjection(app::AppProjectionInput::Ptr projection, QString& error) {
    imaging::SliceBuffer firstFrame;
    if (!projection || projection->depth() > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        !makeProjectionSlice(*projection, 0, firstFrame)) {
        error = QStringLiteral("无法准备新投影的首帧预览。");
        return false;
    }

    projection_ = projection;
    const auto depth = projection_->depth();
    {
        const QSignalBlocker blocker(frame_);
        frame_->setRange(1, static_cast<int>(depth));
        frame_->setValue(1);
    }
    {
        const QSignalBlocker blocker(frameSlider_);
        frameSlider_->setRange(1, static_cast<int>(depth));
        frameSlider_->setValue(1);
    }
    frameCount_->setText(QStringLiteral("/ %1").arg(depth));
    frameCount_->show();
    frame_->setEnabled(true);
    frameSlider_->setEnabled(depth > 1);
    previousFrame_->setEnabled(depth > 1);
    nextFrame_->setEnabled(depth > 1);
    info_->setText(QStringLiteral("%1 × %2 · %3 · %4 MiB")
        .arg(projection_->width()).arg(projection_->height()).arg(RawScalarTypeName(projection_->type()))
        .arg(projection_->bytes().size() / (1024 * 1024)));
    info_->show();
    error_->clear();
    error_->hide();
    canvas_->setSlice(std::move(firstFrame), projection_->pixelSpacingX(), projection_->pixelSpacingY());
    return true;
}

void ProjectionPreviewPage::releaseProjection() {
    projection_ = nullptr;
    canvas_->setSlice({});
    {
        const QSignalBlocker frameBlocker(frame_);
        frame_->setRange(1, 1);
        frame_->setValue(1);
    }
    {
        const QSignalBlocker sliderBlocker(frameSlider_);
        frameSlider_->setRange(1, 1);
        frameSlider_->setValue(1);
    }
    frameCount_->clear();
    frameCount_->hide();
    info_->clear();
    info_->hide();
    frame_->setEnabled(false);
    frameSlider_->setEnabled(false);
    previousFrame_->setEnabled(false);
    nextFrame_->setEnabled(false);
}

MprCanvas& ProjectionPreviewPage::canvas() const noexcept {
    return *canvas_;
}

QSpinBox& ProjectionPreviewPage::frameEditor() const noexcept {
    return *frame_;
}

QString ProjectionPreviewPage::sourceDirectory() const {
    if (!projection_ || projection_->sourcePath().isEmpty()) return {};
    return QFileInfo(projection_->sourcePath()).absolutePath();
}

void ProjectionPreviewPage::changeFrame(int frameNumber) {
    {
        const QSignalBlocker blocker(frameSlider_);
        frameSlider_->setValue(frameNumber);
    }
    imaging::SliceBuffer slice;
    if (!projection_ || !makeProjectionSlice(*projection_, static_cast<std::size_t>(frameNumber - 1), slice)) {
        statusBar_.showMessage(QStringLiteral("无法准备第 %1 帧投影预览。").arg(frameNumber), 5000);
        canvas_->setSlice({});
        return;
    }
    canvas_->setSlice(std::move(slice), projection_->pixelSpacingX(), projection_->pixelSpacingY());
}

void ProjectionPreviewPage::showRendererError(const QString& reason) {
    startup::event(startup::Level::Error, "error.vulkan.projection-preview");
    QString message = QStringLiteral("Vulkan 投影预览失败：%1").arg(reason);
    if (const auto* notice = startup::locationNotice(); *notice)
        message += QStringLiteral("\n\n") + QString::fromWCharArray(notice);
    error_->setText(message);
    error_->show();
}

} // namespace vg::ui
