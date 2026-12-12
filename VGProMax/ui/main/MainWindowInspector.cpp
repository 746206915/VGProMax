#include "MainWindowModules.h"

#include "../calibration/CalibPage.h"
#include "../reconstruction/ReconPanel.h"
#include "../widgets/FluentControlsStyle.h"
#include "../widgets/GrayscaleWindowPanel.h"
#include "../widgets/WheelNeutralEditors.h"
#include <QButtonGroup>
#include <QCheckBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QStackedWidget>
#include <QSizePolicy>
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
    auto* modeBar = fluentRole(new QWidget, "segmentedControl");
    modeBar->setObjectName(QStringLiteral("workspaceModeSwitch"));
    auto* modeRow = new QHBoxLayout(modeBar);
    modeRow->setContentsMargins(3, 3, 3, 3);
    modeRow->setSpacing(2);
    result.modes = new QButtonGroup(modeBar);
    const auto addModeButton = [group = result.modes, modeRow](const QString& text, const char* name, int index) {
        auto* button = fluentRole(new QPushButton(text), "segment");
        button->setObjectName(QString::fromLatin1(name));
        button->setAccessibleName(text);
        button->setCheckable(true);
        button->setDefault(false);
        group->addButton(button, index);
        modeRow->addWidget(button, 1);
        return button;
    };
    result.sliceMode = addModeButton(QStringLiteral("切片模式"), "workspaceSliceMode", 0);
    result.reconMode = addModeButton(QStringLiteral("重建模式"), "workspaceReconMode", 1);
    result.sliceMode->setChecked(true);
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
    auto* viewHelp = fluentRole(new QLabel(QStringLiteral("滚轮缩放；左拖平移画面或交点；体数据模式下右拖旋转体数据。")), "caption");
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
    auto* roiTitle = fluentRole(new QLabel(QStringLiteral("ROI 范围（体素数，修改后立即同步）")), "caption");
    roiTitle->setToolTip(QStringLiteral("每轴物理范围等于体素数 × 当前重建体素间距，同时更新三个 MPR 框和重建参数。"));
    bodyLayout->addWidget(roiTitle, 5, 0, 1, 2);
    for (int i = 0; i < 3; ++i) {
        const auto axisName = axisNames[i];
        auto* axis = vg::ui::inputUnitLabel(QStringLiteral("ROI %1").arg(axisName));
        auto* count = result.mpr.bodyRoiCounts[i] = new vg::ui::ParameterSpinBox;
        count->setObjectName(QStringLiteral("mprBodyRoiCount%1").arg(axisName));
        count->setAccessibleName(QStringLiteral("重建 ROI %1 轴体素数").arg(axisName));
        count->setRange(1, 16384);
        count->setKeyboardTracking(false);
        count->setValue(512);
        count->setEnabled(false);
        axis->setBuddy(count);
        bodyLayout->addWidget(axis, i + 6, 0);
        bodyLayout->addWidget(count, i + 6, 1);
    }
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
    auto* reconPage = fluentRole(new QWidget, "page");
    auto* reconLayout = new QVBoxLayout(reconPage);
    reconLayout->setContentsMargins(8, 8, 8, 8);
    reconLayout->addWidget(result.reconPanel);
    auto* reconInspector = makeInspectorPage(reconPage);
    reconInspector->setProperty("vgFluentForm", true);
    result.side->addWidget(sliceInspector);
    result.side->addWidget(reconInspector);
    return result;
}

} // namespace vg::ui
