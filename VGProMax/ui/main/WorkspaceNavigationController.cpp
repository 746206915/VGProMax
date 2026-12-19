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
#include <QTabWidget>
#include <QWidget>

#include <utility>

namespace vg::ui {
namespace {

using DropKind = FileDropRouter::Kind;

} // namespace

WorkspaceNavigationController::WorkspaceNavigationController(QMainWindow& window, const MainWindowShellBundle& shell,
    const MainWindowWorkspaceBundle& workspace, const MainWindowInspectorBundle& panels,
    ImportWorkflowController& imports, std::function<bool()> canBeginImport)
    : dataTabs_(*workspace.dataTabs), inspector_(*panels.side), loadData_(*shell.loadData),
      footer_(*window.statusBar()), imports_(imports) {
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

void WorkspaceNavigationController::selectInspectorMode(int mode) {
    inspector_.setCurrentIndex(mode);
}

void WorkspaceNavigationController::openDataImport() {
    dataTabs_.setCurrentIndex(inspector_.currentIndex() == 1 ? 1 : 0);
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
