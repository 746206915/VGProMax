#pragma once

#include "../mpr/MprWorkspaceWidgets.h"

class QButtonGroup;
class QLabel;
class QMainWindow;
class QProgressBar;
class QPushButton;
class QSplitter;
class QStackedWidget;
class QStatusBar;
class QStyle;
class QTabWidget;
class QToolButton;
class QVulkanInstance;
class QWidget;

class CalibPage;
class ReconPanel;
class Volume3DCanvas;

namespace vg::ui {

class GrayscaleWindowPanel;
class ProjectionPreviewPage;

// The pointers refer to widgets owned by the Qt parent hierarchy.
struct MainWindowShellBundle {
    QWidget* central = nullptr;
    QStackedWidget* workspacePages = nullptr;
    QPushButton* loadVolume = nullptr;
    QPushButton* loadProjection = nullptr;
    QPushButton* calibNavigation = nullptr;
    QPushButton* workspaceNavigation = nullptr;
    QToolButton* appearanceNavigation = nullptr;
    QLabel* importContext = nullptr;
    QProgressBar* importProgress = nullptr;
    QPushButton* importCancel = nullptr;
    QWidget* statusCapsule = nullptr;
    QLabel* volumeInfo = nullptr;
    QLabel* vulkanIndicator = nullptr;
};

MainWindowShellBundle makeMainWindowShell(QStatusBar& footer, const QString& logNotice);

void setIndicatorState(QLabel& indicator, bool ready, const QString& readyText,
                       const QString& unavailableText);

struct MainWindowWorkspaceBundle {
    QSplitter* splitter = nullptr;
    MprWorkspaceViewWidgets mpr;
    Volume3DCanvas* volume3DCanvas = nullptr;
    QWidget* volume3DSurface = nullptr;
    QLabel* volume3DUnavailable = nullptr;
    QTabWidget* dataTabs = nullptr;
    ProjectionPreviewPage* projectionPage = nullptr;
};

MainWindowWorkspaceBundle makeMainWindowWorkspace(QVulkanInstance* instance, int cudaOrdinal,
                                                  QStatusBar& footer);

struct MainWindowInspectorBundle {
    QWidget* inspector = nullptr;
    ReconPanel* reconPanel = nullptr;
    CalibPage* calibPage = nullptr;
    QButtonGroup* modes = nullptr;
    QPushButton* sliceMode = nullptr;
    QPushButton* reconMode = nullptr;
    GrayscaleWindowPanel* grayPanel = nullptr;
    QLabel* graySource = nullptr;
    QStackedWidget* side = nullptr;
    MprWorkspaceInputWidgets mpr;
};

MainWindowInspectorBundle makeMainWindowInspector(QWidget* parent, QVulkanInstance* instance);

void installMainWindowModules(QMainWindow& window, const MainWindowShellBundle& shell,
                              const MainWindowWorkspaceBundle& workspace,
                              const MainWindowInspectorBundle& panels);

} // namespace vg::ui
