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
#include <QStackedWidget>
#include <QSizePolicy>
#include <QVBoxLayout>
#include <QWidget>

#include <array>
#include <limits>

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
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    contents->setMinimumWidth(0);
    contents->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    scroll->setWidget(contents);
    return scroll;
}

QWidget* makeRotationModeSelector(MprWorkspaceInputWidgets& inputs, QWidget* parent,
                                  QButtonGroup* group, bool volumeMode) {
    auto* selector = fluentRole(new QWidget(parent), "segmentedControl");
    auto* row = new QHBoxLayout(selector);
    row->setContentsMargins(3, 3, 3, 3);
    row->setSpacing(2);
    if (!inputs.rotationModes) inputs.rotationModes = group;
    auto* button = volumeMode
        ? (inputs.rotateVolume = fluentRole(new QPushButton(QStringLiteral("旋转体数据")), "segment"))
        : (inputs.rotateCrosshair = fluentRole(new QPushButton(QStringLiteral("旋转十字线")), "segment"));
    button->setObjectName(volumeMode ? QStringLiteral("mprRotateVolume") : QStringLiteral("mprRotateCrosshair"));
    button->setCheckable(true);
    button->setDefault(false);
    group->addButton(button, volumeMode ? 1 : 0);
    if (!volumeMode) button->setChecked(true);
    row->addWidget(button, 1);
    return selector;
}

} // namespace

MainWindowInspectorBundle makeMainWindowInspector(QWidget* parent, QVulkanInstance* instance) {
    MainWindowInspectorBundle result;
    result.reconPanel = new ReconPanel(parent);
    result.calibPage = new CalibPage(parent);
    result.inspector = fluentRole(new QWidget, "page");
    result.inspector->setObjectName(QStringLiteral("workspaceTools"));
    result.inspector->setMinimumWidth(280);
    result.inspector->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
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
    result.mpr.inspectorPages = result.side;
    result.mpr.rotationModes = new QButtonGroup(result.side);
    inspectorLayout->addWidget(result.side, 1);

    auto* sliceParams = fluentRole(new QWidget, "page");
    auto* sliceLayout = new QVBoxLayout(sliceParams);
    sliceLayout->setContentsMargins(8, 8, 8, 8);
    sliceLayout->setSpacing(9);
    auto* sliceTitle = fluentRole(new QLabel(QStringLiteral("切片参数")), "title");
    sliceTitle->setObjectName(QStringLiteral("sectionTitle"));
    sliceLayout->addWidget(sliceTitle, 0, Qt::AlignLeft);
    auto* viewHelp = fluentRole(new QLabel(QStringLiteral("滚轮缩放；左拖平移画面或交点；Ctrl+左键等同右键拖动。")), "caption");
    viewHelp->setWordWrap(true);
    sliceLayout->addWidget(viewHelp);

    auto* orientationCard = addInspectorCard(sliceLayout, QStringLiteral("任意角度（斜切）"));
    orientationCard->addWidget(makeRotationModeSelector(result.mpr, sliceParams, result.mpr.rotationModes, false));
    result.mpr.rotationHelp = fluentRole(new QLabel, "caption");
    result.mpr.rotationHelp->setWordWrap(true);
    orientationCard->addWidget(result.mpr.rotationHelp);
    result.mpr.rotationControls = new QWidget;
    auto* rotationInput = new QGridLayout(result.mpr.rotationControls);
    rotationInput->setContentsMargins(0, 0, 0, 0);
    rotationInput->setHorizontalSpacing(6);
    rotationInput->setVerticalSpacing(4);
    const std::array<QString, 3> rotationAxes{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    for (int i = 0; i < 3; ++i) {
        auto* axis = fluentRole(new QLabel(QStringLiteral("rotation%1Deg").arg(rotationAxes[i])), "caption");
        auto* angle = result.mpr.sliceRotationAngles[i] = new vg::ui::ParameterDoubleSpinBox;
        angle->setObjectName(QStringLiteral("mprSliceRotation%1Deg").arg(rotationAxes[i]));
        angle->setAccessibleName(QStringLiteral("切片 rotation%1Deg（°）").arg(rotationAxes[i]));
        angle->setRange(-static_cast<double>(std::numeric_limits<float>::max()),
                        static_cast<double>(std::numeric_limits<float>::max()));
        angle->setDecimals(3);
        angle->setKeyboardTracking(false);
        angle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        axis->setBuddy(angle);
        rotationInput->addWidget(axis, i, 0);
        rotationInput->addWidget(vg::ui::withInputUnit(angle, QStringLiteral("°")), i, 1);
    }
    result.mpr.applySliceAngles = new QPushButton(QStringLiteral("应用切片角度"));
    result.mpr.applySliceAngles->setObjectName(QStringLiteral("mprApplySliceAngles"));
    rotationInput->addWidget(result.mpr.applySliceAngles, 3, 0, 1, 2);
    rotationInput->setColumnStretch(1, 1);
    orientationCard->addWidget(result.mpr.rotationControls);

    auto* positionCard = addInspectorCard(sliceLayout, QStringLiteral("切片定位"));
    result.mpr.sliceIndexLabel = fluentRole(new QLabel(QStringLiteral("未加载体数据")), "caption");
    result.mpr.sliceIndexLabel->setObjectName(QStringLiteral("mprSlicePosition"));
    result.mpr.sliceIndexLabel->setWordWrap(true);
    positionCard->addWidget(result.mpr.sliceIndexLabel);
    result.mpr.outputSpacing = fluentRole(new QLabel, "caption");
    result.mpr.outputSpacing->setObjectName(QStringLiteral("mprOutputSpacing"));
    positionCard->addWidget(result.mpr.outputSpacing);

    result.mpr.centerTitle = fluentRole(new QLabel(QStringLiteral("交点中心偏移（mm）")), "caption");
    result.mpr.centerTitle->setWordWrap(true);
    positionCard->addWidget(result.mpr.centerTitle);
    const std::array<QString, 3> axes{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    for (int i = 0; i < 3; ++i) {
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        auto* axis = vg::ui::inputUnitLabel(axes[i]);
        result.mpr.centerSliders[i] = new NoWheelSlider;
        result.mpr.centerSliders[i]->setObjectName(QStringLiteral("mprCenterSlider%1").arg(axes[i]));
        result.mpr.centerSliders[i]->setRange(0, 1000);
        result.mpr.centerSliders[i]->setEnabled(false);
        result.mpr.centers[i] = new vg::ui::ParameterDoubleSpinBox;
        result.mpr.centers[i]->setRange(-std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
        result.mpr.centers[i]->setDecimals(2);
        result.mpr.centers[i]->setKeyboardTracking(false);
        result.mpr.centers[i]->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        result.mpr.centers[i]->setObjectName(QStringLiteral("mprCenterOffset%1").arg(axes[i]));
        result.mpr.centers[i]->setAccessibleName(QStringLiteral("交点中心 %1 偏移（mm）").arg(axes[i]));
        result.mpr.centers[i]->setEnabled(false);
        axis->setBuddy(result.mpr.centers[i]);
        row->addWidget(axis);
        row->addWidget(result.mpr.centerSliders[i], 1);
        row->addWidget(result.mpr.centers[i]);
        positionCard->addLayout(row);
    }
    result.mpr.saveSlice = new QPushButton(QStringLiteral("保存当前切片参数"));
    result.mpr.saveSlice->setObjectName(QStringLiteral("workspaceSaveSlice"));
    positionCard->addWidget(result.mpr.saveSlice);

    auto* reconPage = fluentRole(new QWidget, "page");
    auto* reconLayout = new QVBoxLayout(reconPage);
    reconLayout->setContentsMargins(8, 8, 8, 8);
    reconLayout->setSpacing(8);
    reconLayout->addWidget(result.reconPanel);
    auto* bodyCard = fluentRole(new QFrame, "card");
    auto* bodyCardLayout = new QVBoxLayout(bodyCard);
    bodyCardLayout->setContentsMargins(8, 7, 8, 7);
    bodyCardLayout->setSpacing(5);
    bodyCardLayout->addWidget(fluentRole(new QLabel(QStringLiteral("旋转体数据")), "section"));
    bodyCardLayout->addWidget(makeRotationModeSelector(result.mpr, bodyCard, result.mpr.rotationModes, true));
    auto* bodyPoseControls = new QWidget(bodyCard);
    auto* bodyPoseLayout = new QVBoxLayout(bodyPoseControls);
    bodyPoseLayout->setContentsMargins(0, 0, 0, 0);
    bodyPoseLayout->setSpacing(5);
    auto* bodyAngleTitle = fluentRole(new QLabel(QStringLiteral("体数据 / 重建网格旋转角（Voxel XYZ，°）")), "caption");
    bodyAngleTitle->setToolTip(QStringLiteral("按 X、Y、Z 轴顺序设置体数据姿态；对于重建体，角度与重建输出网格姿态同步。"));
    bodyPoseLayout->addWidget(bodyAngleTitle);
    const std::array<QString, 3> angleAxes{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    for (int i = 0; i < 3; ++i) {
        auto* angle = result.mpr.bodyAngles[i] = new vg::ui::ParameterDoubleSpinBox;
        angle->setObjectName(QStringLiteral("mprBodyAngle%1").arg(angleAxes[i]));
        angle->setAccessibleName(QStringLiteral("体数据 %1 轴角度（°）").arg(angleAxes[i]));
        angle->setRange(-360.0, 360.0);
        angle->setDecimals(8);
        angle->setKeyboardTracking(false);
        auto* axis = vg::ui::inputUnitLabel(angleAxes[i]);
        axis->setBuddy(angle);
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        row->addWidget(axis);
        row->addWidget(angle, 1);
        bodyPoseLayout->addLayout(row);
    }
    result.mpr.outputPoseControls = new QWidget(bodyPoseControls);
    auto* outputPoseLayout = new QVBoxLayout(result.mpr.outputPoseControls);
    outputPoseLayout->setContentsMargins(0, 0, 0, 0);
    outputPoseLayout->setSpacing(4);
    outputPoseLayout->addWidget(fluentRole(new QLabel(QStringLiteral("重建中心偏移（XYZ，mm）")), "caption"));
    for (int i = 0; i < 3; ++i) {
        auto* axis = vg::ui::inputUnitLabel(axes[i]);
        auto* offset = result.mpr.outputPoseOffsets[i] = new vg::ui::ParameterDoubleSpinBox;
        offset->setObjectName(QStringLiteral("mprOutputPoseOffset%1").arg(axes[i]));
        offset->setAccessibleName(QStringLiteral("重建中心 %1 偏移（mm）").arg(axes[i]));
        offset->setRange(-100000.0, 100000.0);
        offset->setDecimals(4);
        offset->setKeyboardTracking(false);
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        row->addWidget(axis);
        row->addWidget(offset, 1);
        outputPoseLayout->addLayout(row);
    }
    bodyPoseLayout->addWidget(result.mpr.outputPoseControls);
    result.mpr.applyBody = new QPushButton(QStringLiteral("应用旋转角"));
    result.mpr.applyBody->setObjectName(QStringLiteral("mprApplyBodyPose"));
    bodyPoseLayout->addWidget(result.mpr.applyBody);

    auto* roiTitle = fluentRole(new QLabel(QStringLiteral("ROI 范围（体素数）")), "caption");
    roiTitle->setToolTip(QStringLiteral("修改后同步重建参数与切片视图中的 ROI 框。"));
    result.mpr.bodyControls = new QWidget;
    auto* bodyLayout = new QGridLayout(result.mpr.bodyControls);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(4);
    bodyLayout->addWidget(roiTitle, 0, 0, 1, 2);
    for (int i = 0; i < 3; ++i) {
        auto* axis = vg::ui::inputUnitLabel(QStringLiteral("ROI %1").arg(axes[i]));
        auto* count = result.mpr.bodyRoiCounts[i] = new vg::ui::ParameterSpinBox;
        count->setObjectName(QStringLiteral("mprBodyRoiCount%1").arg(axes[i]));
        count->setAccessibleName(QStringLiteral("重建 ROI %1 轴体素数").arg(axes[i]));
        count->setRange(1, 16384);
        count->setKeyboardTracking(false);
        count->setValue(512);
        count->setEnabled(false);
        axis->setBuddy(count);
        bodyLayout->addWidget(axis, i + 1, 0);
        bodyLayout->addWidget(count, i + 1, 1);
    }
    bodyLayout->setColumnStretch(1, 1);
    bodyCardLayout->addWidget(bodyPoseControls);
    bodyCardLayout->addWidget(result.mpr.bodyControls);
    reconLayout->addWidget(bodyCard);
    reconLayout->addStretch();
    sliceLayout->addStretch();

    auto* sliceInspector = makeInspectorPage(sliceParams);
    sliceParams->setProperty("vgFluentForm", true);
    sliceInspector->setProperty("vgFluentForm", true);
    auto* reconInspector = makeInspectorPage(reconPage);
    reconInspector->setProperty("vgFluentForm", true);
    result.side->addWidget(sliceInspector);
    result.side->addWidget(reconInspector);
    return result;
}

} // namespace vg::ui
