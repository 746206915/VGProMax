#include "MprWorkspaceController.h"
#include "../reconstruction/ReconPanel.h"

#include "../../app/AppSliceSession.h"
#include "../../app/StartupLog.h"
#include "../widgets/GrayscaleWindowController.h"

#include <QLabel>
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
    return ReferenceSnapshot(crosshairView_, bodyView_);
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
            next.crosshair_, next.body_, next.activeMode_, gridRotation);
    } else {
        plan = prepareInitialVolume(geometry, candidate,
            next.crosshair_, next.body_, next.activeMode_, gridRotation);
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
    mprInput::Mode mode, int layer, std::optional<BodyRotation> gridRotation) const {
    state = {};
    state.layer = layer;
    state.orientation.setMode(mode);
    const auto grid = mprGrid(geometry);
    const bool reconstructedGrid = gridRotation.has_value();
    state.layerOnGridZ = reconstructedGrid;
    if (gridRotation) state.orientation.setReferenceRotation(*gridRotation);
    state.pivot = mprInput::CommonPivot(grid, {}, static_cast<std::uint32_t>(layer), reconstructedGrid);
    if (!state.pivot) return;
    state.fixedRoiGrid = grid;
    state.rasters = mpr::planner::fixedGridRasters(*state.fixedRoiGrid, state.orientation);
    if (reconstructedGrid) {
        if (mode == mprInput::Mode::RotateVolume)
            state.reconstructedGridRotation = gridRotation;
    }
    state.centers = mprImageCenters(geometry, state.orientation, *state.pivot);
    state.samplingCenters = state.centers;
    initializeDisplayFrameSizes(state);
    if (mode == mprInput::Mode::RotateVolume && reconstructedGrid)
        state.bodyFrameSupportExtents = mpr::planner::mprBodyFrameSupportExtents(
            geometry, mprBodyCenter(geometry, state.orientation, *state.pivot, state.sourceShift), state.centers);
    state.blendModes = mode == view_.orientation.mode() ? view_.blendModes : std::array<int, 3>{};
    state.slabPixels = mode == view_.orientation.mode() ? view_.slabPixels : std::array<int, 3>{1, 1, 1};
    state.previousSlabPixels = mode == view_.orientation.mode()
        ? view_.previousSlabPixels : std::array<int, 3>{5, 5, 5};
    state.windowEndpoints = mode == view_.orientation.mode() ? view_.windowEndpoints : grayWindow_.mprWindowEndpoints();
}

void MprWorkspaceController::prepareReconstructionModeState(const app::VolumeGeometry& geometry,
    const ViewState& previous, ViewState& next,
    std::optional<BodyRotation> gridRotation) const {
    next = previous;
    next.orientation.setObjectRotation({});
    next.orientation.setReferenceRotation(gridRotation.value_or(BodyRotation{}));
    next.reconstructedGridRotation = gridRotation;
    next.layerOnGridZ = gridRotation.has_value();
    next.sliceRotationAngles.fill(0.0);
    next.sourceShift = {};
    next.fixedRoiGrid = mprGrid(geometry);
    next.bodyFrameSupportExtents = {};
    next.centers = {};
    next.locatorOffset = {};
    next.centerDrafts.fill(false);
    next.centerDraftText = {};
    next.layer = static_cast<int>((geometry.sizeXYZ[2] - 1) / 2);
    next.pivot = mprInput::CommonPivot(mprGrid(geometry), {}, static_cast<std::uint32_t>(next.layer),
                                        gridRotation.has_value());
    if (!next.pivot) return;
    next.centers = mprImageCenters(geometry, next.orientation, *next.pivot);
    next.samplingCenters = next.centers;
    for (std::size_t index = 0; index < next.samplingCenters.size(); ++index) {
        next.displayFrameCenters[index] = next.centers[index];
        next.displayFrameInitialized[index] = true;
    }
    if (previous.orientation.mode() == mprInput::Mode::RotateVolume && !gridRotation)
        next.bodyFrameSupportExtents = mpr::planner::mprBodyFrameSupportExtents(
            geometry, mprBodyCenter(geometry, next.orientation, *next.pivot, next.sourceShift), next.centers);
    next.samplingCentersMappedToGrid = true;
    next.rasters = {};
    next.rasters = mpr::planner::fixedGridRasters(*next.fixedRoiGrid, next.orientation);
}

MprSlicePlanResult MprWorkspaceController::prepareInitialVolume(const app::VolumeGeometry& geometry,
    const app::AppSliceSession& candidate, ViewState& crosshair, ViewState& body,
    mprInput::Mode activeMode, std::optional<BodyRotation> gridRotation) const {
    productLog::event(productLog::Level::Info, "slice.mpr.initial.begin");
    const int layer = static_cast<int>((geometry.sizeXYZ[2] - 1) / 2);
    initializeModeState(geometry, crosshair, mprInput::Mode::RotateCrosshair, layer, gridRotation);
    initializeModeState(geometry, body, mprInput::Mode::RotateVolume, layer, gridRotation);
    auto& active = activeMode == mprInput::Mode::RotateVolume ? body : crosshair;
    auto plan = prepareMprSlices(geometry, candidate,
        mprSampleFrames(geometry, active.orientation, *active.pivot, active.sourceShift, active.centers),
        sliceRequests(active), allMprViews, active.rasters, gridRotation.has_value(), false);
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
    ViewState& crosshair, ViewState& body, mprInput::Mode activeMode,
    std::optional<BodyRotation> gridRotation) const {
    prepareReconstructionModeState(geometry, previous.crosshair_, crosshair, gridRotation);
    prepareReconstructionModeState(geometry, previous.body_, body, gridRotation);
    auto& active = activeMode == mprInput::Mode::RotateVolume ? body : crosshair;

    // The committed reconstruction already includes the submitted body pose in
    // its voxel axes and center. Sample its three fixed output-grid faces.
    auto plan = prepareMprSlices(geometry, candidate,
        active.samplingCentersMappedToGrid
            ? reconstructionSampleFrames(geometry, active.orientation, active.samplingCenters)
            : mprSampleFrames(geometry, active.orientation, *active.pivot, active.sourceShift, active.centers),
        sliceRequests(active), allMprViews, active.rasters, gridRotation.has_value(), false);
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
    const bool fixedReconstructionRoi = state.orientation.mode() == mprInput::Mode::RotateVolume &&
                                        state.reconstructedGridRotation.has_value();
    auto prepared = prepareMprSlices(geometry, candidate,
        mprSampleFrames(geometry, state.orientation, *state.pivot, state.sourceShift, state.centers),
        sliceRequests(state), allMprViews, state.rasters, keepRaster || fixedReconstructionRoi,
        false, fixedReconstructionRoi ? std::array<double, 3>{} : state.bodyFrameSupportExtents);
    if (prepared.success) {
        state.rasters = prepared.slices.rasters;
        initializeDisplayFrameSizes(state);
        slices = std::move(prepared.slices);
    }
    return prepared;
}

void MprWorkspaceController::installVolume(PreparedVolume&& prepared) {
    endDrag();
    sliceAngleDrafts_.fill(false);
    crosshairView_ = std::move(prepared.crosshair_);
    bodyView_ = std::move(prepared.body_);
    modeStatesInitialized_ = true;
    view_ = prepared.activeMode_ == mprInput::Mode::RotateVolume ? bodyView_ : crosshairView_;
    view_.windowEndpoints = crosshairView_.windowEndpoints = bodyView_.windowEndpoints =
        grayWindow_.mprWindowEndpoints();
    updateRotationHelp(prepared.activeMode_);
    const auto centerDragButton = prepared.activeMode_ == mprInput::Mode::RotateVolume
        ? Qt::RightButton : Qt::LeftButton;
    for (auto* canvas : views_.canvases)
        canvas->setCenterDragButton(centerDragButton);
    syncModeControls();
    const auto geometry = currentGeometry_();
    for (auto* state : {&crosshairView_, &bodyView_}) {
        if (!state->fixedRoiGrid && geometry) state->fixedRoiGrid = mprGrid(*geometry);
        if (!state->fixedRoiGrid) continue;
        if (!state->reconstructedGridRotation && geometry) {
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
    sliceAngleDrafts_.fill(false);
    const auto mode = view_.orientation.mode();
    view_ = {};
    crosshairView_ = {};
    bodyView_ = {};
    crosshairView_.orientation.setMode(mprInput::Mode::RotateCrosshair);
    bodyView_.orientation.setMode(mprInput::Mode::RotateVolume);
    view_.orientation.setMode(mode);
    modeStatesInitialized_ = false;
    updateRotationHelp(mode);
    syncModeControls();
    syncSliceAngles(true);
    syncBodyAngles(bodyView_.orientation, true);
    syncOffsetFields(true);
    grayWindow_.installMprHistogram({}, {});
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
