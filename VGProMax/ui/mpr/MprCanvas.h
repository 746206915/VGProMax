#pragma once

#include <QColor>
#include <QImage>
#include <QMutex>
#include <QPointF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QVulkanWindow>

#include "../../imaging/ScalarType.h"
#include "MprCanvasFit.h"
#include "../reconstruction/ReconstructionRoiGeometry.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

class QMouseEvent;
class QWheelEvent;

class MprCanvas final : public QVulkanWindow {
public:
    using DisplayPlane = vg::mpr_display::DisplayPlane;

    struct ExportSnapshot {
        std::size_t width = 0;
        std::size_t height = 0;
        std::size_t rowBytes = 0;
        vg::imaging::ScalarType scalarType = vg::imaging::ScalarType::UInt16;
        double pixelSpacingX = 1.0;
        double pixelSpacingY = 1.0;
        DisplayPlane displayPlane = DisplayPlane::XZ;
        std::vector<std::uint8_t> pixels;
    };

    explicit MprCanvas(QColor accent, QVulkanInstance* instance);
    ~MprCanvas() override;

    // Moves ownership of a tightly packed UInt16 or Float32 slice into the
    // canvas, with square pixels (including resampled VolumeSlice output).
    // An empty slice clears the display.
    void setSlice(vg::imaging::SliceBuffer slice);
    // Only supply spacing for sources with trustworthy column/row calibration.
    // An invalid pair falls back to square pixels; it doesn't affect sampling.
    void setSlice(vg::imaging::SliceBuffer slice, double pixelSpacingX, double pixelSpacingY);
    // Copy a consistent view of the current source raster for background export.
    // The byte buffer remains in source-raster order and native scalar endian.
    bool copyExportSnapshot(ExportSnapshot* snapshot, QString* error = nullptr) const;
    // WL (center) first, WW (positive width) second, in source scalar units;
    // not min/max. Updating these fragment parameters does not upload a slice.
    void setWindowLevel(float level, float width);
    void setWindowEndpoints(float low, float high);
    // Legacy source-compatibility only. QImage is not accepted as MPR input.
    void setImage(QImage image);

    // On the GUI thread; off by default (e.g. projection preview). Enables MPR gestures.
    void setWheelZoomEnabled(bool enabled);
    void setDisplayPlane(DisplayPlane plane);
    // Call before the first non-empty slice of a different volume if the
    // caller does not clear first. Resets the pan and zoom, not the MPR plane.
    // Ordinary slice updates preserve both pan and zoom.
    void resetZoomToFit();
    void zoomBy(double factor);
    double zoomFactor() const;
    std::function<void(double)> onZoomChanged;
    // Keep the pixel/mm mapping tied to a fixed reference frame while the
    // sampled raster grows to include translated or rotated volume support.
    void setReferenceFrameSizeMm(double width, double height);

    struct RightDragEvent {
        enum class Phase { Begin, Update, End };
        Phase phase = Phase::Begin;
        QPointF previousPosition;
        QPointF position;     // QWindow-local logical pixels, +x right, +y down.
        QPointF pressUv;      // Plane-reference UV mapped from screen UV at button-down.
        QPointF previousUv;   // Same plane-reference coordinates for both endpoints.
        QPointF uv;           // Plane-reference UV mapped from screen UV; not clamped.
        QPointF viewportDelta; // Step displacement / whole viewport size, +y down.
        QPointF framebufferPosition;         // Current endpoint, +x right, +y down.
        QPointF previousFramebufferPosition; // Previous endpoint for this event.
        QSize framebufferSize;
        vg::mpr_display::ImageRect imageRect;
        DisplayPlane displayPlane = DisplayPlane::XZ;
        bool canceled = false; // True on End if the mouse capture/view was lost.
    };
    using RightDragHandler = std::function<void(const RightDragEvent&)>;
    // GUI-thread callback. An empty handler disables right dragging.
    void setRightDragHandler(RightDragHandler handler);

    struct CenterDragEvent {
        enum class Phase { Begin, Update, End, Cancel };
        Phase phase = Phase::Begin;
        QPointF previousPosition;
        QPointF position;   // QWindow-local logical pixels.
        QPointF previousUv; // Plane-reference UV; not clamped.
        QPointF uv;         // Plane-reference UV; not clamped.
        QPointF uvDelta;    // uv - previousUv, using the same current view transform.
        Qt::MouseButton button = Qt::NoButton;
    };
    using CenterDragHandler = std::function<void(const CenterDragEvent&)>;
    // GUI-thread callback. An enabled MPR can start this gesture within 8
    // logical pixels of a visible crossing of two bound lines. The initial
    // press locks its type; an empty handler leaves the usual action per button.
    void setCenterDragHandler(CenterDragHandler handler);
    void setCenterDragButton(Qt::MouseButton button);

    struct CrosshairOverlay {
        QPointF centerUv;                 // Same top-down display UV as RightDragEvent.
        QPointF firstDirectionUv{1, 0};   // Direction vectors in that UV space.
        QPointF secondDirectionUv{0, 1};  // Magnitude ignored; zero hides that line.
        QColor firstColor{};              // RGB assigned by the other plane's identity.
        QColor secondColor{};             // Invalid QColor means unbound/hidden.
    };
    // Colors aren't tied to the slot index. Lines are clipped to the visible image.
    // nullopt hides both; clearing the slice also discards the overlay.
    void setCrosshairOverlay(std::optional<CrosshairOverlay> overlay);
    void setCrosshairVisible(bool visible);
    bool crosshairVisible() const;

    void setReconstructionRoiOverlay(std::optional<vg::reconstruction_roi::SliceOutline> outline);

    QVulkanWindowRenderer* createRenderer() override;
    void setVulkanFailureHandler(std::function<void(const QString&)> handler);
    void dispatchVulkanFailure(const QString& reason);

protected:
    bool event(QEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    friend class MprCanvasRenderer;

    struct View {
        double zoom = 1.0; // Relative to the aspect-preserving fit.
        QPointF centerUv{0.5, 0.5}; // Image coordinate at framebuffer center.
    };
    struct InputViewport {
        QSize framebuffer;
        vg::mpr_display::ImageRect fit;
        double maxZoom = 1.0;
        vg::mpr_display::ImageRect centerHitImage;
        std::optional<CrosshairOverlay> centerHitOverlay;
        bool fixedReferenceFrame = false;
    };
    struct DragCoordinates {
        QPointF previousUv;
        QPointF uv;
        QPointF viewportDelta;
    };

    void requestSliceRedraw();
    bool updateDrag(QPointF position);
    void endDrag(QPointF position, bool canceled);
    std::optional<DragCoordinates> dragCoordinates(QPointF from, QPointF to, bool requireCenterHit);
    std::optional<RightDragEvent> rightDragStep(RightDragEvent::Phase phase, QPointF from, QPointF to);
    std::optional<CenterDragEvent> centerDragStep(CenterDragEvent::Phase phase, QPointF from, QPointF to,
                                                 Qt::MouseButton button);

    QColor accent_;
    std::function<void(const QString&)> failureHandler_;
    mutable QMutex sliceMutex_;
    vg::imaging::SliceBuffer slice_;
    vg::mpr_display::PixelSpacing slicePixelSpacing_;
    float windowCenter_ = 0.0f;
    float windowWidth_ = 1.0f;
    std::array<float, 4> endpointWindow_{};
    std::uint64_t sliceGeneration_ = 0;
    bool wheelZoomEnabled_ = false;
    DisplayPlane displayPlane_ = DisplayPlane::XZ;
    DisplayPlane dragDisplayPlane_ = DisplayPlane::XZ;
    View view_;
    InputViewport inputViewport_;
    QSizeF referenceFrameSizeMm_;
    std::optional<CrosshairOverlay> crosshair_;
    bool crosshairVisible_ = true;
    std::optional<vg::reconstruction_roi::SliceOutline> reconstructionRoi_;

    // Native input and the callback are accessed only on the GUI thread.
    RightDragHandler rightDragHandler_;
    CenterDragHandler centerDragHandler_;
    Qt::MouseButton centerDragButton_ = Qt::LeftButton;
    // dragButton_ is the mapped gesture; dragSourceButton_ tracks the Qt event button.
    Qt::MouseButton dragButton_ = Qt::NoButton;
    Qt::MouseButton dragSourceButton_ = Qt::NoButton;
    bool dragCenter_ = false;
    QPointF dragPosition_;
    QPointF dragPressUv_;
    QPointF dragUv_;
    vg::mpr_display::ImageRect dragImage_;
    vg::mpr_display::ImageRect dragCenterHitImage_;
    std::optional<CrosshairOverlay> dragCenterHitOverlay_;
    QSize dragLogicalSize_;
    QSize dragFramebufferSize_;
    bool dragMappingFrozen_ = false;
    bool mouseGrabbed_ = false;
};
