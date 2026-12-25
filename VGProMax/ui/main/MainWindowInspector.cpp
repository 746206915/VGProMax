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
#include <QProgressBar>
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

QVBoxLayout* addParameterColumn(QHBoxLayout* parent, const QString& title) {
    auto* layout = new QVBoxLayout;
    layout->setSpacing(8);
    layout->addWidget(fluentRole(new QLabel(title), "caption"));
    parent->addLayout(layout, 1);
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

    auto* modeBar = result.pageNavigation = fluentRole(new QWidget, "segmentedControl");
    modeBar->setObjectName(QStringLiteral("workspaceModeSwitch"));
    auto* modeRow = new QHBoxLayout(modeBar);
    modeRow->setContentsMargins(4, 4, 4, 4);
    modeRow->setSpacing(4);
    result.pages = new QButtonGroup(modeBar);
    const auto addModeButton = [group = result.pages, modeRow](const QString& text, const char* name, int index) {
        auto* button = fluentRole(new QPushButton(text), "segment");
        button->setObjectName(QString::fromLatin1(name));
        button->setAccessibleName(text);
        button->setCheckable(true);
        button->setDefault(false);
        group->addButton(button, index);
        modeRow->addWidget(button, 1);
        return button;
    };
    result.pageButtons[0] = addModeButton(QStringLiteral("体数据"), "workspaceVolumePage", 0);
    result.pageButtons[1] = addModeButton(QStringLiteral("投影预览"), "workspaceProjectionPage", 1);
    result.pageButtons[2] = addModeButton(QStringLiteral("标定"), "workspaceCalibrationPage", 2);
    result.pageButtons[0]->setChecked(true);

    result.grayPanel = new vg::ui::GrayscaleWindowPanel(instance, result.inspector);
    inspectorLayout->addWidget(result.grayPanel);
    result.graySource = fluentRole(new QLabel(result.inspector), "caption");
    result.graySource->setObjectName(QStringLiteral("graySampleSource"));
    result.graySource->setWordWrap(true);
    inspectorLayout->addWidget(result.graySource);

    auto* sliceParams = fluentRole(new QWidget, "page");
    auto* parameterLayout = new QVBoxLayout(sliceParams);
    parameterLayout->setContentsMargins(0, 0, 0, 0);
    parameterLayout->setSpacing(16);
    auto* parameterModeSwitch = fluentRole(new QWidget, "segmentedControl");
    parameterModeSwitch->setObjectName(QStringLiteral("parameterModeSwitch"));
    auto* parameterModeRow = new QHBoxLayout(parameterModeSwitch);
    parameterModeRow->setContentsMargins(4, 4, 4, 4);
    parameterModeRow->setSpacing(4);
    result.mpr.parameterModes = new QButtonGroup(parameterModeSwitch);
    result.mpr.parameterModePages = new QStackedWidget(sliceParams);
    result.mpr.parameterModePages->setObjectName(QStringLiteral("parameterModePages"));
    const auto addParameterMode = [group = result.mpr.parameterModes, parameterModeRow](const QString& text, const char* name, int index) {
        auto* button = fluentRole(new QPushButton(text), "segment");
        button->setObjectName(QString::fromLatin1(name));
        button->setAccessibleName(text);
        button->setCheckable(true);
        button->setDefault(false);
        group->addButton(button, index);
        parameterModeRow->addWidget(button, 1);
        return button;
    };
    auto* sliceModeButton = addParameterMode(QStringLiteral("切片定位"), "slicePositionMode", 0);
    addParameterMode(QStringLiteral("重建摆正"), "reconstructionGridMode", 1);
    sliceModeButton->setChecked(true);
    parameterLayout->addWidget(parameterModeSwitch);
    auto* sliceModePage = new QWidget(result.mpr.parameterModePages);
    auto* sliceModeLayout = new QVBoxLayout(sliceModePage);
    sliceModeLayout->setContentsMargins(0, 0, 0, 0);
    sliceModeLayout->setSpacing(16);
    auto* reconstructionModePage = new QWidget(result.mpr.parameterModePages);
    auto* reconstructionModeLayout = new QVBoxLayout(reconstructionModePage);
    reconstructionModeLayout->setContentsMargins(0, 0, 0, 0);
    reconstructionModeLayout->setSpacing(16);
    result.mpr.parameterModePages->addWidget(sliceModePage);
    result.mpr.parameterModePages->addWidget(reconstructionModePage);
    QObject::connect(result.mpr.parameterModes, &QButtonGroup::idClicked, result.mpr.parameterModePages,
                     &QStackedWidget::setCurrentIndex);
    parameterLayout->addWidget(result.mpr.parameterModePages, 1);
    auto* sliceLayout = addInspectorCard(sliceModeLayout, QStringLiteral("切片参数"));

    result.mpr.rotationControls = new QWidget;
    auto* rotationInput = new QHBoxLayout(result.mpr.rotationControls);
    rotationInput->setContentsMargins(0, 0, 0, 0);
    rotationInput->setSpacing(16);
    const std::array<QString, 3> rotationAxes{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    const std::array<QString, 3> axes{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    auto* sliceOffsetCard = addParameterColumn(rotationInput, QStringLiteral("偏移"));
    auto* sliceAngleCard = addParameterColumn(rotationInput, QStringLiteral("角度"));
    for (int i = 0; i < 3; ++i) {
        auto* offsetRow = new QHBoxLayout;
        offsetRow->setSpacing(4);
        auto* offsetLabel = vg::ui::inputUnitLabel(axes[i]);
        offsetLabel->setFixedWidth(20);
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
        angleLabel->setFixedWidth(20);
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

    auto* sliceParameterActions = new QWidget;
    auto* sliceParameterActionLayout = new QHBoxLayout(sliceParameterActions);
    sliceParameterActionLayout->setContentsMargins(0, 0, 0, 0);
    sliceParameterActionLayout->setSpacing(8);
    result.mpr.importSliceParameters = new QPushButton(QStringLiteral("导入切片参数"));
    result.mpr.importSliceParameters->setObjectName(QStringLiteral("workspaceImportSliceParameters"));
    result.mpr.exportSliceParameters = new QPushButton(QStringLiteral("导出切片参数"));
    result.mpr.exportSliceParameters->setObjectName(QStringLiteral("workspaceExportSliceParameters"));
    sliceParameterActionLayout->addWidget(result.mpr.importSliceParameters, 1);
    sliceParameterActionLayout->addWidget(result.mpr.exportSliceParameters, 1);
    sliceLayout->addWidget(sliceParameterActions);

    auto* reconLayout = addInspectorCard(reconstructionModeLayout, QStringLiteral("重建网格"));
    const std::array<QString, 3> angleAxes{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    auto* bodyPoseCards = new QHBoxLayout;
    bodyPoseCards->setContentsMargins(0, 0, 0, 0);
    bodyPoseCards->setSpacing(16);
    auto* bodyOffsetCard = addParameterColumn(bodyPoseCards, QStringLiteral("偏移"));
    auto* bodyAngleCard = addParameterColumn(bodyPoseCards, QStringLiteral("角度"));
    for (int i = 0; i < 3; ++i) {
        auto* angleRow = new QHBoxLayout;
        angleRow->setSpacing(4);
        auto* angleLabel = vg::ui::inputUnitLabel(angleAxes[i]);
        angleLabel->setFixedWidth(20);
        auto* angle = result.mpr.bodyAngles[i] = new vg::ui::ParameterDoubleSpinBox;
        angle->setObjectName(QStringLiteral("mprBodyAngle%1").arg(angleAxes[i]));
        angle->setAccessibleName(QStringLiteral("重建 %1 轴角度（°）").arg(angleAxes[i]));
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
        auto* axis = vg::ui::inputUnitLabel(axes[i]);
        axis->setFixedWidth(20);
        axis->setBuddy(offset);
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        row->addWidget(axis);
        row->addWidget(withInputUnit(offset, QStringLiteral("mm")), 1);
        bodyOffsetCard->addLayout(row);
    }
    reconLayout->addLayout(bodyPoseCards);

    result.mpr.bodyControls = new QWidget;
    auto* gridColumns = new QHBoxLayout(result.mpr.bodyControls);
    gridColumns->setContentsMargins(0, 0, 0, 0);
    gridColumns->setSpacing(16);
    auto* roiLayout = addParameterColumn(gridColumns, QStringLiteral("ROI"));
    auto* spacingLayout = addParameterColumn(gridColumns, QStringLiteral("体素间距"));
    auto* bodyLayout = new QGridLayout;
    roiLayout->addLayout(bodyLayout);
    auto* spacingGrid = new QGridLayout;
    spacingLayout->addLayout(spacingGrid);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setHorizontalSpacing(8);
    bodyLayout->setVerticalSpacing(4);
    for (int i = 0; i < 3; ++i) {
        auto* axis = vg::ui::inputUnitLabel(axes[i]);
        axis->setFixedWidth(20);
        auto* count = result.mpr.bodyRoiCounts[i] = new vg::ui::ParameterSpinBox;
        count->setObjectName(QStringLiteral("mprBodyRoiCount%1").arg(axes[i]));
        count->setAccessibleName(QStringLiteral("重建 ROI %1 轴体素数").arg(axes[i]));
        count->setRange(1, 16384);
        count->setKeyboardTracking(false);
        count->setValue(static_cast<int>(result.reconPanel->outputGridCounts()[i]));
        count->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        axis->setBuddy(count);
        bodyLayout->addWidget(axis, i, 0);
        bodyLayout->addWidget(count, i, 1);
        auto* step = result.mpr.voxelSpacing[i] = new ParameterDoubleSpinBox;
        step->setObjectName(QStringLiteral("mprVoxelSpacing%1").arg(axes[i]));
        step->setAccessibleName(QStringLiteral("重建 %1 方向体素间距（mm）").arg(axes[i]));
        step->setDecimals(8);
        step->setRange(0.00000001, 1000.0);
        step->setSingleStep(0.0001);
        step->setKeyboardTracking(false);
        step->setValue(result.reconPanel->outputGridSpacing()[i]);
        step->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        auto* spacingAxis = inputUnitLabel(axes[i]);
        spacingAxis->setFixedWidth(20);
        spacingAxis->setBuddy(step);
        spacingGrid->addWidget(spacingAxis, i, 0);
        spacingGrid->addWidget(withInputUnit(step, QStringLiteral("mm")), i, 1);
    }
    bodyLayout->setColumnStretch(1, 1);
    spacingGrid->setColumnStretch(1, 1);
    reconLayout->addWidget(result.mpr.bodyControls);
    sliceModeLayout->addStretch();
    reconstructionModeLayout->addWidget(result.reconPanel);
    // The save-volume action occupies the footer position that otherwise
    // shows cancel-reconstruction, and falls back to a disabled
    // "保存数据" placeholder while no volume exists.
    result.mpr.saveVolume = new QPushButton(QStringLiteral("保存数据"), result.reconPanel);
    result.mpr.saveVolume->setObjectName(QStringLiteral("saveVolumeData"));
    result.mpr.saveVolume->setToolTip(QStringLiteral("将当前体数据保存为无头 RAW 文件"));
    vg::ui::fluent_detail::setLineIcon(*result.mpr.saveVolume, QStringLiteral("save"));
    result.mpr.saveVolumeAction = new QStackedWidget(result.reconPanel);
    result.mpr.saveVolumeAction->setObjectName(QStringLiteral("saveVolumeAction"));
    result.mpr.saveVolumeProgress = new QProgressBar(result.mpr.saveVolumeAction);
    result.mpr.saveVolumeProgress->setObjectName(QStringLiteral("saveVolumeProgress"));
    result.mpr.saveVolumeProgress->setRange(0, 100);
    result.mpr.saveVolumeProgress->setTextVisible(true);
    result.mpr.saveVolumeProgress->setFormat(QStringLiteral("正在保存体数据… %p%"));
    result.mpr.saveVolumeAction->addWidget(result.mpr.saveVolume);
    result.mpr.saveVolumeAction->addWidget(result.mpr.saveVolumeProgress);
    result.mpr.saveVolumeAction->setCurrentWidget(result.mpr.saveVolume);
    result.reconPanel->setFooterActionWidget(result.mpr.saveVolumeAction);
    reconstructionModeLayout->addStretch();
    auto* inspectorScroll = makeInspectorPage(sliceParams);
    inspectorScroll->setObjectName(QStringLiteral("workspaceParameters"));
    sliceParams->setProperty("vgFluentForm", true);
    inspectorScroll->setProperty("vgFluentForm", true);
    result.parameterPages = new QStackedWidget(result.inspector);
    result.parameterPages->setObjectName(QStringLiteral("workspaceParameterPages"));
    result.parameterPages->addWidget(inspectorScroll);
    result.parameterPages->addWidget(result.calibPage->takeCalibrationOptionsScroll());
    inspectorLayout->addWidget(result.parameterPages, 1);
    return result;
}

} // namespace vg::ui
