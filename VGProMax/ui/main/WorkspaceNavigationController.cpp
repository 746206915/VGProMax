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
    : dataTabs_(*workspace.dataTabs), loadData_(*shell.loadData),
      footer_(*window.statusBar()), imports_(imports) {
    connect(panels.pages, &QButtonGroup::idClicked, this, &WorkspaceNavigationController::selectPage);
    connect(&dataTabs_, &QTabWidget::currentChanged, panels.pages, [pages = panels.pages](int index) {
        if (auto* button = pages->button(index)) button->setChecked(true);
    });
    connect(&dataTabs_, &QTabWidget::currentChanged, panels.parameterPages,
        [pages = panels.parameterPages](int index) { pages->setCurrentIndex(index == 2 ? 1 : 0); });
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
    const auto busyTip = allowed ? QString() : QStringLiteral("请等待当前导入、重建或体数据保存结束。");
    loadData_.setEnabled(allowed);
    loadData_.setToolTip(busyTip.isEmpty()
        ? QStringLiteral("加载 RAW / TIFF 数据，可在对话框中选择体数据或投影图")
        : busyTip);
}

void WorkspaceNavigationController::selectPage(int page) {
    dataTabs_.setCurrentIndex(page);
}

void WorkspaceNavigationController::openDataImport() {
    beginImport(defaultDropKind(), {});
}

DropKind WorkspaceNavigationController::defaultDropKind() const {
    return dataTabs_.currentIndex() == 0 ? DropKind::Volume : DropKind::Projection;
}

void WorkspaceNavigationController::beginImport(DropKind kind, const QString& path) {
    imports_.beginImport(kind == DropKind::Projection ? 1 : 0, path);
}

void WorkspaceNavigationController::reportDropError(const QString& error) {
    footer_.showMessage(error, 6000);
}

} // namespace vg::ui
