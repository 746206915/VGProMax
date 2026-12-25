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
    QPushButton* loadData = nullptr;
    QPushButton* releaseData = nullptr;
    QToolButton* appearanceNavigation = nullptr;
    QProgressBar* importProgress = nullptr;
    QPushButton* importCancel = nullptr;
    QWidget* statusCapsule = nullptr;
    QLabel* volumeInfo = nullptr;
    QLabel* projectionInfo = nullptr;
    QLabel* workspaceStatus = nullptr;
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

MainWindowWorkspaceBundle makeMainWindowWorkspace(const MainWindowShellBundle& shell,
                                                  CalibPage* calibrationPage,
                                                  QWidget* pageNavigation,
                                                  QVulkanInstance* instance, int cudaOrdinal,
                                                  QStatusBar& footer);

struct MainWindowInspectorBundle {
    QWidget* inspector = nullptr;
    ReconPanel* reconPanel = nullptr;
    CalibPage* calibPage = nullptr;
    QWidget* pageNavigation = nullptr;
    QStackedWidget* parameterPages = nullptr;
    QButtonGroup* pages = nullptr;
    std::array<QPushButton*, 3> pageButtons{};
    GrayscaleWindowPanel* grayPanel = nullptr;
    QLabel* graySource = nullptr;
    MprWorkspaceInputWidgets mpr;
};

MainWindowInspectorBundle makeMainWindowInspector(QWidget* parent, QVulkanInstance* instance);

void installMainWindowModules(QMainWindow& window, const MainWindowShellBundle& shell,
                              const MainWindowWorkspaceBundle& workspace,
                              const MainWindowInspectorBundle& panels);

} // namespace vg::ui
