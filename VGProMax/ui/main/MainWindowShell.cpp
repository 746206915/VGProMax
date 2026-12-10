#include "MainWindowModules.h"

#include "../../app/UserSettings.h"
#include "../widgets/FluentControlsStyle.h"
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QProgressBar>
#include <QPushButton>
#include <QSize>
#include <QStackedWidget>
#include <QStatusBar>
#include <QToolButton>
#include <QVBoxLayout>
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
    indicator.setText(QStringLiteral("●  %1").arg(ready ? readyText : unavailableText));
    indicator.setAccessibleName(ready ? readyText : unavailableText);
    indicator.setToolTip(ready ? readyText : unavailableText);
}

MainWindowShellBundle makeMainWindowShell(QStatusBar& footer, const QString& logNotice) {
    MainWindowShellBundle result;
    result.central = fluentRole(new QWidget, "shell");
    auto* outer = new QVBoxLayout(result.central);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* toolbar = fluentRole(new QWidget, "command");
    toolbar->setObjectName(QStringLiteral("toolbar"));
    auto* tools = new QHBoxLayout(toolbar);
    tools->setContentsMargins(14, 8, 14, 8);
    tools->setSpacing(8);
    auto* brand = fluentRole(new QLabel(QStringLiteral("VGProMax")), "title");
    brand->setObjectName(QStringLiteral("brand"));
    result.loadData = fluentRole(new QPushButton(QStringLiteral("加载数据")), "command");
    result.calibNavigation = fluentRole(new QPushButton(QStringLiteral("标定")), "command");
    result.workspaceNavigation = fluentRole(new QPushButton(QStringLiteral("工作台")), "command");
    result.appearanceNavigation = fluentRole(new QToolButton, "nav");
    result.loadData->setObjectName(QStringLiteral("loadData"));
    result.appearanceNavigation->setObjectName(QStringLiteral("appearanceNavigation"));
    result.loadData->setProperty("vgPrimaryAction", true);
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
    fluent_detail::setFontAwesomeIcon(*result.appearanceNavigation, QStringLiteral("adjust"));
    tools->addWidget(brand);
    tools->addStretch();
    fluent_detail::setFontAwesomeIcon(*result.loadData, QStringLiteral("folder-open"));
    result.loadData->setIconSize(QSize(20, 20));
    result.loadData->setAccessibleName(QStringLiteral("加载数据"));
    result.loadData->setToolTip(QStringLiteral("加载 RAW / TIFF 数据，可在对话框中选择体数据或投影图"));
    fluent_detail::setFontAwesomeIcon(*result.calibNavigation, QStringLiteral("crosshairs"));
    result.calibNavigation->setIconSize(QSize(20, 20));
    result.calibNavigation->setAccessibleName(QStringLiteral("标定"));
    result.calibNavigation->setToolTip(QStringLiteral("标定"));
    result.calibNavigation->setText({});
    fluent_detail::setFontAwesomeIcon(*result.workspaceNavigation, QStringLiteral("th-large"));
    result.workspaceNavigation->setIconSize(QSize(20, 20));
    result.workspaceNavigation->setAccessibleName(QStringLiteral("工作台"));
    result.workspaceNavigation->setToolTip(QStringLiteral("工作台"));
    result.workspaceNavigation->setText({});
    result.appearanceNavigation->setIconSize(QSize(28, 28));
    tools->addWidget(result.loadData);
    tools->addWidget(result.calibNavigation);
    tools->addWidget(result.workspaceNavigation);
    tools->addWidget(result.appearanceNavigation);
    outer->addWidget(toolbar);

    auto* importStatus = fluentRole(new QWidget, "command");
    auto* importRow = new QHBoxLayout(importStatus);
    importRow->setContentsMargins(18, 4, 18, 4);
    result.importContext = new QLabel;
    result.importContext->setObjectName(QStringLiteral("volumeImportContext"));
    result.importContext->setWordWrap(true);
    result.importProgress = new QProgressBar;
    result.importProgress->setObjectName(QStringLiteral("volumeImportProgress"));
    result.importProgress->setAccessibleName(QStringLiteral("数据导入进度"));
    result.importProgress->setRange(0, 100);
    result.importProgress->hide();
    result.importCancel = new QPushButton(QStringLiteral("取消导入"));
    result.importCancel->setObjectName(QStringLiteral("volumeImportCancel"));
    result.importCancel->hide();
    importRow->addWidget(result.importContext, 1);
    importRow->addWidget(result.importProgress);
    importRow->addWidget(result.importCancel);
    outer->addWidget(importStatus);
    importStatus->hide();

    result.workspacePages = new QStackedWidget;
    result.workspacePages->setObjectName(QStringLiteral("workspacePages"));
    outer->addWidget(result.workspacePages, 1);

    fluentRole(&footer, "footer");
    result.statusCapsule = fluentRole(new QWidget(&footer), "statusCapsule");
    result.statusCapsule->setObjectName(QStringLiteral("statusCapsule"));
    auto* statusLayout = new QHBoxLayout(result.statusCapsule);
    statusLayout->setContentsMargins(10, 3, 10, 3);
    statusLayout->setSpacing(12);
    result.volumeInfo = fluentRole(new QLabel(QStringLiteral("未加载体数据")), "caption");
    result.volumeInfo->setObjectName(QStringLiteral("workspaceVolumeInfo"));
    statusLayout->addWidget(result.volumeInfo);
    result.vulkanIndicator = fluentRole(new QLabel, "caption");
    result.vulkanIndicator->setObjectName(QStringLiteral("vulkanStatusIndicator"));
    result.vulkanIndicator->setProperty(fluent_detail::statusProperty, QStringLiteral("unavailable"));
    result.vulkanIndicator->setAccessibleName(QStringLiteral("Vulkan 未加载"));
    statusLayout->addWidget(result.vulkanIndicator);
    footer.setContentsMargins(12, 5, 12, 5);
    footer.setSizeGripEnabled(false);
    footer.addPermanentWidget(result.statusCapsule);
    setIndicatorState(*result.vulkanIndicator, false, QStringLiteral("Vulkan 已加载"),
                      QStringLiteral("Vulkan 未加载"));
    if (!logNotice.isEmpty()) {
        auto* logLocation = new QLabel(logNotice);
        logLocation->setProperty("vgFluentRole", QStringLiteral("caption"));
        footer.addPermanentWidget(logLocation);
    }
    return result;
}

} // namespace vg::ui
