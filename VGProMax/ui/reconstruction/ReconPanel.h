#pragma once

#include "../../app/AppProjectionInput.h"
#include "ReconApi.h"
#include "../../../Calib/include/CalibApi.h"

#include <QPointer>
#include <QString>
#include <QWidget>

#include <array>
#include <cstdint>
#include <functional>

class QDialog;
class QLabel;
class QProgressBar;
class QStackedWidget;
class QPushButton;
class QComboBox;
class QGridLayout;

class ReconPanel final : public QWidget {
    Q_OBJECT

public:
    friend struct ReconPanelCalibrationSmokeAccess;
    enum class BackendSelection : int {
        ForceCuda = RECON_BACKEND_CUDA,
        ForceVulkanCompute = RECON_BACKEND_VULKAN_COMPUTE,
        ForceCpu = RECON_BACKEND_CPU,
    };

    Q_ENUM(BackendSelection)

    struct BrightFieldInput {
        QString path; // Empty: submit without a light image (I0 defaults to 65535).
        // Expected frame dimensions from the loaded projection (zero if absent).
        unsigned int width = 0;
        unsigned int height = 0;
        bool sourceBigEndian = false;
        std::uint64_t headerOffset = 0;
        bool isTiff() const;
    };

    struct ReconstructionSettings {
        ReconParam parameters;
        BackendSelection backend = BackendSelection::ForceCuda;
        BrightFieldInput brightField;
        bool parkerWeighting = false;
        int parkerMode = RECON_PARKER_OFF;
        ReconFilterType filterType = RECON_FILTER_HANN_RAM_LAK_GEOMETRIC_SCALE;
        double filterCutoff = 1.0;
        double verticalSmoothing = 0.0;
        bool subvoxelSupersampling = false;
    };

    struct OutputPose {
        std::array<double, 3> offsetMm{};
        std::array<double, 3> rotationDegrees{};
        bool operator==(const OutputPose&) const = default;
    };

    using OutputPosePreview = std::function<bool(const ReconParam&, QString&)>;

    explicit ReconPanel(QWidget* parent = nullptr);

    // Returns the complete UI-owned reconstruction description. The caller must
    // supply lightImage only for an explicitly selected and validated file.
    ReconstructionSettings reconstructionSettings() const;
    ReconParam reconstructionParameters() const;
    std::array<unsigned int, 3> outputGridCounts() const noexcept;
    std::array<double, 3> outputGridSpacing() const noexcept;
    bool setOutputGridCounts(const std::array<unsigned int, 3>& counts);
    bool setOutputGridSpacing(const std::array<double, 3>& spacing);
    bool validateParameters(QString* errorMessage = nullptr) const;
    bool saveParametersJson(const QString& path, QString& error) const;
    bool loadParametersJson(const QString& path, QString& error);
    OutputPose outputPose() const noexcept;
    static bool canSetOutputPose(const OutputPose& pose) noexcept;
    void setOutputPoseFromView(const OutputPose& pose);
    bool applyOutputPose(const OutputPose& pose, QString& error);
    void setOutputPosePreview(OutputPosePreview preview);

    BackendSelection backendSelection() const;
    bool isRunning() const noexcept;

    // Notify a successfully installed projection; its bright-field setting starts empty.
    void setProjectionDimensions(unsigned int width, unsigned int height,
                                 unsigned int fullWidth, unsigned int fullHeight,
                                 unsigned int imageQuantity);
    bool applyCalibration(const CalibResult& result);
    bool applyCalibration(const CalibResult& result, const CalibConfig& config);
    std::array<unsigned int, 5> projectionDimensions() const;

    QPushButton* parametersButton() const noexcept;
    QPushButton* startButton() const noexcept;
    QPushButton* cancelButton() const noexcept;
    QLabel* statusLabel() const noexcept;
    QLabel* actualBackendLabel() const noexcept;
    QLabel* fallbackReasonLabel() const noexcept;
    QLabel* errorLabel() const noexcept;
    QProgressBar* progressBar() const noexcept;

    void setBackendSelection(BackendSelection selection);
    void setRunning(bool running);
    // Install an externally owned widget into the footer's right-hand action
    // slot. It shares that spot with cancelButton(): the action widget is shown
    // when no reconstruction is running, the cancel button while it runs.
    void setFooterActionWidget(QWidget* widget);
    void setStatusText(const QString& text);
    void setProgress(int percent, const QString& text = QString());
    void resetProgress();
    // GUI thread. requestId is the controller's nonzero, increasing request
    // ID (including across controllers that reuse this panel). Report the
    // actual FDK backend, device and reason here, not the requested policy.
    void beginReconRequest(quint64 requestId);
    void setReconActualBackend(quint64 requestId, const QString& backend, const QString& reason);
    void finishReconRequest(quint64 requestId, const QString& status);
    void setErrorText(const QString& error);
    void clearError();

Q_SIGNALS:
    void startRequested();
    void cancelRequested();
    void backendSelectionChanged(ReconPanel::BackendSelection selection);
    void parametersChanged();
    void validationChanged(bool valid, const QString& message);

private:
    friend class ReconController;

    struct ParameterValues {
        std::array<unsigned int, 5> projection{};
        double sdd = 0, sod = 0, px = 0, py = 0;
        double startAngle = 0, angleExtent = 360;
        bool parkerWeighting = false;
        int parkerMode = RECON_PARKER_OFF;
        ReconFilterType filterType = RECON_FILTER_HANN_RAM_LAK_GEOMETRIC_SCALE;
        double filterCutoff = 1.0;
        double verticalSmoothing = 0.0;
        bool subvoxelSupersampling = false;
        double detectorOffsetV = 0, detectorOffsetH = 0, axisRotateX = 0, axisRotateY = 0, axisOffsetH = 0;
        std::array<unsigned int, 3> counts{512, 512, 384};
        std::array<double, 3> spacing{0.2, 0.2, 0.2};
        OutputPose pose;
        int direction = 0;
        int dataType = RECON_DATA_FLOAT32;
        BackendSelection backend = BackendSelection::ForceCuda;
        BrightFieldInput brightField;

        ReconstructionSettings snapshot() const;
    };
    class ParametersDialog;

    void setProjectionInput(const std::array<unsigned int, 3>& dimensions, const QString& error);
    QString startError() const;
    QString parametersError(const ParameterValues& values) const;
    void updateBackendPolicy();
    void updateBackendObservation();
    void updateFooterState();
    void openParameters();
    void publishParameters();
    void handleStartClicked();
    bool emitValidationState();

    ParameterValues values_;
    OutputPosePreview previewOutputPose_;
    QPointer<QDialog> dialog_;
    QLabel* status_ = nullptr;
    QLabel* backendPolicy_ = nullptr;
    QLabel* actualBackend_ = nullptr;
    QLabel* fallbackReason_ = nullptr;
    QLabel* error_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QStackedWidget* startAction_ = nullptr;
    QGridLayout* footerActions_ = nullptr;
    QWidget* footerAction_ = nullptr;
    QPushButton* parametersButton_ = nullptr;
    QPushButton* importParametersButton_ = nullptr;
    QPushButton* exportParametersButton_ = nullptr;
    QPushButton* startButton_ = nullptr;
    QPushButton* cancelButton_ = nullptr;
    std::array<unsigned int, 3> loadedProjectionDimensions_{};
    QString projectionError_;
    quint64 lastReconRequestId_ = 0;
    quint64 activeReconRequestId_ = 0;
    BackendSelection requestedBackend_ = BackendSelection::ForceCuda;
    QString actualBackendValue_;
    QString backendFallbackReason_;
    bool hasStarted_ = false;
    bool running_ = false;
};
