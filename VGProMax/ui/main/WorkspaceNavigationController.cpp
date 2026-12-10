#include "WorkspaceNavigationController.h"

#include "MainWindowModules.h"
#include "../calibration/CalibPage.h"
#include "../import/ImportWorkflowController.h"
#include "../mpr/MprCanvas.h"
#include "../projection/ProjectionPreviewPage.h"
#include "../volume3d/Volume3DCanvas.h"

#include <QButtonGroup>
#include <QMainWindow>
#include <QPushButton>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QWidget>

#include <utility>

namespace vg::ui {
namespace {

using DropKind = FileDropRouter::Kind;

} // namespace

WorkspaceNavigationController::WorkspaceNavigationController(QMainWindow& window, const MainWindowShellBundle& shell,
    const MainWindowWorkspaceBundle& workspace, const MainWindowInspectorBundle& panels,
    ImportWorkflowController& imports, std::function<bool()> canBeginImport)
    : pages_(*shell.workspacePages), workspace_(*workspace.splitter), calibration_(*panels.calibPage),
      inspector_(*panels.side), loadData_(*shell.loadData),
      sliceMode_(*panels.sliceMode), reconMode_(*panels.reconMode),
      footer_(*window.statusBar()), imports_(imports) {
    connect(shell.calibNavigation, &QPushButton::clicked, this, &WorkspaceNavigationController::showCalibration);
    connect(shell.workspaceNavigation, &QPushButton::clicked, this, &WorkspaceNavigationController::showWorkspace);
    connect(panels.modes, &QButtonGroup::idClicked, this, &WorkspaceNavigationController::selectInspectorMode);
    connect(&loadData_, &QPushButton::clicked, this, &WorkspaceNavigationController::openDataImport);

    dropRouter_ = std::make_unique<FileDropRouter>(window,
        std::bind_front(&WorkspaceNavigationController::defaultDropKind, this), std::move(canBeginImport),
        std::bind_front(&WorkspaceNavigationController::beginImport, this),
        std::bind_front(&WorkspaceNavigationController::reportDropError, this));
    for (auto* canvas : workspace.mpr.canvases) dropRouter_->addCanvas(*canvas, DropKind::Volume);
    dropRouter_->addCanvas(*workspace.volume3DCanvas, DropKind::Volume);
    dropRouter_->addCanvas(workspace.projectionPage->canvas(), DropKind::Projection);
}

void WorkspaceNavigationController::setImportAllowed(bool allowed) {
    const auto busyTip = allowed ? QString() : QStringLiteral("请等待当前导入或重建结束。");
    loadData_.setEnabled(allowed);
    loadData_.setToolTip(busyTip.isEmpty()
        ? QStringLiteral("加载 RAW / TIFF 数据，可在对话框中选择体数据或投影图")
        : busyTip);
}

void WorkspaceNavigationController::showWorkspace() {
    pages_.setCurrentWidget(workspace_.parentWidget());
}

void WorkspaceNavigationController::showCalibration() {
    pages_.setCurrentWidget(&calibration_);
}

void WorkspaceNavigationController::selectInspectorMode(int mode) {
    inspector_.setCurrentIndex(mode);
    sliceMode_.setProperty("vgPrimaryAction", mode == 0);
    reconMode_.setProperty("vgPrimaryAction", mode == 1);
}

void WorkspaceNavigationController::openDataImport() {
    showWorkspace();
    beginImport(defaultDropKind(), {});
}

DropKind WorkspaceNavigationController::defaultDropKind() const {
    return inspector_.currentIndex() == 1 ? DropKind::Projection : DropKind::Volume;
}

void WorkspaceNavigationController::beginImport(DropKind kind, const QString& path) {
    imports_.beginImport(kind == DropKind::Projection ? 1 : 0, path);
}

void WorkspaceNavigationController::reportDropError(const QString& error) {
    footer_.showMessage(error, 6000);
}

} // namespace vg::ui
