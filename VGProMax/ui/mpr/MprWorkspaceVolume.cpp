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
using mpr::planner::MprSlicePlanResult;
using mpr::planner::mprGrid;
using mpr::planner::mprImageCenters;
using mpr::planner::mprSampleFrames;
using mpr::planner::mprVector;
using mpr::planner::prepareMprSlices;
using mpr::planner::reconstructionSampleFrames;

std::optional<MprWorkspaceController::ReferenceSnapshot> MprWorkspaceController::referenceSnapshot() const {
    const auto geometry = currentGeometry_();
    if (!geometry || !view_.pivot) return std::nullopt;
    return ReferenceSnapshot(view_, *geometry);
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
    next.view_.layer = next.maxLayer_ / 2;
    const bool reuseReference = previous &&
        std::all_of(previous->view_.rasters.begin(), previous->view_.rasters.end(), [](const Raster& raster) {
            return raster.width > 0 && raster.height > 0 && raster.spacing > 0;
        });
    auto plan = reuseReference ? prepareReconstructionVolume(geometry, candidate, *previous, next.view_)
                               : prepareInitialVolume(geometry, candidate, next.view_);
    error = std::move(plan.error);
    if (!plan.success) return std::nullopt;
    next.view_.reconstructedGridRotation = gridRotation;
    next.slices_ = std::move(plan.slices);
    return next;
}

MprSlicePlanResult MprWorkspaceController::prepareInitialVolume(const app::VolumeGeometry& geometry,
    const app::AppSliceSession& candidate, ViewState& initial) const {
    productLog::event(productLog::Level::Info, "slice.mpr.initial.begin");
    initial.orientation.setMode(view_.orientation.mode());
    initial.pivot = mprInput::CommonPivot(mprGrid(geometry), {}, static_cast<std::uint32_t>(initial.layer));
    if (!initial.pivot) {
        productLog::event(productLog::Level::Error, "error.slice.mpr.initial");
        return {false, {}, QStringLiteral("无法确定三向切面交点。")};
    }
    initial.fixedRoiGrid = mprGrid(geometry);
    initial.centers = mprImageCenters(geometry, initial.orientation, *initial.pivot);
    initial.samplingCenters = initial.centers;
    auto plan = prepareMprSlices(geometry, candidate,
        mprSampleFrames(geometry, initial.orientation, *initial.pivot, {}, initial.centers), sliceRequest(),
        allMprViews, {});
    productLog::event(plan.success ? productLog::Level::Info : productLog::Level::Error,
                      plan.success ? "slice.mpr.initial.ready" : "error.slice.mpr.initial");
    return plan;
}

MprSlicePlanResult MprWorkspaceController::prepareReconstructionVolume(const app::VolumeGeometry& geometry,
    const app::AppSliceSession& candidate, const ReferenceSnapshot& previous, ViewState& initial) const {
    initial = previous.view_;
    initial.orientation.setObjectRotation({});
    initial.sourceShift = {};
    initial.fixedRoiGrid = mprGrid(geometry);

    // The new output grid already includes the submitted pose. Keep the old
    // preview's sampling centers in absolute world coordinates. VolumeSlice
    // subtracts the new center and projects onto the new voxel axes.
    const auto grid = mprGrid(geometry);
    const auto& old = previous.geometry_;
    for (std::size_t index = 0; index < initial.samplingCenters.size(); ++index) {
        const auto source = initial.samplingCenters[index];
        const auto offset = source - mprVector(geometry.centerMm);
        const Vec3 local{mprInput::Dot(offset, grid.axes[0]), mprInput::Dot(offset, grid.axes[1]),
                         mprInput::Dot(offset, grid.axes[2])};
        mpr::planner::appendMprDiagnostic(QStringLiteral(
            "MPR_RECON_COORD_DIAGNOSTIC axis=%1 sourcePoint=(%2,%3,%4) "
            "oldCenter=(%5,%6,%7) oldAxisX=(%8,%9,%10) oldAxisY=(%11,%12,%13) oldAxisZ=(%14,%15,%16) "
            "globalWorld=(%17,%18,%19) newLocalProjection=(%20,%21,%22) "
            "requestOffset=(%23,%24,%25)")
            .arg(static_cast<int>(index))
            .arg(source.x, 0, 'f', 9).arg(source.y, 0, 'f', 9).arg(source.z, 0, 'f', 9)
            .arg(old.centerMm[0], 0, 'f', 9).arg(old.centerMm[1], 0, 'f', 9).arg(old.centerMm[2], 0, 'f', 9)
            .arg(old.axisX[0], 0, 'f', 9).arg(old.axisX[1], 0, 'f', 9).arg(old.axisX[2], 0, 'f', 9)
            .arg(old.axisY[0], 0, 'f', 9).arg(old.axisY[1], 0, 'f', 9).arg(old.axisY[2], 0, 'f', 9)
            .arg(old.axisZ[0], 0, 'f', 9).arg(old.axisZ[1], 0, 'f', 9).arg(old.axisZ[2], 0, 'f', 9)
            .arg(source.x, 0, 'f', 9).arg(source.y, 0, 'f', 9).arg(source.z, 0, 'f', 9)
            .arg(local.x, 0, 'f', 9).arg(local.y, 0, 'f', 9).arg(local.z, 0, 'f', 9)
            .arg(offset.x, 0, 'f', 9).arg(offset.y, 0, 'f', 9).arg(offset.z, 0, 'f', 9));
    }
    auto plan = prepareMprSlices(geometry, candidate,
        reconstructionSampleFrames(geometry, initial.orientation, initial.samplingCenters), sliceRequest(),
        allMprViews, initial.rasters);
    productLog::event(plan.success ? productLog::Level::Info : productLog::Level::Error,
                      plan.success ? "slice.mpr.reconstruction-reference.ready" : "error.slice.mpr.reconstruction-reference");
    return plan;
}

void MprWorkspaceController::installVolume(PreparedVolume&& prepared) {
    endDrag();
    {
        const QSignalBlocker blocker(inputs_.sliceIndex);
        inputs_.sliceIndex->setRange(0, prepared.maxLayer_);
        inputs_.sliceIndex->setValue(prepared.view_.layer);
        inputs_.sliceIndex->setEnabled(true);
    }
    view_ = std::move(prepared.view_);
    syncBodyAngles(view_.orientation, true);
    const auto counts = reconPanel_.outputGridCounts();
    const auto spacing = reconPanel_.outputGridSpacing();
    if (view_.fixedRoiGrid) {
        view_.fixedRoiGrid->sizeXYZ = counts;
        view_.fixedRoiGrid->spacingMm = spacing;
    }
    syncBodyRoiGrid();
    syncOffsetFields(true);
    showSlices(prepared.slices_);
    tabs_.setCurrentWidget(views_.page);
}

void MprWorkspaceController::clearVolume() {
    endDrag();
    const auto mode = view_.orientation.mode();
    view_ = {};
    view_.orientation.setMode(mode);
    syncBodyAngles(view_.orientation, true);
    syncOffsetFields(true);
    grayWindow_.installMprHistogram({}, {});
    const QSignalBlocker blocker(inputs_.sliceIndex);
    inputs_.sliceIndex->setRange(0, 0);
    inputs_.sliceIndex->setEnabled(false);
    inputs_.sliceIndexLabel->setText(QStringLiteral("未加载体数据"));
    inputs_.outputSpacing->clear();
    // Clearing the slice restores fit for the next volume. Live slice
    // updates preserve each canvas's individual zoom.
    for (auto* canvas : views_.canvases) {
        canvas->setCrosshairOverlay(std::nullopt);
        canvas->setSlice({});
    }
    setEditingAllowed(false);
    refreshReconstructionRoi();
}

} // namespace vg::ui
