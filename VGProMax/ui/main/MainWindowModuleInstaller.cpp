#include "MainWindowModules.h"

#include "../calibration/CalibPage.h"
#include "../mpr/MprCanvas.h"
#include "../projection/ProjectionPreviewPage.h"
#include "../reconstruction/ReconPanel.h"
#include "../widgets/GrayscaleWindowPanel.h"
#include <QMainWindow>
#include <QCheckBox>
#include <QPushButton>
#include <QSplitter>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QWidget>


namespace vg::ui {
void installMainWindowModules(QMainWindow& window, const MainWindowShellBundle& shell,
                              const MainWindowWorkspaceBundle& workspace,
                              const MainWindowInspectorBundle& panels) {
    workspace.splitter->addWidget(panels.inspector);
    workspace.splitter->setStretchFactor(0, 1);
    workspace.splitter->setSizes({1100, 400});
    auto* workspacePage = new QWidget;
    workspacePage->setProperty("vgFluentRole", QStringLiteral("page"));
    auto* workspaceLayout = new QVBoxLayout(workspacePage);
    workspaceLayout->setContentsMargins(8, 8, 8, 8);
    workspaceLayout->setSpacing(0);
    workspaceLayout->addWidget(workspace.splitter);
    shell.workspacePages->addWidget(workspacePage);
    panels.calibPage->setProperty("vgFluentRole", QStringLiteral("page"));
    shell.workspacePages->addWidget(panels.calibPage);
    window.setCentralWidget(shell.central);

    QWidget::setTabOrder({shell.loadData, workspace.dataTabs, workspace.mpr.layouts,
                          workspace.mpr.reset, workspace.mpr.showReconstructionRoi, &workspace.projectionPage->frameEditor(),
                          panels.sliceMode, panels.reconMode,
                          panels.grayPanel->findChild<QWidget*>(QStringLiteral("grayMinSlider")),
                          panels.grayPanel->findChild<QWidget*>(QStringLiteral("grayMinEdit")),
                          panels.grayPanel->findChild<QWidget*>(QStringLiteral("grayMaxSlider")),
                          panels.grayPanel->findChild<QWidget*>(QStringLiteral("grayMaxEdit")),
                          panels.mpr.rotateCrosshair, panels.mpr.sliceRotationAngles[0],
                          panels.mpr.sliceRotationAngles[1], panels.mpr.sliceRotationAngles[2],
                          panels.mpr.applySliceAngles, panels.mpr.rotateVolume, panels.mpr.bodyAngles[0],
                          panels.mpr.bodyAngles[1], panels.mpr.bodyAngles[2],
                          panels.mpr.outputPoseOffsets[0], panels.mpr.outputPoseOffsets[1],
                          panels.mpr.outputPoseOffsets[2],
                          panels.mpr.bodyRoiCounts[0], panels.mpr.bodyRoiCounts[1], panels.mpr.bodyRoiCounts[2],
                          panels.mpr.applyBody, panels.mpr.centerSliders[0], panels.mpr.centers[0],
                          panels.mpr.centerSliders[1], panels.mpr.centers[1], panels.mpr.centerSliders[2],
                          panels.mpr.centers[2], panels.mpr.saveSlice});
}

} // namespace vg::ui
