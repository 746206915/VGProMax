#ifndef VGPROMAX_UI_GRAYHISTOGRAMPLOT_H
#define VGPROMAX_UI_GRAYHISTOGRAMPLOT_H

#include <QtWidgets/QWidget>
#include <QVulkanInstance>

#include <array>
#include <cstdint>
#include <functional>

namespace vg {
namespace ui {

// Lightweight grayscale histogram interaction control.
// Stable objectName: grayHistogramPlot
class GrayHistogramPlot : public QWidget
{
    Q_OBJECT
public:
    explicit GrayHistogramPlot(QVulkanInstance* instance, QWidget* parent = nullptr);
    ~GrayHistogramPlot() override;

    void setHistogram(const std::array<std::uint64_t, 256>& histogram);
    void setWindowPositions(double low01, double high01);
    void setOnDrag(std::function<void(bool isMinimum, double normalizedX)> callback);

private:
    class Surface;
    Surface* m_surface = nullptr;
};

} // namespace ui
} // namespace vg

#endif // VGPROMAX_UI_GRAYHISTOGRAMPLOT_H
