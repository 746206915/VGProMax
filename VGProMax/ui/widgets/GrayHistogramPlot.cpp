#include "GrayHistogramPlot.h"

#include <QMouseEvent>
#include <QVBoxLayout>
#include <QVulkanFunctions>
#include <QVulkanWindow>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <numeric>
#include <optional>
#include <utility>
#include <vector>

namespace vg::ui {
namespace {

using Histogram = std::array<std::uint64_t, 256>;
using OnDrag = std::function<void(bool, double)>;

struct PlotGeometry {
    PlotGeometry(QSize framebuffer, QSize logical)
        : scaleX(double(framebuffer.width()) / logical.width()),
          scaleY(double(framebuffer.height()) / logical.height()) {
        const auto inset = [](int extent, double scale) {
            return std::min(qRound(8 * scale), std::max(0, (extent - 2) / 2));
        };
        const int insetX = inset(framebuffer.width(), scaleX);
        const int insetY = inset(framebuffer.height(), scaleY);
        bounds = QRect(QPoint(0, 0), framebuffer).adjusted(insetX, insetY, -insetX, -insetY);
    }

    int column(double normalized) const {
        return bounds.left() + qRound(normalized * (bounds.width() - 1));
    }

    double normalizedX(double logicalX) const {
        return std::clamp((logicalX * scaleX - bounds.left()) / std::max(1, bounds.width() - 1), 0.0, 1.0);
    }

    bool nearerMinimum(double logicalX, double low, double high) const {
        const int left = column(low);
        const int right = column(high);
        return left == right || logicalX <= std::midpoint(double(left), double(right)) / scaleX;
    }

    QRect bounds;
    double scaleX;
    double scaleY;
};

class ClearBatch {
public:
    ClearBatch(QVulkanDeviceFunctions& functions, VkCommandBuffer commands, QSize extent)
        : functions_(functions), commands_(commands), frame_(QPoint(0, 0), extent) {
        rects_.reserve(256);
    }

    void add(QRect rect) {
        rect = rect.intersected(frame_);
        if (!rect.isEmpty()) {
            rects_.push_back({{{rect.x(), rect.y()}, {std::uint32_t(rect.width()), std::uint32_t(rect.height())}}, 0, 1});
        }
    }

    void flush(VkClearColorValue color) {
        if (rects_.empty()) return;
        VkClearAttachment attachment{};
        attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        attachment.clearValue.color = color;
        functions_.vkCmdClearAttachments(commands_, 1, &attachment, std::uint32_t(rects_.size()), rects_.data());
        rects_.clear();
    }

private:
    QVulkanDeviceFunctions& functions_;
    VkCommandBuffer commands_;
    QRect frame_;
    std::vector<VkClearRect> rects_;
};

void drawHistogram(ClearBatch& batch, const QRect& bounds, const Histogram& histogram) {
    const auto peak = *std::max_element(histogram.begin(), histogram.end());
    if (!peak) return;
    const auto edge = [&](std::size_t index) {
        return bounds.left() + int(index * std::uint64_t(bounds.width()) / histogram.size());
    };
    for (std::size_t bin = 0; bin < histogram.size(); ++bin) {
        if (!histogram[bin]) continue;
        const int left = edge(bin);
        const int width = std::max(1, edge(bin + 1) - left);
        const int height = std::max(1, qRound(double(histogram[bin]) / double(peak) * bounds.height()));
        batch.add({left, bounds.bottom() - height + 1, width >= 4 ? width - 1 : width, height});
    }
    batch.flush({{0.5f, 0.5f, 0.5f, 1.0f}});
}

void drawWindow(ClearBatch& batch, const PlotGeometry& plot, double low, double high) {
    const auto& bounds = plot.bounds;
    const int lowX = plot.column(low);
    const int highX = plot.column(high);
    const int stroke = std::max(1, qRound(plot.scaleY));
    batch.add({bounds.left(), bounds.bottom(), lowX - bounds.left() + 1, stroke});
    int previous = highX;
    for (int row = 0; row < bounds.height(); ++row) {
        const double fraction = std::min(1.0, (row + 0.5) / std::max(1, bounds.height() - 1));
        const int next = highX - qRound((highX - lowX) * fraction);
        batch.add({next, bounds.top() + row, previous - next + 1, stroke});
        previous = next;
    }
    batch.add({highX, bounds.top(), bounds.right() - highX + 1, stroke});
    batch.flush({{122.0f / 255.0f, 167.0f / 255.0f, 216.0f / 255.0f, 1.0f}});
}

} // namespace

class GrayHistogramPlot::Surface final : public QVulkanWindow {
public:
    explicit Surface(QVulkanInstance* instance) {
        setObjectName(QStringLiteral("grayHistogramPlotVulkanSurface"));
        setVulkanInstance(instance);
    }

    QVulkanWindowRenderer* createRenderer() override { return new Renderer(*this); }

    void setHistogram(const Histogram& histogram) {
        if (histogram_ == histogram) return;
        histogram_ = histogram;
        if (isExposed()) requestUpdate();
    }

    void setWindowPositions(double low, double high) {
        if (!std::isfinite(low) || !std::isfinite(high)) return;
        low = std::clamp(low, 0.0, 1.0);
        high = std::clamp(high, 0.0, 1.0);
        if (low > high) std::swap(low, high);
        if (low_ == low && high_ == high) return;
        low_ = low;
        high_ = high;
        if (isExposed()) requestUpdate();
    }

    void setOnDrag(OnDrag callback) {
        endDrag();
        onDrag_ = std::move(callback);
    }

protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton || draggedMinimum_ || !onDrag_ || !isExposed() || !isValid()) return;
        const auto plot = plotGeometry();
        if (!plot || plot->bounds.width() < 2 || !setMouseGrabEnabled(true)) return;
        const double logicalX = event->position().x();
        draggedMinimum_ = plot->nearerMinimum(logicalX, low_, high_);
        event->accept();
        const auto notify = onDrag_;
        notify(*draggedMinimum_, plot->normalizedX(logicalX));
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override { mousePressEvent(event); }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (!draggedMinimum_) return;
        event->accept();
        const auto plot = plotGeometry();
        if (!event->buttons().testFlag(Qt::LeftButton) || !plot || plot->bounds.width() < 2) {
            endDrag();
            return;
        }
        const auto notify = onDrag_;
        notify(*draggedMinimum_, plot->normalizedX(event->position().x()));
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (!draggedMinimum_ || event->button() != Qt::LeftButton) return;
        event->accept();
        const auto plot = plotGeometry();
        const bool minimum = *draggedMinimum_;
        const auto notify = onDrag_;
        endDrag();
        if (plot && plot->bounds.width() >= 2) notify(minimum, plot->normalizedX(event->position().x()));
    }

    bool event(QEvent* event) override {
        switch (event->type()) {
        case QEvent::UngrabMouse:
        case QEvent::FocusOut:
        case QEvent::WindowDeactivate:
        case QEvent::Hide:
            endDrag();
            break;
        default:
            break;
        }
        return QVulkanWindow::event(event);
    }

#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override {
        const auto* native = static_cast<const MSG*>(message);
        if (native->message == WM_CAPTURECHANGED) draggedMinimum_.reset();
        if (native->message == WM_CANCELMODE) endDrag();
        return QVulkanWindow::nativeEvent(eventType, message, result);
    }
#endif

private:
    class Renderer final : public QVulkanWindowRenderer {
    public:
        explicit Renderer(Surface& surface) : surface_(surface) {}

        void startNextFrame() override {
            const auto plot = surface_.plotGeometry();
            auto* functions = surface_.vulkanInstance()->deviceFunctions(surface_.device());
            if (plot && functions) {
                const auto extent = surface_.swapChainImageSize();
                VkClearValue clears[3]{};
                clears[0].color = {{18.0f / 255.0f, 18.0f / 255.0f, 18.0f / 255.0f, 1.0f}};
                clears[1].depthStencil = {1.0f, 0};
                clears[2].color = clears[0].color;
                VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
                pass.renderPass = surface_.defaultRenderPass();
                pass.framebuffer = surface_.currentFramebuffer();
                pass.renderArea.extent = {std::uint32_t(extent.width()), std::uint32_t(extent.height())};
                pass.clearValueCount = surface_.sampleCountFlagBits() == VK_SAMPLE_COUNT_1_BIT ? 2 : 3;
                pass.pClearValues = clears;
                const auto commands = surface_.currentCommandBuffer();
                functions->vkCmdBeginRenderPass(commands, &pass, VK_SUBPASS_CONTENTS_INLINE);
                ClearBatch batch(*functions, commands, extent);
                drawHistogram(batch, plot->bounds, surface_.histogram_);
                drawWindow(batch, *plot, surface_.low_, surface_.high_);
                functions->vkCmdEndRenderPass(commands);
            }
            surface_.frameReady();
        }

    private:
        Surface& surface_;
    };

    std::optional<PlotGeometry> plotGeometry() const {
        const QSize extent = swapChainImageSize();
        if (extent.isEmpty() || size().isEmpty()) return std::nullopt;
        return PlotGeometry(extent, size());
    }

    void endDrag() {
        if (draggedMinimum_) {
            draggedMinimum_.reset();
            setMouseGrabEnabled(false);
        }
    }

    Histogram histogram_{};
    double low_ = 0.0;
    double high_ = 1.0;
    OnDrag onDrag_;
    std::optional<bool> draggedMinimum_;
};

GrayHistogramPlot::GrayHistogramPlot(QVulkanInstance* instance, QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("grayHistogramPlot"));
    if (!instance || !instance->isValid()) {
        hide();
        return;
    }
    m_surface = new Surface(instance);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(QWidget::createWindowContainer(m_surface, this));
}

GrayHistogramPlot::~GrayHistogramPlot() = default;

void GrayHistogramPlot::setHistogram(const Histogram& histogram) {
    if (m_surface) m_surface->setHistogram(histogram);
}

void GrayHistogramPlot::setWindowPositions(double low01, double high01) {
    if (m_surface) m_surface->setWindowPositions(low01, high01);
}

void GrayHistogramPlot::setOnDrag(OnDrag callback) {
    if (m_surface) m_surface->setOnDrag(std::move(callback));
}

} // namespace vg::ui
