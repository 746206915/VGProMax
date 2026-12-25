#include "MainWindowModules.h"

#include "../../app/UserSettings.h"
#include "../widgets/FluentControlsStyle.h"
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QProgressBar>
#include <QPushButton>
#include <QSize>
#include <QSizePolicy>
#include <QStatusBar>
#include <QToolButton>
#include <QWidget>

#include <array>
#include <limits>
#include <utility>

namespace vg::ui {
namespace {
template <typename Widget>
Widget* fluentRole(Widget* widget, const char* role) {
    widget->setProperty("vgFluentRole", QString::fromLatin1(role));
    return widget;
}
} // namespace

void setIndicatorState(QLabel& indicator, bool ready, const QString& readyText,
                       const QString& unavailableText) {
    indicator.setProperty(fluent_detail::statusProperty,
                          ready ? QStringLiteral("ready") : QStringLiteral("unavailable"));
    indicator.setText(ready ? readyText : unavailableText);
    indicator.setAccessibleName(ready ? readyText : unavailableText);
    indicator.setToolTip(ready ? readyText : unavailableText);
}

MainWindowShellBundle makeMainWindowShell(QStatusBar& footer, const QString& logNotice) {
    MainWindowShellBundle result;
    result.central = fluentRole(new QWidget, "shell");
    result.loadData = fluentRole(new QPushButton(QStringLiteral("加载数据")), "command");
    result.releaseData = fluentRole(new QPushButton(QStringLiteral("释放数据")), "command");
    result.appearanceNavigation = fluentRole(new QToolButton, "nav");
    result.loadData->setObjectName(QStringLiteral("loadData"));
    result.releaseData->setObjectName(QStringLiteral("releaseData"));
    result.appearanceNavigation->setObjectName(QStringLiteral("appearanceNavigation"));
    result.appearanceNavigation->setPopupMode(QToolButton::InstantPopup);
    result.appearanceNavigation->setAccessibleName(QStringLiteral("界面外观"));
    const auto selectedAppearance = fluent_detail::appearanceMode(*qApp);
    const auto selectedAppearanceLabel = selectedAppearance == fluent_detail::AppearanceMode::Light
        ? QStringLiteral("浅色") : selectedAppearance == fluent_detail::AppearanceMode::Dark
            ? QStringLiteral("深色") : QStringLiteral("跟随系统");
    result.appearanceNavigation->setToolTip(QStringLiteral("界面外观：%1").arg(selectedAppearanceLabel));
    auto* appearanceMenu = new QMenu(result.appearanceNavigation);
    auto* appearanceGroup = new QActionGroup(appearanceMenu);
    appearanceGroup->setExclusive(true);
    const std::array<std::pair<fluent_detail::AppearanceMode, QString>, 3> appearanceModes{{
        {fluent_detail::AppearanceMode::System, QStringLiteral("跟随系统")},
        {fluent_detail::AppearanceMode::Light, QStringLiteral("浅色")},
        {fluent_detail::AppearanceMode::Dark, QStringLiteral("深色")}
    }};
    for (const auto& [mode, text] : appearanceModes) {
        auto* action = appearanceMenu->addAction(text);
        action->setCheckable(true);
        appearanceGroup->addAction(action);
        action->setChecked(selectedAppearance == mode);
        QObject::connect(action, &QAction::triggered, result.appearanceNavigation, [mode, text, button = result.appearanceNavigation] {
            qApp->setProperty(fluent_detail::appearanceProperty, static_cast<int>(mode));
            vg::app::saveAppearanceMode(static_cast<int>(mode));
            button->setToolTip(QStringLiteral("界面外观：%1").arg(text));
        });
    }
    result.appearanceNavigation->setMenu(appearanceMenu);
    fluent_detail::setLineIcon(*result.appearanceNavigation, QStringLiteral("adjust"));
    fluent_detail::setLineIcon(*result.loadData, QStringLiteral("folder-open"));
    result.loadData->setIconSize(QSize(20, 20));
    result.loadData->setAccessibleName(QStringLiteral("加载数据"));
    result.loadData->setToolTip(QStringLiteral("加载 RAW / TIFF 数据，可在对话框中选择体数据或投影图"));
    fluent_detail::setLineIcon(*result.releaseData, QStringLiteral("trash"));
    result.releaseData->setIconSize(QSize(20, 20));
    result.releaseData->setAccessibleName(QStringLiteral("释放数据"));
    result.releaseData->setToolTip(QStringLiteral("释放当前已加载的体数据和投影数据"));
    result.releaseData->setEnabled(false);
    result.appearanceNavigation->setIconSize(QSize(20, 20));

    fluentRole(&footer, "footer");
    result.statusCapsule = new QWidget(&footer);
    result.statusCapsule->setObjectName(QStringLiteral("statusCapsule"));
    auto* statusLayout = new QHBoxLayout(result.statusCapsule);
    statusLayout->setContentsMargins(8, 4, 8, 4);
    statusLayout->setSpacing(12);
    result.volumeInfo = fluentRole(new QLabel(QStringLiteral("未加载体数据")), "caption");
    result.volumeInfo->setObjectName(QStringLiteral("workspaceVolumeInfo"));
    statusLayout->addWidget(result.volumeInfo);
    result.projectionInfo = fluentRole(new QLabel, "caption");
    result.projectionInfo->setObjectName(QStringLiteral("projectionStatusIndicator"));
    result.projectionInfo->setProperty(fluent_detail::statusProperty, QStringLiteral("unavailable"));
    result.projectionInfo->setAccessibleName(QStringLiteral("投影图-未加载到内存"));
    statusLayout->addWidget(result.projectionInfo);
    result.importProgress = new QProgressBar(result.statusCapsule);
    result.importProgress->setObjectName(QStringLiteral("volumeImportProgress"));
    result.importProgress->setAccessibleName(QStringLiteral("数据导入进度"));
    result.importProgress->setRange(0, 100);
    result.importProgress->setFixedWidth(150);
    result.importProgress->hide();
    result.importCancel = new QPushButton(QStringLiteral("取消导入"), result.statusCapsule);
    result.importCancel->setObjectName(QStringLiteral("volumeImportCancel"));
    result.importCancel->hide();
    statusLayout->addWidget(result.importProgress);
    statusLayout->addWidget(result.importCancel);
    footer.setContentsMargins(12, 4, 12, 4);
    footer.setSizeGripEnabled(false);
    footer.addPermanentWidget(result.statusCapsule);
    result.workspaceStatus = fluentRole(new QLabel, "caption");
    result.workspaceStatus->setObjectName(QStringLiteral("workspaceStatusMessage"));
    result.workspaceStatus->setAccessibleName(QStringLiteral("当前页面状态"));
    result.workspaceStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    result.workspaceStatus->setMinimumWidth(240);
    result.workspaceStatus->setMaximumWidth(560);
    result.workspaceStatus->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    result.workspaceStatus->hide();
    footer.addPermanentWidget(result.workspaceStatus, 1);
    setIndicatorState(*result.projectionInfo, false, QStringLiteral("投影图-已加载到内存"),
                      QStringLiteral("投影图-未加载到内存"));
    if (!logNotice.isEmpty()) {
        auto* logLocation = new QLabel(logNotice);
        logLocation->setProperty("vgFluentRole", QStringLiteral("caption"));
        footer.addPermanentWidget(logLocation);
    }
    return result;
}

} // namespace vg::ui
