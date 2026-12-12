#include "MprWorkspaceController.h"

#include "../../app/StartupLog.h"

#include <QComboBox>
#include <QEvent>

#include <cmath>
#include <utility>

namespace vg::ui {
namespace mprInput = mpr::interaction;
namespace productLog = vg::startup;
using mpr::planner::allMprViews;
using mpr::planner::mprMovedPlanes;
using mpr::planner::mprPivotSourceUv;

bool MprWorkspaceController::eventFilter(QObject* watched, QEvent* event) {
    if (centerDrag_ && watched == views_.canvases[centerDrag_->view]) {
        // The active raster and mapping belong to the press. A viewport
        // resize or DPR change invalidates that mapping.
        if (event->type() == QEvent::Wheel) {
            event->accept();
            return true;
        }
        if (event->type() == QEvent::Resize || event->type() == QEvent::DevicePixelRatioChange) endDrag();
    }
    return false;
}

void MprWorkspaceController::beginPoseGesture() {
    poseGestureActive_ = true;
    poseGestureChanged_ = false;
    productLog::event(productLog::Level::Info, "pose.gesture.begin");
}

void MprWorkspaceController::recordPoseChange() {
    if (poseGestureActive_) poseGestureChanged_ = true;
    else productLog::event(productLog::Level::Info, "pose.changed");
}

void MprWorkspaceController::endDrag() {
    dragTimer_.stop();
    if (poseGestureActive_) {
        productLog::event(productLog::Level::Info, "pose.gesture.end");
        if (poseGestureChanged_) productLog::event(productLog::Level::Info, "pose.changed");
        poseGestureActive_ = false;
        poseGestureChanged_ = false;
    }
    rotationDrag_.reset();
    centerDrag_.reset();
}

void MprWorkspaceController::flushDrag() {
    if (!canEdit_()) {
        endDrag();
        return;
    }
    if (rotationDrag_) {
        if (std::exchange(rotationDrag_->dirty, false)) applyOrientation(rotationDrag_->pending, rotationDrag_->view);
        return;
    }
    if (!centerDrag_ || !std::exchange(centerDrag_->dirty, false)) return;
    const auto geometry = currentGeometry_();
    if (!geometry || !view_.pivot) return;
    const auto& drag = *centerDrag_;
    const auto plane = mprInput::Planes[drag.view];
    const auto frame = drag.orientation.frame(plane).reference;
    const auto& raster = drag.activeRaster;
    const auto delta = mprInput::DisplayMotionToWorld(frame, {drag.totalDisplayUv.x(), drag.totalDisplayUv.y()},
        raster.width, raster.height, raster.spacing, raster.spacing);
    if (!delta) return;
    const auto translated = drag.orientation.translateDrag(plane, drag.pressed, *delta);
    if (!translated) return;
    const auto& [pivot, shift, imageCenters] = *translated;
    const bool body = drag.orientation.mode() == mprInput::Mode::RotateVolume;
    const auto changed = body ? shift - view_.sourceShift : pivot - *view_.pivot;
    if (mprInput::Dot(changed, changed) <= 1e-24) return;
    const auto offset = drag.pressedLocatorOffset + (pivot - drag.pressed.pivot);
    const auto mask = body ? allMprViews : mprMovedPlanes(view_.centers, imageCenters);
    const bool preserveSpacing = body && drag.activeRaster.spacing > 0;
    if (commitMpr(*geometry, view_.orientation, pivot, shift, offset, imageCenters, mask, body,
                  body ? BodyEdit::Translate : BodyEdit::None, preserveSpacing)) syncOffsetFields();
}

void MprWorkspaceController::handleRotationDrag(std::size_t index, const MprCanvas::RightDragEvent& event) {
    using Phase = MprCanvas::RightDragEvent::Phase;
    if (event.phase == Phase::Begin) {
        endDrag();
        if (!canEdit_() || !view_.pivot || !view_.rasters[index].spacing) return;
        if (view_.orientation.mode() == mprInput::Mode::RotateCrosshair)
            inputs_.activeMprPlane->setCurrentIndex(static_cast<int>(index));
        else
            beginPoseGesture();
        rotationDrag_.emplace(RotationDrag{index, view_.orientation, view_.orientation,
                                           view_.rasters[index], event.pressUv, {}});
        return;
    }
    if (!rotationDrag_ || rotationDrag_->view != index) return;
    if (event.canceled) {
        endDrag();
        return;
    }
    auto& drag = *rotationDrag_;
    const auto plane = mprInput::Planes[index];
    auto candidate = drag.pending.mode() == mprInput::Mode::RotateVolume ? drag.pressed : drag.pending;
    if (candidate.mode() == mprInput::Mode::RotateCrosshair) {
        const auto& raster = drag.activeRaster;
        const auto pivotUv = mprPivotSourceUv(raster, candidate.frame(plane).reference, *view_.pivot, view_.centers[index]);
        const auto radial = [pivotUv, &raster](QPointF uv) {
            return mprInput::Vec2{(uv.x() - pivotUv.x()) * raster.width,
                                  (1.0 - uv.y() - pivotUv.y()) * raster.height};
        };
        const auto from = radial(event.previousUv), to = radial(event.uv);
        if (std::hypot(from.x, from.y) >= 0.5 && std::hypot(to.x, to.y) >= 0.5)
            if (drag.pending.drag(plane, mprInput::ScreenAngleDegrees(from, to).value_or(0.0)))
                candidate = drag.pending;
    } else {
        // Build the pose from the press-time orientation and total pointer
        // displacement so a bent drag path cannot accumulate extra turns.
        drag.totalViewportDelta += event.viewportDelta;
        const auto rotationComponents = mprInput::VolumeRotationComponentsFromScreenDelta(
            plane, {drag.totalViewportDelta.x(), drag.totalViewportDelta.y()});
        const double a = rotationComponents.x * 180.0;
        const double b = rotationComponents.y * 180.0;
        if (std::isfinite(a) && std::isfinite(b)) candidate.drag(plane, a, b);
    }
    drag.pending = candidate;
    drag.dirty = true;
    if (event.phase == Phase::End) {
        flushDrag(); // Include motion at release even if events were compressed.
        endDrag();
    } else if (drag.dirty && !dragTimer_.isActive()) {
        dragTimer_.start();
    }
}

void MprWorkspaceController::handleCenterDrag(std::size_t index, const MprCanvas::CenterDragEvent& event) {
    using Phase = MprCanvas::CenterDragEvent::Phase;
    if (event.phase == Phase::Begin) {
        const auto expectedButton = view_.orientation.mode() == mprInput::Mode::RotateVolume
            ? Qt::RightButton : Qt::LeftButton;
        if (event.button != expectedButton) return;
        endDrag();
        if (!canEdit_() || !view_.pivot || !view_.rasters[index].spacing) return;
        const bool body = view_.orientation.mode() == mprInput::Mode::RotateVolume;
        if (body) beginPoseGesture();
        centerDrag_.emplace(CenterDrag{index, view_.orientation, {*view_.pivot, view_.sourceShift, view_.centers},
            view_.locatorOffset, view_.rasters[index], {}});
        return;
    }
    if (!centerDrag_ || centerDrag_->view != index) return;
    if (event.phase == Phase::Cancel) {
        endDrag();
        return;
    }
    auto& drag = *centerDrag_;
    if (!event.uvDelta.isNull() && std::isfinite(event.uvDelta.x()) && std::isfinite(event.uvDelta.y())) {
        drag.totalDisplayUv += event.uvDelta;
        drag.dirty = true;
    }
    if (event.phase == Phase::End) {
        flushDrag();
        endDrag();
    } else if (drag.dirty && !dragTimer_.isActive()) {
        dragTimer_.start();
    }
}

} // namespace vg::ui
