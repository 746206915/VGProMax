#pragma once

#include "../import/FileDropRouter.h"

#include <functional>
#include <memory>

class ImportWorkflowController;
class QMainWindow;
class QPushButton;
class QStackedWidget;
class QStatusBar;

namespace vg::ui {

struct MainWindowShellBundle;
struct MainWindowWorkspaceBundle;
struct MainWindowInspectorBundle;

class WorkspaceNavigationController final : public QObject {
public:
    WorkspaceNavigationController(QMainWindow& window, const MainWindowShellBundle& shell,
                                  const MainWindowWorkspaceBundle& workspace,
                                  const MainWindowInspectorBundle& panels,
                                  ImportWorkflowController& imports, std::function<bool()> canBeginImport);

    void setImportAllowed(bool allowed);

private:
    void showWorkspace();
    void showCalibration();
    void selectInspectorMode(int mode);
    void openVolumeImport();
    void openProjectionImport();
    FileDropRouter::Kind defaultDropKind() const;
    void beginImport(FileDropRouter::Kind kind, const QString& path);
    void reportDropError(const QString& error);

    QStackedWidget& pages_;
    QWidget& workspace_;
    QWidget& calibration_;
    QStackedWidget& inspector_;
    QPushButton& loadVolume_;
    QPushButton& loadProjection_;
    QPushButton& sliceMode_;
    QPushButton& reconMode_;
    QStatusBar& footer_;
    ImportWorkflowController& imports_;
    std::unique_ptr<FileDropRouter> dropRouter_;
};

} // namespace vg::ui
