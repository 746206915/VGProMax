#pragma once

#include "../../app/AppProjectionInput.h"

#include <QWidget>
#include "../widgets/WheelNeutralEditors.h"
#include <QString>

class QLabel;
class QSpinBox;
class QStatusBar;
class QVulkanInstance;
class QToolButton;
class MprCanvas;

namespace vg::ui {

class ProjectionPreviewPage final : public QWidget {
public:
    ProjectionPreviewPage(QVulkanInstance* instance, QStatusBar& statusBar, QWidget* parent = nullptr);
    ~ProjectionPreviewPage() override;

    // Borrows a MainWindow-owned stack until releaseProjection or replacement.
    bool setProjection(app::AppProjectionInput::Ptr projection, QString& error);
    void releaseProjection();

    MprCanvas& canvas() const noexcept;
    QSpinBox& frameEditor() const noexcept;
    QString sourceDirectory() const;

private:
    void changeFrame(int frameNumber);
    void updateZoomLevel();
    void showRendererError(const QString& reason);

    QStatusBar& statusBar_;
    QToolButton* previousFrame_ = nullptr;
    QToolButton* nextFrame_ = nullptr;
    QSpinBox* frame_ = nullptr;
    NoWheelSlider* frameSlider_ = nullptr;
    QLabel* frameCount_ = nullptr;
    QLabel* info_ = nullptr;
    QLabel* zoomLevel_ = nullptr;
    QLabel* error_ = nullptr;
    MprCanvas* canvas_ = nullptr;
    app::AppProjectionInput::Ptr projection_ = nullptr;
};

} // namespace vg::ui
