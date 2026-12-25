#pragma once

#include "../../app/AppProjectionInput.h"
#include "../../../Calib/include/CalibApi.h"
#include "../../../BallDetection/include/BallDetectionApi.h"
#include "CalibrationTargetConfig.h"

#include <QMetaType>
#include <QImage>
#include <QRect>
#include <QWidget>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

class QLabel;
class QString;
class QSpinBox;
class QDoubleSpinBox;
class QSlider;
class QPushButton;
class QComboBox;
class QThread;
class QProgressBar;
class QTimer;
class QScrollArea;
class QHBoxLayout;
class QLineEdit;

class CalibPreviewCanvas;
struct BallInferenceResult;
struct CalibrationComputationResult;

Q_DECLARE_METATYPE(CalibConfig)

class CalibPage final : public QWidget {
    Q_OBJECT
public:
    explicit CalibPage(QWidget* parent = nullptr);
    ~CalibPage() override;
    // Borrows the MainWindow-owned projection. Any active worker is joined
    // before this pointer is replaced.
    void setProjection(vg::app::AppProjectionInput::Ptr projection);
    void showStatusMessage(const QString& message);
    QScrollArea* takeCalibrationOptionsScroll();

Q_SIGNALS:
    void applyGeometryRequested(const CalibResult& result, const CalibConfig& config);
    void statusMessage(const QString& message);

private:
    friend struct CalibPageDetectionSmokeAccess;

    void updateFrame();
    void startInference(std::uint32_t frame);
    void finishInference(QThread* worker);
    // True when the frame is on the detection grid for the current frame
    // stride. Every frame is planned when the stride is 1 (default).
    bool isPlannedFrame(std::size_t frameIndex) const;
    std::size_t plannedFrameCount() const;
    void clearDetectionCache();
    void updateCalibrationFilters();
    QRect currentDetectionRoi() const;
    std::vector<BallDetectionForestCandidate> filteredCandidates(
        const std::vector<BallDetectionForestCandidate>& candidates) const;
    void updateCalibrationSamples();
    void loadCalibrationTarget();
    bool parseTargetSubset(const QString& text, QVector<int>& targetIndices, QString& error) const;
    std::vector<double> distanceMatrixForTargets(
        const vg::calibration::CalibrationTargetConfig& target, const QVector<int>& targetIndices) const;
    void updateTargetSubset();
    void updateTargetSummary();
    void updateCalibrationMode();
    void updateRoiControls(bool reset);
    void toggleSequenceDetection();
    void stopSequenceDetection();
    void updateSequenceControls();
    void updatePrimaryAction();
    void runCalibration();
    void finishCalibration(QThread* worker);
    void applyCalibrationResult();

    vg::app::AppProjectionInput::Ptr projection_ = nullptr;
    std::vector<BallDetectionForestCandidate> candidates_;
    std::vector<CalibCenterSample> calibrationSamples_;
    vg::calibration::CalibrationTargetConfig calibrationTarget_;
    QVector<int> selectedTargetIndices_;
    bool targetSubsetValid_ = true;
    QString calibrationTargetPath_;
    CalibResult calibrationResult_{};
    std::array<std::uint32_t, CALIB_MAX_TARGETS> calibrationTargetSampleCounts_{};
    CalibConfig calibrationConfig_{};
    bool hasCalibrationResult_ = false;
    std::optional<std::size_t> sequenceStoppedFrame_;
    std::vector<std::vector<BallDetectionForestCandidate>> frameCandidates_;
    std::vector<bool> frameEvaluated_;
    vg::app::AppProjectionInput::Ptr frameCacheProjection_ = nullptr;
    std::uint64_t detectionOptionsRevision_ = 0;
    std::uint64_t frameOptionsRevision_ = 0;
    std::uint64_t calibrationInputRevision_ = 0;
    std::uint64_t activeCalibrationRevision_ = 0;
    QImage displayImage_;
    std::unique_ptr<BallInferenceResult> inferenceResult_;
    std::unique_ptr<CalibrationComputationResult> calibrationComputation_;
    std::uint64_t inferenceGeneration_ = 0;
    std::uint32_t displayFrame_ = 0;
    std::uint32_t displayWidth_ = 0;
    std::uint32_t displayHeight_ = 0;
    QThread* inferenceWorker_ = nullptr;
    QThread* calibrationWorker_ = nullptr;
    QProgressBar* detectionProgress_ = nullptr;
    QTimer* detectionProgressTimer_ = nullptr;
    double canvasZoom_ = 1.0;
    CalibPreviewCanvas* canvas_ = nullptr;
    QHBoxLayout* contentLayout_ = nullptr;
    QScrollArea* optionsScroll_ = nullptr;
    QSpinBox* frame_ = nullptr;
    QSlider* frameSlider_ = nullptr;
    QLabel* frameCount_ = nullptr;
    QSpinBox* frameStride_ = nullptr;
    QDoubleSpinBox* minimumRadius_ = nullptr;
    QDoubleSpinBox* maximumRadius_ = nullptr;
    QSpinBox* roiLeft_ = nullptr;
    QSpinBox* roiTop_ = nullptr;
    QSpinBox* roiWidth_ = nullptr;
    QSpinBox* roiHeight_ = nullptr;
    QRect roiState_;
    QPushButton* selectRoi_ = nullptr;
    bool detectingSequence_ = false;
    bool runCalibrationAfterSequence_ = false;
    bool calibrationReady_ = false;
    bool calibrationFiltersDirty_ = false;
    QComboBox* calibrationMode_ = nullptr;
    QPushButton* loadTarget_ = nullptr;
    QLabel* targetSummary_ = nullptr;
    QLineEdit* targetSubset_ = nullptr;
    QDoubleSpinBox* pixelSizeX_ = nullptr;
    QDoubleSpinBox* pixelSizeY_ = nullptr;
    QDoubleSpinBox* ballDistance_ = nullptr;
    QLabel* ballDistanceLabel_ = nullptr;
    QDoubleSpinBox* angleExtent_ = nullptr;
    QComboBox* rotationDirection_ = nullptr;
    QPushButton* calibrate_ = nullptr;
    QProgressBar* calibrationProgress_ = nullptr;
    QPushButton* applyCalibration_ = nullptr;
    QLabel* calibrationSampleSummary_ = nullptr;
    QLabel* calibrationResultLabel_ = nullptr;
};
