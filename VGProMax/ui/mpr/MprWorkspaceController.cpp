#include "MprWorkspaceController.h"

#include "../../app/AppSliceSession.h"
#include "../../app/StartupLog.h"
#include "../../recon/ReconPoseGeometry.h"
#include "../../recon/ReconTask.h"
#include "../reconstruction/ReconPanel.h"
#include "MprCanvasFit.h"
#include "../volume3d/Volume3DCanvas.h"
#include "../widgets/GrayscaleWindowController.h"
#include "../widgets/WheelNeutralEditors.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSplitter>
#include <QStatusBar>
#include <QTabWidget>
#include <QToolButton>

#include <nlohmann/json.hpp>

#include <cmath>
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
    CurrentGeometry currentGeometry, CanEdit canEdit)
    : window_(window), footer_(footer), tabs_(tabs), views_(views), inputs_(inputs), sliceSession_(sliceSession),
      reconPanel_(reconPanel), volume3DCanvas_(volume3DCanvas), grayWindow_(grayWindow),
      currentGeometry_(std::move(currentGeometry)), canEdit_(std::move(canEdit)) {
    view_.orientation.setMode(mprInput::Mode::RotateCrosshair);
    crosshairView_.orientation.setMode(mprInput::Mode::RotateCrosshair);
    bodyView_.orientation.setMode(mprInput::Mode::RotateVolume);
    view_.blendMode = crosshairView_.blendMode = bodyView_.blendMode = inputs_.blend->currentIndex();
    view_.slabPixels = crosshairView_.slabPixels = bodyView_.slabPixels = inputs_.slabPixels->value();
    view_.previousSlabPixels = crosshairView_.previousSlabPixels = bodyView_.previousSlabPixels = inputs_.slabPixels->value();
    view_.activePlane = crosshairView_.activePlane = inputs_.activeMprPlane->currentIndex();
    view_.rotationStepDegrees = crosshairView_.rotationStepDegrees = inputs_.rotationStep->value();
    view_.windowEndpoints = crosshairView_.windowEndpoints = bodyView_.windowEndpoints = grayWindow_.mprWindowEndpoints();
    inputs_.rotationControls->setVisible(true);
    inputs_.bodyControls->setVisible(false);
    inputs_.applyBodyCenter->setVisible(false);
    dragTimer_.setSingleShot(true);
    dragTimer_.setInterval(24);
    dragTimer_.setTimerType(Qt::PreciseTimer);
    connect(&dragTimer_, &QTimer::timeout, this, &MprWorkspaceController::flushDrag);

    updateRotationHelp(0);
    syncOffsetFields(true);
    connect(&tabs_, &QTabWidget::currentChanged, this, &MprWorkspaceController::tabChanged);
    connect(views_.layouts, &QComboBox::currentIndexChanged, this, &MprWorkspaceController::changeLayout);
    connect(views_.showReconstructionRoi, &QCheckBox::toggled, this, &MprWorkspaceController::roiToggled);
    connect(views_.reset, &QToolButton::clicked, this, &MprWorkspaceController::resetViews);
    connect(inputs_.rotationModes, &QButtonGroup::idClicked, this, &MprWorkspaceController::changeRotationMode);
    connect(inputs_.sliceIndex, &QSlider::valueChanged, this, &MprWorkspaceController::changeLayer);
    connect(inputs_.applyBodyCenter, &QPushButton::clicked, this, &MprWorkspaceController::applyBodyCenter);
    connect(inputs_.rotateByStep, &QPushButton::clicked, this, &MprWorkspaceController::rotateByStep);
    connect(inputs_.applyBody, &QPushButton::clicked, this, &MprWorkspaceController::applyBodyAngles);
    connect(&reconPanel_, &ReconPanel::parametersChanged, this, &MprWorkspaceController::syncBodyRoiGrid);
    connect(inputs_.blend, &QComboBox::currentIndexChanged, this, &MprWorkspaceController::changeBlend);
    connect(inputs_.slabPixels, &QSpinBox::valueChanged, this, &MprWorkspaceController::refreshSlab);
    connect(inputs_.saveSlice, &QPushButton::clicked, this, &MprWorkspaceController::saveSliceSettings);
    connect(reconPanel_.parametersButton(), &QPushButton::clicked, this, &MprWorkspaceController::endDrag);

    for (std::size_t index = 0; index < inputs_.centers.size(); ++index) {
        auto* center = inputs_.centers[index];
        connect(center, &QDoubleSpinBox::valueChanged, this,
                [this, index](double value) { changeCenter(index, value); });
        connect(center->findChild<QLineEdit*>(), &QLineEdit::textEdited, this,
                [this, index] { markCenterEdited(index); });
    }
    for (std::size_t index = 0; index < inputs_.bodyAngles.size(); ++index) {
        auto* angle = inputs_.bodyAngles[index];
        const auto markEdited = [this, index] {
            bodyAngleDrafts_[index] = true;
            view_.angleDrafts = bodyAngleDrafts_;
            if (auto* editor = inputs_.bodyAngles[index]->findChild<QLineEdit*>())
                view_.angleDraftText[index] = editor->text();
        };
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

SliceRequest MprWorkspaceController::sliceRequest(const ViewState& view) const {
    constexpr std::array projections{SLICE_SLAB_SINGLE, SLICE_SLAB_MEAN, SLICE_SLAB_MAXIMUM, SLICE_SLAB_MINIMUM};
    SliceRequest request{};
    request.projection = projections[std::clamp(view.blendMode, 0, 3)];
    request.slabPixels = static_cast<std::uint32_t>(std::max(1, view.slabPixels));
    return request;
}

void MprWorkspaceController::saveActiveModeState() {
    if (view_.orientation.mode() == mprInput::Mode::RotateCrosshair) {
        view_.activePlane = inputs_.activeMprPlane->currentIndex();
        view_.rotationStepDegrees = inputs_.rotationStep->value();
    }
    view_.blendMode = inputs_.blend->currentIndex();
    view_.slabPixels = inputs_.slabPixels->value();
    if (view_.blendMode != 0) view_.previousSlabPixels = view_.slabPixels;
    view_.windowEndpoints = grayWindow_.mprWindowEndpoints();
    view_.centerDrafts = bodyCenterDrafts_;
    view_.angleDrafts = bodyAngleDrafts_;
    for (std::size_t index = 0; index < inputs_.centers.size(); ++index)
        if (auto* editor = inputs_.centers[index]->findChild<QLineEdit*>())
            view_.centerDraftText[index] = editor->text();
    for (std::size_t index = 0; index < inputs_.bodyAngles.size(); ++index)
        if (auto* editor = inputs_.bodyAngles[index]->findChild<QLineEdit*>())
            view_.angleDraftText[index] = editor->text();
    view_.showReconstructionRoi = views_.showReconstructionRoi->isChecked();
    if (view_.orientation.mode() == mprInput::Mode::RotateCrosshair) crosshairView_ = view_;
    else bodyView_ = view_;
}

void MprWorkspaceController::syncModeControls() {
    const auto mode = view_.orientation.mode();
    const auto centerDrafts = view_.centerDrafts;
    const auto centerDraftText = view_.centerDraftText;
    const auto angleDrafts = view_.angleDrafts;
    const auto angleDraftText = view_.angleDraftText;
    const QSignalBlocker blendBlocker(inputs_.blend);
    const QSignalBlocker slabBlocker(inputs_.slabPixels);
    const QSignalBlocker planeBlocker(inputs_.activeMprPlane);
    const QSignalBlocker stepBlocker(inputs_.rotationStep);
    inputs_.blend->setCurrentIndex(view_.blendMode);
    if (view_.blendMode == 0) {
        inputs_.slabPixels->setRange(1, 1);
        inputs_.slabPixels->setValue(1);
    } else {
        inputs_.slabPixels->setRange(2, 64);
        inputs_.slabPixels->setValue(std::clamp(view_.slabPixels, 2, 64));
    }
    inputs_.activeMprPlane->setCurrentIndex(view_.activePlane);
    inputs_.rotationStep->setValue(view_.rotationStepDegrees);
    inputs_.rotationControls->setVisible(mode == mprInput::Mode::RotateCrosshair);
    inputs_.bodyControls->setVisible(mode == mprInput::Mode::RotateVolume);
    inputs_.applyBodyCenter->setVisible(mode == mprInput::Mode::RotateVolume);
    {
        const QSignalBlocker roiBlocker(views_.showReconstructionRoi);
        views_.showReconstructionRoi->setChecked(view_.showReconstructionRoi);
    }
    syncBodyAngles(view_.orientation, true);
    syncOffsetFields(true);
    bodyCenterDrafts_ = centerDrafts;
    bodyAngleDrafts_ = angleDrafts;
    view_.centerDrafts = centerDrafts;
    view_.centerDraftText = centerDraftText;
    view_.angleDrafts = angleDrafts;
    view_.angleDraftText = angleDraftText;
    for (std::size_t index = 0; index < inputs_.centers.size(); ++index)
        if (centerDrafts[index]) inputs_.centers[index]->setDraftText(centerDraftText[index]);
    for (std::size_t index = 0; index < inputs_.bodyAngles.size(); ++index)
        if (angleDrafts[index]) inputs_.bodyAngles[index]->setDraftText(angleDraftText[index]);
    grayWindow_.setMprWindowEndpoints(view_.windowEndpoints);
    setEditingAllowed(canEdit_());
}

void MprWorkspaceController::restoreModeState(mprInput::Mode mode, bool resetFit) {
    auto& target = mode == mprInput::Mode::RotateVolume ? bodyView_ : crosshairView_;
    const auto geometry = currentGeometry_();
    if (!geometry || !sliceSession_.hasVolume() || !target.pivot) return;
    Slices slices;
    const auto prepared = prepareModeSlices(*geometry, sliceSession_, target, slices, false);
    if (!prepared.success) {
        if (view_.orientation.mode() == mprInput::Mode::RotateVolume) inputs_.rotateVolume->setChecked(true);
        else inputs_.rotateCrosshair->setChecked(true);
        footer_.showMessage(prepared.error, 5000);
        return;
    }
    view_ = target;
    if (mode == mprInput::Mode::RotateVolume) inputs_.rotateVolume->setChecked(true);
    else inputs_.rotateCrosshair->setChecked(true);
    const auto centerDragButton = mode == mprInput::Mode::RotateVolume
        ? Qt::RightButton : Qt::LeftButton;
    for (auto* canvas : views_.canvases)
        canvas->setCenterDragButton(centerDragButton);
    {
        const QSignalBlocker blocker(inputs_.sliceIndex);
        inputs_.sliceIndex->setValue(view_.layer);
    }
    syncModeControls();
    showSlices(slices, resetFit);
    saveActiveModeState();
}

void MprWorkspaceController::setEditingAllowed(bool allowed) {
    const bool enabled = allowed && sliceSession_.hasVolume();
    if (!enabled) endDrag();
    for (auto* center : inputs_.centers) center->setEnabled(enabled);
    inputs_.sliceIndex->setEnabled(enabled);
    inputs_.rotateByStep->setEnabled(enabled);
    inputs_.applyBody->setEnabled(enabled);
    for (auto* count : inputs_.bodyRoiCounts)
        count->setEnabled(enabled && view_.orientation.mode() == mprInput::Mode::RotateVolume &&
                          view_.reconstructedGridRotation.has_value());
    inputs_.applyBodyCenter->setEnabled(enabled);
    inputs_.blend->setEnabled(allowed);
    inputs_.slabPixels->setEnabled(allowed && inputs_.blend->currentIndex() != 0);
    views_.reset->setEnabled(enabled && tabs_.currentWidget() == views_.page);
}

void MprWorkspaceController::tabChanged() {
    const bool inVolumeView = tabs_.currentWidget() == views_.page;
    views_.layouts->setEnabled(inVolumeView);
    views_.reset->setEnabled(inVolumeView && sliceSession_.hasVolume() && canEdit_());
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
    inputs_.applyBody->setVisible(bodyMode);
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
    inputs_.sliceIndexLabel->setText(QStringLiteral("交点 Z = %1 mm  |  层 %2 / %3")
        .arg(view_.pivot->z, 0, 'f', 2).arg(inputs_.sliceIndex->value()).arg(inputs_.sliceIndex->maximum()));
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
        sliceRequest(view_), dirtyViews, view_.rasters, preserveExtent, preserveSpacing,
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
    if (!crosshair) {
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
        ? QStringLiteral("左拖交点定位，右拖旋转十字线；本图不变，另两面重新切片。")
        : QStringLiteral("右键按住中心交点并拖动可平移体数据；从中心外按下并拖动可旋转体数据。三张切片的橙色 ROI 框保持固定。重建体位姿同步到参数，不会启动重建。"));
}

void MprWorkspaceController::changeRotationMode(int mode) {
    const auto tool = mode == 0 ? mprInput::Mode::RotateCrosshair : mprInput::Mode::RotateVolume;
    if (tool == view_.orientation.mode()) return;
    endDrag();
    saveActiveModeState();
    if (!modeStatesInitialized_) {
        view_.orientation.setMode(tool);
    }
    updateRotationHelp(mode);
    if (modeStatesInitialized_) {
        restoreModeState(tool, true);
    } else {
        if (tool == mprInput::Mode::RotateCrosshair) inputs_.rotateCrosshair->setChecked(true);
        else inputs_.rotateVolume->setChecked(true);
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
    inputs_.centerTitle->setToolTip(body ? QStringLiteral("当前体中心相对原体中心的世界 XYZ 位移。编辑后点击应用体中心。")
                                       : QStringLiteral("交点相对当前层的世界 XYZ 偏移；层滑块的 Z 位移单独计入。"));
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
}

void MprWorkspaceController::syncBodyAngles(const Orientation& orientation, bool discardDrafts) {
    if (discardDrafts) {
        bodyAngleDrafts_.fill(false);
        view_.angleDrafts.fill(false);
        view_.angleDraftText = {};
    } else bodyAngleDrafts_ = view_.angleDrafts;
    const auto euler = xyz(orientation.objectEulerDegrees());
    for (std::size_t index = 0; index < inputs_.bodyAngles.size(); ++index)
        if (!bodyAngleDrafts_[index]) writeNumber(inputs_.bodyAngles[index], euler[index]);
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
    if (view_.orientation.mode() != mprInput::Mode::RotateCrosshair) return;
    endDrag();
    const auto geometry = currentGeometry_();
    if (geometry && view_.pivot && canEdit_()) {
        auto offset = xyz(view_.locatorOffset);
        offset[index] = value;
        moveLocator(*geometry, mprVector(offset), view_.layer);
    }
    syncOffsetFields(false, index);
}

void MprWorkspaceController::changeLayer(int layer) {
    endDrag();
    const auto geometry = currentGeometry_();
    const int previousLayer = view_.layer;
    view_.layer = layer;
    if (geometry && canEdit_() && moveLocator(*geometry, view_.locatorOffset, layer)) {
        view_.layer = layer;
        saveActiveModeState();
        syncOffsetFields(true);
    } else {
        view_.layer = previousLayer;
        const QSignalBlocker blocker(inputs_.sliceIndex);
        inputs_.sliceIndex->setValue(previousLayer);
    }
}

bool MprWorkspaceController::checkNumber(QAbstractSpinBox* field) {
    const auto error = numberInputError(*field);
    if (error.isEmpty()) return true;
    footer_.showMessage(error, 7000);
    field->setFocus(Qt::OtherFocusReason);
    return false;
}

void MprWorkspaceController::applyBodyCenter() {
    if (view_.orientation.mode() != mprInput::Mode::RotateVolume || !canEdit_()) return;
    const auto geometry = currentGeometry_();
    if (!geometry || !view_.pivot) return;
    for (auto* center : inputs_.centers)
        if (!checkNumber(center)) return;
    endDrag();
    const auto previous = bodyOffset(*geometry);
    auto offset = xyz(previous);
    for (std::size_t index = 0; index < inputs_.centers.size(); ++index) {
        const auto* field = inputs_.centers[index];
        const double value = field->enteredValue();
        if (bodyCenterDrafts_[index] || value != field->value()) offset[index] = value;
    }
    const auto delta = mprVector(offset) - previous;
    if (mprInput::Dot(delta, delta) == 0 || commitMpr(*geometry, view_.orientation, *view_.pivot,
        view_.orientation.translateSourceShift(view_.sourceShift, delta), view_.locatorOffset,
        view_.centers, allMprViews, true, BodyEdit::Translate)) syncOffsetFields(true);
}

void MprWorkspaceController::rotateByStep() {
    if (!checkNumber(inputs_.rotationStep)) return;
    endDrag();
    const double angle = inputs_.rotationStep->enteredValue();
    if (angle == 0.0 || view_.orientation.mode() != mprInput::Mode::RotateCrosshair) return;
    const auto index = static_cast<std::size_t>(inputs_.activeMprPlane->currentIndex());
    auto candidate = view_.orientation;
    if (candidate.drag(mprInput::Planes[index], angle) && applyOrientation(candidate, index))
        writeNumber(inputs_.rotationStep, 0);
}

void MprWorkspaceController::applyBodyAngles() {
    for (auto* angle : inputs_.bodyAngles)
        if (!checkNumber(angle)) return;
    endDrag();
    if (view_.orientation.mode() != mprInput::Mode::RotateVolume) return;
    auto candidate = view_.orientation;
    auto euler = xyz(candidate.objectEulerDegrees());
    bool edited = false;
    for (std::size_t index = 0; index < inputs_.bodyAngles.size(); ++index) {
        const auto* field = inputs_.bodyAngles[index];
        const double value = field->enteredValue();
        if (!bodyAngleDrafts_[index] && value == field->value()) continue;
        euler[index] = value;
        edited = true;
    }
    if (edited && candidate.setObjectEuler(mprVector(euler)) && applyOrientation(candidate, 0))
    {
        syncBodyAngles(candidate, true);
        saveActiveModeState();
    }
}

void MprWorkspaceController::resetViews() {
    endDrag();
    const auto geometry = currentGeometry_();
    if (!geometry || !view_.pivot || !canEdit_()) return;
    auto* slider = inputs_.sliceIndex;
    const int layer = (slider->maximum() - slider->minimum()) / 2 + slider->minimum();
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
    const QSignalBlocker blockLayer(slider);
    const int previousLayer = slider->value();
    slider->setValue(layer);
    const bool preserveBodySupport = candidate.mode() == mprInput::Mode::RotateVolume && !resetReconstruction;
    if (!commitMpr(*geometry, candidate, *pivot, shift, {}, centers, allMprViews, false,
                   resetReconstruction ? BodyEdit::Rotate : BodyEdit::None, preserveBodySupport)) {
        slider->setValue(previousLayer);
        return;
    }
    view_.layer = layer;
    if (view_.orientation.mode() == mprInput::Mode::RotateCrosshair) crosshairView_ = view_;
    else bodyView_ = view_;
    syncOffsetFields(true);
    syncBodyAngles(candidate, resetReconstruction || !view_.reconstructedGridRotation);
    writeNumber(inputs_.rotationStep, 0);
    inputs_.activeMprPlane->setCurrentIndex(0);
    view_.rotationStepDegrees = 0.0;
    view_.activePlane = 0;
    grayWindow_.resetMprWindow();
    view_.windowEndpoints = grayWindow_.mprWindowEndpoints();
    if (view_.orientation.mode() == mprInput::Mode::RotateCrosshair) crosshairView_ = view_;
    else bodyView_ = view_;
    for (auto* canvas : views_.canvases) canvas->resetZoomToFit();
}

void MprWorkspaceController::changeBlend(int mode) {
    auto* pixels = inputs_.slabPixels;
    const QSignalBlocker blocker(pixels);
    if (mode == 0) {
        if (view_.blendMode != 0) view_.previousSlabPixels = pixels->value();
        pixels->setRange(1, 1);
        pixels->setEnabled(false);
    } else if (pixels->maximum() == 1) {
        pixels->setRange(2, 64);
        pixels->setValue(std::clamp(view_.previousSlabPixels, 2, 64));
        pixels->setEnabled(true);
    }
    view_.blendMode = mode;
    view_.slabPixels = pixels->value();
    if (mode != 0) view_.previousSlabPixels = view_.slabPixels;
    refreshSlab();
}

void MprWorkspaceController::refreshSlab() {
    endDrag();
    const auto geometry = currentGeometry_();
    if (geometry && view_.pivot && canEdit_())
        commitMpr(*geometry, view_.orientation, *view_.pivot, view_.sourceShift, view_.locatorOffset,
                  view_.centers, allMprViews);
}

void MprWorkspaceController::saveSliceSettings() {
    const std::array<QAbstractSpinBox*, 4> fields{
        inputs_.centers[0], inputs_.centers[1], inputs_.centers[2], inputs_.slabPixels};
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
    nlohmann::json settings = {
        {"formatVersion", 2},
        {"centerOffsetMm", xyz(view_.locatorOffset)},
        {"bodyRotationDegrees", xyz(view_.orientation.objectEulerDegrees())},
        {"inverseSourceShiftMm", xyz(view_.sourceShift)},
        {"sliceIndex", inputs_.sliceIndex->value()},
        {"thickSlab", inputs_.blend->currentText().toStdString()},
        {"slabPixels", inputs_.slabPixels->isEnabled() ? inputs_.slabPixels->enteredValue() : 1}
    };
    if (view_.pivot) {
        settings["pivotWorldMm"] = xyz(*view_.pivot);
        if (const auto geometry = currentGeometry_()) settings["objectCenterOffsetMm"] = xyz(bodyOffset(*geometry));
        constexpr std::array names{"XY", "XZ", "YZ"};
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
    const QString path = QFileDialog::getSaveFileName(&window_, "保存切片参数", "slice.json", "JSON (*.json)");
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::critical(&window_, "保存失败", file.errorString());
        return;
    }
    file.write(QByteArray::fromStdString(settings.dump(2)));
    footer_.showMessage("切片参数已保存");
}

} // namespace vg::ui
