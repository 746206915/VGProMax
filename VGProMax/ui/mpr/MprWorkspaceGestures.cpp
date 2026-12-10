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
    if (commitMpr(*geometry, view_.orientation, pivot, shift, offset, imageCenters, mask, true,
                  body ? BodyEdit::Translate : BodyEdit::None)) syncOffsetFields();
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
        rotationDrag_.emplace(RotationDrag{index, view_.orientation, view_.rasters[index]});
        return;
    }
    if (!rotationDrag_ || rotationDrag_->view != index) return;
    if (event.canceled) {
        endDrag();
        return;
    }
    auto& drag = *rotationDrag_;
    const auto plane = mprInput::Planes[index];
    double a = 0, b = 0;
    if (drag.pending.mode() == mprInput::Mode::RotateCrosshair) {
        const auto& raster = drag.activeRaster;
        const auto pivotUv = mprPivotSourceUv(raster, drag.pending.frame(plane).reference, *view_.pivot, view_.centers[index]);
        const auto radial = [pivotUv, &raster](QPointF uv) {
            return mprInput::Vec2{(uv.x() - pivotUv.x()) * raster.width,
                                  (1.0 - uv.y() - pivotUv.y()) * raster.height};
        };
        const auto from = radial(event.previousUv), to = radial(event.uv);
        if (std::hypot(from.x, from.y) >= 0.5 && std::hypot(to.x, to.y) >= 0.5)
            a = mprInput::ScreenAngleDegrees(from, to).value_or(0.0);
    } else {
        // Whole-viewport deltas survive reslicing. Reflect Y into source UV
        // before applying the rotation in the camera's reflected basis.
        a = -event.viewportDelta.x() * 180.0;
        b = event.viewportDelta.y() * 180.0;
    }
    if ((std::abs(a) > 1e-10 || std::abs(b) > 1e-10) && drag.pending.drag(plane, a, b)) drag.dirty = true;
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
        const bool body = view_.orientation.mode() == mprInput::Mode::RotateVolume;
        if (event.button != (body ? Qt::RightButton : Qt::LeftButton)) return;
        endDrag();
        if (!canEdit_() || !view_.pivot || !view_.rasters[index].spacing) return;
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
