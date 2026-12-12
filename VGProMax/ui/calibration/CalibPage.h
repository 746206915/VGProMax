#pragma once

#include "../../app/AppProjectionInput.h"
#include "CalibApi.h"

#include <QImage>
#include <QWidget>

#include <memory>
#include <limits>
#include <vector>

class QLabel;
class QSpinBox;
class QDoubleSpinBox;
class QRadioButton;
class QPushButton;
class QComboBox;
class QDialog;
class QSlider;
class QToolButton;
class QWheelEvent;
class QMouseEvent;

class CalibPage final : public QWidget {
    Q_OBJECT
public:
    explicit CalibPage(QWidget* parent = nullptr);
    void setProjection(vg::app::AppProjectionInput::Ptr projection);

Q_SIGNALS:
    void applyGeometryRequested(const CalibResult& result);

private:
    void setSampleCoverageEnabled();
    void updateFrame();
    void recordCenter(double x, double y);
    void runCalibration();
    void updateSampleSummary();
    void exportAnnotations();

    vg::app::AppProjectionInput::Ptr projection_;
    const vg::app::AppProjectionInput* previewProjectionIdentity_ = nullptr;
    std::size_t previewFrameIndex_ = std::numeric_limits<std::size_t>::max();
    QImage previewImage_;
    std::vector<CalibCenterSample> samples_;
    class ProjectionCanvas* canvas_ = nullptr;
    QToolButton* previousFrame_ = nullptr;
    QToolButton* nextFrame_ = nullptr;
    QSpinBox* frame_ = nullptr;
    QSlider* frameSlider_ = nullptr;
    QLabel* frameCount_ = nullptr;
    QDoubleSpinBox* pixelX_ = nullptr;
    QDoubleSpinBox* pixelY_ = nullptr;
    QDoubleSpinBox* distance_ = nullptr;
    QDoubleSpinBox* angle_ = nullptr;
    QComboBox* direction_ = nullptr;
    QRadioButton* topBall_ = nullptr;
    QLabel* summary_ = nullptr;
    QLabel* result_ = nullptr;
    QPushButton* run_ = nullptr;
    QPushButton* export_ = nullptr;
    QPushButton* apply_ = nullptr;
    QPushButton* annotate_ = nullptr;
    class BallAnnotationDialog* annotationDialog_ = nullptr;
    CalibResult lastResult_{};
    bool hasResult_ = false;
};
