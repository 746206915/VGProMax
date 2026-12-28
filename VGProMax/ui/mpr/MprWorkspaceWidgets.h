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
class QProgressBar;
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
    std::array<QWidget*, 3> viewFrames{};
    std::array<MprCanvas*, 3> canvases{};
    std::array<ParameterComboBox*, 3> slabModes{};
    std::array<ParameterSpinBox*, 3> slabPixels{};
    std::array<QToolButton*, 3> saveFullRange{};
    std::array<QToolButton*, 3> saveWindowed{};
    std::array<QToolButton*, 3> crosshairToggles{};
    QComboBox* layouts = nullptr;
    QComboBox* primaryView = nullptr;
    QLabel* primaryViewLabel = nullptr;
    QToolButton* reset = nullptr;
    QCheckBox* showReconstructionRoi = nullptr;
};

struct MprWorkspaceInputWidgets {
    QButtonGroup* parameterModes = nullptr;
    QStackedWidget* parameterModePages = nullptr;
    QWidget* rotationControls = nullptr;
    std::array<ParameterDoubleSpinBox*, 3> sliceRotationAngles{};
    QWidget* bodyControls = nullptr;
    std::array<ParameterDoubleSpinBox*, 3> bodyAngles{};
    std::array<ParameterDoubleSpinBox*, 3> outputPoseOffsets{};
    std::array<ParameterSpinBox*, 3> bodyRoiCounts{};
    std::array<ParameterDoubleSpinBox*, 3> voxelSpacing{};
    std::array<ParameterDoubleSpinBox*, 3> sliceCenterOffsets{};
    QPushButton* importSliceParameters = nullptr;
    QPushButton* exportSliceParameters = nullptr;
    QPushButton* saveVolume = nullptr;
    QStackedWidget* saveVolumeAction = nullptr;
    QProgressBar* saveVolumeProgress = nullptr;
};

QColor mprPlaneColor(mpr::interaction::Plane plane);

} // namespace vg::ui
