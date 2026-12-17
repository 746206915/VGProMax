#include "MprWorkspaceController.h"

#include "../../app/StartupLog.h"
#include "../../mpr/MprSlicePlanner.h"
#include "MprCanvasFit.h"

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
using mpr::planner::mprBodyCenter;

bool MprWorkspaceController::eventFilter(QObject* watched, QEvent* event) {
    const bool centerCanvas = centerDrag_ && watched == views_.canvases[centerDrag_->view];
    const bool rotationCanvas = rotationDrag_ && watched == views_.canvases[rotationDrag_->view];
    if (centerCanvas || rotationCanvas) {
        // The active raster and mapping belong to the press. A viewport
        // resize or DPR change invalidates that mapping.
        if (centerCanvas && event->type() == QEvent::Wheel) {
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
        if (std::exchange(rotationDrag_->dirty, false)) {
            const bool committed = applyOrientation(rotationDrag_->pending, rotationDrag_->view,
                rotationDrag_->pendingInPlaneScreenAngleDegrees);
            rotationDrag_->pendingInPlaneScreenAngleDegrees = 0.0;
            if (!committed) {
                endDrag();
                return;
            }
        }
        return;
    }
    if (!centerDrag_ || !std::exchange(centerDrag_->dirty, false)) return;
    const auto geometry = currentGeometry_();
    if (!geometry || !view_.pivot) return;
    const auto& drag = *centerDrag_;
    const auto plane = mprInput::Planes[drag.view];
    const auto frame = drag.orientation.frame(plane).reference;
    const auto& raster = drag.activeRaster;
    const auto delta = mprInput::ReferenceMotionToWorld(frame, {drag.totalReferenceUv.x(), drag.totalReferenceUv.y()},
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
    if (!body) {
        if (commitMpr(*geometry, view_.orientation, pivot, shift, offset, imageCenters, mask))
            syncOffsetFields();
        return;
    }
    const bool preserveSpacing = body && drag.activeRaster.spacing > 0;
    if (commitMpr(*geometry, view_.orientation, pivot, shift, offset, imageCenters, mask, body,
                  body ? BodyEdit::Translate : BodyEdit::None, preserveSpacing)) syncOffsetFields();
}

void MprWorkspaceController::handleRotationDrag(std::size_t index, const MprCanvas::RightDragEvent& event) {
    using Phase = MprCanvas::RightDragEvent::Phase;
    if (event.phase == Phase::Begin) {
        endDrag();
        if (!canEdit_() || !view_.pivot || !view_.rasters[index].spacing) return;
        QPointF projectedCenter;
        double projectedRadiusPixels = 0.0;
        mprInput::Vec2 pressedTrackball{};
        mprInput::Vec2 previousCrosshairRadial{};
        bool hasPreviousCrosshairRadial = false;
        const bool bodyRotation = view_.orientation.mode() == mprInput::Mode::RotateVolume;
        if (bodyRotation) {
            const auto plane = mprInput::Planes[index];
            const auto frame = view_.orientation.frame(plane).reference;
            const auto displayCenter = view_.displayFrameInitialized[index]
                ? view_.displayFrameCenters[index] : view_.centers[index];
            const auto centerUv = mprPivotSourceUv(view_.rasters[index], frame, *view_.pivot, displayCenter);
            const auto screenUv = vg::mpr_display::screenCenterFromReference(event.displayPlane,
                {centerUv.x(), 1.0 - centerUv.y()});
            projectedCenter = {event.imageRect.x + screenUv.x * event.imageRect.width,
                               event.imageRect.y + screenUv.y * event.imageRect.height};
            previousCrosshairRadial = {
                event.framebufferPosition.x() - projectedCenter.x(),
                event.framebufferPosition.y() - projectedCenter.y()};
            hasPreviousCrosshairRadial =
                std::hypot(previousCrosshairRadial.x, previousCrosshairRadial.y) >= 0.5;
        } else {
            const auto sourcePivotUv = mprPivotSourceUv(
                view_.rasters[index], view_.orientation.frame(mprInput::Planes[index]).reference,
                *view_.pivot, view_.centers[index]);
            const auto screenPivotUv = vg::mpr_display::screenCenterFromReference(event.displayPlane,
                {sourcePivotUv.x(), 1.0 - sourcePivotUv.y()});
            projectedCenter = {
                event.imageRect.x + screenPivotUv.x * event.imageRect.width,
                event.imageRect.y + screenPivotUv.y * event.imageRect.height};
            previousCrosshairRadial = {
                event.framebufferPosition.x() - projectedCenter.x(),
                event.framebufferPosition.y() - projectedCenter.y()};
            hasPreviousCrosshairRadial =
                std::hypot(previousCrosshairRadial.x, previousCrosshairRadial.y) >= 0.5;
        }
        if (bodyRotation)
            beginPoseGesture();
        rotationDrag_.emplace(RotationDrag{index, view_.orientation, view_.orientation,
                                           view_.rasters[index], projectedCenter, projectedRadiusPixels,
                                           pressedTrackball, previousCrosshairRadial,
                                           hasPreviousCrosshairRadial});
        return;
    }
    if (!rotationDrag_ || rotationDrag_->view != index) return;
    if (event.canceled) {
        endDrag();
        return;
    }
    auto& drag = *rotationDrag_;
    const auto plane = mprInput::Planes[index];
    auto candidate = drag.pending;
    bool changed = false;
    if (candidate.mode() == mprInput::Mode::RotateCrosshair ||
        candidate.mode() == mprInput::Mode::RotateVolume) {
        const mprInput::Vec2 currentRadial{
            event.framebufferPosition.x() - drag.projectedCenter.x(),
            event.framebufferPosition.y() - drag.projectedCenter.y()};
        if (std::hypot(currentRadial.x, currentRadial.y) < 0.5) {
            drag.hasPreviousCrosshairRadial = false;
        } else if (!drag.hasPreviousCrosshairRadial) {
            drag.previousCrosshairRadial = currentRadial;
            drag.hasPreviousCrosshairRadial = true;
        } else {
            if (const auto screenAngle = mprInput::ScreenAngleDegrees(
                    drag.previousCrosshairRadial, currentRadial)) {
                if (std::abs(*screenAngle) > 1e-12) {
                    if (candidate.mode() == mprInput::Mode::RotateVolume) {
                        changed = candidate.rotateObjectInPlane(plane, *screenAngle);
                    } else {
                        if (const auto rotation = mprInput::CrosshairRotationFromScreenAngle(plane, *screenAngle);
                            rotation && candidate.drag(plane, *rotation)) changed = true;
                    }
                    if (changed) drag.pendingInPlaneScreenAngleDegrees += *screenAngle;
                }
            }
            drag.previousCrosshairRadial = currentRadial;
        }
    }
    if (changed) {
        drag.pending = candidate;
        drag.dirty = true;
    }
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
        drag.totalReferenceUv += event.uvDelta;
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
