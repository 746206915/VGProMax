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
class QSplitter;
class QToolButton;
class QWidget;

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
    QComboBox* layouts = nullptr;
    QToolButton* reset = nullptr;
    QCheckBox* showReconstructionRoi = nullptr;
};

struct MprWorkspaceInputWidgets {
    QButtonGroup* rotationModes = nullptr;
    QPushButton* rotateCrosshair = nullptr;
    QPushButton* rotateVolume = nullptr;
    QLabel* rotationHelp = nullptr;
    QWidget* rotationControls = nullptr;
    QWidget* bodyControls = nullptr;
    std::array<ParameterDoubleSpinBox*, 3> bodyAngles{};
    std::array<ParameterSpinBox*, 3> bodyRoiCounts{};
    QPushButton* applyBody = nullptr;
    QComboBox* activeMprPlane = nullptr;
    ParameterDoubleSpinBox* rotationStep = nullptr;
    QPushButton* rotateByStep = nullptr;
    QSlider* sliceIndex = nullptr;
    QLabel* sliceIndexLabel = nullptr;
    QLabel* outputSpacing = nullptr;
    std::array<ParameterDoubleSpinBox*, 3> centers{};
    QLabel* centerTitle = nullptr;
    QPushButton* applyBodyCenter = nullptr;
    QComboBox* blend = nullptr;
    ParameterSpinBox* slabPixels = nullptr;
    QPushButton* saveSlice = nullptr;
};

QColor mprPlaneColor(mpr::interaction::Plane plane);

} // namespace vg::ui
