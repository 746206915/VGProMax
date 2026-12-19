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
#include <QHBoxLayout>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QWidget>


namespace vg::ui {
void installMainWindowModules(QMainWindow& window, const MainWindowShellBundle& shell,
                              const MainWindowWorkspaceBundle& workspace,
                              const MainWindowInspectorBundle& panels) {
    workspace.splitter->addWidget(panels.inspector);
    workspace.splitter->setStretchFactor(0, 1);
    workspace.splitter->setSizes({1100, 400});
    auto* workspaceLayout = new QHBoxLayout(shell.central);
    workspaceLayout->setContentsMargins(16, 16, 16, 16);
    workspaceLayout->setSpacing(0);
    workspaceLayout->addWidget(workspace.splitter);
    QObject::connect(workspace.dataTabs, &QTabWidget::currentChanged, panels.inspector,
        [splitter = workspace.splitter, inspector = panels.inspector](int index) {
            const bool showInspector = index != 2;
            inspector->setVisible(showInspector);
            if (showInspector)
                splitter->setSizes({1100, 400});
        });
    window.setCentralWidget(shell.central);

    QWidget::setTabOrder({shell.loadData, workspace.dataTabs, workspace.mpr.layouts,
                          workspace.mpr.reset, workspace.mpr.showReconstructionRoi, &workspace.projectionPage->frameEditor(),
                          panels.sliceMode, panels.reconMode,
                          panels.grayPanel->findChild<QWidget*>(QStringLiteral("grayMinSlider")),
                          panels.grayPanel->findChild<QWidget*>(QStringLiteral("grayMinEdit")),
                          panels.grayPanel->findChild<QWidget*>(QStringLiteral("grayMaxSlider")),
                          panels.grayPanel->findChild<QWidget*>(QStringLiteral("grayMaxEdit")),
                          panels.mpr.sliceCenterOffsets[0], panels.mpr.sliceCenterOffsets[1],
                          panels.mpr.sliceCenterOffsets[2], panels.mpr.sliceRotationAngles[0],
                          panels.mpr.sliceRotationAngles[1], panels.mpr.sliceRotationAngles[2],
                          panels.mpr.bodyCenters[0], panels.mpr.bodyCenters[1], panels.mpr.bodyCenters[2],
                          panels.mpr.bodyAngles[0],
                          panels.mpr.bodyAngles[1], panels.mpr.bodyAngles[2],
                          panels.mpr.outputPoseOffsets[0], panels.mpr.outputPoseOffsets[1],
                          panels.mpr.outputPoseOffsets[2],
                          panels.mpr.bodyRoiCounts[0], panels.mpr.bodyRoiCounts[1], panels.mpr.bodyRoiCounts[2],
                          panels.mpr.saveSlice});
}

} // namespace vg::ui
