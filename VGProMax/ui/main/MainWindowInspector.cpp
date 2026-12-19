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
#include <algorithm>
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
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(8);
    layout->addWidget(fluentRole(new QLabel(title), "section"));
    parent->addWidget(card);
    return layout;
}

QVBoxLayout* addInspectorCard(QHBoxLayout* parent, const QString& title) {
    auto* card = fluentRole(new QFrame, "card");
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(8);
    layout->addWidget(fluentRole(new QLabel(title), "section"));
    parent->addWidget(card, 1);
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
    inspectorLayout->setSpacing(16);

    auto* modeBar = fluentRole(new QWidget, "segmentedControl");
    modeBar->setObjectName(QStringLiteral("workspaceModeSwitch"));
    auto* modeRow = new QHBoxLayout(modeBar);
    modeRow->setContentsMargins(4, 4, 4, 4);
    modeRow->setSpacing(4);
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
    inspectorLayout->addWidget(result.side, 1);

    auto* sliceParams = fluentRole(new QWidget, "page");
    auto* sliceLayout = new QVBoxLayout(sliceParams);
    sliceLayout->setContentsMargins(0, 0, 0, 0);
    sliceLayout->setSpacing(16);
    auto* sliceTitle = fluentRole(new QLabel(QStringLiteral("切片参数")), "title");
    sliceTitle->setObjectName(QStringLiteral("sectionTitle"));
    sliceLayout->addWidget(sliceTitle, 0, Qt::AlignLeft);
    auto* viewHelp = fluentRole(new QLabel(QStringLiteral("滚轮缩放；左拖平移画面或交点；Ctrl+左键等同右键拖动。")), "caption");
    viewHelp->setWordWrap(true);
    sliceLayout->addWidget(viewHelp);

    result.mpr.rotationControls = new QWidget;
    auto* rotationInput = new QHBoxLayout(result.mpr.rotationControls);
    rotationInput->setContentsMargins(0, 0, 0, 0);
    rotationInput->setSpacing(16);
    const std::array<QString, 3> rotationAxes{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    const std::array<QString, 3> axes{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    auto* sliceOffsetCard = addInspectorCard(rotationInput, QStringLiteral("偏移"));
    auto* sliceAngleCard = addInspectorCard(rotationInput, QStringLiteral("角度"));
    for (int i = 0; i < 3; ++i) {
        auto* offsetRow = new QHBoxLayout;
        offsetRow->setSpacing(4);
        auto* offsetLabel = vg::ui::inputUnitLabel(axes[i]);
        offsetLabel->setFixedWidth(12);
        auto* offset = result.mpr.sliceCenterOffsets[i] = new vg::ui::ParameterDoubleSpinBox;
        offset->setRange(-std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
        offset->setDecimals(2);
        offset->setKeyboardTracking(false);
        offset->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        offset->setObjectName(QStringLiteral("mprCenterOffset%1").arg(axes[i]));
        offset->setAccessibleName(QStringLiteral("交点中心 %1 偏移（mm）").arg(axes[i]));
        offset->setEnabled(false);
        offsetLabel->setBuddy(offset);
        offsetRow->addWidget(offsetLabel);
        offsetRow->addWidget(vg::ui::withInputUnit(offset, QStringLiteral("mm")), 1);
        sliceOffsetCard->addLayout(offsetRow);

        auto* angleRow = new QHBoxLayout;
        angleRow->setSpacing(4);
        auto* angleLabel = vg::ui::inputUnitLabel(rotationAxes[i]);
        angleLabel->setFixedWidth(12);
        auto* angle = result.mpr.sliceRotationAngles[i] = new vg::ui::ParameterDoubleSpinBox;
        angle->setObjectName(QStringLiteral("mprSliceRotation%1Deg").arg(rotationAxes[i]));
        angle->setAccessibleName(QStringLiteral("切片 rotation%1Deg（°）").arg(rotationAxes[i]));
        angle->setRange(-static_cast<double>(std::numeric_limits<float>::max()),
                        static_cast<double>(std::numeric_limits<float>::max()));
        angle->setDecimals(3);
        angle->setKeyboardTracking(false);
        angle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        angleLabel->setBuddy(angle);
        angleRow->addWidget(angleLabel);
        angleRow->addWidget(vg::ui::withInputUnit(angle, QStringLiteral("°")), 1);
        sliceAngleCard->addLayout(angleRow);
    }
    sliceLayout->addWidget(result.mpr.rotationControls);

    auto* positionCard = addInspectorCard(sliceLayout, QStringLiteral("切片定位"));
    result.mpr.sliceIndexLabel = fluentRole(new QLabel(QStringLiteral("未加载体数据")), "caption");
    result.mpr.sliceIndexLabel->setObjectName(QStringLiteral("mprSlicePosition"));
    result.mpr.sliceIndexLabel->setWordWrap(true);
    positionCard->addWidget(result.mpr.sliceIndexLabel);
    result.mpr.outputSpacing = fluentRole(new QLabel, "caption");
    result.mpr.outputSpacing->setObjectName(QStringLiteral("mprOutputSpacing"));
    positionCard->addWidget(result.mpr.outputSpacing);

    result.mpr.saveSlice = new QPushButton(QStringLiteral("保存当前切片参数"));
    result.mpr.saveSlice->setObjectName(QStringLiteral("workspaceSaveSlice"));
    positionCard->addWidget(result.mpr.saveSlice);

    auto* reconPage = fluentRole(new QWidget, "page");
    auto* reconLayout = new QVBoxLayout(reconPage);
    reconLayout->setContentsMargins(0, 0, 0, 0);
    reconLayout->setSpacing(16);
    reconLayout->addWidget(result.reconPanel);
    auto* bodyCard = new QFrame;
    auto* bodyCardLayout = new QVBoxLayout(bodyCard);
    bodyCardLayout->setContentsMargins(0, 0, 0, 0);
    bodyCardLayout->setSpacing(16);
    auto* bodyPoseControls = new QWidget(bodyCard);
    auto* bodyPoseLayout = new QVBoxLayout(bodyPoseControls);
    bodyPoseLayout->setContentsMargins(0, 0, 0, 0);
    bodyPoseLayout->setSpacing(16);
    const std::array<QString, 3> angleAxes{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    auto* bodyPoseCards = new QHBoxLayout;
    bodyPoseCards->setContentsMargins(0, 0, 0, 0);
    bodyPoseCards->setSpacing(16);
    auto* bodyOffsetCard = addInspectorCard(bodyPoseCards, QStringLiteral("偏移"));
    auto* bodyAngleCard = addInspectorCard(bodyPoseCards, QStringLiteral("角度"));
    for (int i = 0; i < 3; ++i) {
        auto* angleRow = new QHBoxLayout;
        angleRow->setSpacing(4);
        auto* angleLabel = vg::ui::inputUnitLabel(angleAxes[i]);
        angleLabel->setFixedWidth(12);
        auto* angle = result.mpr.bodyAngles[i] = new vg::ui::ParameterDoubleSpinBox;
        angle->setObjectName(QStringLiteral("mprBodyAngle%1").arg(angleAxes[i]));
        angle->setAccessibleName(QStringLiteral("体数据 %1 轴角度（°）").arg(angleAxes[i]));
        angle->setRange(-360.0, 360.0);
        angle->setDecimals(8);
        angle->setKeyboardTracking(false);
        angle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        angleLabel->setBuddy(angle);
        angleRow->addWidget(angleLabel);
        angleRow->addWidget(vg::ui::withInputUnit(angle, QStringLiteral("°")), 1);
        bodyAngleCard->addLayout(angleRow);
    }
    for (int i = 0; i < 3; ++i) {
        auto* offset = result.mpr.outputPoseOffsets[i] = new vg::ui::ParameterDoubleSpinBox;
        offset->setObjectName(QStringLiteral("mprOutputPoseOffset%1").arg(axes[i]));
        offset->setAccessibleName(QStringLiteral("重建中心 %1 偏移（mm）").arg(axes[i]));
        offset->setRange(-100000.0, 100000.0);
        offset->setDecimals(4);
        offset->setKeyboardTracking(false);
        offset->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        auto* bodyOffset = result.mpr.bodyCenters[i] = new vg::ui::ParameterDoubleSpinBox;
        bodyOffset->setObjectName(QStringLiteral("mprBodyCenterOffset%1").arg(axes[i]));
        bodyOffset->setAccessibleName(QStringLiteral("体中心 %1 偏移（mm）").arg(axes[i]));
        bodyOffset->setRange(-std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
        bodyOffset->setDecimals(2);
        bodyOffset->setKeyboardTracking(false);
        bodyOffset->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        auto* offsetStack = result.mpr.bodyOffsetStacks[i] = new QStackedWidget;
        offsetStack->addWidget(vg::ui::withInputUnit(bodyOffset, QStringLiteral("mm")));
        offsetStack->addWidget(vg::ui::withInputUnit(offset, QStringLiteral("mm")));
        auto* axis = vg::ui::inputUnitLabel(axes[i]);
        axis->setFixedWidth(12);
        axis->setBuddy(bodyOffset);
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        row->addWidget(axis);
        row->addWidget(offsetStack, 1);
        bodyOffsetCard->addLayout(row);
    }
    bodyPoseLayout->addLayout(bodyPoseCards);

    auto* roiTitle = fluentRole(new QLabel(QStringLiteral("ROI")), "section");
    roiTitle->setToolTip(QStringLiteral("修改后同步重建参数与切片视图中的 ROI 框。"));
    auto* roiCard = fluentRole(new QFrame, "card");
    auto* roiLayout = new QVBoxLayout(roiCard);
    roiLayout->setContentsMargins(4, 4, 4, 4);
    roiLayout->setSpacing(4);
    roiLayout->addWidget(roiTitle);
    result.mpr.bodyControls = new QWidget;
    auto* bodyLayout = new QGridLayout(result.mpr.bodyControls);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setHorizontalSpacing(8);
    bodyLayout->setVerticalSpacing(4);
    for (int i = 0; i < 3; ++i) {
        auto* axis = vg::ui::inputUnitLabel(axes[i]);
        axis->setFixedWidth(12);
        auto* count = result.mpr.bodyRoiCounts[i] = new vg::ui::ParameterSpinBox;
        count->setObjectName(QStringLiteral("mprBodyRoiCount%1").arg(axes[i]));
        count->setAccessibleName(QStringLiteral("重建 ROI %1 轴体素数").arg(axes[i]));
        count->setRange(1, 16384);
        count->setKeyboardTracking(false);
        count->setValue(512);
        count->setEnabled(false);
        axis->setBuddy(count);
        bodyLayout->addWidget(axis, i, 0);
        bodyLayout->addWidget(count, i, 1);
    }
    bodyLayout->setColumnStretch(1, 1);
    roiLayout->addWidget(result.mpr.bodyControls);
    bodyCardLayout->addWidget(bodyPoseControls);
    bodyCardLayout->addWidget(roiCard);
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
