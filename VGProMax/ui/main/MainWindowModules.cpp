#include "MainWindowModules.h"

#include "../../mpr/MprInteractionGeometry.h"
#include "../calibration/CalibPage.h"
#include "../mpr/MprCanvas.h"
#include "../projection/ProjectionPreviewPage.h"
#include "../reconstruction/ReconPanel.h"
#include "../volume3d/Volume3DCanvas.h"
#include "../widgets/FluentControlsStyle.h"
#include "../widgets/GrayscaleWindowPanel.h"
#include "../widgets/WheelNeutralEditors.h"

#include <QButtonGroup>
#include <QActionGroup>
#include <QAction>
#include <QCheckBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLoggingCategory>
#include <QMenu>
#include <QMainWindow>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QSettings>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include <limits>
#include <array>
#include <utility>

namespace vg::ui {
namespace {

Q_LOGGING_CATEGORY(volumeLifecycle, "vgpromax.volume.lifecycle", QtWarningMsg)

template <typename Widget>
Widget* fluentRole(Widget* widget, const char* role) {
    widget->setProperty("vgFluentRole", QString::fromLatin1(role));
    return widget;
}

void addViewHeader(QVBoxLayout* root, const QString& title, const QString& subtitle) {
    auto* header = fluentRole(new QWidget, "command");
    header->setObjectName(QStringLiteral("viewHeader"));
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(12, 7, 12, 7);
    auto* name = fluentRole(new QLabel(title), "section");
    name->setObjectName(QStringLiteral("viewTitle"));
    auto* info = fluentRole(new QLabel(subtitle), "caption");
    info->setObjectName(QStringLiteral("viewInfo"));
    headerLayout->addWidget(name);
    headerLayout->addStretch();
    headerLayout->addWidget(info);
    root->addWidget(header);
}

QWidget* makeMprView(const QString& title, const QString& subtitle, QColor accent,
                     QVulkanInstance* instance, MprCanvas*& canvas) {
    auto* frame = fluentRole(new QFrame, "card");
    frame->setObjectName(QStringLiteral("viewFrame"));
    frame->setMinimumSize(230, 170);
    auto* root = new QVBoxLayout(frame);
    root->setContentsMargins(1, 1, 1, 1);
    root->setSpacing(0);
    addViewHeader(root, title, subtitle);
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
    root->setContentsMargins(1, 1, 1, 1);
    root->setSpacing(0);
    addViewHeader(root, title, subtitle);
    auto* window = new Volume3DCanvas(instance);
    // Only pin the 3D window, before its container can expose it. The MPR
    // windows continue to use their own existing Vulkan adapter selection.
    const bool pinned = window->configureCudaDevice(cudaOrdinal);
    qCDebug(volumeLifecycle) << "3D CUDA adapter configuration" << cudaOrdinal << pinned;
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

QVBoxLayout* addInspectorCard(QVBoxLayout* parent, const QString& title) {
    auto* card = fluentRole(new QFrame, "card");
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(8, 7, 8, 7);
    layout->setSpacing(5);
    layout->addWidget(fluentRole(new QLabel(title), "section"));
    parent->addWidget(card);
    return layout;
}

QScrollArea* makeInspectorPage(QWidget* contents) {
    auto* scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(contents);
    return scroll;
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

MainWindowWorkspaceBundle makeMainWindowWorkspace(QVulkanInstance* instance, int cudaOrdinal,
                                                  QStatusBar& footer) {
    using mpr::interaction::Plane;
    MainWindowWorkspaceBundle result;
    result.splitter = new QSplitter;
    result.splitter->setChildrenCollapsible(false);
    result.mpr.page = fluentRole(new QWidget, "page");
    auto* grid = new QVBoxLayout(result.mpr.page);
    grid->setContentsMargins(8, 8, 8, 8);
    grid->setSpacing(4);
    result.mpr.top = new QSplitter(Qt::Horizontal);
    result.mpr.bottom = new QSplitter(Qt::Horizontal);
    result.mpr.top->addWidget(makeMprView(QStringLiteral("XY 切片"), QStringLiteral("MPR"), mprPlaneColor(Plane::XY),
                                      instance, result.mpr.canvases[0]));
    result.mpr.top->addWidget(makeMprView(QStringLiteral("XZ 切片"), QStringLiteral("MPR"), mprPlaneColor(Plane::XZ),
                                      instance, result.mpr.canvases[1]));
    result.mpr.bottom->addWidget(makeMprView(QStringLiteral("YZ 切片"), QStringLiteral("MPR"), mprPlaneColor(Plane::YZ),
                                         instance, result.mpr.canvases[2]));
    result.mpr.bottom->addWidget(makeVolume3DView(QStringLiteral("3D 体视图"), QStringLiteral("体渲染"), instance,
                                              cudaOrdinal, result));
    grid->addWidget(result.mpr.top);
    grid->addWidget(result.mpr.bottom);

    result.dataTabs = fluentRole(new QTabWidget, "page");
    result.dataTabs->setObjectName(QStringLiteral("dataViews"));
    result.dataTabs->setAccessibleName(QStringLiteral("成像视图"));
    auto* viewCommands = new QWidget;
    auto* viewCommandRow = new QHBoxLayout(viewCommands);
    viewCommandRow->setContentsMargins(8, 3, 10, 3);
    result.mpr.layouts = new vg::ui::ParameterComboBox;
    result.mpr.layouts->setObjectName(QStringLiteral("workspaceViewLayout"));
    result.mpr.layouts->setAccessibleName(QStringLiteral("体数据视图布局"));
    result.mpr.layouts->addItems({QStringLiteral("四视图"), QStringLiteral("三视图"), QStringLiteral("双视图"), QStringLiteral("单视图")});
    auto* layoutLabel = fluentRole(new QLabel(QStringLiteral("视图布局")), "caption");
    layoutLabel->setBuddy(result.mpr.layouts);
    viewCommandRow->addWidget(layoutLabel);
    viewCommandRow->addWidget(result.mpr.layouts);
    result.mpr.reset = fluentRole(new QToolButton, "nav");
    result.mpr.reset->setObjectName(QStringLiteral("resetMprViews"));
    fluent_detail::setFontAwesomeIcon(*result.mpr.reset, QStringLiteral("sync-alt"));
    result.mpr.reset->setAccessibleName(QStringLiteral("复位全部视图"));
    result.mpr.reset->setToolTip(QStringLiteral("复位切片定位、十字线、缩放平移和灰度。重建体在体模式下同时恢复到原始重建位姿；在十字线模式下保留体位姿。"));
    result.mpr.reset->setFocusPolicy(Qt::StrongFocus);
    result.mpr.reset->setEnabled(false);
    viewCommandRow->addWidget(result.mpr.reset);
    result.mpr.showReconstructionRoi = new QCheckBox(QStringLiteral("重建 ROI"));
    result.mpr.showReconstructionRoi->setObjectName(QStringLiteral("showReconstructionRoi"));
    result.mpr.showReconstructionRoi->setToolTip(QStringLiteral("显示已重建体素网格的边界。不裁剪投影，也不改变输出尺寸。"));
    result.mpr.showReconstructionRoi->setChecked(true);
    result.mpr.showReconstructionRoi->hide();
    viewCommandRow->addWidget(result.mpr.showReconstructionRoi);
    result.dataTabs->setCornerWidget(viewCommands, Qt::TopRightCorner);
    result.dataTabs->addTab(result.mpr.page, QStringLiteral("体数据"));

    result.projectionPage = new ProjectionPreviewPage(instance, footer);
    result.dataTabs->addTab(result.projectionPage, QStringLiteral("投影预览"));
    result.splitter->addWidget(result.dataTabs);
    return result;
}

MainWindowInspectorBundle makeMainWindowInspector(QWidget* parent, QVulkanInstance* instance) {
    MainWindowInspectorBundle result;
    result.reconPanel = new ReconPanel(parent);
    result.calibPage = new CalibPage(parent);
    result.inspector = fluentRole(new QWidget, "page");
    result.inspector->setObjectName(QStringLiteral("workspaceTools"));
    result.inspector->setMinimumWidth(320);
    result.inspector->setMaximumWidth(350);
    auto* inspectorLayout = new QVBoxLayout(result.inspector);
    inspectorLayout->setContentsMargins(8, 8, 8, 8);
    inspectorLayout->setSpacing(6);
    auto* modeBar = fluentRole(new QWidget, "command");
    auto* modeRow = new QHBoxLayout(modeBar);
    modeRow->setContentsMargins(0, 0, 0, 0);
    modeRow->setSpacing(6);
    result.modes = new QButtonGroup(modeBar);
    const auto addModeButton = [group = result.modes, modeRow](const QString& text, const char* name, int index) {
        auto* button = fluentRole(new QPushButton(text), "nav");
        button->setObjectName(QString::fromLatin1(name));
        button->setCheckable(true);
        button->setDefault(false);
        group->addButton(button, index);
        modeRow->addWidget(button, 1);
        return button;
    };
    result.sliceMode = addModeButton(QStringLiteral("切片模式"), "workspaceSliceMode", 0);
    result.reconMode = addModeButton(QStringLiteral("重建模式"), "workspaceReconMode", 1);
    result.sliceMode->setChecked(true);
    result.sliceMode->setProperty("vgPrimaryAction", true);
    inspectorLayout->addWidget(modeBar);
    result.grayPanel = new vg::ui::GrayscaleWindowPanel(instance, result.inspector);
    inspectorLayout->addWidget(result.grayPanel);
    result.graySource = fluentRole(new QLabel(result.inspector), "caption");
    result.graySource->setObjectName(QStringLiteral("graySampleSource"));
    result.graySource->setWordWrap(true);
    inspectorLayout->addWidget(result.graySource);
    result.side = new QStackedWidget;
    result.side->setObjectName(QStringLiteral("workspaceInspectorPages"));
    inspectorLayout->addWidget(result.side, 1);

    auto* sliceParams = fluentRole(new QWidget, "page");
    auto* sliceLayout = new QVBoxLayout(sliceParams);
    sliceLayout->setContentsMargins(8, 8, 8, 8);
    sliceLayout->setSpacing(9);
    auto* sliceTitle = fluentRole(new QLabel(QStringLiteral("切片参数")), "title");
    sliceTitle->setObjectName(QStringLiteral("sectionTitle"));
    sliceLayout->addWidget(sliceTitle, 0, Qt::AlignLeft);
    auto* viewHelp = fluentRole(new QLabel(QStringLiteral("滚轮缩放；左拖平移画面（十字线模式下可左拖交点定位）；右拖由当前模式决定。")), "caption");
    viewHelp->setWordWrap(true);
    sliceLayout->addWidget(viewHelp);

    auto* orientationCard = addInspectorCard(sliceLayout, QStringLiteral("任意角度（斜切）"));
    result.mpr.rotationModes = new QButtonGroup(orientationCard->parentWidget());
    auto* rotationRow = new QHBoxLayout;
    rotationRow->setSpacing(5);
    result.mpr.rotateCrosshair = fluentRole(new QPushButton(QStringLiteral("旋转十字线")), "nav");
    result.mpr.rotateCrosshair->setObjectName(QStringLiteral("mprRotateCrosshair"));
    result.mpr.rotateVolume = fluentRole(new QPushButton(QStringLiteral("旋转体数据")), "nav");
    result.mpr.rotateVolume->setObjectName(QStringLiteral("mprRotateVolume"));
    result.mpr.rotateCrosshair->setCheckable(true);
    result.mpr.rotateVolume->setCheckable(true);
    result.mpr.rotationModes->addButton(result.mpr.rotateCrosshair, 0);
    result.mpr.rotationModes->addButton(result.mpr.rotateVolume, 1);
    result.mpr.rotateCrosshair->setChecked(true);
    rotationRow->addWidget(result.mpr.rotateCrosshair, 1);
    rotationRow->addWidget(result.mpr.rotateVolume, 1);
    orientationCard->addLayout(rotationRow);
    result.mpr.rotationHelp = fluentRole(new QLabel, "caption");
    result.mpr.rotationHelp->setWordWrap(true);
    orientationCard->addWidget(result.mpr.rotationHelp);
    result.mpr.activeMprPlane = new vg::ui::ParameterComboBox;
    result.mpr.activeMprPlane->setObjectName(QStringLiteral("mprRotationPlane"));
    result.mpr.activeMprPlane->setAccessibleName(QStringLiteral("数字旋转参考平面"));
    result.mpr.activeMprPlane->addItems({QStringLiteral("XY 法线"), QStringLiteral("XZ 法线"), QStringLiteral("YZ 法线")});
    result.mpr.rotationStep = new vg::ui::ParameterDoubleSpinBox;
    result.mpr.rotationStep->setObjectName(QStringLiteral("mprRotationDelta"));
    result.mpr.rotationStep->setAccessibleName(QStringLiteral("本次角度增量（度）"));
    result.mpr.rotationStep->setRange(-180.0, 180.0);
    result.mpr.rotationStep->setDecimals(2);
    result.mpr.rotationStep->setKeyboardTracking(false);
    result.mpr.rotateByStep = new QPushButton(QStringLiteral("应用增量"));
    result.mpr.rotateByStep->setObjectName(QStringLiteral("mprApplyRotationDelta"));
    result.mpr.rotateByStep->setEnabled(false);
    result.mpr.rotationControls = new QWidget;
    auto* rotationInput = new QGridLayout(result.mpr.rotationControls);
    rotationInput->setContentsMargins(0, 0, 0, 0);
    rotationInput->setSpacing(5);
    auto* rotationAxisLabel = fluentRole(new QLabel(QStringLiteral("旋转轴")), "caption");
    rotationAxisLabel->setBuddy(result.mpr.activeMprPlane);
    rotationInput->addWidget(rotationAxisLabel, 0, 0);
    rotationInput->addWidget(result.mpr.activeMprPlane, 0, 1);
    rotationInput->addWidget(vg::ui::withInputUnit(result.mpr.rotationStep, QStringLiteral("°")), 1, 0);
    rotationInput->addWidget(result.mpr.rotateByStep, 1, 1);
    rotationInput->setColumnStretch(0, 1);
    orientationCard->addWidget(result.mpr.rotationControls);
    result.mpr.bodyControls = new QWidget;
    auto* bodyLayout = new QGridLayout(result.mpr.bodyControls);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(4);
    auto* bodyTitle = fluentRole(new QLabel(QStringLiteral("相对原体的世界 XYZ 转角（°）")), "caption");
    bodyTitle->setToolTip(QStringLiteral("先绕世界 X，再 Y、Z。此处相对原体，不含原体已有的扫描轴倾斜和网格旋转。修改后点应用姿态。"));
    bodyLayout->addWidget(bodyTitle, 0, 0, 1, 2);
    const std::array<QString, 3> axisNames{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    for (int i = 0; i < 3; ++i) {
        auto* angle = result.mpr.bodyAngles[i] = new vg::ui::ParameterDoubleSpinBox;
        angle->setObjectName(QStringLiteral("mprBodyAngle%1").arg(axisNames[i]));
        angle->setAccessibleName(QStringLiteral("世界 %1 绝对体角度（°）").arg(axisNames[i]));
        angle->setRange(-180.0, 180.0);
        angle->setDecimals(2);
        angle->setKeyboardTracking(false);
        auto* axis = vg::ui::inputUnitLabel(axisNames[i]);
        axis->setBuddy(angle);
        bodyLayout->addWidget(axis, i + 1, 0);
        bodyLayout->addWidget(angle, i + 1, 1);
    }
    result.mpr.applyBody = new QPushButton(QStringLiteral("应用姿态"));
    result.mpr.applyBody->setObjectName(QStringLiteral("mprApplyBodyPose"));
    result.mpr.applyBody->setEnabled(false);
    bodyLayout->addWidget(result.mpr.applyBody, 4, 0, 1, 2);
    bodyLayout->setColumnStretch(1, 1);
    orientationCard->addWidget(result.mpr.bodyControls);
    result.mpr.bodyControls->hide();

    auto* positionCard = addInspectorCard(sliceLayout, QStringLiteral("切片定位"));
    result.mpr.sliceIndex = new QSlider(Qt::Horizontal);
    result.mpr.sliceIndex->setObjectName(QStringLiteral("volumeSliceIndex"));
    result.mpr.sliceIndex->setAccessibleName(QStringLiteral("当前层"));
    result.mpr.sliceIndex->setRange(0, 0);
    result.mpr.sliceIndex->setEnabled(false);
    result.mpr.sliceIndexLabel = fluentRole(new QLabel(QStringLiteral("未加载体数据")), "caption");
    result.mpr.sliceIndexLabel->setWordWrap(true);
    positionCard->addWidget(result.mpr.sliceIndex);
    positionCard->addWidget(result.mpr.sliceIndexLabel);
    result.mpr.outputSpacing = fluentRole(new QLabel, "caption");
    result.mpr.outputSpacing->setObjectName(QStringLiteral("mprOutputSpacing"));
    positionCard->addWidget(result.mpr.outputSpacing);

    result.mpr.centerTitle = fluentRole(new QLabel, "caption");
    result.mpr.centerTitle->setWordWrap(true);
    auto* geometryGrid = new QGridLayout;
    geometryGrid->setHorizontalSpacing(6);
    geometryGrid->setVerticalSpacing(4);
    geometryGrid->setColumnStretch(1, 1);
    geometryGrid->addWidget(result.mpr.centerTitle, 0, 1);
    const std::array<QString, 3> axes{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    for (int i = 0; i < 3; ++i) {
        auto* axis = vg::ui::inputUnitLabel(axes[i]);
        result.mpr.centers[i] = new vg::ui::ParameterDoubleSpinBox;
        result.mpr.centers[i]->setRange(-std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
        result.mpr.centers[i]->setDecimals(2);
        result.mpr.centers[i]->setKeyboardTracking(false);
        result.mpr.centers[i]->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        result.mpr.centers[i]->setAccessibleName({});
        result.mpr.centers[i]->setObjectName(QStringLiteral("mprCenterOffset%1").arg(axes[i]));
        result.mpr.centers[i]->setEnabled(false);
        axis->setBuddy(result.mpr.centers[i]);
        geometryGrid->addWidget(axis, i + 1, 0);
        geometryGrid->addWidget(result.mpr.centers[i], i + 1, 1);
    }
    positionCard->addLayout(geometryGrid);
    result.mpr.applyBodyCenter = new QPushButton(QStringLiteral("应用体中心"));
    result.mpr.applyBodyCenter->setObjectName(QStringLiteral("mprApplyBodyCenter"));
    result.mpr.applyBodyCenter->setEnabled(false);
    result.mpr.applyBodyCenter->hide();
    positionCard->addWidget(result.mpr.applyBodyCenter);

    auto* slabCard = addInspectorCard(sliceLayout, QStringLiteral("厚层叠加"));
    result.mpr.blend = new vg::ui::ParameterComboBox;
    result.mpr.blend->setObjectName(QStringLiteral("mprSlabProjection"));
    result.mpr.blend->setAccessibleName(QStringLiteral("厚层叠加方式"));
    result.mpr.blend->addItems({QStringLiteral("单层"), QStringLiteral("平均"), QStringLiteral("最大值"), QStringLiteral("最小值")});
    slabCard->addWidget(result.mpr.blend);
    result.mpr.slabPixels = new vg::ui::ParameterSpinBox;
    result.mpr.slabPixels->setObjectName(QStringLiteral("mprSlabPixels"));
    result.mpr.slabPixels->setRange(1, 1);
    result.mpr.slabPixels->setEnabled(false);
    result.mpr.slabPixels->setKeyboardTracking(false);
    result.mpr.slabPixels->setAccessibleName(QStringLiteral("厚层采样层数"));
    result.mpr.slabPixels->setToolTip(QStringLiteral("相邻采样层的距离等于输出像素间距。"));
    auto* slabLabel = fluentRole(new QLabel(QStringLiteral("厚层采样层数")), "caption");
    slabLabel->setBuddy(result.mpr.slabPixels);
    slabCard->addWidget(slabLabel);
    slabCard->addWidget(vg::ui::withInputUnit(result.mpr.slabPixels, QStringLiteral("层")));
    result.mpr.saveSlice = new QPushButton(QStringLiteral("保存切片 JSON"));
    result.mpr.saveSlice->setObjectName(QStringLiteral("workspaceSaveSlice"));
    sliceLayout->addWidget(result.mpr.saveSlice);
    sliceLayout->addStretch();

    result.reconPanel->setMinimumWidth(280);
    result.reconPanel->setStatusText(QStringLiteral("等待投影数据"));
    result.reconPanel->startButton()->setEnabled(false);
    auto* sliceInspector = makeInspectorPage(sliceParams);
    sliceParams->setProperty("vgFluentForm", true);
    sliceInspector->setProperty("vgFluentForm", true);
    auto* reconInspector = fluentRole(new QWidget, "page");
    auto* reconLayout = new QVBoxLayout(reconInspector);
    reconLayout->setContentsMargins(8, 8, 8, 8);
    reconLayout->addWidget(result.reconPanel);
    result.side->addWidget(sliceInspector);
    result.side->addWidget(reconInspector);
    return result;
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
    result.loadVolume = fluentRole(new QPushButton(QStringLiteral("加载体数据")), "command");
    result.loadProjection = fluentRole(new QPushButton(QStringLiteral("加载投影")), "command");
    result.calibNavigation = fluentRole(new QPushButton(QStringLiteral("标定")), "command");
    result.workspaceNavigation = fluentRole(new QPushButton(QStringLiteral("工作台")), "command");
    result.appearanceNavigation = fluentRole(new QToolButton, "nav");
    result.loadVolume->setObjectName(QStringLiteral("loadVolume"));
    result.loadProjection->setObjectName(QStringLiteral("loadProjection"));
    result.appearanceNavigation->setObjectName(QStringLiteral("appearanceNavigation"));
    result.loadVolume->setProperty("vgPrimaryAction", true);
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
            QSettings{}.setValue(QStringLiteral("appearanceMode"), static_cast<int>(mode));
            button->setToolTip(QStringLiteral("界面外观：%1").arg(text));
        });
    }
    result.appearanceNavigation->setMenu(appearanceMenu);
    fluent_detail::setFontAwesomeIcon(*result.appearanceNavigation, QStringLiteral("adjust"));
    tools->addWidget(brand);
    tools->addStretch();
    fluent_detail::setFontAwesomeIcon(*result.loadVolume, QStringLiteral("folder-open"));
    result.loadVolume->setIconSize(QSize(20, 20));
    result.loadVolume->setAccessibleName(QStringLiteral("加载体数据"));
    result.loadVolume->setToolTip(QStringLiteral("加载体数据"));
    fluent_detail::setFontAwesomeIcon(*result.loadProjection, QStringLiteral("file-image"));
    result.loadProjection->setIconSize(QSize(20, 20));
    result.loadProjection->setAccessibleName(QStringLiteral("加载投影"));
    result.loadProjection->setToolTip(QStringLiteral("加载投影"));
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
    tools->addWidget(result.loadVolume);
    tools->addWidget(result.loadProjection);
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

void installMainWindowModules(QMainWindow& window, const MainWindowShellBundle& shell,
                              const MainWindowWorkspaceBundle& workspace,
                              const MainWindowInspectorBundle& panels) {
    workspace.splitter->addWidget(panels.inspector);
    workspace.splitter->setStretchFactor(0, 1);
    workspace.splitter->setSizes({1180, 320});
    auto* workspacePage = fluentRole(new QWidget, "page");
    auto* workspaceLayout = new QVBoxLayout(workspacePage);
    workspaceLayout->setContentsMargins(8, 8, 8, 8);
    workspaceLayout->setSpacing(0);
    workspaceLayout->addWidget(workspace.splitter);
    shell.workspacePages->addWidget(workspacePage);
    shell.workspacePages->addWidget(panels.calibPage);
    window.setCentralWidget(shell.central);

    QWidget::setTabOrder({shell.loadVolume, shell.loadProjection, workspace.dataTabs, workspace.mpr.layouts,
                          workspace.mpr.reset, workspace.mpr.showReconstructionRoi, &workspace.projectionPage->frameEditor(),
                          panels.sliceMode, panels.reconMode,
                          panels.grayPanel->findChild<QWidget*>(QStringLiteral("grayMinSlider")),
                          panels.grayPanel->findChild<QWidget*>(QStringLiteral("grayMinEdit")),
                          panels.grayPanel->findChild<QWidget*>(QStringLiteral("grayMaxSlider")),
                          panels.grayPanel->findChild<QWidget*>(QStringLiteral("grayMaxEdit")),
                          panels.mpr.rotateCrosshair, panels.mpr.rotateVolume, panels.mpr.activeMprPlane, panels.mpr.rotationStep,
                          panels.mpr.rotateByStep, panels.mpr.bodyAngles[0], panels.mpr.bodyAngles[1], panels.mpr.bodyAngles[2],
                          panels.mpr.applyBody, panels.mpr.sliceIndex, panels.mpr.centers[0], panels.mpr.centers[1], panels.mpr.centers[2],
                          panels.mpr.applyBodyCenter, panels.mpr.blend, panels.mpr.slabPixels, panels.mpr.saveSlice});
}

} // namespace vg::ui

