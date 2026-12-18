#pragma once

#include "../widgets/WheelNeutralEditors.h"

#include <array>

class MprCanvas;
class QButtonGroup;
class QCheckBox;
class QColor;
class QComboBox;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;
class QSplitter;
class QToolButton;
class QWidget;
class QStackedWidget;

namespace vg::mpr::interaction {
enum class Plane;
}

namespace vg::ui {

// Widgets are owned by the Qt parent hierarchy.
struct MprWorkspaceViewWidgets {
    QWidget* page = nullptr;
    QSplitter* top = nullptr;
    QSplitter* bottom = nullptr;
    std::array<MprCanvas*, 3> canvases{};
    std::array<ParameterComboBox*, 3> slabModes{};
    std::array<ParameterSpinBox*, 3> slabPixels{};
    std::array<QToolButton*, 3> saveFullRange{};
    std::array<QToolButton*, 3> saveWindowed{};
    std::array<QToolButton*, 3> crosshairToggles{};
    QComboBox* layouts = nullptr;
    QToolButton* reset = nullptr;
    QCheckBox* showReconstructionRoi = nullptr;
};

struct MprWorkspaceInputWidgets {
    QStackedWidget* inspectorPages = nullptr;
    QButtonGroup* rotationModes = nullptr;
    QPushButton* rotateCrosshair = nullptr;
    QPushButton* rotateVolume = nullptr;
    QLabel* rotationHelp = nullptr;
    QWidget* rotationControls = nullptr;
    std::array<ParameterDoubleSpinBox*, 3> sliceRotationAngles{};
    QPushButton* applySliceAngles = nullptr;
    QWidget* bodyControls = nullptr;
    QWidget* outputPoseControls = nullptr;
    std::array<ParameterDoubleSpinBox*, 3> bodyAngles{};
    std::array<ParameterDoubleSpinBox*, 3> outputPoseOffsets{};
    std::array<ParameterSpinBox*, 3> bodyRoiCounts{};
    QPushButton* applyBody = nullptr;
    QLabel* sliceIndexLabel = nullptr;
    std::array<NoWheelSlider*, 3> centerSliders{};
    QLabel* outputSpacing = nullptr;
    std::array<ParameterDoubleSpinBox*, 3> centers{};
    QLabel* centerTitle = nullptr;
    QPushButton* saveSlice = nullptr;
};

QColor mprPlaneColor(mpr::interaction::Plane plane);

} // namespace vg::ui
