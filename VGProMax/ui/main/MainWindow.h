#pragma once

#include "../../app/AppProjectionInput.h"

#include <QMainWindow>
#include <QHash>
#include <QString>
#include <QVulkanInstance>

#include <memory>
#include <atomic>

class QCloseEvent;
class QStatusBar;
class QTabWidget;
class QLabel;
class QPushButton;
class QWidget;
class QThread;
class ImportWorkflowController;
class ReconPanel;

namespace vg::ui {
class CalibrationWorkflowController;
class GrayscaleWindowController;
class MprWorkspaceController;
class ProjectionPreviewPage;
class ReconstructionWorkflowController;
class VolumeDisplayController;
class WorkspaceNavigationController;
}

class MainWindow final : public QMainWindow {
public:
    MainWindow();
    ~MainWindow() override;

    bool isVulkanReady() const noexcept;

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    bool initializeVulkan();
    void handleMprVulkanFailure(const QString& reason);
    void setProjectionIndicator(bool loaded);
    void connectImportWorkflow(QStatusBar& footer);
    bool canBeginImport() const noexcept;
    bool canEditVolume() const noexcept;
    bool installImportedData(RawVolumeData volume, vg::app::AppProjectionInput::Owner projection, QString& error);
    void updateVolumeActions();
    bool hasLoadedData() const noexcept;
    void releaseAllData();
    void setPageStatus(QWidget* page, const QString& message);
    void showCurrentPageStatus();
    bool retireDisplayedVolume(QString& error);
    void stopVolumeOperations();

    QVulkanInstance vulkanInstance_;
    vg::app::AppProjectionInput::Owner projectionOwner_;
    ReconPanel* reconPanel_ = nullptr;
    QLabel* projectionInfo_ = nullptr;
    QLabel* workspaceStatus_ = nullptr;
    QPushButton* releaseData_ = nullptr;
    QTabWidget* dataTabs_ = nullptr;
    QHash<QWidget*, QString> pageStatusMessages_;
    vg::ui::ProjectionPreviewPage* projectionPage_ = nullptr;
    std::unique_ptr<vg::ui::CalibrationWorkflowController> calibration_;
    std::unique_ptr<vg::ui::GrayscaleWindowController> grayWindow_;
    std::unique_ptr<vg::ui::VolumeDisplayController> volumeDisplay_;
    std::unique_ptr<vg::ui::MprWorkspaceController> mprWorkspace_;
    std::unique_ptr<vg::ui::ReconstructionWorkflowController> reconstruction_;
    std::unique_ptr<vg::ui::WorkspaceNavigationController> navigation_;
    ImportWorkflowController* importController_ = nullptr;
    QThread* volumeSaveThread_ = nullptr;
    std::atomic_bool cancelVolumeSave_{false};
    bool closeAfterVolumeSave_ = false;
    bool closing_ = false;
    bool vulkanReady_ = false;
    bool vulkanFailureReported_ = false;
};
