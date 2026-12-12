#include "MprWorkspaceController.h"
#include "../reconstruction/ReconPanel.h"

#include "../../app/AppSliceSession.h"
#include "../../app/StartupLog.h"
#include "../widgets/GrayscaleWindowController.h"

#include <QLabel>
#include <QSignalBlocker>
#include <QSlider>
#include <QTabWidget>

#include <algorithm>
#include <limits>
#include <utility>

namespace vg::ui {
namespace mprInput = mpr::interaction;
namespace productLog = vg::startup;
using mpr::planner::allMprViews;
using mpr::planner::mprBodyCenter;
using mpr::planner::MprSlicePlanResult;
using mpr::planner::mprGrid;
using mpr::planner::mprImageCenters;
using mpr::planner::mprSampleFrames;
using mpr::planner::mprVector;
using mpr::planner::prepareMprSlices;
using mpr::planner::reconstructionSampleFrames;

std::optional<MprWorkspaceController::ReferenceSnapshot> MprWorkspaceController::referenceSnapshot() {
    const auto geometry = currentGeometry_();
    if (!geometry || !view_.pivot) return std::nullopt;
    saveActiveModeState();
    return ReferenceSnapshot(crosshairView_, bodyView_, *geometry);
}

std::optional<MprWorkspaceController::PreparedVolume> MprWorkspaceController::prepareVolume(
    const app::VolumeGeometry& geometry, const app::AppSliceSession& candidate, QString& error,
    const ReferenceSnapshot* previous, std::optional<BodyRotation> gridRotation) const {
    const auto depth = geometry.sizeXYZ[2];
    if (!depth || depth - 1 > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
        error = QStringLiteral("体数据层数超出滑块范围。");
        return std::nullopt;
    }

    PreparedVolume next;
    next.maxLayer_ = static_cast<int>(depth - 1);
    next.activeMode_ = view_.orientation.mode();
    next.crosshair_.layer = next.body_.layer = next.maxLayer_ / 2;
    MprSlicePlanResult plan;
    if (previous) {
        plan = prepareReconstructionVolume(geometry, candidate, *previous,
            next.crosshair_, next.body_, next.activeMode_);
    } else {
        plan = prepareInitialVolume(geometry, candidate,
            next.crosshair_, next.body_, next.activeMode_, gridRotation.has_value());
    }
    error = std::move(plan.error);
    if (!plan.success) return std::nullopt;

    next.body_.reconstructedGridRotation = gridRotation;
    next.crosshair_.reconstructedGridRotation.reset();
    next.slices_ = std::move(plan.slices);
    auto& active = next.activeMode_ == mprInput::Mode::RotateVolume ? next.body_ : next.crosshair_;
    active.rasters = next.slices_.rasters;
    return next;
}

void MprWorkspaceController::initializeModeState(const app::VolumeGeometry& geometry, ViewState& state,
    mprInput::Mode mode, int layer, bool useReconstructionGrid) const {
    state = {};
    state.layer = layer;
    state.orientation.setMode(mode);
    state.pivot = mprInput::CommonPivot(mprGrid(geometry), {}, static_cast<std::uint32_t>(layer));
    if (!state.pivot) return;
    state.fixedRoiGrid = mprGrid(geometry);
    if (useReconstructionGrid) {
        state.fixedRoiGrid->sizeXYZ = reconPanel_.outputGridCounts();
        state.fixedRoiGrid->spacingMm = reconPanel_.outputGridSpacing();
    }
    state.centers = mprImageCenters(geometry, state.orientation, *state.pivot);
    state.samplingCenters = state.centers;
    initializeDisplayFrameSizes(state);
    if (mode == mprInput::Mode::RotateVolume && useReconstructionGrid)
        state.bodyFrameSupportExtents = mpr::planner::mprBodyFrameSupportExtents(
            geometry, mprBodyCenter(geometry, state.orientation, *state.pivot, state.sourceShift), state.centers);
    state.blendMode = mode == view_.orientation.mode() ? view_.blendMode : 0;
    state.slabPixels = mode == view_.orientation.mode() ? view_.slabPixels : 1;
    state.previousSlabPixels = mode == view_.orientation.mode() ? view_.previousSlabPixels : 5;
    state.activePlane = mode == mprInput::Mode::RotateCrosshair ? inputs_.activeMprPlane->currentIndex() : 0;
    state.rotationStepDegrees = mode == mprInput::Mode::RotateCrosshair ? inputs_.rotationStep->value() : 0.0;
    state.windowEndpoints = mode == view_.orientation.mode() ? view_.windowEndpoints : grayWindow_.mprWindowEndpoints();
}

void MprWorkspaceController::prepareReconstructionModeState(const app::VolumeGeometry& geometry,
    const app::VolumeGeometry& previousGeometry, const ViewState& previous, ViewState& next) const {
    const bool bodyMode = previous.orientation.mode() == mprInput::Mode::RotateVolume;
    const auto previousBodyCenter = bodyMode && previous.pivot
        ? mprBodyCenter(previousGeometry, previous.orientation, *previous.pivot, previous.sourceShift)
        : mprVector(previousGeometry.centerMm);
    next = previous;
    next.orientation.setObjectRotation({});
    next.sourceShift = {};
    next.fixedRoiGrid = mprGrid(geometry);
    next.fixedRoiGrid->sizeXYZ = reconPanel_.outputGridCounts();
    next.fixedRoiGrid->spacingMm = reconPanel_.outputGridSpacing();
    next.bodyFrameSupportExtents = {};
    next.centers = {};
    next.locatorOffset = {};
    next.layer = std::clamp(next.layer, 0, static_cast<int>(geometry.sizeXYZ[2]) - 1);
    next.pivot = mprInput::CommonPivot(mprGrid(geometry), {}, static_cast<std::uint32_t>(next.layer));
    if (!next.pivot) return;
    next.centers = mprImageCenters(geometry, next.orientation, *next.pivot);
    if (bodyMode) {
        next.sourceShift = mprVector(geometry.centerMm) - previousBodyCenter;
        for (std::size_t index = 0; index < next.samplingCenters.size(); ++index) {
            next.samplingCenters[index] = next.orientation.sourcePoint(next.centers[index], *next.pivot) + next.sourceShift;
            next.displayFrameCenters[index] = next.centers[index];
            next.displayFrameInitialized[index] = true;
        }
    } else {
        next.samplingCenters = next.centers;
    }
    if (bodyMode)
        next.bodyFrameSupportExtents = mpr::planner::mprBodyFrameSupportExtents(
            geometry, mprBodyCenter(geometry, next.orientation, *next.pivot, next.sourceShift), next.centers);
    next.samplingCentersMappedToGrid = true;
    next.rasters = {};
}

MprSlicePlanResult MprWorkspaceController::prepareInitialVolume(const app::VolumeGeometry& geometry,
    const app::AppSliceSession& candidate, ViewState& crosshair, ViewState& body,
    mprInput::Mode activeMode, bool useReconstructionGrid) const {
    productLog::event(productLog::Level::Info, "slice.mpr.initial.begin");
    const int layer = static_cast<int>(geometry.sizeXYZ[2] / 2);
    initializeModeState(geometry, crosshair, mprInput::Mode::RotateCrosshair, layer, useReconstructionGrid);
    initializeModeState(geometry, body, mprInput::Mode::RotateVolume, layer, useReconstructionGrid);
    auto& active = activeMode == mprInput::Mode::RotateVolume ? body : crosshair;
    auto plan = prepareMprSlices(geometry, candidate,
        mprSampleFrames(geometry, active.orientation, *active.pivot, active.sourceShift, active.centers),
        sliceRequest(active), allMprViews, active.rasters, false,
        activeMode == mprInput::Mode::RotateVolume,
        activeMode == mprInput::Mode::RotateVolume && useReconstructionGrid
            ? active.bodyFrameSupportExtents : std::array<double, 3>{});
    if (plan.success) {
        active.rasters = plan.slices.rasters;
        initializeDisplayFrameSizes(active);
    }
    productLog::event(plan.success ? productLog::Level::Info : productLog::Level::Error,
        plan.success ? "slice.mpr.initial.ready" : "error.slice.mpr.initial");
    return plan;
}

MprSlicePlanResult MprWorkspaceController::prepareReconstructionVolume(const app::VolumeGeometry& geometry,
    const app::AppSliceSession& candidate, const ReferenceSnapshot& previous,
    ViewState& crosshair, ViewState& body, mprInput::Mode activeMode) const {
    prepareReconstructionModeState(geometry, previous.geometry_, previous.crosshair_, crosshair);
    prepareReconstructionModeState(geometry, previous.geometry_, previous.body_, body);
    auto& active = activeMode == mprInput::Mode::RotateVolume ? body : crosshair;

    // The committed reconstruction already includes the body transform in its
    // voxel axes and center. Do not rotate those axes a second time for slicing.
    auto plan = prepareMprSlices(geometry, candidate,
        active.samplingCentersMappedToGrid
            ? reconstructionSampleFrames(geometry, active.orientation, active.samplingCenters)
            : mprSampleFrames(geometry, active.orientation, *active.pivot, active.sourceShift, active.centers),
        sliceRequest(active), allMprViews, active.rasters, false,
        activeMode == mprInput::Mode::RotateVolume,
        activeMode == mprInput::Mode::RotateVolume ? active.bodyFrameSupportExtents : std::array<double, 3>{});
    if (plan.success) {
        active.rasters = plan.slices.rasters;
        initializeDisplayFrameSizes(active);
    }
    productLog::event(plan.success ? productLog::Level::Info : productLog::Level::Error,
        plan.success ? "slice.mpr.reconstruction-reference.ready" : "error.slice.mpr.reconstruction-reference");
    return plan;
}

MprSlicePlanResult MprWorkspaceController::prepareModeSlices(const app::VolumeGeometry& geometry,
    const app::AppSliceSession& candidate, ViewState& state, Slices& slices, bool keepRaster) const {
    auto prepared = prepareMprSlices(geometry, candidate,
        mprSampleFrames(geometry, state.orientation, *state.pivot, state.sourceShift, state.centers),
        sliceRequest(state), allMprViews, state.rasters, keepRaster,
        state.orientation.mode() == mprInput::Mode::RotateVolume,
        state.orientation.mode() == mprInput::Mode::RotateVolume ? state.bodyFrameSupportExtents
                                                                  : std::array<double, 3>{});
    if (prepared.success) {
        state.rasters = prepared.slices.rasters;
        initializeDisplayFrameSizes(state);
        slices = std::move(prepared.slices);
    }
    return prepared;
}

void MprWorkspaceController::installVolume(PreparedVolume&& prepared) {
    endDrag();
    crosshairView_ = std::move(prepared.crosshair_);
    bodyView_ = std::move(prepared.body_);
    modeStatesInitialized_ = true;
    view_ = prepared.activeMode_ == mprInput::Mode::RotateVolume ? bodyView_ : crosshairView_;
    view_.windowEndpoints = crosshairView_.windowEndpoints = bodyView_.windowEndpoints =
        grayWindow_.mprWindowEndpoints();
    {
        const QSignalBlocker blocker(inputs_.sliceIndex);
        inputs_.sliceIndex->setRange(0, prepared.maxLayer_);
        inputs_.sliceIndex->setValue(view_.layer);
        inputs_.sliceIndex->setEnabled(true);
    }
    if (prepared.activeMode_ == mprInput::Mode::RotateVolume) inputs_.rotateVolume->setChecked(true);
    else inputs_.rotateCrosshair->setChecked(true);
    const auto centerDragButton = prepared.activeMode_ == mprInput::Mode::RotateVolume
        ? Qt::RightButton : Qt::LeftButton;
    for (auto* canvas : views_.canvases)
        canvas->setCenterDragButton(centerDragButton);
    syncModeControls();
    const auto counts = reconPanel_.outputGridCounts();
    const auto spacing = reconPanel_.outputGridSpacing();
    const auto geometry = currentGeometry_();
    for (auto* state : {&crosshairView_, &bodyView_}) {
        if (!state->fixedRoiGrid && geometry) state->fixedRoiGrid = mprGrid(*geometry);
        if (!state->fixedRoiGrid) continue;
        if (state->reconstructedGridRotation) {
            state->fixedRoiGrid->sizeXYZ = counts;
            state->fixedRoiGrid->spacingMm = spacing;
        } else if (geometry) {
            state->fixedRoiGrid = mprGrid(*geometry);
        }
        initializeDisplayFrameSizes(*state);
    }
    syncBodyRoiGrid();
    syncOffsetFields(true);
    showSlices(prepared.slices_);
    for (auto* canvas : views_.canvases) canvas->resetZoomToFit();
    tabs_.setCurrentWidget(views_.page);
}

void MprWorkspaceController::clearVolume() {
    endDrag();
    const auto mode = view_.orientation.mode();
    view_ = {};
    crosshairView_ = {};
    bodyView_ = {};
    crosshairView_.orientation.setMode(mprInput::Mode::RotateCrosshair);
    bodyView_.orientation.setMode(mprInput::Mode::RotateVolume);
    view_.orientation.setMode(mode);
    modeStatesInitialized_ = false;
    if (mode == mprInput::Mode::RotateVolume) inputs_.rotateVolume->setChecked(true);
    else inputs_.rotateCrosshair->setChecked(true);
    syncModeControls();
    syncBodyAngles(view_.orientation, true);
    syncOffsetFields(true);
    grayWindow_.installMprHistogram({}, {});
    const QSignalBlocker blocker(inputs_.sliceIndex);
    inputs_.sliceIndex->setRange(0, 0);
    inputs_.sliceIndex->setEnabled(false);
    inputs_.sliceIndexLabel->setText(QStringLiteral("未加载体数据"));
    inputs_.outputSpacing->clear();
    for (auto* canvas : views_.canvases) {
        canvas->setCrosshairOverlay(std::nullopt);
        canvas->setReconstructionRoiOverlay(std::nullopt);
        canvas->setSlice({});
    }
    setEditingAllowed(false);
    refreshReconstructionRoi();
}

} // namespace vg::ui
