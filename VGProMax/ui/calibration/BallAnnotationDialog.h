#pragma once

#include "../../app/AppProjectionInput.h"
#include "../../calibration/BallCircleFit.h"
#include "../../calibration/BallSegmentation.h"

#include <QDialog>
#include <QImage>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

class QLabel;
class QSpinBox;
class QComboBox;
class QPushButton;
class QThread;
class QCloseEvent;
class QShowEvent;
class QProgressDialog;
class QProgressBar;
class QTimer;
class QWheelEvent;

class BallAnnotationCanvas;

struct BallFrameLabel {
    std::uint32_t frame = 0;
    vg::calibration::ball::PointLabel point;
    vg::calibration::ball::LabelRegion region;
    bool regionLabel = false;
    bool showMarker = true;

    [[nodiscard]] bool foreground() const noexcept {
        return regionLabel ? region.foreground : point.foreground;
    }
};

struct BallInferenceResult;
struct IndexedBallImportResult;

class BallAnnotationDialog final : public QDialog {
    Q_OBJECT
public:
    explicit BallAnnotationDialog(QWidget* parent = nullptr);
    ~BallAnnotationDialog() override;
    void setProjection(vg::app::AppProjectionInput::Ptr projection);

private:
    void updateFrame();
    void startInference(std::uint64_t generation, std::uint32_t frame);
    void finishInference(QThread* worker, const std::shared_ptr<BallInferenceResult>& result);
    void addRegion(double left, double top, double right, double bottom, bool foreground);
    void undoSeed();
    void importAnnotations();
    void importIndexedCenterAnnotations();
    void finishIndexedCenterImport(QThread* worker,
                                   const std::shared_ptr<IndexedBallImportResult>& result);
    void exportAnnotations();
    void importModel();
    void exportModel();
    void exportCandidates();
    void revertModel();

protected:
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    vg::app::AppProjectionInput::Ptr projection_;
    std::vector<BallFrameLabel> seeds_;
    std::vector<vg::calibration::ball::Candidate> candidates_;
    vg::calibration::ball::Network model_;
    vg::calibration::ball::Network previousModel_;
    QImage displayImage_;
    std::shared_ptr<BallInferenceResult> inferenceResult_;
    std::shared_ptr<IndexedBallImportResult> indexedImportResult_;
    const vg::app::AppProjectionInput* modelProjectionIdentity_ = nullptr;
    std::uint32_t inferenceFrame_ = 0;
    std::uint32_t displayFrame_ = 0;
    std::uint32_t modelWidth_ = 0;
    std::uint32_t modelHeight_ = 0;
    std::uint32_t displayWidth_ = 0;
    std::uint32_t displayHeight_ = 0;
    std::atomic<std::uint64_t> inferenceGeneration_{0};
    std::uint64_t annotationRevision_ = 0;
    std::uint64_t trainedRevision_ = 0;
    std::uint64_t failedTrainingRevision_ = 0;
    QThread* inferenceWorker_ = nullptr;
    QThread* indexedImportWorker_ = nullptr;
    QProgressDialog* indexedImportProgress_ = nullptr;
    QProgressBar* trainingProgress_ = nullptr;
    QTimer* indexedImportTimer_ = nullptr;
    QTimer* trainingProgressTimer_ = nullptr;
    bool closed_ = false;
    double canvasZoom_ = 1.0;
    BallAnnotationCanvas* canvas_ = nullptr;
    QSpinBox* frame_ = nullptr;
    QComboBox* labelMode_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* undo_ = nullptr;
    QPushButton* importSeeds_ = nullptr;
    QPushButton* importIndexedCenters_ = nullptr;
    QPushButton* exportSeeds_ = nullptr;
    QPushButton* importModel_ = nullptr;
    QPushButton* exportModel_ = nullptr;
    QPushButton* revertModel_ = nullptr;
    QPushButton* exportCandidates_ = nullptr;
};
