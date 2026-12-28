#include "MainWindowModules.h"

#include "../../mpr/MprInteractionGeometry.h"
#include "../calibration/CalibPage.h"
#include "../mpr/MprCanvas.h"
#include "../projection/ProjectionPreviewPage.h"
#include "../volume3d/Volume3DCanvas.h"
#include "../widgets/FluentControlsStyle.h"
#include "../widgets/RangeSlider.h"
#include "../widgets/WheelNeutralEditors.h"
#include <QCheckBox>
#include <QComboBox>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLoggingCategory>
#include <QSize>
#include <QSpinBox>
#include <QSizePolicy>
#include <QSplitter>
#include <QTabWidget>
#include <QTabBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include <array>
#include <limits>
#include <utility>

namespace vg::ui {
namespace {
Q_LOGGING_CATEGORY(volume3DAdapter, "vgpromax.volume.lifecycle", QtWarningMsg)
template <typename Widget>
Widget* fluentRole(Widget* widget, const char* role) {
    widget->setProperty("vgFluentRole", QString::fromLatin1(role));
    return widget;
}

QWidget* makeMprView(const QString& title, QColor accent,
                     QVulkanInstance* instance, MprCanvas*& canvas,
                     MprWorkspaceViewWidgets& widgets, std::size_t index,
                     const QString& planeName) {
    auto* frame = fluentRole(new QFrame, "card");
    frame->setObjectName(QStringLiteral("viewFrame"));
    frame->setMinimumSize(384, 170);
    auto* root = new QVBoxLayout(frame);
    root->setContentsMargins(4, 4, 4, 4);
    root->setSpacing(0);
    auto* tools = fluentRole(new QWidget(frame), "command");
    tools->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    tools->setMinimumWidth(0);
    auto* toolRow = new QHBoxLayout(tools);
    toolRow->setContentsMargins(4, 4, 4, 4);
    toolRow->setSpacing(4);
    auto* planeTitle = fluentRole(new QLabel(title, tools), "section");
    planeTitle->setObjectName(QStringLiteral("viewTitle%1").arg(planeName));
    planeTitle->setAccessibleName(title);
    planeTitle->setFixedWidth(60);
    planeTitle->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    toolRow->addWidget(planeTitle);
    widgets.slabModes[index] = new vg::ui::ParameterComboBox(tools);
    widgets.slabModes[index]->setObjectName(QStringLiteral("mprSlabMode%1").arg(planeName));
    widgets.slabModes[index]->setAccessibleName(QStringLiteral("%1 切面叠加方式").arg(planeName));
    widgets.slabModes[index]->addItems({QStringLiteral("单层"), QStringLiteral("平均"),
                                        QStringLiteral("最大值"), QStringLiteral("最小值")});
    const int slabModeWidth = qMax(96, widgets.slabModes[index]->fontMetrics().horizontalAdvance(QStringLiteral("最大值")) + 48);
    widgets.slabModes[index]->setFixedWidth(slabModeWidth);
    widgets.slabModes[index]->setToolTip(QStringLiteral("切面叠加方式"));
    widgets.slabModes[index]->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    toolRow->addWidget(widgets.slabModes[index]);
    widgets.slabPixels[index] = new vg::ui::ParameterSpinBox(tools);
    widgets.slabPixels[index]->setObjectName(QStringLiteral("mprSlabPixels%1").arg(planeName));
    widgets.slabPixels[index]->setAccessibleName(QStringLiteral("%1 切面叠加层数").arg(planeName));
    widgets.slabPixels[index]->setRange(1, 1);
    widgets.slabPixels[index]->setEnabled(false);
    widgets.slabPixels[index]->setKeyboardTracking(false);
    widgets.slabPixels[index]->setFixedWidth(80);
    widgets.slabPixels[index]->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto* layerLabel = fluentRole(new QLabel(QStringLiteral("层数"), tools), "caption");
    layerLabel->setBuddy(widgets.slabPixels[index]);
    toolRow->addWidget(layerLabel);
    toolRow->addWidget(widgets.slabPixels[index]);

    widgets.saveFullRange[index] = fluentRole(new QToolButton(tools), "compactNav");
    widgets.saveFullRange[index]->setObjectName(QStringLiteral("mprSaveFullRange%1").arg(planeName));
    fluent_detail::setCompactLineIcon(*widgets.saveFullRange[index], QStringLiteral("save"));
    widgets.saveFullRange[index]->setAccessibleName(QStringLiteral("%1 全灰度范围 TIFF 保存").arg(planeName));
    widgets.saveFullRange[index]->setToolTip(QStringLiteral("保存完整灰度范围 TIFF"));
    toolRow->addWidget(widgets.saveFullRange[index]);

    widgets.saveWindowed[index] = fluentRole(new QToolButton(tools), "compactNav");
    widgets.saveWindowed[index]->setObjectName(QStringLiteral("mprSaveWindowed%1").arg(planeName));
    fluent_detail::setCompactLineIcon(*widgets.saveWindowed[index], QStringLiteral("save"));
    widgets.saveWindowed[index]->setAccessibleName(QStringLiteral("%1 当前窗宽窗位 TIFF 保存").arg(planeName));
    widgets.saveWindowed[index]->setToolTip(QStringLiteral("保存当前窗宽窗位 TIFF"));
    toolRow->addWidget(widgets.saveWindowed[index]);

    widgets.crosshairToggles[index] = fluentRole(new QToolButton(tools), "compactNav");
    widgets.crosshairToggles[index]->setObjectName(QStringLiteral("mprCrosshairToggle%1").arg(planeName));
    widgets.crosshairToggles[index]->setCheckable(true);
    widgets.crosshairToggles[index]->setChecked(true);
    fluent_detail::setCompactLineIcon(*widgets.crosshairToggles[index], QStringLiteral("crosshairs"));
    widgets.crosshairToggles[index]->setAccessibleName(QStringLiteral("%1 切面十字线").arg(planeName));
    widgets.crosshairToggles[index]->setToolTip(QStringLiteral("显示或隐藏当前切面的十字线"));
    toolRow->addWidget(widgets.crosshairToggles[index]);
    for (auto* button : {widgets.saveFullRange[index], widgets.saveWindowed[index], widgets.crosshairToggles[index]}) {
        button->setFixedSize(24, 24);
        button->setIconSize(QSize(20, 20));
    }
    toolRow->addStretch(1);
    frame->setMinimumWidth(qMax(384, toolRow->minimumSize().width() + 8));
    root->addWidget(tools);

    canvas = new MprCanvas(accent, instance);
    canvas->setWheelZoomEnabled(true);
    // Let Vulkan fit the image once in the full surface. A QWidget-side fit
    // would quantize the viewport twice and cannot honor non-square spacing.
    auto* surface = QWidget::createWindowContainer(canvas, frame);
    surface->setMinimumSize(230, 140);
    root->addWidget(surface, 1);
    return frame;
}

QWidget* makeVolume3DView(const QString& title, const QString& subtitle, QVulkanInstance* instance,
                          int cudaOrdinal, MainWindowWorkspaceBundle& result) {
    auto* frame = fluentRole(new QFrame, "card");
    frame->setObjectName(QStringLiteral("viewFrame"));
    frame->setMinimumSize(230, 170);
    auto* root = new QVBoxLayout(frame);
    root->setContentsMargins(4, 4, 4, 4);
    root->setSpacing(0);
    auto* window = new Volume3DCanvas(instance);
    // Only pin the 3D window, before its container can expose it. The MPR
    // windows continue to use their own existing Vulkan adapter selection.
    const bool pinned = window->configureCudaDevice(cudaOrdinal);
    const bool configured = pinned || window->configureHostRenderingDevice();
    qCDebug(volume3DAdapter) << "3D rendering device configuration" << cudaOrdinal << pinned << configured;

    // 3D view top bar: title plus icon toggles for the slice indication planes
    // and the volume bounding box.
    auto* header = fluentRole(new QWidget, "command");
    header->setObjectName(QStringLiteral("viewHeader"));
    auto* headerRow = new QHBoxLayout(header);
    headerRow->setContentsMargins(8, 4, 8, 4);
    headerRow->setSpacing(6);
    auto* name = fluentRole(new QLabel(title), "section");
    name->setObjectName(QStringLiteral("viewTitle"));
    headerRow->addWidget(name);
    auto* sliceToggle = fluentRole(new QToolButton(header), "compactNav");
    sliceToggle->setObjectName(QStringLiteral("volume3DSlicesToggle"));
    sliceToggle->setCheckable(true);
    sliceToggle->setChecked(true);
    fluent_detail::setCompactLineIcon(*sliceToggle, QStringLiteral("layer-group"));
    sliceToggle->setAccessibleName(QStringLiteral("3D 切片示意"));
    sliceToggle->setToolTip(QStringLiteral("显示或隐藏三向切片在 3D 中的示意平面"));
    headerRow->addWidget(sliceToggle);
    auto* borderToggle = fluentRole(new QToolButton(header), "compactNav");
    borderToggle->setObjectName(QStringLiteral("volume3DBorderToggle"));
    borderToggle->setCheckable(true);
    borderToggle->setChecked(true);
    fluent_detail::setCompactLineIcon(*borderToggle, QStringLiteral("cube"));
    borderToggle->setAccessibleName(QStringLiteral("3D 体数据边框"));
    borderToggle->setToolTip(QStringLiteral("显示或隐藏体数据外包围盒"));
    headerRow->addWidget(borderToggle);
    for (auto* button : {sliceToggle, borderToggle}) {
        button->setFixedSize(24, 24);
        button->setIconSize(QSize(20, 20));
    }
    auto* windowRange = new vg::ui::RangeSlider(header);
    windowRange->setObjectName(QStringLiteral("volume3DWindowRange"));
    windowRange->setAccessibleName(QStringLiteral("3D 灰度范围下限上限"));
    windowRange->setRange(0.0, 1.0);
    windowRange->setValues(0.0, 1.0);
    windowRange->setMinimumWidth(120);
    windowRange->setMaximumWidth(220);
    windowRange->onChanged = [window](double low, double high) {
        window->setTransferWindow(static_cast<float>(low), static_cast<float>(high));
    };
    headerRow->addWidget(windowRange);
    headerRow->addStretch(1);
    if (!subtitle.isEmpty()) {
        auto* info = fluentRole(new QLabel(subtitle), "caption");
        info->setObjectName(QStringLiteral("viewInfo"));
        headerRow->addWidget(info);
    }
    root->addWidget(header);
    QObject::connect(sliceToggle, &QToolButton::toggled, window, &Volume3DCanvas::setShowSlicePlanes);
    QObject::connect(borderToggle, &QToolButton::toggled, window, &Volume3DCanvas::setShowVolumeBorder);

    auto* surface = QWidget::createWindowContainer(window, frame);
    surface->setMinimumSize(230, 140);
    root->addWidget(surface, 1);
    result.volume3DCanvas = window;
    result.volume3DSurface = surface;
    result.volume3DUnavailable = new QLabel(frame);
    result.volume3DUnavailable->setObjectName(QStringLiteral("volume3DUnavailable"));
    result.volume3DUnavailable->setAlignment(Qt::AlignCenter);
    result.volume3DUnavailable->setWordWrap(true);
    result.volume3DUnavailable->hide();
    root->addWidget(result.volume3DUnavailable);
    return frame;
}

} // namespace

MainWindowWorkspaceBundle makeMainWindowWorkspace(const MainWindowShellBundle& shell,
                                                  CalibPage* calibrationPage,
                                                  QWidget* pageNavigation,
                                                  QVulkanInstance* instance, int cudaOrdinal,
                                                  QStatusBar& footer) {
    using mpr::interaction::Plane;
    MainWindowWorkspaceBundle result;
    result.splitter = new QSplitter;
    result.splitter->setChildrenCollapsible(false);
    result.splitter->setHandleWidth(1);
    result.mpr.page = fluentRole(new QWidget, "page");
    auto* grid = new QVBoxLayout(result.mpr.page);
    grid->setContentsMargins(8, 8, 8, 8);
    grid->setSpacing(12);
    result.mpr.top = new QSplitter(Qt::Horizontal);
    result.mpr.bottom = new QSplitter(Qt::Horizontal);
    result.mpr.top->setHandleWidth(1);
    result.mpr.bottom->setHandleWidth(1);
    result.mpr.viewFrames[0] = makeMprView(QStringLiteral("XY 切面"), mprPlaneColor(Plane::XY),
                                           instance, result.mpr.canvases[0], result.mpr, 0, QStringLiteral("XY"));
    result.mpr.viewFrames[1] = makeMprView(QStringLiteral("XZ 切面"), mprPlaneColor(Plane::XZ),
                                           instance, result.mpr.canvases[1], result.mpr, 1, QStringLiteral("XZ"));
    result.mpr.viewFrames[2] = makeMprView(QStringLiteral("YZ 切面"), mprPlaneColor(Plane::YZ),
                                           instance, result.mpr.canvases[2], result.mpr, 2, QStringLiteral("YZ"));
    result.mpr.top->addWidget(result.mpr.viewFrames[0]);
    result.mpr.top->addWidget(result.mpr.viewFrames[1]);
    result.mpr.bottom->addWidget(result.mpr.viewFrames[2]);
    result.mpr.canvases[0]->setDisplayPlane(MprCanvas::DisplayPlane::XY);
    result.mpr.canvases[1]->setDisplayPlane(MprCanvas::DisplayPlane::XZ);
    result.mpr.canvases[2]->setDisplayPlane(MprCanvas::DisplayPlane::YZ);
    result.mpr.bottom->addWidget(makeVolume3DView(QStringLiteral("3D 体视图"),
                                              QStringLiteral("左拖旋转，右拖平移；Ctrl+左键=右键"), instance,
                                              cudaOrdinal, result));
    grid->addWidget(result.mpr.top);
    grid->addWidget(result.mpr.bottom);

    result.dataTabs = fluentRole(new QTabWidget, "page");
    result.dataTabs->setObjectName(QStringLiteral("dataViews"));
    result.dataTabs->setAccessibleName(QStringLiteral("成像视图"));
    auto* viewCommands = new QWidget;
    auto* viewCommandRow = new QHBoxLayout(viewCommands);
    viewCommandRow->setContentsMargins(8, 4, 8, 4);
    viewCommandRow->setSpacing(8);
    auto* volumeCommands = new QWidget(viewCommands);
    auto* volumeCommandRow = new QHBoxLayout(volumeCommands);
    volumeCommandRow->setContentsMargins(0, 0, 0, 0);
    volumeCommandRow->setSpacing(8);
    result.mpr.layouts = new vg::ui::ParameterComboBox;
    result.mpr.layouts->setObjectName(QStringLiteral("workspaceViewLayout"));
    result.mpr.layouts->setAccessibleName(QStringLiteral("体数据视图布局"));
    result.mpr.layouts->addItems({QStringLiteral("四视图"), QStringLiteral("三视图"), QStringLiteral("双视图"), QStringLiteral("单视图")});
    auto* layoutLabel = fluentRole(new QLabel(QStringLiteral("视图布局")), "caption");
    layoutLabel->setBuddy(result.mpr.layouts);
    volumeCommandRow->addWidget(layoutLabel);
    volumeCommandRow->addWidget(result.mpr.layouts);
    result.mpr.primaryView = new vg::ui::ParameterComboBox;
    result.mpr.primaryView->setObjectName(QStringLiteral("workspacePrimaryView"));
    result.mpr.primaryView->setAccessibleName(QStringLiteral("主视图"));
    result.mpr.primaryView->setToolTip(QStringLiteral("单视图显示所选切面；双视图将所选切面放在左侧，并显示下一个切面"));
    result.mpr.primaryView->addItems({QStringLiteral("XY 切面"), QStringLiteral("XZ 切面"),
                                      QStringLiteral("YZ 切面")});
    result.mpr.primaryViewLabel = fluentRole(new QLabel(QStringLiteral("主视图")), "caption");
    result.mpr.primaryViewLabel->setBuddy(result.mpr.primaryView);
    volumeCommandRow->addWidget(result.mpr.primaryViewLabel);
    volumeCommandRow->addWidget(result.mpr.primaryView);
    result.mpr.reset = fluentRole(new QToolButton, "nav");
    result.mpr.reset->setObjectName(QStringLiteral("resetMprViews"));
    fluent_detail::setLineIcon(*result.mpr.reset, QStringLiteral("sync-alt"));
    result.mpr.reset->setIconSize(QSize(20, 20));
    result.mpr.reset->setAccessibleName(QStringLiteral("复位全部视图"));
    result.mpr.reset->setToolTip(QStringLiteral("复位切片定位、十字线、缩放平移和灰度。"));
    result.mpr.reset->setFocusPolicy(Qt::StrongFocus);
    result.mpr.reset->setEnabled(false);
    volumeCommandRow->addWidget(result.mpr.reset);
    result.mpr.showReconstructionRoi = new QCheckBox(QStringLiteral("重建 ROI"));
    result.mpr.showReconstructionRoi->setObjectName(QStringLiteral("showReconstructionRoi"));
    result.mpr.showReconstructionRoi->setToolTip(QStringLiteral("显示已重建体素网格的边界。不裁剪投影，也不改变输出尺寸。"));
    result.mpr.showReconstructionRoi->setChecked(true);
    result.mpr.showReconstructionRoi->hide();
    volumeCommandRow->addWidget(result.mpr.showReconstructionRoi);
    viewCommandRow->addWidget(volumeCommands);
    viewCommandRow->addStretch(1);
    viewCommandRow->addWidget(shell.releaseData);
    viewCommandRow->addWidget(shell.loadData);
    viewCommandRow->addWidget(shell.appearanceNavigation);
    result.dataTabs->addTab(result.mpr.page, QStringLiteral("体数据"));

    result.projectionPage = new ProjectionPreviewPage(instance, footer);
    result.dataTabs->addTab(result.projectionPage, QStringLiteral("投影预览"));
    calibrationPage->setProperty("vgFluentRole", QStringLiteral("page"));
    result.dataTabs->addTab(calibrationPage, QStringLiteral("标定"));
    QObject::connect(result.dataTabs, &QTabWidget::currentChanged, viewCommands,
        [volumeCommands](int index) { volumeCommands->setVisible(index == 0); });
    result.dataTabs->tabBar()->hide();
    auto* workspacePage = new QWidget;
    auto* workspaceLayout = new QVBoxLayout(workspacePage);
    workspaceLayout->setContentsMargins(0, 0, 0, 0);
    workspaceLayout->setSpacing(8);
    auto* header = new QHBoxLayout;
    header->addWidget(pageNavigation);
    header->addWidget(viewCommands, 1);
    workspaceLayout->addLayout(header);
    workspaceLayout->addWidget(result.dataTabs, 1);
    result.splitter->addWidget(workspacePage);
    return result;
}

} // namespace vg::ui
