#include "MainWindow.h"
#include "MainWindowModules.h"
#include "WorkspaceNavigationController.h"

#include "../../app/StartupLog.h"
#include "../calibration/CalibrationWorkflowController.h"
#include "../calibration/CalibPage.h"
#include "../import/ImportWorkflowController.h"
#include "../mpr/MprCanvas.h"
#include "../mpr/MprWorkspaceController.h"
#include "../projection/ProjectionPreviewPage.h"
#include "../reconstruction/ReconPanel.h"
#include "../reconstruction/ReconstructionWorkflowController.h"
#include "../volume/VolumeDisplayController.h"
#include "../volume3d/Volume3DCanvas.h"
#include "../widgets/GrayscaleWindowController.h"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QFontMetrics>
#include <QMessageBox>
#include <QScreen>
#include <QStatusBar>
#include <QTabWidget>
#include <QVersionNumber>
#include <QFileDialog>
#include <QDir>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QThread>
#include <QTimer>
#include <QVulkanFunctions>

#include <functional>
#include <exception>
#include <memory>
#include <mutex>
#include <utility>

namespace productLog = vg::startup;
using vg::ui::CalibrationWorkflowController;
using vg::ui::MprWorkspaceController;
using vg::ui::ReconstructionWorkflowController;
using vg::ui::VolumeDisplayController;
using vg::ui::WorkspaceNavigationController;

static QString withLogLocation(QString reason) {
    const wchar_t* notice = productLog::locationNotice();
    if (*notice) reason += QStringLiteral("\n\n") + QString::fromWCharArray(notice);
    return reason;
}

MainWindow::MainWindow() {
    setProperty("vgFluentForm", true);
    setProperty("vgFluentRole", QStringLiteral("shell"));
    vulkanReady_ = initializeVulkan();
    if (!vulkanReady_) return;
    setWindowTitle("VGProMax");
    const QSize preferredSize(1500, 920);
    // QWidget sizes are logical pixels. Leave room for the native frame on
    // small/high-DPI desktops; the viewport minima still come from layout.
    const auto* initialScreen = screen();
    resize(initialScreen ? preferredSize.boundedTo(initialScreen->availableGeometry().size() - QSize(24, 56))
                         : preferredSize);

    auto& footer = *statusBar();
    const auto shell = vg::ui::makeMainWindowShell(footer, QString::fromWCharArray(productLog::locationNotice()));
    const auto panels = vg::ui::makeMainWindowInspector(shell.central, &vulkanInstance_);
    const auto workspace = vg::ui::makeMainWindowWorkspace(
        shell, panels.calibPage, panels.pageNavigation, &vulkanInstance_, ReconParam{}.deviceId, footer);
    projectionInfo_ = shell.projectionInfo;
    workspaceStatus_ = shell.workspaceStatus;
    releaseData_ = shell.releaseData;
    dataTabs_ = workspace.dataTabs;
    projectionPage_ = workspace.projectionPage;
    reconPanel_ = panels.reconPanel;

    importController_ = new ImportWorkflowController(this, shell.importProgress, shell.importCancel, this);
    calibration_ = std::make_unique<CalibrationWorkflowController>(*panels.calibPage, *reconPanel_);
    grayWindow_ = std::make_unique<vg::ui::GrayscaleWindowController>(
        *panels.grayPanel, *panels.graySource, *dataTabs_, workspace.mpr.canvases, *projectionPage_);
    volumeDisplay_ = std::make_unique<VolumeDisplayController>(*workspace.volume3DCanvas, *workspace.volume3DSurface,
        *workspace.volume3DUnavailable, *shell.volumeInfo, *grayWindow_);

    vg::ui::installMainWindowModules(*this, shell, workspace, panels);
    for (auto* canvas : workspace.mpr.canvases)
        canvas->setVulkanFailureHandler(std::bind_front(&MainWindow::handleMprVulkanFailure, this));
    workspace.projectionPage->canvas().setVulkanFailureHandler(
        std::bind_front(&MainWindow::handleMprVulkanFailure, this));
    mprWorkspace_ = std::make_unique<MprWorkspaceController>(
        *this, footer, *dataTabs_, workspace.mpr, panels.mpr, volumeDisplay_->sliceSession(), *reconPanel_,
        workspace.volume3DCanvas, *grayWindow_,
        std::bind_front(&VolumeDisplayController::currentGeometry, volumeDisplay_.get()),
        std::bind_front(&MainWindow::canEditVolume, this),
        [this] {
            const QString volumeDirectory = volumeDisplay_->sourceDirectory();
            return volumeDirectory.isEmpty() ? projectionPage_->sourceDirectory() : volumeDirectory;
        },
        std::bind_front(&VolumeDisplayController::volumeScalarType, volumeDisplay_.get()));
    connect(panels.mpr.saveVolume, &QPushButton::clicked, this,
            [this, button = panels.mpr.saveVolume, action = panels.mpr.saveVolumeAction,
             saveProgress = panels.mpr.saveVolumeProgress] {
        if (!canBeginImport()) return;
        const auto directory = projectionPage_->sourceDirectory().isEmpty()
            ? volumeDisplay_->sourceDirectory() : projectionPage_->sourceDirectory();
        const auto geometry = volumeDisplay_->currentGeometry();
        if (!geometry) return;
        const auto scalarName = volumeDisplay_->volumeScalarType() == RawScalarType::UInt16
            ? QStringLiteral("u16") : volumeDisplay_->volumeScalarType() == RawScalarType::Float32
                ? QStringLiteral("f32") : RawScalarTypeName(volumeDisplay_->volumeScalarType()).toLower();
        const auto name = QStringLiteral("%1_%2x%3x%4.raw").arg(scalarName)
            .arg(geometry->sizeXYZ[0]).arg(geometry->sizeXYZ[1]).arg(geometry->sizeXYZ[2]);
        const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("保存体数据"),
            QDir(directory).filePath(name), QStringLiteral("RAW 体数据 (*.raw);;所有文件 (*.*)"));
        if (path.isEmpty()) return;
        if (!canBeginImport()) return;
        auto* progress = saveProgress;
        action->setCurrentWidget(progress);
        progress->setValue(0);
        const auto display = volumeDisplay_.get();
        struct SaveResult {
            std::mutex mutex;
            bool success = false;
            QString error;
            std::atomic_int percent{0};
        };
        const auto result = std::make_shared<SaveResult>();
        cancelVolumeSave_.store(false);
        volumeSaveThread_ = QThread::create([this, display, path, result] {
            bool success = false;
            QString error;
            try {
                success = display->saveVolume(path, error, cancelVolumeSave_,
                    [result](std::uint64_t done, std::uint64_t total) {
                        result->percent.store(total ? static_cast<int>(100.0 * done / total) : 0);
                    });
            } catch (const std::exception& exception) {
                error = QStringLiteral("保存体数据失败：%1").arg(QString::fromUtf8(exception.what()));
            } catch (...) {
                error = QStringLiteral("保存体数据时发生未知错误。");
            }
            const std::lock_guard lock(result->mutex);
            result->success = success;
            result->error = std::move(error);
        });
        auto* timer = new QTimer(progress);
        connect(timer, &QTimer::timeout, progress, [progress, result] {
            const int percent = result->percent.load();
            progress->setValue(percent);
        });
        timer->start(100);
        connect(volumeSaveThread_, &QThread::finished, this, [this, progress, result, path, button, timer, action] {
            if (closing_) return;
            volumeSaveThread_->wait();
            bool success = false;
            QString error;
            {
                const std::lock_guard lock(result->mutex);
                success = result->success;
                error = result->error;
            }
            volumeSaveThread_->deleteLater();
            volumeSaveThread_ = nullptr;
            timer->stop();
            timer->deleteLater();
            action->setCurrentWidget(button);
            progress->setValue(0);
            updateVolumeActions();
            if (closeAfterVolumeSave_) { close(); return; }
            if (success) {
                statusBar()->showMessage(QStringLiteral("体数据已保存：%1").arg(path), 5000);
                button->setFocus();
            } else if (error.isEmpty()) {
                statusBar()->showMessage(QStringLiteral("已取消保存体数据。"), 5000);
            } else {
                QMessageBox::warning(this, QStringLiteral("保存失败"), error);
            }
        }, Qt::QueuedConnection);
        updateVolumeActions();
        button->setEnabled(false);
        volumeSaveThread_->start();
    });
    reconstruction_ = std::make_unique<ReconstructionWorkflowController>(
        *reconPanel_, *importController_, *volumeDisplay_, *mprWorkspace_,
        std::bind_front(&MainWindow::updateVolumeActions, this));
    navigation_ = std::make_unique<WorkspaceNavigationController>(
        *this, shell, workspace, panels, *importController_, std::bind_front(&MainWindow::canBeginImport, this));

    connectImportWorkflow(footer);
    if (releaseData_)
        connect(releaseData_, &QPushButton::clicked, this, &MainWindow::releaseAllData);
    updateVolumeActions();
    footer.clearMessage();
    connect(panels.calibPage, &CalibPage::statusMessage, this,
        [this, page = panels.calibPage](const QString& message) { setPageStatus(page, message); });
    connect(&footer, &QStatusBar::messageChanged, this, [this](const QString& message) {
        if (message.isEmpty() || !dataTabs_) return;
        setPageStatus(dataTabs_->currentWidget(), message);
        statusBar()->clearMessage();
    });
    connect(dataTabs_, &QTabWidget::currentChanged, this, [this, &footer](int) {
        footer.clearMessage();
        showCurrentPageStatus();
    });
    panels.calibPage->showStatusMessage(QStringLiteral("加载 UInt16 投影后显示检测结果。"));
}

void MainWindow::setPageStatus(QWidget* page, const QString& message) {
    if (!page || !dataTabs_ || !workspaceStatus_) return;
    if (message.isEmpty()) pageStatusMessages_.remove(page);
    else pageStatusMessages_.insert(page, message);
    if (dataTabs_->currentWidget() == page) showCurrentPageStatus();
}

void MainWindow::showCurrentPageStatus() {
    if (!dataTabs_ || !workspaceStatus_) return;
    const auto message = pageStatusMessages_.value(dataTabs_->currentWidget());
    workspaceStatus_->setText(QFontMetrics(workspaceStatus_->font()).elidedText(
        message, Qt::ElideMiddle, workspaceStatus_->maximumWidth()));
    workspaceStatus_->setToolTip(message);
    workspaceStatus_->setVisible(!message.isEmpty());
}

MainWindow::~MainWindow() {
    stopVolumeOperations();
    navigation_.reset();
    calibration_.reset();
    reconstruction_.reset();
    mprWorkspace_.reset();
    grayWindow_.reset();
    if (volumeDisplay_) volumeDisplay_->clearSliceSession();
    delete takeCentralWidget();
    volumeDisplay_.reset();
    vulkanInstance_.destroy();
}

bool MainWindow::initializeVulkan() {
    vulkanInstance_.setApiVersion(QVersionNumber(1, 1));
    if (!vulkanInstance_.create()) {
        const auto error = vulkanInstance_.errorCode();
        productLog::mark("error.vulkan.instance.create", error);
        QMessageBox::critical(nullptr, QStringLiteral("Vulkan 初始化失败"), withLogLocation(
            QStringLiteral("无法创建 Vulkan 实例（VkResult=%1）。请确认显卡驱动和 Vulkan Runtime 已安装。").arg(error)));
        return false;
    }
    auto* functions = vulkanInstance_.functions();
    uint32_t deviceCount = 0;
    const auto result = functions ? functions->vkEnumeratePhysicalDevices(vulkanInstance_.vkInstance(), &deviceCount, nullptr)
                                  : VK_ERROR_INITIALIZATION_FAILED;
    if (result != VK_SUCCESS || !deviceCount) {
        productLog::mark("error.vulkan.physical-devices", result);
        QMessageBox::critical(nullptr, QStringLiteral("Vulkan 初始化失败"), withLogLocation(
            QStringLiteral("无法枚举可用 Vulkan 物理设备（VkResult=%1，设备数=%2）。请检查显卡驱动。").arg(result).arg(deviceCount)));
        return false;
    }
    productLog::mark("stage vulkan.devices.ready", deviceCount);
    return true;
}

void MainWindow::handleMprVulkanFailure(const QString& reason) {
    if (vulkanFailureReported_) return;
    vulkanFailureReported_ = true;
    productLog::mark("error.mpr.exit-requested");
    vulkanReady_ = false;
    QMessageBox::critical(this, QStringLiteral("Vulkan 渲染失败"), withLogLocation(reason));
    QCoreApplication::exit(2);
}

void MainWindow::setProjectionIndicator(bool loaded) {
    if (!projectionInfo_) return;
    vg::ui::setIndicatorState(*projectionInfo_, loaded, QStringLiteral("投影图-已加载到内存"),
                              QStringLiteral("投影图-未加载到内存"));
}

void MainWindow::connectImportWorkflow(QStatusBar& footer) {
    importController_->setCanBeginCallback(std::bind_front(&MainWindow::canBeginImport, this));
    importController_->setReconActiveCallback(std::bind_front(&ReconstructionWorkflowController::isActive, reconstruction_.get()));
    importController_->setHasVolumeCallback(std::bind_front(&VolumeDisplayController::hasHostVolume, volumeDisplay_.get()));
    importController_->setRetireCallback(std::bind_front(&MainWindow::retireDisplayedVolume, this));
    importController_->setInstallCallback(std::bind_front(&MainWindow::installImportedData, this));
    importController_->setRefreshActionsCallback(std::bind_front(&MainWindow::updateVolumeActions, this));
    connect(importController_, &ImportWorkflowController::statusMessage, &footer, &QStatusBar::showMessage);
}

bool MainWindow::canBeginImport() const noexcept {
    return !volumeSaveThread_ && canEditVolume();
}

bool MainWindow::canEditVolume() const noexcept {
    return importController_ && !closing_ && !closeAfterVolumeSave_ &&
           !importController_->hasDialog() && !importController_->isActive() &&
           (!reconstruction_ || !reconstruction_->isActive());
}

void MainWindow::updateVolumeActions() {
    const bool canImport = canBeginImport();
    navigation_->setImportAllowed(canImport);
    reconPanel_->setEnabled(!closing_ && !closeAfterVolumeSave_ && !volumeSaveThread_ &&
                           !importController_->hasDialog() && !importController_->isActive());
    mprWorkspace_->setEditingAllowed(canEditVolume());
    if (releaseData_) {
        const bool loaded = hasLoadedData();
        releaseData_->setEnabled(canImport && loaded);
        releaseData_->setToolTip(loaded
            ? QStringLiteral("释放当前已加载的体数据和投影数据")
            : QStringLiteral("当前没有已加载的数据"));
    }
}

bool MainWindow::hasLoadedData() const noexcept {
    const bool volume = volumeDisplay_ &&
        (volumeDisplay_->hasHostVolume() || volumeDisplay_->hasVolumeLease());
    return volume || projectionOwner_ != nullptr;
}

void MainWindow::releaseAllData() {
    if (!canBeginImport()) {
        statusBar()->showMessage(QStringLiteral("请等待当前导入、重建或体数据保存结束后再释放数据。"), 6000);
        return;
    }
    if (!hasLoadedData()) {
        statusBar()->showMessage(QStringLiteral("当前没有已加载的数据。"), 5000);
        return;
    }
    const bool hadVolume = volumeDisplay_ &&
        (volumeDisplay_->hasHostVolume() || volumeDisplay_->hasVolumeLease());
    if (hadVolume) {
        QString error;
        if (!volumeDisplay_->retire(*mprWorkspace_, error)) {
            QMessageBox::warning(this, QStringLiteral("释放数据失败"),
                error.isEmpty() ? QStringLiteral("无法释放体数据。") : error);
            updateVolumeActions();
            return;
        }
    }
    if (projectionOwner_) {
        // Detach every borrower before dropping the owning projection.
        if (reconstruction_) reconstruction_->setProjection(nullptr);
        if (calibration_) calibration_->setProjection(nullptr);
        if (projectionPage_) projectionPage_->releaseProjection();
        if (grayWindow_) grayWindow_->clearProjectionHistogram();
        projectionOwner_.reset();
        setProjectionIndicator(false);
    }
    updateVolumeActions();
    statusBar()->showMessage(QStringLiteral("已释放已加载的体数据和投影数据。"), 5000);
}

bool MainWindow::installImportedData(RawVolumeData volume, vg::app::AppProjectionInput::Owner projection,
                                     QString& error) {
    if (projection) {
        Q_ASSERT(!reconstruction_->isActive());
        const auto* previous = projectionOwner_.get();
        const auto* borrowed = projection.get();
        try {
            if (!projectionPage_->setProjection(borrowed, error)) return false;
            calibration_->setProjection(borrowed);
            reconstruction_->setProjection(borrowed);
            grayWindow_->installProjectionHistogram(*projection);
        } catch (...) {
            // The incoming Owner is still alive while unwinding. Restore the
            // previous borrowed view before it goes out of scope; otherwise a
            // page could retain a pointer to the just-failed local Owner.
            projectionPage_->releaseProjection();
            calibration_->setProjection(previous);
            reconstruction_->setProjection(previous);
            if (previous) grayWindow_->installProjectionHistogram(*previous);
            else grayWindow_->clearProjectionHistogram();
            throw;
        }
        // Old borrowers have detached or joined before this replaces the
        // previous owner. Keep the incoming Owner local until all new borrows
        // have been installed.
        projectionOwner_ = std::move(projection);
        dataTabs_->setCurrentWidget(projectionPage_);
        setProjectionIndicator(true);
    } else if (!volumeDisplay_->installImported(std::move(volume), *mprWorkspace_, error)) {
        return false;
    }
    return true;
}

bool MainWindow::retireDisplayedVolume(QString& error) {
    if (volumeSaveThread_) {
        error = QStringLiteral("体数据正在保存，请等待保存完成或取消保存。");
        return false;
    }
    return volumeDisplay_->retire(*mprWorkspace_, error);
}

void MainWindow::stopVolumeOperations() {
    if (closing_) return;
    closing_ = true;
    if (volumeSaveThread_) {
        cancelVolumeSave_.store(true);
        volumeSaveThread_->wait();
        delete volumeSaveThread_;
        volumeSaveThread_ = nullptr;
    }
    if (volumeDisplay_) volumeDisplay_->stopForShutdown();
    if (grayWindow_) grayWindow_->stopEditing();
    if (mprWorkspace_) mprWorkspace_->setEditingAllowed(false);
    if (importController_) importController_->stopForShutdown();
    if (reconstruction_) reconstruction_->stopForShutdown();
    if (calibration_) calibration_->setProjection(nullptr);
    // Task cancellation/join precedes unmapping its input. Detach all borrowed
    // projection views before releasing the owning projection.
    if (projectionPage_) {
        projectionPage_->releaseProjection();
        setProjectionIndicator(false);
    }
    projectionOwner_.reset();
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (volumeSaveThread_) {
        closeAfterVolumeSave_ = true;
        cancelVolumeSave_.store(true);
        updateVolumeActions();
        event->ignore();
        return;
    }
    stopVolumeOperations();
    QMainWindow::closeEvent(event);
}

bool MainWindow::isVulkanReady() const noexcept {
    return vulkanReady_;
}
