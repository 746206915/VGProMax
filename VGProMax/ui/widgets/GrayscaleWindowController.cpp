#include "GrayscaleWindowController.h"

#include "GrayscaleWindowPanel.h"
#include "../mpr/MprCanvas.h"
#include "../projection/ProjectionPreviewPage.h"

#include <QLabel>
#include <QTabWidget>

#include <cmath>
#include <functional>
#include <span>
#include <utility>

namespace vg::ui {

GrayscaleWindowController::GrayscaleWindowController(GrayscaleWindowPanel& panel, QLabel& source, QTabWidget& tabs,
                                                     const std::array<MprCanvas*, 3>& mprCanvases,
                                                     ProjectionPreviewPage& projectionPage)
    : panel_(panel), source_(source), tabs_(tabs), mprCanvases_(mprCanvases), projectionPage_(projectionPage) {
    panel_.setOnManualChanged(std::bind_front(&GrayscaleWindowController::changeEndpoints, this));
    connect(&tabs_, &QTabWidget::currentChanged, this, &GrayscaleWindowController::refreshPanel);
    refreshPanel();
}

GrayscaleWindowController::~GrayscaleWindowController() {
    stopEditing();
}

void GrayscaleWindowController::installMprHistogram(gray_sampling::Histogram histogram, QString scope) {
    installHistogram(mpr_, std::move(histogram), std::move(scope));
}

void GrayscaleWindowController::installProjectionHistogram(const app::AppProjectionInput& projection) {
    const auto range = projection.mappedRange();
    installHistogram(projection_, gray_sampling::sampleHistogram(projection.type(),
                     std::array{std::as_bytes(projection.bytes())}, range),
                     range ? QStringLiteral("投影专用：原始投影栈分段抽样，范围取自导入时的全栈统计")
                           : QStringLiteral("投影专用：原始投影栈分段抽样，范围取自样本"));
}

void GrayscaleWindowController::clearProjectionHistogram() {
    projection_ = WindowState{};
    if (showingProjection()) refreshPanel();
}

void GrayscaleWindowController::resetMprWindow() {
    mpr_.resetEndpoints();
    applyEndpoints(mpr_);
    if (mpr_.histogram.finiteSamples && !showingProjection()) panel_.setManualEndpoints(mpr_.low, mpr_.high);
}

std::array<double, 2> GrayscaleWindowController::mprWindowEndpoints() const noexcept {
    return {mpr_.low, mpr_.high};
}

void GrayscaleWindowController::setMprWindowEndpoints(std::array<double, 2> endpoints) {
    if (!std::isfinite(endpoints[0]) || !std::isfinite(endpoints[1]) || endpoints[0] >= endpoints[1]) return;
    if (mpr_.histogram.finiteSamples) {
        endpoints[0] = std::clamp(endpoints[0], mpr_.histogram.domainMin, mpr_.histogram.domainMax);
        endpoints[1] = std::clamp(endpoints[1], mpr_.histogram.domainMin, mpr_.histogram.domainMax);
        if (endpoints[0] >= endpoints[1]) return;
    }
    mpr_.low = endpoints[0];
    mpr_.high = endpoints[1];
    applyEndpoints(mpr_);
    if (mpr_.histogram.finiteSamples && !showingProjection()) panel_.setManualEndpoints(mpr_.low, mpr_.high);
}

void GrayscaleWindowController::stopEditing() {
    panel_.setOnManualChanged({});
}

void GrayscaleWindowController::WindowState::resetEndpoints() {
    low = histogram.domainMin;
    high = histogram.domainMax;
}

bool GrayscaleWindowController::showingProjection() const {
    return tabs_.currentWidget() == &projectionPage_;
}

void GrayscaleWindowController::installHistogram(WindowState& state, gray_sampling::Histogram histogram, QString scope) {
    state.histogram = std::move(histogram);
    state.sampleScope = std::move(scope);
    state.resetEndpoints();
    if (&state == &(showingProjection() ? projection_ : mpr_)) refreshPanel();
    else applyEndpoints(state);
}

void GrayscaleWindowController::applyEndpoints(const WindowState& state) {
    if (state.sampleScope.isEmpty()) return;
    const auto low = static_cast<float>(state.low);
    const auto high = static_cast<float>(state.high);
    if (&state == &projection_) {
        projectionPage_.canvas().setWindowEndpoints(low, high);
        return;
    }
    for (auto* canvas : mprCanvases_) canvas->setWindowEndpoints(low, high);
}

void GrayscaleWindowController::refreshPanel() {
    const bool isProjection = showingProjection();
    const auto& state = isProjection ? projection_ : mpr_;
    applyEndpoints(state);
    const auto& histogram = state.histogram;
    QString description = state.sampleScope;
    if (description.isEmpty()) {
        description = isProjection ? QStringLiteral("未加载投影") : QStringLiteral("未加载体数据");
    } else if (!histogram.finiteSamples) {
        description += QStringLiteral(" · 未采到有限灰度值");
    } else {
        description += QStringLiteral(" · %1 个有限样本 · 原值范围 [%2, %3]").arg(histogram.finiteSamples)
            .arg(histogram.rawRange->first, 0, 'g', 10).arg(histogram.rawRange->second, 0, 'g', 10);
    }
    source_.setText(description);
    source_.setVisible(!state.sampleScope.isEmpty());
    panel_.setToolTip(description + QStringLiteral("\n换层、换帧或切换页面保留上下限；更换数据只重置对应组。"));
    const bool available = histogram.finiteSamples != 0;
    if (available) {
        panel_.setManualHistogram(histogram.bins, histogram.domainMin, histogram.domainMax, histogram.integral);
        panel_.setManualEndpoints(state.low, state.high);
    }
    panel_.setEnabled(available);
    panel_.setVisible(available);
}

void GrayscaleWindowController::changeEndpoints(double low, double high) {
    auto& state = showingProjection() ? projection_ : mpr_;
    if (!state.histogram.finiteSamples || !std::isfinite(low) || !std::isfinite(high) || low >= high ||
        low < state.histogram.domainMin || high > state.histogram.domainMax) return;
    state.low = low;
    state.high = high;
    applyEndpoints(state);
}

} // namespace vg::ui
