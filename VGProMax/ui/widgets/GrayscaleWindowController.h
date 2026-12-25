#pragma once

#include "ManualGraySampling.h"

#include <QObject>
#include <QString>

#include <array>

class QLabel;
class QTabWidget;
class MprCanvas;

namespace vg::app {
class AppProjectionInput;
}

namespace vg::ui {

class GrayscaleWindowPanel;
class ProjectionPreviewPage;

class GrayscaleWindowController final : public QObject {
public:
    GrayscaleWindowController(GrayscaleWindowPanel& panel, QLabel& source, QTabWidget& tabs,
                              const std::array<MprCanvas*, 3>& mprCanvases, ProjectionPreviewPage& projectionPage);
    ~GrayscaleWindowController() override;

    void installMprHistogram(gray_sampling::Histogram histogram, QString scope);
    void installProjectionHistogram(const app::AppProjectionInput& projection);
    void clearProjectionHistogram();
    void resetMprWindow();
    std::array<double, 2> mprWindowEndpoints() const noexcept;
    void setMprWindowEndpoints(std::array<double, 2> endpoints);
    void stopEditing();

private:
    struct WindowState {
        gray_sampling::Histogram histogram;
        QString sampleScope;
        double low = 0.0;
        double high = 1.0;

        void resetEndpoints();
    };

    bool showingProjection() const;
    void installHistogram(WindowState& state, gray_sampling::Histogram histogram, QString scope);
    void applyEndpoints(const WindowState& state);
    void refreshPanel();
    void changeEndpoints(double low, double high);

    GrayscaleWindowPanel& panel_;
    QLabel& source_;
    QTabWidget& tabs_;
    std::array<MprCanvas*, 3> mprCanvases_;
    ProjectionPreviewPage& projectionPage_;
    WindowState mpr_;
    WindowState projection_;
};

} // namespace vg::ui
