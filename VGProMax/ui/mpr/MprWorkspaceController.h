#pragma once

#include "../../app/CudaVolume.h"
#include "../../mpr/MprSlicePlanner.h"
#include "MprCanvas.h"
#include "MprWorkspaceWidgets.h"

#include <QObject>
#include <QTimer>

#include <array>
#include <functional>
#include <optional>

struct ReconParam;
class QAbstractSpinBox;
class QStatusBar;
class QTabWidget;
class ReconPanel;
class Volume3DCanvas;

namespace vg::ui {

class GrayscaleWindowController;

class MprWorkspaceController final : public QObject {
private:
    using Orientation = mpr::interaction::Geometry;
    using Vec3 = mpr::interaction::Vec3;
    using Raster = mpr::planner::MprRaster;
    using Slices = mpr::planner::MprSlices;

public:
    using BodyRotation = Orientation::ObjectRotation;

private:
    struct ViewState {
        Orientation orientation;
        std::optional<BodyRotation> reconstructedGridRotation;
        std::optional<Vec3> pivot;
        Vec3 sourceShift{};
        Vec3 locatorOffset{}; // World offset in addition to the layer slider.
        std::optional<mpr::interaction::VolumeGrid> fixedRoiGrid;
        int layer = 0;
        // Display centers anchor the crosshair and ROI. Sampling centers are
        // absolute world points passed to the slicer for the current source.
        std::array<Vec3, 3> centers{};
        std::array<Vec3, 3> samplingCenters{};
        std::array<Raster, 3> rasters{};
        bool roiGeometryFailureLogged = false;
    };

public:
    class ReferenceSnapshot final {
        friend class MprWorkspaceController;

        ReferenceSnapshot(const ViewState& view, const app::VolumeGeometry& geometry)
            : view_(view), geometry_(geometry) {}

        ViewState view_;
        app::VolumeGeometry geometry_;
    };

    class PreparedVolume final {
        friend class MprWorkspaceController;
        PreparedVolume() = default;

    public:
        const mpr::planner::MprSlices& slices() const noexcept { return slices_; }

    private:
        ViewState view_;
        Slices slices_;
        int maxLayer_ = 0;
    };

    using CurrentGeometry = std::function<std::optional<app::VolumeGeometry>()>;
    using CanEdit = std::function<bool()>;

    MprWorkspaceController(QWidget& window, QStatusBar& footer, QTabWidget& tabs,
                           MprWorkspaceViewWidgets views, MprWorkspaceInputWidgets inputs,
                           const app::AppSliceSession& sliceSession, ReconPanel& reconPanel,
                           Volume3DCanvas* volume3DCanvas, GrayscaleWindowController& grayWindow,
                           CurrentGeometry currentGeometry, CanEdit canEdit);
    ~MprWorkspaceController() override;

    static BodyRotation outputGridRotation(const ReconParam& parameters);

    std::optional<ReferenceSnapshot> referenceSnapshot() const;
    // Prepare against the candidate session. Install after the caller has
    // committed that session and its backing volume.
    std::optional<PreparedVolume> prepareVolume(const app::VolumeGeometry& geometry,
        const app::AppSliceSession& candidate, QString& error, const ReferenceSnapshot* previous = nullptr,
        std::optional<BodyRotation> gridRotation = {}) const;
    void installVolume(PreparedVolume&& prepared);
    void clearVolume();
    void setEditingAllowed(bool allowed);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    enum class BodyEdit { None, Translate, Rotate };

    struct RotationDrag {
        std::size_t view;
        Orientation pending;
        Raster activeRaster;
        bool dirty = false;
    };
    struct CenterDrag {
        std::size_t view;
        Orientation orientation;
        mpr::interaction::TranslationState pressed;
        Vec3 pressedLocatorOffset;
        Raster activeRaster;
        QPointF totalDisplayUv;
        bool dirty = false;
    };

    SliceRequest sliceRequest() const;
    mpr::planner::MprSlicePlanResult prepareInitialVolume(const app::VolumeGeometry& geometry,
        const app::AppSliceSession& candidate, ViewState& initial) const;
    mpr::planner::MprSlicePlanResult prepareReconstructionVolume(const app::VolumeGeometry& geometry,
        const app::AppSliceSession& candidate, const ReferenceSnapshot& previous, ViewState& initial) const;
    void showSlices(Slices& slices);
    bool commitMpr(const app::VolumeGeometry& geometry, const Orientation& orientation, Vec3 pivot,
                   Vec3 sourceShift, Vec3 offset, const std::array<Vec3, 3>& imageCenters,
                   unsigned dirtyViews, bool keepRaster = false, BodyEdit bodyEdit = BodyEdit::None);
    bool moveLocator(const app::VolumeGeometry& geometry, Vec3 offset, int layer);
    bool applyOrientation(const Orientation& candidate, std::size_t active);
    bool previewOutputPose(const ReconParam& parameters, QString& error);
    Vec3 bodyOffset(const app::VolumeGeometry& geometry) const;

    void tabChanged();
    void changeLayout(int index);
    void roiToggled(bool enabled);
    void refreshReconstructionRoi();
    void updateRotationHelp(int mode);
    void changeRotationMode(int mode);
    void syncOffsetFields(bool discardDrafts = false, std::optional<std::size_t> committed = {});
    void syncBodyAngles(const Orientation& orientation, bool discardDrafts = false);
    void syncBodyRoiGrid();
    void changeBodyRoiCount(std::size_t axis, int count);
    void markCenterEdited(std::size_t index);
    void changeCenter(std::size_t index, double value);
    void changeLayer(int layer);
    bool checkNumber(QAbstractSpinBox* field);
    void applyBodyCenter();
    void rotateByStep();
    void applyBodyAngles();
    void resetViews();
    void changeBlend(int mode);
    void refreshSlab();
    void saveSliceSettings();

    void beginPoseGesture();
    void recordPoseChange();
    void endDrag();
    void flushDrag();
    void handleRotationDrag(std::size_t index, const MprCanvas::RightDragEvent& event);
    void handleCenterDrag(std::size_t index, const MprCanvas::CenterDragEvent& event);

    QWidget& window_;
    QStatusBar& footer_;
    QTabWidget& tabs_;
    MprWorkspaceViewWidgets views_;
    MprWorkspaceInputWidgets inputs_;
    const app::AppSliceSession& sliceSession_;
    ReconPanel& reconPanel_;
    Volume3DCanvas* volume3DCanvas_;
    GrayscaleWindowController& grayWindow_;
    CurrentGeometry currentGeometry_;
    CanEdit canEdit_;

    ViewState view_;
    QTimer dragTimer_;
    std::optional<RotationDrag> rotationDrag_;
    std::optional<CenterDrag> centerDrag_;
    bool poseGestureActive_ = false;
    bool poseGestureChanged_ = false;
    std::array<bool, 3> bodyCenterDrafts_{};
    std::array<bool, 3> bodyAngleDrafts_{};
    int previousSlabCount_ = 5;
};

} // namespace vg::ui
