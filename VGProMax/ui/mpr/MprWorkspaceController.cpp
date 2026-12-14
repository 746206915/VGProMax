#include "MprWorkspaceController.h"

#include "../../app/AppSliceSession.h"
#include "../../app/StartupLog.h"
#include "../../recon/ReconPoseGeometry.h"
#include "../../recon/ReconTask.h"
#include "../reconstruction/ReconPanel.h"
#include "MprCanvasFit.h"
#include "../volume3d/Volume3DCanvas.h"
#include "../../imaging/MprTiffWriter.h"
#include "../../imaging/RawData.h"
#include "../widgets/GrayscaleWindowController.h"
#include "../widgets/WheelNeutralEditors.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSaveFile>
#include <QStackedWidget>
#include <QStringList>
#include <QSlider>
#include <QSplitter>
#include <QStatusBar>
#include <QTabWidget>
#include <QToolButton>

#include <nlohmann/json.hpp>

#include <cmath>
#include <limits>
#include <utility>

namespace vg::ui {
namespace mprInput = mpr::interaction;
namespace productLog = vg::startup;
using mpr::planner::allMprViews;
using mpr::planner::mprBodyCenter;
using mpr::planner::mprGrid;
using mpr::planner::mprImageCenters;
using mpr::planner::mprMovedPlanes;
using mpr::planner::mprPivotSourceUv;
using mpr::planner::mprSampleFrames;
using mpr::planner::mprVector;
using mpr::planner::prepareMprSlices;

namespace {
std::array<double, 3> xyz(mprInput::Vec3 vector) {
    return {vector.x, vector.y, vector.z};
}

void writeNumber(ParameterDoubleSpinBox* field, double value) {
    const QSignalBlocker block(field);
    field->setValue(value);
    setInputInvalid(*field, false);
}

QPointF displayDirection(const mpr::planner::MprRaster& raster, mprInput::Vec2 direction) {
    return {direction.x / raster.width, -direction.y / raster.height};
}

} // namespace

MprWorkspaceController::MprWorkspaceController(QWidget& window, QStatusBar& footer, QTabWidget& tabs,
    MprWorkspaceViewWidgets views, MprWorkspaceInputWidgets inputs, const app::AppSliceSession& sliceSession,
    ReconPanel& reconPanel, Volume3DCanvas* volume3DCanvas, GrayscaleWindowController& grayWindow,
    CurrentGeometry currentGeometry, CanEdit canEdit, DefaultSaveDirectory defaultSaveDirectory)
    : window_(window), footer_(footer), tabs_(tabs), views_(views), inputs_(inputs), sliceSession_(sliceSession),
      reconPanel_(reconPanel), volume3DCanvas_(volume3DCanvas), grayWindow_(grayWindow),
      currentGeometry_(std::move(currentGeometry)), canEdit_(std::move(canEdit)),
      defaultSaveDirectory_(std::move(defaultSaveDirectory)) {
    view_.orientation.setMode(mprInput::Mode::RotateCrosshair);
    crosshairView_.orientation.setMode(mprInput::Mode::RotateCrosshair);
    bodyView_.orientation.setMode(mprInput::Mode::RotateVolume);
    view_.blendModes.fill(0);
    crosshairView_.blendModes.fill(0);
    bodyView_.blendModes.fill(0);
    view_.slabPixels.fill(1);
    crosshairView_.slabPixels.fill(1);
    bodyView_.slabPixels.fill(1);
    view_.previousSlabPixels.fill(5);
    crosshairView_.previousSlabPixels.fill(5);
    bodyView_.previousSlabPixels.fill(5);
    view_.windowEndpoints = crosshairView_.windowEndpoints = bodyView_.windowEndpoints = grayWindow_.mprWindowEndpoints();
    dragTimer_.setSingleShot(true);
    dragTimer_.setInterval(24);
    dragTimer_.setTimerType(Qt::PreciseTimer);
    connect(&dragTimer_, &QTimer::timeout, this, &MprWorkspaceController::flushDrag);

    updateRotationHelp(0);
    syncOffsetFields(true);
    connect(&tabs_, &QTabWidget::currentChanged, this, &MprWorkspaceController::tabChanged);
    connect(inputs_.inspectorPages, &QStackedWidget::currentChanged, this, &MprWorkspaceController::tabChanged);
    connect(views_.layouts, &QComboBox::currentIndexChanged, this, &MprWorkspaceController::changeLayout);
    connect(views_.showReconstructionRoi, &QCheckBox::toggled, this, &MprWorkspaceController::roiToggled);
    connect(views_.reset, &QToolButton::clicked, this, &MprWorkspaceController::resetViews);
    connect(inputs_.rotationModes, &QButtonGroup::idClicked, this, &MprWorkspaceController::changeRotationMode);
    connect(inputs_.applySliceAngles, &QPushButton::clicked, this, &MprWorkspaceController::applySliceAngles);
    connect(inputs_.applyBody, &QPushButton::clicked, this, &MprWorkspaceController::applyBodyAngles);
    connect(&reconPanel_, &ReconPanel::parametersChanged, this, &MprWorkspaceController::syncBodyRoiGrid);
    connect(inputs_.saveSlice, &QPushButton::clicked, this, &MprWorkspaceController::saveSliceSettings);
    for (std::size_t viewIndex = 0; viewIndex < views_.canvases.size(); ++viewIndex) {
        connect(views_.slabModes[viewIndex], &QComboBox::currentIndexChanged, this,
                [this, viewIndex](int mode) {
                    if (views_.slabModes[viewIndex]->property("syncingSlabControls").toBool()) return;
                    changeBlend(viewIndex, mode);
                });
        connect(views_.slabPixels[viewIndex], &QSpinBox::valueChanged, this,
                [this, viewIndex](int pixels) { changeSlabPixels(viewIndex, pixels); });
        connect(views_.saveFullRange[viewIndex], &QToolButton::clicked, this,
                [this, viewIndex] { saveSliceTiff(viewIndex, false); });
        connect(views_.saveWindowed[viewIndex], &QToolButton::clicked, this,
                [this, viewIndex] { saveSliceTiff(viewIndex, true); });
        connect(views_.crosshairToggles[viewIndex], &QToolButton::toggled, this,
                [this, viewIndex](bool visible) { views_.canvases[viewIndex]->setCrosshairVisible(visible); });
    }
    connect(reconPanel_.parametersButton(), &QPushButton::clicked, this, &MprWorkspaceController::endDrag);

    for (std::size_t index = 0; index < inputs_.centers.size(); ++index) {
        auto* center = inputs_.centers[index];
        connect(center, &QDoubleSpinBox::valueChanged, this,
                [this, index](double value) { changeCenter(index, value); });
        connect(center->findChild<QLineEdit*>(), &QLineEdit::textEdited, this,
                [this, index] { markCenterEdited(index); });
        connect(inputs_.centerSliders[index], &QSlider::valueChanged, this,
                [this, index](int value) { setCenterFromSlider(index, value); });
    }
    for (std::size_t index = 0; index < inputs_.sliceRotationAngles.size(); ++index) {
        auto* angle = inputs_.sliceRotationAngles[index];
        const auto markEdited = [this, index] { sliceAngleDrafts_[index] = true; };
        connect(angle, &QDoubleSpinBox::valueChanged, this, markEdited);
        connect(angle->findChild<QLineEdit*>(), &QLineEdit::textEdited, this, markEdited);
    }
    for (std::size_t index = 0; index < inputs_.bodyAngles.size(); ++index) {
        auto* angle = inputs_.bodyAngles[index];
        const auto markEdited = [this, index] { bodyAngleDrafts_[index] = true; };
        connect(angle, &QDoubleSpinBox::valueChanged, this, markEdited);
        connect(angle->findChild<QLineEdit*>(), &QLineEdit::textEdited, this, markEdited);
    }
    for (std::size_t index = 0; index < inputs_.bodyRoiCounts.size(); ++index)
        connect(inputs_.bodyRoiCounts[index], &QSpinBox::valueChanged, this,
                [this, index](int count) { changeBodyRoiCount(index, count); });
    reconPanel_.setOutputPosePreview(std::bind_front(&MprWorkspaceController::previewOutputPose, this));
    for (std::size_t index = 0; index < views_.canvases.size(); ++index) {
        auto* canvas = views_.canvases[index];
        canvas->installEventFilter(this);
        canvas->setRightDragHandler(std::bind_front(&MprWorkspaceController::handleRotationDrag, this, index));
        canvas->setCenterDragHandler(std::bind_front(&MprWorkspaceController::handleCenterDrag, this, index));
    }
}

MprWorkspaceController::~MprWorkspaceController() {
    endDrag();
    reconPanel_.setOutputPosePreview({});
    for (auto* canvas : views_.canvases) {
        canvas->removeEventFilter(this);
        canvas->setRightDragHandler({});
        canvas->setCenterDragHandler({});
    }
}

QColor mprPlaneColor(mprInput::Plane plane) {
    switch (plane) {
    case mprInput::Plane::YZ: return QColor(255, 64, 64);  // X normal: red.
    case mprInput::Plane::XZ: return QColor(255, 220, 48); // Y normal: yellow.
    case mprInput::Plane::XY: return QColor(72, 150, 255); // Z normal: blue.
    }
    return {};
}

MprWorkspaceController::BodyRotation MprWorkspaceController::outputGridRotation(const ReconParam& parameters) {
    return recon_geometry::outputGridRotation(parameters);
}

std::array<SliceRequest, 3> MprWorkspaceController::sliceRequests(const ViewState& view) const {
    constexpr std::array projections{SLICE_SLAB_SINGLE, SLICE_SLAB_MEAN, SLICE_SLAB_MAXIMUM, SLICE_SLAB_MINIMUM};
    std::array<SliceRequest, 3> requests{};
    for (std::size_t index = 0; index < requests.size(); ++index) {
        requests[index].projection = projections[std::clamp(view.blendModes[index], 0, 3)];
        requests[index].slabPixels = static_cast<std::uint32_t>(std::max(1, view.slabPixels[index]));
    }
    return requests;
}

void MprWorkspaceController::saveActiveModeState() {
    for (std::size_t index = 0; index < views_.canvases.size(); ++index) {
        view_.blendModes[index] = views_.slabModes[index]->currentIndex();
        view_.slabPixels[index] = views_.slabPixels[index]->value();
        if (view_.blendModes[index] != 0) view_.previousSlabPixels[index] = view_.slabPixels[index];
    }
    view_.windowEndpoints = grayWindow_.mprWindowEndpoints();
    view_.centerDrafts = bodyCenterDrafts_;
    for (std::size_t index = 0; index < inputs_.centers.size(); ++index)
        if (auto* editor = inputs_.centers[index]->findChild<QLineEdit*>())
            view_.centerDraftText[index] = editor->text();
    view_.showReconstructionRoi = views_.showReconstructionRoi->isChecked();
    if (view_.orientation.mode() == mprInput::Mode::RotateCrosshair) crosshairView_ = view_;
    else bodyView_ = view_;
}

void MprWorkspaceController::syncModeControls() {
    const auto mode = view_.orientation.mode();
    const auto centerDrafts = view_.centerDrafts;
    const auto centerDraftText = view_.centerDraftText;
    syncSlabControls();
    {
        const QSignalBlocker blocker(inputs_.rotationModes);
        if (mode == mprInput::Mode::RotateCrosshair) inputs_.rotateCrosshair->setChecked(true);
        else inputs_.rotateVolume->setChecked(true);
    }
    inputs_.rotateCrosshair->setEnabled(tabs_.currentWidget() == views_.page);
    inputs_.rotateVolume->setEnabled(tabs_.currentWidget() != views_.page);
    inputs_.rotationControls->setVisible(mode == mprInput::Mode::RotateCrosshair);
    inputs_.bodyControls->setVisible(mode == mprInput::Mode::RotateVolume);
    {
        const QSignalBlocker roiBlocker(views_.showReconstructionRoi);
        views_.showReconstructionRoi->setChecked(view_.showReconstructionRoi);
    }
    syncSliceAngles();
    syncBodyAngles(bodyView_.orientation);
    syncOffsetFields(true);
    bodyCenterDrafts_ = centerDrafts;
    view_.centerDrafts = centerDrafts;
    view_.centerDraftText = centerDraftText;
    for (std::size_t index = 0; index < inputs_.centers.size(); ++index)
        if (centerDrafts[index]) inputs_.centers[index]->setDraftText(centerDraftText[index]);
    grayWindow_.setMprWindowEndpoints(view_.windowEndpoints);
    setEditingAllowed(canEdit_());
}

void MprWorkspaceController::syncSlabControls() {
    for (std::size_t index = 0; index < views_.canvases.size(); ++index) {
        views_.slabModes[index]->setProperty("syncingSlabControls", true);
        const QSignalBlocker modeBlocker(views_.slabModes[index]);
        const QSignalBlocker pixelsBlocker(views_.slabPixels[index]);
        const auto mode = view_.blendModes[index];
        views_.slabModes[index]->setCurrentIndex(mode);
        if (mode == 0) {
            views_.slabPixels[index]->setRange(1, 1);
            views_.slabPixels[index]->setValue(1);
            views_.slabPixels[index]->setEnabled(false);
        } else {
            views_.slabPixels[index]->setRange(1, (std::numeric_limits<int>::max)());
            views_.slabPixels[index]->setValue(std::clamp(view_.slabPixels[index], 1,
                                                           (std::numeric_limits<int>::max)()));
            views_.slabPixels[index]->setEnabled(canEdit_());
        }
        views_.slabModes[index]->setProperty("syncingSlabControls", false);
    }
}

void MprWorkspaceController::restoreModeState(mprInput::Mode mode, bool resetFit) {
    auto& target = mode == mprInput::Mode::RotateVolume ? bodyView_ : crosshairView_;
    const auto geometry = currentGeometry_();
    if (!geometry || !sliceSession_.hasVolume() || !target.pivot) return;
    Slices slices;
    const auto prepared = prepareModeSlices(*geometry, sliceSession_, target, slices, false);
    if (!prepared.success) {
        const QSignalBlocker blocker(inputs_.rotationModes);
        if (view_.orientation.mode() == mprInput::Mode::RotateVolume) inputs_.rotateVolume->setChecked(true);
        else inputs_.rotateCrosshair->setChecked(true);
        footer_.showMessage(prepared.error, 5000);
        return;
    }
    view_ = target;
    {
        const QSignalBlocker blocker(inputs_.rotationModes);
        if (mode == mprInput::Mode::RotateVolume) inputs_.rotateVolume->setChecked(true);
        else inputs_.rotateCrosshair->setChecked(true);
    }
    const auto centerDragButton = mode == mprInput::Mode::RotateVolume
        ? Qt::RightButton : Qt::LeftButton;
    for (auto* canvas : views_.canvases)
        canvas->setCenterDragButton(centerDragButton);
    syncModeControls();
    showSlices(slices, resetFit);
    saveActiveModeState();
}

void MprWorkspaceController::setEditingAllowed(bool allowed) {
    const bool enabled = allowed && sliceSession_.hasVolume();
    if (!enabled) endDrag();
    for (auto* center : inputs_.centers) center->setEnabled(enabled);
    for (auto* slider : inputs_.centerSliders) slider->setEnabled(enabled);
    inputs_.applyBody->setEnabled(enabled);
    const bool sliceAnglesEnabled = enabled && view_.orientation.mode() == mprInput::Mode::RotateCrosshair;
    for (auto* angle : inputs_.sliceRotationAngles) angle->setEnabled(sliceAnglesEnabled);
    inputs_.applySliceAngles->setEnabled(sliceAnglesEnabled);
    for (auto* count : inputs_.bodyRoiCounts)
        count->setEnabled(enabled && view_.orientation.mode() == mprInput::Mode::RotateVolume &&
                          view_.reconstructedGridRotation.has_value());
    for (std::size_t index = 0; index < views_.canvases.size(); ++index) {
        views_.slabModes[index]->setEnabled(allowed);
        views_.slabPixels[index]->setEnabled(allowed && view_.blendModes[index] != 0);
        views_.saveFullRange[index]->setEnabled(enabled);
        views_.saveWindowed[index]->setEnabled(enabled);
    }
    inputs_.saveSlice->setEnabled(enabled);
    syncCenterSliders();
    views_.reset->setEnabled(enabled && tabs_.currentWidget() == views_.page);
}

void MprWorkspaceController::tabChanged() {
    const bool sliceMode = inputs_.inspectorPages->currentIndex() == 0;
    const auto requested = sliceMode ? mprInput::Mode::RotateCrosshair : mprInput::Mode::RotateVolume;
    const bool changed = requested != view_.orientation.mode();
    if (changed) changeRotationMode(requested == mprInput::Mode::RotateCrosshair ? 0 : 1);
    const bool inVolumeView = tabs_.currentWidget() == views_.page;
    views_.layouts->setEnabled(inVolumeView);
    views_.reset->setEnabled(inVolumeView && sliceSession_.hasVolume() && canEdit_());
    inputs_.rotateCrosshair->setEnabled(sliceMode);
    inputs_.rotateVolume->setEnabled(!sliceMode);
    refreshReconstructionRoi();
}

void MprWorkspaceController::changeLayout(int index) {
    views_.top->setVisible(true);
    views_.bottom->setVisible(index <= 1);
    views_.top->widget(0)->setVisible(true);
    views_.top->widget(1)->setVisible(index <= 2);
    views_.bottom->widget(0)->setVisible(index <= 1);
    views_.bottom->widget(1)->setVisible(index == 0);
}

void MprWorkspaceController::roiToggled(bool enabled) {
    productLog::event(productLog::Level::Info, enabled ? "roi.enabled" : "roi.disabled");
    view_.showReconstructionRoi = enabled;
    refreshReconstructionRoi();
}

void MprWorkspaceController::refreshReconstructionRoi() {
    namespace roi = vg::reconstruction_roi;
    const auto geometry = currentGeometry_();
    const bool bodyMode = view_.orientation.mode() == mprInput::Mode::RotateVolume;
    const bool hasReconstruction = bodyMode && geometry && view_.pivot && view_.reconstructedGridRotation;
    views_.showReconstructionRoi->setVisible(hasReconstruction && tabs_.currentWidget() == views_.page);
    for (auto* count : inputs_.bodyRoiCounts) count->setVisible(bodyMode);
    const bool visible = hasReconstruction && views_.showReconstructionRoi->isChecked();
    if (!hasReconstruction) {
        view_.roiGeometryFailureLogged = false;
        const bool keepBodyFrame = bodyMode && view_.fixedRoiGrid.has_value();
        for (auto* canvas : views_.canvases) {
            canvas->setReconstructionRoiOverlay(std::nullopt);
        }
        if (keepBodyFrame) initializeDisplayFrameSizes(view_);
        for (std::size_t index = 0; index < views_.canvases.size(); ++index) {
            const auto frameSize = keepBodyFrame ? view_.displayFrameSizesMm[index]
                                                 : std::array<double, 2>{};
            views_.canvases[index]->setReferenceFrameSizeMm(frameSize[0], frameSize[1]);
        }
        if (volume3DCanvas_) volume3DCanvas_->setDisplayPose(std::nullopt);
        return;
    }

    const auto outputGrid = view_.fixedRoiGrid.value_or(mprGrid(*geometry));
    auto displayGrid = outputGrid;
    displayGrid.center = mprBodyCenter(*geometry, view_.orientation, *view_.pivot, view_.sourceShift);
    for (auto& axis : displayGrid.axes) axis = view_.orientation.objectRotation().apply(axis);
    unsigned geometryFailureMask = 0;
    const bool validGridAxes = roi::validPose({displayGrid.center, displayGrid.axes});
    if (!validGridAxes) geometryFailureMask |= 1u;
    bool validGeometry = validGridAxes;
    for (std::size_t axis = 0; axis < displayGrid.sizeXYZ.size(); ++axis)
        if (!(displayGrid.sizeXYZ[axis] > 0 && std::isfinite(displayGrid.spacingMm[axis]) && displayGrid.spacingMm[axis] > 0)) {
            geometryFailureMask |= 1u << (axis + 1);
            validGeometry = false;
        }
    const roi::VolumePose pose{displayGrid.center, displayGrid.axes, std::array<double, 3>{
        0.5 * displayGrid.sizeXYZ[0] * displayGrid.spacingMm[0],
        0.5 * displayGrid.sizeXYZ[1] * displayGrid.spacingMm[1],
        0.5 * displayGrid.sizeXYZ[2] * displayGrid.spacingMm[2]}};
    const bool validGridPose = roi::validPose(pose);
    if (!validGridPose) geometryFailureMask |= 1u << 4;
    validGeometry = validGeometry && validGridPose;
    const auto frames = mprSampleFrames(*geometry, view_.orientation, *view_.pivot, view_.sourceShift, view_.centers);
    for (std::size_t index = 0; index < views_.canvases.size(); ++index) {
        const auto& frame = frames[index];
        const auto& raster = view_.rasters[index];
        const Vec3 u{frame.u.x, frame.u.y, frame.u.z};
        const Vec3 v{frame.v.x, frame.v.y, frame.v.z};
        const roi::VolumePose slicePose{
            {frame.offset.x, frame.offset.y, frame.offset.z}, std::array<Vec3, 3>{u, v, mprInput::Cross(u, v)}};
        const bool validRaster = raster.width > 0 && raster.height > 0 &&
            std::isfinite(raster.spacing) && raster.spacing > 0;
        const bool validFrame = roi::validPose(slicePose);
        if (!validRaster) geometryFailureMask |= 1u << (5 + index);
        if (!validFrame) geometryFailureMask |= 1u << (8 + index);
        validGeometry = validGeometry && validRaster && validFrame;
    }
    if (!validGeometry && !view_.roiGeometryFailureLogged)
        productLog::event(productLog::Level::Error, "error.roi.geometry.update", geometryFailureMask);
    view_.roiGeometryFailureLogged = !validGeometry;
    if (volume3DCanvas_) {
        if (validGeometry) volume3DCanvas_->setDisplayPose(pose, visible);
        else volume3DCanvas_->setDisplayPose(std::nullopt, false);
    }
    for (std::size_t index = 0; index < views_.canvases.size(); ++index) {
        const auto& raster = view_.rasters[index];
        const auto reference = view_.orientation.frame(mprInput::Planes[index]).reference;
        const auto frameSize = view_.displayFrameSizesMm[index];
        const auto frameCenter = view_.displayFrameInitialized[index]
            ? view_.displayFrameCenters[index] : view_.centers[index];
        const auto outline = validGeometry && visible ? roi::makeSliceOutline(outputGrid, {
            frameCenter - outputGrid.center, reference.u, reference.v, raster.width, raster.height,
            raster.spacing, raster.spacing}) : std::nullopt;
        views_.canvases[index]->setReferenceFrameSizeMm(frameSize[0], frameSize[1]);
        views_.canvases[index]->setReconstructionRoiOverlay(outline);
    }
}

void MprWorkspaceController::showSlices(Slices& slices, bool resetFit) {
    view_.rasters = slices.rasters;
    for (std::size_t index = 0; index < views_.canvases.size(); ++index) {
        auto& slice = slices.pixels[index];
        auto* canvas = views_.canvases[index];
        const auto& raster = slices.rasters[index];
        if (slice.byteSize())
            canvas->setSlice(std::move(slice), raster.spacing, raster.spacing);
        canvas->setProperty("mprRasterWidth", raster.width);
        canvas->setProperty("mprRasterHeight", raster.height);
        canvas->setProperty("mprRasterSpacingMm", raster.spacing);
        const auto frameSize = view_.orientation.mode() == mprInput::Mode::RotateVolume
            ? view_.displayFrameSizesMm[index] : std::array<double, 2>{};
        canvas->setReferenceFrameSizeMm(frameSize[0], frameSize[1]);
        canvas->setProperty("mprDisplayFrameWidthMm", frameSize[0]);
        canvas->setProperty("mprDisplayFrameHeightMm", frameSize[1]);
        const auto frame = view_.orientation.frame(mprInput::Planes[index]);
        const auto displayCenter = view_.orientation.mode() == mprInput::Mode::RotateVolume &&
            view_.displayFrameInitialized[index] ? view_.displayFrameCenters[index] : view_.centers[index];
        const auto sourceUv = mprPivotSourceUv(raster, frame.reference, *view_.pivot, displayCenter);
        const QPointF crosshairCenter{sourceUv.x(), 1.0 - sourceUv.y()};
        canvas->setProperty("mprCrosshairCenterUv", crosshairCenter);
        canvas->setCrosshairOverlay(MprCanvas::CrosshairOverlay{
            {sourceUv.x(), 1.0 - sourceUv.y()}, displayDirection(raster, frame.intersections[0].direction),
            displayDirection(raster, frame.intersections[1].direction),
            mprPlaneColor(frame.intersections[0].other), mprPlaneColor(frame.intersections[1].other)});
    }
    inputs_.sliceIndexLabel->setText(QStringLiteral("交点 XYZ = (%1, %2, %3) mm")
        .arg(view_.pivot->x, 0, 'f', 2).arg(view_.pivot->y, 0, 'f', 2).arg(view_.pivot->z, 0, 'f', 2));
    const float spacing = slices.rasters[0].spacing;
    inputs_.outputSpacing->setText(spacing == slices.rasters[1].spacing && spacing == slices.rasters[2].spacing
        ? QStringLiteral("输出像素间距 %1 mm").arg(spacing, 0, 'g', 6)
        : QStringLiteral("XY / XZ / YZ 间距：%1 / %2 / %3 mm").arg(spacing, 0, 'g', 6)
              .arg(slices.rasters[1].spacing, 0, 'g', 6).arg(slices.rasters[2].spacing, 0, 'g', 6));
    setEditingAllowed(canEdit_());
    refreshReconstructionRoi();
    if (resetFit)
        for (auto* canvas : views_.canvases) canvas->resetZoomToFit();
}

bool MprWorkspaceController::commitMpr(const app::VolumeGeometry& geometry, const Orientation& orientation,
    Vec3 pivot, Vec3 sourceShift, Vec3 offset, const std::array<Vec3, 3>& imageCenters, unsigned dirtyViews,
    bool, BodyEdit bodyEdit, bool preserveRasterSpacing) {
    std::optional<ReconPanel::OutputPose> outputPose;
    bool outputPoseChanged = false;
    if (bodyEdit != BodyEdit::None && view_.reconstructedGridRotation) {
        const auto parameters = reconPanel_.reconstructionParameters();
        const auto currentPose = reconPanel_.outputPose();
        outputPose = currentPose;
        const auto gridRotation = orientation.objectRotation() * *view_.reconstructedGridRotation;
        const auto gridPose = recon_geometry::poseForGrid(
            mprBodyCenter(geometry, orientation, pivot, sourceShift), gridRotation, parameters);
        outputPose->offsetMm = xyz(gridPose.offsetMm);
        if (bodyEdit == BodyEdit::Rotate) {
            outputPose->rotationDegrees = xyz(gridPose.rotationDegrees);
        }
        outputPoseChanged = *outputPose != currentPose;
        if (!ReconPanel::canSetOutputPose(*outputPose)) {
            footer_.showMessage(QStringLiteral("体位姿超出重建输出参数的范围，未应用。"), 5000);
            return false;
        }
    }
    const auto previousBackend = sliceSession_.selectedBackend();
    const bool preserveSpacing = preserveRasterSpacing ||
        (bodyEdit != BodyEdit::None && view_.orientation.mode() == mprInput::Mode::RotateVolume &&
         view_.rasters[0].spacing > 0.0f);
    const bool preserveExtent = preserveRasterSpacing && dirtyViews == allMprViews;
    auto prepared = prepareMprSlices(geometry, sliceSession_,
        mprSampleFrames(geometry, orientation, pivot, sourceShift, imageCenters),
        sliceRequests(view_), dirtyViews, view_.rasters, preserveExtent, preserveSpacing,
        orientation.mode() == mprInput::Mode::RotateVolume ? view_.bodyFrameSupportExtents
                                                           : std::array<double, 3>{});
    if (!prepared.success) {
        static bool logged = false;
        if (!std::exchange(logged, true)) productLog::event(productLog::Level::Error, "error.slice.mpr.update");
        mpr::planner::appendMprDiagnostic(QStringLiteral(
            "MPR_UPDATE_FAILED mode=%1 dirtyMask=%2 bodyEdit=%3 preserveSpacing=%4 backend=%5 "
            "raster0=%6x%7@%8 raster1=%9x%10@%11 raster2=%12x%13@%14 error=%15")
            .arg(orientation.mode() == mprInput::Mode::RotateVolume ? QStringLiteral("body") : QStringLiteral("crosshair"))
            .arg(dirtyViews).arg(static_cast<int>(bodyEdit)).arg(preserveSpacing)
            .arg(static_cast<int>(previousBackend.value_or(sliceSession_.attemptedBackend().value_or(SLICE_BACKEND_CPU))))
            .arg(view_.rasters[0].width).arg(view_.rasters[0].height).arg(view_.rasters[0].spacing, 0, 'g', 9)
            .arg(view_.rasters[1].width).arg(view_.rasters[1].height).arg(view_.rasters[1].spacing, 0, 'g', 9)
            .arg(view_.rasters[2].width).arg(view_.rasters[2].height).arg(view_.rasters[2].spacing, 0, 'g', 9)
            .arg(prepared.error));
        footer_.showMessage(prepared.error, 5000);
        return false;
    }
    view_.orientation = orientation;
    view_.pivot = pivot;
    view_.sourceShift = sourceShift;
    view_.locatorOffset = offset;
    view_.centers = imageCenters;
    if (bodyEdit == BodyEdit::Translate) {
        const auto center = xyz(mprBodyCenter(geometry, orientation, pivot, sourceShift) - mprVector(geometry.centerMm));
        for (std::size_t axis = 0; axis < inputs_.centers.size(); ++axis)
            writeNumber(inputs_.centers[axis], center[axis]);
    }
    if (orientation.mode() == mprInput::Mode::RotateVolume && !preserveRasterSpacing) {
        const auto bodyCenter = mprBodyCenter(geometry, orientation, pivot, sourceShift);
        view_.bodyFrameSupportExtents = mpr::planner::mprBodyFrameSupportExtents(geometry, bodyCenter, imageCenters);
    }
    for (std::size_t i = 0; i < view_.samplingCenters.size(); ++i)
        view_.samplingCenters[i] = orientation.sourcePoint(imageCenters[i], pivot) + sourceShift;
    initializeDisplayFrameSizes(view_);
    if (view_.orientation.mode() == mprInput::Mode::RotateCrosshair) {
        crosshairView_.orientation = view_.orientation;
        crosshairView_.pivot = view_.pivot;
        crosshairView_.sourceShift = view_.sourceShift;
        crosshairView_.locatorOffset = view_.locatorOffset;
        crosshairView_.centers = view_.centers;
        crosshairView_.samplingCenters = view_.samplingCenters;
        crosshairView_.rasters = prepared.slices.rasters;
        crosshairView_.displayFrameSizesMm = view_.displayFrameSizesMm;
        crosshairView_.displayFrameCenters = view_.displayFrameCenters;
        crosshairView_.displayFrameInitialized = view_.displayFrameInitialized;
        crosshairView_.sliceRotationAngles = view_.sliceRotationAngles;
        crosshairView_.layer = view_.layer;
    } else {
        bodyView_.orientation = view_.orientation;
        bodyView_.pivot = view_.pivot;
        bodyView_.sourceShift = view_.sourceShift;
        bodyView_.locatorOffset = view_.locatorOffset;
        bodyView_.centers = view_.centers;
        bodyView_.samplingCenters = view_.samplingCenters;
        bodyView_.rasters = prepared.slices.rasters;
        bodyView_.displayFrameSizesMm = view_.displayFrameSizesMm;
        bodyView_.displayFrameCenters = view_.displayFrameCenters;
        bodyView_.displayFrameInitialized = view_.displayFrameInitialized;
        bodyView_.sliceRotationAngles = view_.sliceRotationAngles;
        bodyView_.layer = view_.layer;
    }
    showSlices(prepared.slices);
    if (sliceSession_.selectedBackend() != previousBackend && !sliceSession_.fallbackReason().isEmpty())
        footer_.showMessage(QStringLiteral("切片后端已切换（%1）").arg(sliceSession_.fallbackReason()), 8000);
    if (outputPose) {
        reconPanel_.setOutputPoseFromView(*outputPose);
        if (outputPoseChanged) recordPoseChange();
    }
    return true;
}

void MprWorkspaceController::initializeDisplayFrameSizes(ViewState& state) {
    if (state.orientation.mode() != mprInput::Mode::RotateVolume) {
        state.displayFrameSizesMm = {};
        state.displayFrameCenters = {};
        return;
    }
    if (!state.fixedRoiGrid) return;
    constexpr std::array<std::array<std::size_t, 2>, 3> frameAxes{{{{0, 1}}, {{0, 2}}, {{1, 2}}}};
    for (std::size_t index = 0; index < mprInput::Planes.size(); ++index) {
        const auto [axisU, axisV] = frameAxes[index];
        const auto& grid = *state.fixedRoiGrid;
        const double width = grid.sizeXYZ[axisU] * grid.spacingMm[axisU];
        const double height = grid.sizeXYZ[axisV] * grid.spacingMm[axisV];
        if (width > 0.0 && height > 0.0 && std::isfinite(width) && std::isfinite(height))
            state.displayFrameSizesMm[index] = {width, height};
        if (!state.displayFrameInitialized[index]) {
            state.displayFrameCenters[index] = state.centers[index];
            state.displayFrameInitialized[index] = true;
        }
    }
}

bool MprWorkspaceController::moveLocator(const app::VolumeGeometry& geometry, Vec3 offset, int layer) {
    const auto pivot = mprInput::CommonPivot(mprGrid(geometry), offset, static_cast<std::uint32_t>(layer));
    if (!pivot || !view_.pivot) return false;
    const auto shift = view_.orientation.rebaseSourceShift(view_.sourceShift, *view_.pivot, *pivot);
    const auto centers = mprImageCenters(geometry, view_.orientation, *pivot);
    return commitMpr(geometry, view_.orientation, *pivot, shift, offset, centers,
                     mprMovedPlanes(view_.centers, centers), true);
}

bool MprWorkspaceController::applyOrientation(const Orientation& candidate, std::size_t active) {
    const auto geometry = currentGeometry_();
    if (!geometry || !view_.pivot || !canEdit_()) return false;
    const bool crosshair = candidate.mode() == mprInput::Mode::RotateCrosshair;
    // Keep the active image and raster exactly as they were.
    const unsigned mask = crosshair ? allMprViews & ~(1u << active) : allMprViews;
    auto centers = crosshair ? mprImageCenters(*geometry, candidate, *view_.pivot) : view_.centers;
    centers[active] = view_.centers[active];
    auto live = candidate;
    live.setMode(view_.orientation.mode());
    auto shift = view_.sourceShift;
    if (!crosshair && live.mode() == mprInput::Mode::RotateVolume) {
        // Compensate for rotation around the crosshair to keep the displayed
        // body center fixed when the crosshair is displaced.
        const auto center = mprBodyCenter(*geometry, view_.orientation, *view_.pivot, view_.sourceShift);
        shift = mprVector(geometry->centerMm) - *view_.pivot -
            live.objectRotation().inverse().apply(center - *view_.pivot);
    }
    if (!commitMpr(*geometry, live, *view_.pivot, shift, view_.locatorOffset, centers, mask, !crosshair,
                   crosshair ? BodyEdit::None : BodyEdit::Rotate, !crosshair))
        return false;
    if (crosshair) {
        syncSliceAngles();
    } else {
        syncBodyAngles(candidate);
        if (live.mode() == mprInput::Mode::RotateVolume) syncOffsetFields();
    }
    saveActiveModeState();
    return true;
}

bool MprWorkspaceController::previewOutputPose(const ReconParam& parameters, QString& error) {
    if (!view_.reconstructedGridRotation) return true;
    const auto geometry = currentGeometry_();
    if (!geometry || !view_.pivot || !canEdit_()) {
        error = QStringLiteral("当前重建体忙，无法应用位姿。请稍后重试。");
        return false;
    }
    endDrag();
    const auto previousCenter = mprBodyCenter(*geometry, view_.orientation, *view_.pivot, view_.sourceShift);
    const auto previousAxes = view_.orientation.objectRotation();
    auto orientation = view_.orientation;
    orientation.setObjectRotation(outputGridRotation(parameters) * view_.reconstructedGridRotation->inverse());
    const auto center = recon_geometry::outputCenter(parameters);
    const auto shift = mprVector(geometry->centerMm) - orientation.sourcePoint(center, *view_.pivot);
    const auto nextCenter = mprBodyCenter(*geometry, orientation, *view_.pivot, shift);
    const auto centerDelta = nextCenter - previousCenter;
    bool poseChanged = mprInput::Dot(centerDelta, centerDelta) > 1e-24;
    for (const auto axis : mprGrid(*geometry).axes) {
        const auto axisDelta = orientation.objectRotation().apply(axis) - previousAxes.apply(axis);
        poseChanged = poseChanged || mprInput::Dot(axisDelta, axisDelta) > 1e-24;
    }
    if (!commitMpr(*geometry, orientation, *view_.pivot, shift, view_.locatorOffset, view_.centers,
                   allMprViews, true, BodyEdit::None, true)) {
        error = QStringLiteral("无法按新位姿更新当前重建体预览；未保存参数。");
        return false;
    }
    if (poseChanged) recordPoseChange();
    syncBodyAngles(orientation);
    syncOffsetFields();
    saveActiveModeState();
    return true;
}

MprWorkspaceController::Vec3 MprWorkspaceController::bodyOffset(const app::VolumeGeometry& geometry) const {
    return mprBodyCenter(geometry, view_.orientation, *view_.pivot, view_.sourceShift) - mprVector(geometry.centerMm);
}

void MprWorkspaceController::updateRotationHelp(int mode) {
    inputs_.rotationHelp->setText(mode == 0
        ? QStringLiteral("左拖交点定位，右拖旋转十字线。rotationXDeg / rotationYDeg / rotationZDeg 使用切片模块的 X→Y→Z 角度；应用时三面一起重切。")
        : QStringLiteral("右键按住中心交点并拖动可平移体数据；从中心外按下并拖动可旋转体数据。三张切片的橙色 ROI 框保持固定。重建体位姿同步到参数，不会启动重建。"));
}

void MprWorkspaceController::changeRotationMode(int mode) {
    const auto tool = mode == 0 ? mprInput::Mode::RotateCrosshair : mprInput::Mode::RotateVolume;
    if (tool == view_.orientation.mode()) return;
    endDrag();
    sliceAngleDrafts_.fill(false);
    saveActiveModeState();
    if (!modeStatesInitialized_) {
        view_.orientation.setMode(tool);
    }
    updateRotationHelp(mode);
    if (modeStatesInitialized_) {
        restoreModeState(tool, true);
    } else {
        {
            const QSignalBlocker blocker(inputs_.rotationModes);
            if (tool == mprInput::Mode::RotateCrosshair) inputs_.rotateCrosshair->setChecked(true);
            else inputs_.rotateVolume->setChecked(true);
        }
        const auto centerDragButton = tool == mprInput::Mode::RotateVolume
            ? Qt::RightButton : Qt::LeftButton;
        for (auto* canvas : views_.canvases)
            canvas->setCenterDragButton(centerDragButton);
        syncModeControls();
    }
}

void MprWorkspaceController::syncOffsetFields(bool discardDrafts, std::optional<std::size_t> committed) {
    const bool body = view_.orientation.mode() == mprInput::Mode::RotateVolume;
    if (discardDrafts) {
        bodyCenterDrafts_.fill(false);
        view_.centerDrafts.fill(false);
        view_.centerDraftText = {};
    } else {
        bodyCenterDrafts_ = view_.centerDrafts;
    }
    inputs_.centerTitle->setText(body ? QStringLiteral("体中心偏移（mm）")
                                      : QStringLiteral("交点中心偏移（mm，不含层位）"));
    inputs_.centerTitle->setToolTip(body ? QStringLiteral("当前体中心相对原体中心的世界 XYZ 位移。编辑后立即同步到重建参数。")
                                       : QStringLiteral("三条滑块和数值框共同定位切片交点的世界 XYZ 偏移。"));
    const auto geometry = currentGeometry_();
    const auto values = xyz(body && geometry && view_.pivot ? bodyOffset(*geometry) : view_.locatorOffset);
    for (std::size_t index = 0; index < inputs_.centers.size(); ++index) {
        auto* field = inputs_.centers[index];
        field->setAccessibleName(QStringLiteral("%1 %2 偏移（mm）")
            .arg(body ? QStringLiteral("体中心") : QStringLiteral("交点中心"), QStringLiteral("XYZ").mid(index, 1)));
        const auto* edit = field->findChild<QLineEdit*>();
        if (discardDrafts || committed == index ||
            (!bodyCenterDrafts_[index] && field->hasAcceptableInput() && (!edit || !edit->isModified())))
            writeNumber(field, values[index]);
    }
    syncCenterSliders();
}

void MprWorkspaceController::syncCenterSliders() {
    const auto geometry = currentGeometry_();
    if (!geometry) return;
    const auto grid = mprGrid(*geometry);
    const auto offset = view_.orientation.mode() == mprInput::Mode::RotateVolume
        ? bodyOffset(*geometry) : view_.locatorOffset;
    const std::array components{Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
    const std::array values{offset.x, offset.y, offset.z};
    for (std::size_t axis = 0; axis < inputs_.centerSliders.size(); ++axis) {
        double extent = 0.0;
        for (std::size_t volumeAxis = 0; volumeAxis < grid.sizeXYZ.size(); ++volumeAxis) {
            extent += std::abs(mprInput::Dot(grid.axes[volumeAxis], components[axis])) *
                0.5 * (grid.sizeXYZ[volumeAxis] - 1) * grid.spacingMm[volumeAxis];
        }
        auto* slider = inputs_.centerSliders[axis];
        const QSignalBlocker blocker(slider);
        slider->setRange(0, 1000);
        const double normalized = extent > 0.0 ? std::clamp((values[axis] + extent) / (2.0 * extent), 0.0, 1.0) : 0.5;
        slider->setValue(static_cast<int>(std::lround(normalized * 1000.0)));
    }
}

void MprWorkspaceController::setCenterFromSlider(std::size_t axis, int position) {
    if (axis >= inputs_.centerSliders.size()) return;
    const auto geometry = currentGeometry_();
    if (!geometry || !canEdit_()) return;
    const auto grid = mprGrid(*geometry);
    const std::array components{Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
    double extent = 0.0;
    for (std::size_t volumeAxis = 0; volumeAxis < grid.sizeXYZ.size(); ++volumeAxis) {
        extent += std::abs(mprInput::Dot(grid.axes[volumeAxis], components[axis])) *
            0.5 * (grid.sizeXYZ[volumeAxis] - 1) * grid.spacingMm[volumeAxis];
    }
    const double value = (static_cast<double>(position) / 1000.0 * 2.0 - 1.0) * extent;
    if (view_.orientation.mode() == mprInput::Mode::RotateVolume) {
        if (!view_.pivot) return;
        auto offset = xyz(bodyOffset(*geometry));
        const auto previous = mprVector(offset);
        offset[axis] = value;
        const auto delta = mprVector(offset) - previous;
        if (mprInput::Dot(delta, delta) == 0.0 || commitMpr(*geometry, view_.orientation, *view_.pivot,
            view_.orientation.translateSourceShift(view_.sourceShift, delta), view_.locatorOffset,
            view_.centers, allMprViews, true, BodyEdit::Translate)) {
            syncOffsetFields(true);
        }
        return;
    }
    auto offset = xyz(view_.locatorOffset);
    offset[axis] = value;
    if (moveLocator(*geometry, mprVector(offset), view_.layer)) syncOffsetFields(true);
}

void MprWorkspaceController::syncBodyAngles(const Orientation& orientation, bool discardDrafts) {
    if (discardDrafts) bodyAngleDrafts_.fill(false);
    const auto euler = xyz(orientation.objectEulerDegrees());
    for (std::size_t index = 0; index < inputs_.bodyAngles.size(); ++index) {
        double displayAngle = std::fmod(euler[index], 360.0);
        if (displayAngle < 0.0) displayAngle += 360.0;
        if (displayAngle >= 360.0) displayAngle = 0.0;
        if (!bodyAngleDrafts_[index]) writeNumber(inputs_.bodyAngles[index], displayAngle);
    }
}

void MprWorkspaceController::syncBodyRoiGrid() {
    const auto counts = reconPanel_.outputGridCounts();
    const auto spacing = reconPanel_.outputGridSpacing();
    for (std::size_t axis = 0; axis < counts.size(); ++axis) {
        const QSignalBlocker blocker(inputs_.bodyRoiCounts[axis]);
        inputs_.bodyRoiCounts[axis]->setValue(static_cast<int>(counts[axis]));
    }
    if (!bodyView_.fixedRoiGrid || !bodyView_.reconstructedGridRotation) return;
    bodyView_.fixedRoiGrid->sizeXYZ = counts;
    bodyView_.fixedRoiGrid->spacingMm = spacing;
    initializeDisplayFrameSizes(bodyView_);
    if (view_.orientation.mode() == mprInput::Mode::RotateVolume) {
        view_.fixedRoiGrid = bodyView_.fixedRoiGrid;
        view_.displayFrameSizesMm = bodyView_.displayFrameSizesMm;
        view_.displayFrameCenters = bodyView_.displayFrameCenters;
        view_.displayFrameInitialized = bodyView_.displayFrameInitialized;
        for (std::size_t index = 0; index < views_.canvases.size(); ++index) {
            const auto frameSize = view_.displayFrameSizesMm[index];
            views_.canvases[index]->setReferenceFrameSizeMm(frameSize[0], frameSize[1]);
        }
    }
    refreshReconstructionRoi();
}

void MprWorkspaceController::changeBodyRoiCount(std::size_t axis, int count) {
    if (axis >= inputs_.bodyRoiCounts.size() || !bodyView_.reconstructedGridRotation || !canEdit_()) return;
    auto counts = reconPanel_.outputGridCounts();
    counts[axis] = static_cast<unsigned int>(count);
    if (!reconPanel_.setOutputGridCounts(counts)) syncBodyRoiGrid();
}

void MprWorkspaceController::markCenterEdited(std::size_t index) {
    bodyCenterDrafts_[index] = true;
    view_.centerDrafts = bodyCenterDrafts_;
    if (auto* editor = inputs_.centers[index]->findChild<QLineEdit*>())
        view_.centerDraftText[index] = editor->text();
}

void MprWorkspaceController::changeCenter(std::size_t index, double value) {
    markCenterEdited(index);
    endDrag();
    const auto geometry = currentGeometry_();
    if (geometry && view_.pivot && canEdit_()) {
        if (view_.orientation.mode() == mprInput::Mode::RotateCrosshair) {
            auto offset = xyz(view_.locatorOffset);
            offset[index] = value;
            moveLocator(*geometry, mprVector(offset), view_.layer);
        } else {
            auto offset = xyz(bodyOffset(*geometry));
            const auto previous = mprVector(offset);
            offset[index] = value;
            const auto delta = mprVector(offset) - previous;
            if (mprInput::Dot(delta, delta) != 0.0)
                commitMpr(*geometry, view_.orientation, *view_.pivot,
                    view_.orientation.translateSourceShift(view_.sourceShift, delta), view_.locatorOffset,
                    view_.centers, allMprViews, true, BodyEdit::Translate);
        }
    }
    syncOffsetFields(false, index);
}

bool MprWorkspaceController::checkNumber(QAbstractSpinBox* field) {
    const auto error = numberInputError(*field);
    if (error.isEmpty()) return true;
    footer_.showMessage(error, 7000);
    field->setFocus(Qt::OtherFocusReason);
    return false;
}

void MprWorkspaceController::syncSliceAngles(bool discardDrafts) {
    if (discardDrafts) sliceAngleDrafts_.fill(false);
    for (std::size_t index = 0; index < inputs_.sliceRotationAngles.size(); ++index)
        if (!sliceAngleDrafts_[index])
            writeNumber(inputs_.sliceRotationAngles[index], crosshairView_.sliceRotationAngles[index]);
}

void MprWorkspaceController::applySliceAngles() {
    for (auto* angle : inputs_.sliceRotationAngles)
        if (!checkNumber(angle)) return;
    endDrag();
    const auto geometry = currentGeometry_();
    if (!geometry || !view_.pivot || !canEdit_() ||
        view_.orientation.mode() != mprInput::Mode::RotateCrosshair) return;
    std::array<double, 3> angles{};
    for (std::size_t index = 0; index < angles.size(); ++index)
        angles[index] = inputs_.sliceRotationAngles[index]->enteredValue();
    auto candidate = view_.orientation;
    if (!candidate.setReferenceEuler(mprVector(angles))) return;
    const auto imageCenters = mprImageCenters(*geometry, candidate, *view_.pivot);
    if (!commitMpr(*geometry, candidate, *view_.pivot, view_.sourceShift, view_.locatorOffset,
                   imageCenters, allMprViews)) return;
    view_.sliceRotationAngles = angles;
    crosshairView_.sliceRotationAngles = angles;
    syncSliceAngles(true);
    saveActiveModeState();
}

void MprWorkspaceController::applyBodyAngles() {
    for (auto* angle : inputs_.bodyAngles)
        if (!checkNumber(angle)) return;
    endDrag();
    const auto currentMode = view_.orientation.mode();
    auto candidate = bodyView_.orientation;
    auto euler = xyz(candidate.objectEulerDegrees());
    for (auto& angle : euler) {
        angle = std::fmod(angle, 360.0);
        if (angle < 0.0) angle += 360.0;
        if (angle >= 360.0) angle = 0.0;
    }
    bool edited = false;
    for (std::size_t index = 0; index < inputs_.bodyAngles.size(); ++index) {
        const auto* field = inputs_.bodyAngles[index];
        const double value = field->enteredValue();
        if (!bodyAngleDrafts_[index] && value == field->value()) continue;
        euler[index] = value;
        edited = true;
    }
    if (!edited) return;
    if (!candidate.setObjectEuler(mprVector(euler))) return;

    if (currentMode == mprInput::Mode::RotateVolume) {
        if (!applyOrientation(candidate, 0)) return;
        bodyView_ = view_;
    } else {
        saveActiveModeState();
        const auto crosshair = view_;
        view_ = bodyView_;
        const bool applied = applyOrientation(candidate, 0);
        if (!applied) {
            view_ = crosshair;
            restoreModeState(mprInput::Mode::RotateCrosshair, false);
            return;
        }
        bodyView_ = view_;
        restoreModeState(mprInput::Mode::RotateCrosshair, false);
    }
    syncBodyAngles(bodyView_.orientation);
}

void MprWorkspaceController::resetViews() {
    endDrag();
    const auto geometry = currentGeometry_();
    if (!geometry || !view_.pivot || !canEdit_()) return;
    const int layer = static_cast<int>((geometry->sizeXYZ[2] - 1) / 2);
    const auto pivot = mprInput::CommonPivot(mprGrid(*geometry), {}, static_cast<std::uint32_t>(layer));
    if (!pivot) return;
    auto candidate = view_.orientation;
    const bool resetReconstruction = view_.reconstructedGridRotation && candidate.mode() == mprInput::Mode::RotateVolume;
    Vec3 shift{};
    candidate.reset();
    if (view_.reconstructedGridRotation && !resetReconstruction) {
        candidate.setObjectRotation(view_.orientation.objectRotation());
        shift = candidate.rebaseSourceShift(view_.sourceShift, *view_.pivot, *pivot);
    }
    const auto centers = mprImageCenters(*geometry, candidate, *pivot);
    const bool preserveBodySupport = candidate.mode() == mprInput::Mode::RotateVolume && !resetReconstruction;
    // Reset the slab before planning so the slice request and controls commit
    // the same single-layer result atomically.
    view_.blendModes.fill(0);
    view_.slabPixels.fill(1);
    view_.previousSlabPixels.fill(5);
    if (!commitMpr(*geometry, candidate, *pivot, shift, {}, centers, allMprViews, false,
                   resetReconstruction ? BodyEdit::Rotate : BodyEdit::None, preserveBodySupport)) {
        return;
    }
    view_.layer = layer;
    if (view_.orientation.mode() == mprInput::Mode::RotateCrosshair) crosshairView_ = view_;
    else bodyView_ = view_;
    if (view_.orientation.mode() == mprInput::Mode::RotateCrosshair) {
        view_.sliceRotationAngles.fill(0.0);
        crosshairView_.sliceRotationAngles.fill(0.0);
    }
    syncOffsetFields(true);
    syncSliceAngles(true);
    syncBodyAngles(bodyView_.orientation, resetReconstruction || !view_.reconstructedGridRotation);
    syncSlabControls();
    grayWindow_.resetMprWindow();
    view_.windowEndpoints = grayWindow_.mprWindowEndpoints();
    if (view_.orientation.mode() == mprInput::Mode::RotateCrosshair) crosshairView_ = view_;
    else bodyView_ = view_;
    for (auto* canvas : views_.canvases) canvas->resetZoomToFit();
}

void MprWorkspaceController::changeBlend(std::size_t viewIndex, int mode) {
    if (viewIndex >= view_.blendModes.size() || mode < 0 || mode > 3) return;
    if (mode == 0 && view_.blendModes[viewIndex] != 0)
        view_.previousSlabPixels[viewIndex] = view_.slabPixels[viewIndex];
    view_.blendModes[viewIndex] = mode;
    view_.slabPixels[viewIndex] = mode == 0 ? 1 : std::clamp(view_.previousSlabPixels[viewIndex], 1,
                                                             (std::numeric_limits<int>::max)());
    if (mode != 0) view_.previousSlabPixels[viewIndex] = view_.slabPixels[viewIndex];
    syncSlabControls();
    refreshSlab(viewIndex);
}

void MprWorkspaceController::changeSlabPixels(std::size_t viewIndex, int pixels) {
    if (viewIndex >= views_.slabPixels.size() || view_.blendModes[viewIndex] == 0) return;
    view_.slabPixels[viewIndex] = std::clamp(pixels, 1, (std::numeric_limits<int>::max)());
    view_.previousSlabPixels[viewIndex] = view_.slabPixels[viewIndex];
    syncSlabControls();
    refreshSlab(viewIndex);
}

void MprWorkspaceController::refreshSlab(std::size_t viewIndex) {
    if (viewIndex >= view_.blendModes.size()) return;
    endDrag();
    const auto geometry = currentGeometry_();
    if (geometry && view_.pivot && canEdit_())
        commitMpr(*geometry, view_.orientation, *view_.pivot, view_.sourceShift, view_.locatorOffset,
                  view_.centers, 1u << viewIndex);
}

void MprWorkspaceController::saveSliceTiff(std::size_t viewIndex, bool currentWindow) {
    if (viewIndex >= views_.canvases.size()) return;
    MprCanvas::ExportSnapshot snapshot;
    QString error;
    if (!views_.canvases[viewIndex]->copyExportSnapshot(&snapshot, &error)) {
        footer_.showMessage(error, 5000);
        return;
    }
    QString directory = defaultSaveDirectory_ ? defaultSaveDirectory_() : QString{};
    if (directory.isEmpty()) directory = QDir::homePath();
    const auto planeName = QStringList{QStringLiteral("XY"), QStringLiteral("XZ"), QStringLiteral("YZ")}
        .at(static_cast<qsizetype>(viewIndex));
    const QString fileName = QStringLiteral("%1_%2.tif").arg(planeName,
        currentWindow ? QStringLiteral("window") : QStringLiteral("full-range"));
    const QString path = QFileDialog::getSaveFileName(&window_, QStringLiteral("保存切面 TIFF"),
        QDir(directory).filePath(fileName), QStringLiteral("TIFF 图像 (*.tif *.tiff)"));
    if (path.isEmpty()) return;

    vg::imaging::MprTiffPlane plane = vg::imaging::MprTiffPlane::XY;
    if (snapshot.displayPlane == MprCanvas::DisplayPlane::XZ) plane = vg::imaging::MprTiffPlane::XZ;
    else if (snapshot.displayPlane == MprCanvas::DisplayPlane::YZ) plane = vg::imaging::MprTiffPlane::YZ;
    const vg::imaging::MprTiffImageView image{
        snapshot.width, snapshot.height, snapshot.rowBytes, snapshot.pixels.size(), snapshot.scalarType, plane,
        snapshot.pixels.data(), snapshot.pixelSpacingX, snapshot.pixelSpacingY};
    const auto endpoints = grayWindow_.mprWindowEndpoints();
    const auto mode = currentWindow ? vg::imaging::MprTiffMode::CurrentWindow
                                    : vg::imaging::MprTiffMode::FullRange;
    if (!vg::imaging::writeMprTiff(path, image, mode, endpoints[0], endpoints[1], &error)) {
        QMessageBox::critical(&window_, QStringLiteral("保存失败"), error);
        return;
    }
    footer_.showMessage(QStringLiteral("切面图像已保存：%1").arg(QFileInfo(path).fileName()), 5000);
}

void MprWorkspaceController::saveSliceSettings() {
    const std::array<QAbstractSpinBox*, 6> fields{
        inputs_.centers[0], inputs_.centers[1], inputs_.centers[2],
        inputs_.sliceRotationAngles[0], inputs_.sliceRotationAngles[1], inputs_.sliceRotationAngles[2]};
    QAbstractSpinBox* first = nullptr;
    QString message;
    for (auto* field : fields) {
        const auto error = numberInputError(*field);
        if (!first && !error.isEmpty()) {
            first = field;
            message = error;
        }
    }
    if (first) {
        footer_.showMessage(message, 7000);
        first->setFocus(Qt::OtherFocusReason);
        return;
    }
    const auto geometry = currentGeometry_();
    const auto centerOffset = view_.orientation.mode() == mprInput::Mode::RotateVolume && geometry
        ? xyz(bodyOffset(*geometry)) : xyz(view_.locatorOffset);
    nlohmann::json settings = {
        {"formatVersion", 4},
        {"centerOffsetXYZMm", centerOffset},
        {"sliceRotationDegreesXYZ", crosshairView_.sliceRotationAngles}
    };
    constexpr std::array names{"XY", "XZ", "YZ"};
    for (std::size_t index = 0; index < names.size(); ++index) {
        settings["slabs"][names[index]] = {
            {"mode", view_.blendModes[index]},
            {"pixels", view_.blendModes[index] == 0 ? 1 : view_.slabPixels[index]}};
    }
    if (view_.pivot) {
        settings["pivotWorldMm"] = xyz(*view_.pivot);
        if (geometry) settings["objectCenterOffsetMm"] = xyz(bodyOffset(*geometry));
        for (std::size_t index = 0; index < names.size(); ++index) {
            const auto frame = view_.orientation.frame(mprInput::Planes[index]);
            settings["views"][names[index]] = {
                {"displayCenterWorldMm", xyz(view_.centers[index])},
                {"displayU", xyz(frame.reference.u)}, {"displayV", xyz(frame.reference.v)},
                {"samplingRotationDegrees", xyz(frame.rotationDegrees)},
                {"samplingCenterWorldMm",
                 xyz(view_.orientation.sourcePoint(view_.centers[index], *view_.pivot) + view_.sourceShift)}};
        }
    }
    QString directory = defaultSaveDirectory_ ? defaultSaveDirectory_() : QString{};
    if (directory.isEmpty()) directory = QDir::homePath();
    const QString path = QFileDialog::getSaveFileName(&window_, QStringLiteral("保存当前切片参数"),
        QDir(directory).filePath(QStringLiteral("slice.json")), QStringLiteral("JSON (*.json)"));
    if (path.isEmpty()) return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        QMessageBox::critical(&window_, QStringLiteral("保存失败"), file.errorString());
        return;
    }
    const auto payload = QByteArray::fromStdString(settings.dump(2));
    if (file.write(payload) != payload.size() || !file.commit()) {
        QMessageBox::critical(&window_, QStringLiteral("保存失败"), file.errorString());
        return;
    }
    footer_.showMessage(QStringLiteral("切片参数已保存"));
}

} // namespace vg::ui
