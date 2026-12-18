#include "../../ui/widgets/GrayscaleWindowPanel.h"
#include "../../ui/widgets/FluentControlsStyle.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QtTest/QTest>

#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using Panel = vg::ui::GrayscaleWindowPanel;
using Histogram = std::array<std::uint64_t, 256>;
using Endpoints = std::pair<double, double>;
using Limits = std::numeric_limits<float>;

#define CHECK(...) do { if (!(__VA_ARGS__)) throw std::runtime_error( \
    std::string(__func__) + ":" + std::to_string(__LINE__) + ": " + #__VA_ARGS__); } while (false)
}

#ifdef VG_TEST_RECORDING_PLOT
namespace {
struct PlotProbe {
    Histogram bins{};
    Endpoints positions{};
    std::function<void(bool, double)> drag;
    bool echoNextWrite = false;

    void echo() {
        if (std::exchange(echoNextWrite, false)) drag(true, 0.9);
    }
} probe;
}

namespace vg::ui {
GrayHistogramPlot::GrayHistogramPlot(QVulkanInstance*, QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("grayHistogramPlot"));
}
GrayHistogramPlot::~GrayHistogramPlot() = default;
void GrayHistogramPlot::setHistogram(const Histogram& bins) { probe.bins = bins; probe.echo(); }
void GrayHistogramPlot::setWindowPositions(double low, double high) { probe.positions = {low, high}; probe.echo(); }
void GrayHistogramPlot::setOnDrag(std::function<void(bool, double)> callback) { probe.drag = std::move(callback); }
}
#endif

namespace {
void enterText(QLineEdit& edit, const QString& text) {
    edit.setFocus();
    edit.selectAll();
    QTest::keyClick(&edit, Qt::Key_Backspace);
    if (!text.isEmpty()) QTest::keyClicks(&edit, text);
}

void commit(QLineEdit& edit, const QString& text) {
    enterText(edit, text);
    QTest::keyClick(&edit, Qt::Key_Return);
}

void sendWheel(QWidget& target, QPoint pixelDelta, QPoint angleDelta) {
    const auto point = target.rect().center();
    QWheelEvent wheel(QPointF(point), QPointF(target.mapToGlobal(point)), pixelDelta, angleDelta,
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&target, &wheel);
    CHECK(!wheel.isAccepted());
}

struct Controls {
    Panel panel{nullptr};
    QLineEdit* low = panel.findChild<QLineEdit*>("grayMinEdit");
    QLineEdit* high = panel.findChild<QLineEdit*>("grayMaxEdit");
    QSlider* minSlider = panel.findChild<QSlider*>("grayMinSlider");
    QSlider* maxSlider = panel.findChild<QSlider*>("grayMaxSlider");
    vg::ui::GrayHistogramPlot* plot = panel.findChild<vg::ui::GrayHistogramPlot*>();
    QLabel* error = panel.findChild<QLabel*>("grayscaleWindowError");
    Histogram bins{};
    std::vector<Endpoints> notices;

    Controls() {
        CHECK(low && high && minSlider && maxSlider && plot && error);
        CHECK(plot->objectName() == "grayHistogramPlot");
        bins[17] = 42;
        panel.setLocale(QLocale::c());
        panel.show();
        QApplication::processEvents();
        panel.setOnManualChanged([this](double minimum, double maximum) {
            notices.emplace_back(minimum, maximum);
            panel.setManualEndpoints(minimum, maximum);
        });
    }

    Endpoints endpoints() const { return {panel.lowEndpoint(), panel.highEndpoint()}; }

    void synced(double minimum, double maximum, double first, double last, bool integral = false) const {
        CHECK(endpoints() == Endpoints(minimum, maximum));
        CHECK(minimum < maximum && panel.values().width > 0 && std::isfinite(panel.values().width));
        CHECK(panel.values().center == static_cast<float>((minimum + maximum) / 2));
        const double lowPosition = (minimum - first) / (last - first);
        const double highPosition = (maximum - first) / (last - first);
#ifdef VG_TEST_RECORDING_PLOT
        CHECK(probe.positions == Endpoints(lowPosition, highPosition));
#endif
        CHECK(minSlider->value() == qRound(lowPosition * minSlider->maximum()));
        CHECK(maxSlider->value() == qRound(highPosition * maxSlider->maximum()));
        bool ok = false;
        const auto locale = panel.locale();
        CHECK((integral ? locale.toDouble(low->text(), &ok) : locale.toFloat(low->text(), &ok)) == minimum && ok);
        CHECK((integral ? locale.toDouble(high->text(), &ok) : locale.toFloat(high->text(), &ok)) == maximum && ok);
    }
};

void testEmptyAndManualControls() {
    Controls form;
    CHECK(form.panel.objectName() == "grayscaleWindowPanel");
    CHECK(form.panel.findChildren<QAbstractSpinBox*>().isEmpty());
    CHECK(form.panel.findChildren<QComboBox*>().isEmpty());
    CHECK(form.panel.findChildren<QAbstractButton*>().isEmpty());
    CHECK(form.panel.findChildren<QLineEdit*>().size() == 2 && form.panel.findChildren<QSlider*>().size() == 2);
    CHECK(form.panel.property("vgFluentForm").toBool() && form.panel.property("vgFluentRole") == "card");
    CHECK(!form.low->isEnabled() && !form.high->isEnabled() && !form.plot->isEnabled());
    CHECK(!form.minSlider->isEnabled() && !form.maxSlider->isEnabled());
    CHECK(form.low->text().isEmpty() && form.high->text().isEmpty());
    form.panel.setManualHistogram({}, -100, 100, true);
    form.panel.setManualHistogram(form.bins, Limits::quiet_NaN(), 10, false);
    form.panel.setManualHistogram(form.bins, 2, 2, true);
    form.panel.setManualEndpoints(0.2, 0.8);
    CHECK(form.endpoints() == Endpoints(0, 1) && form.low->text().isEmpty() && form.notices.empty());
    form.panel.setManualHistogram(form.bins, 0, 100, true);
    CHECK(form.low->isEnabled() && form.high->isEnabled() && form.plot->isEnabled());
    CHECK(form.minSlider->isEnabled() && form.maxSlider->isEnabled());
    form.synced(0, 100, 0, 100, true);
    CHECK(form.notices.empty());
}

void testIntegralControls() {
    Controls form;
    form.panel.setManualHistogram(form.bins, 0, 100, true);
    const auto reset = [&] { form.panel.setManualEndpoints(19.75, 69.75); form.notices.clear(); };
    const auto changed = [&](double minimum, double maximum) {
        form.synced(minimum, maximum, 0, 100, true);
        CHECK(form.notices == std::vector<Endpoints>{{minimum, maximum}});
    };
    reset();
    form.synced(20, 70, 0, 100, true);
    commit(*form.low, "94.75");
    changed(69, 70);
    commit(*form.low, "70");
    changed(69, 70);
    reset();
    commit(*form.high, "-100");
    changed(20, 21);
    reset();
    commit(*form.low, "31.5");
    changed(32, 70);
    reset();
    form.minSlider->setSliderDown(true);
    form.minSlider->setSliderPosition(form.minSlider->maximum());
    form.minSlider->setSliderDown(false);
    changed(69, 70);
    reset();
    QTest::keyClick(form.maxSlider, Qt::Key_Home);
    changed(20, 21);
    reset();
    form.minSlider->setSliderPosition(23500);
    changed(24, 70);
    form.panel.setManualHistogram(form.bins, -30, 30, true);
    form.synced(24, 30, -30, 30, true);
    form.panel.setManualEndpoints(80, 90);
    form.synced(29, 30, -30, 30, true);
    form.panel.setManualEndpoints(-400, -35);
    form.synced(-30, -29, -30, 30, true);
    commit(*form.high, "-2.5");
    form.synced(-30, -3, -30, 30, true);
    const double largest = std::numeric_limits<std::uint32_t>::max();
    form.panel.setManualHistogram(form.bins, 0, largest, true);
    form.panel.setManualEndpoints(largest - 5, largest);
    commit(*form.low, "4294967295");
    form.synced(largest - 1, largest, 0, largest, true);
}

void testFloat32() {
    Controls form;
    const float largest = Limits::max();
    form.panel.setManualHistogram(form.bins, -largest, largest, false);
    form.synced(-largest, largest, -largest, largest);
    CHECK(form.panel.values().width == largest);
    commit(*form.low, "-3.40282347e38");
    commit(*form.high, "3.4028235e38");
    CHECK(form.notices.empty() && !form.error->isVisible());
    for (const float low : {-largest, -12345.6787f, -1.0f, -Limits::denorm_min(), 0.0f, Limits::denorm_min(),
                            Limits::min(), 1.0f, 12345.6787f, std::nextafter(largest, 0.0f)}) {
        const float high = std::nextafter(low, largest);
        form.panel.setManualEndpoints(low, high);
        form.synced(low, high, -largest, largest);
        CHECK(form.low->text() != form.high->text() && form.panel.values().width == high - low);
        commit(*form.low, form.low->text());
        commit(*form.high, form.high->text());
        form.synced(low, high, -largest, largest);
        CHECK(form.notices.empty() && !form.error->isVisible());
    }
    form.panel.setManualEndpoints(-2, 1);
    QTest::keyClick(form.minSlider, Qt::Key_End);
    form.synced(std::nextafter(1.0f, 0.0f), 1, -largest, largest);
    form.panel.setManualEndpoints(-1, 2);
    commit(*form.high, "-1000");
    form.synced(-1, std::nextafter(-1.0f, 0.0f), -largest, largest);
    form.panel.setManualEndpoints(0, 2);
    QTest::keyClick(form.maxSlider, Qt::Key_Home);
    form.synced(0, Limits::denorm_min(), -largest, largest);
    CHECK(form.notices.size() == 3);
}

void testInvalidAndDrafts() {
    Controls form;
    form.panel.setManualHistogram(form.bins, -10, 10, false);
    form.panel.setManualEndpoints(-1, 2);
    auto replacement = form.bins;
    replacement[9] = 17;
    form.panel.setManualHistogram(replacement, -Limits::infinity(), 8, false);
    form.panel.setManualHistogram(replacement, 4, 4, false);
    form.panel.setManualHistogram(replacement, 6, 5, false);
    form.panel.setManualHistogram(replacement, 5.1, 5.9, true);
    form.panel.setManualHistogram(replacement, 1.0, std::nextafter(1.0, 2.0), false);
    form.panel.setManualHistogram({}, 100, 200, true);
    form.panel.setManualEndpoints(Limits::quiet_NaN(), 6);
    form.panel.setManualEndpoints(3, Limits::infinity());
    form.panel.setManualEndpoints(5, 4);
    form.panel.setManualEndpoints(4, 4);
    CHECK(form.notices.empty());
    form.synced(-1, 2, -10, 10);
    enterText(*form.low, {});
    form.panel.setManualEndpoints(-1, 2);
    form.panel.setManualEndpoints(-1.0 + 1.e-9, 2.0 - 1.e-9);
    form.panel.setManualHistogram(replacement, -10, 10, false);
    QApplication::processEvents();
    CHECK(form.low->text().isEmpty());
    CHECK(form.endpoints() == Endpoints(-1, 2) && form.notices.empty());
    form.high->setFocus();
    form.synced(-1, 2, -10, 10);
    CHECK(form.error->isVisible());
    for (const auto* invalid : {"", "nan", "-inf", "1e80", "3.4028236e38", "1e-90", "-", "bad"}) {
        commit(*form.low, invalid);
        form.synced(-1, 2, -10, 10);
        CHECK(form.error->isVisible() && form.notices.empty());
    }
    commit(*form.high, "1.25");
    form.synced(-1, 1.25, -10, 10);
    CHECK(!form.error->isVisible() && form.notices.size() == 1);
}

void testWheelAndLocale() {
    Controls form;
    form.panel.setManualHistogram(form.bins, -10, 10, false);
    form.panel.setManualEndpoints(-1.25, 2.5);
    for (auto* widget : std::array<QWidget*, 4>{form.low, form.high, form.minSlider, form.maxSlider}) {
        CHECK(widget->focusPolicy() == Qt::StrongFocus);
        widget->setFocus();
        sendWheel(*widget, {}, {0, 120});
        sendWheel(*widget, {0, -20}, {});
    }
    QTest::keyClick(form.low, Qt::Key_Up);
    QTest::keyClick(form.high, Qt::Key_Down);
    form.synced(-1.25, 2.5, -10, 10);
    form.panel.setLocale(QLocale(QLocale::German, QLocale::Germany));
    CHECK(form.low->text() == "-1,25" && form.high->text() == "2,5" && form.notices.empty());
    commit(*form.low, "-0,125");
    QApplication::processEvents();
    form.synced(-0.125, 2.5, -10, 10);
    CHECK(form.notices == std::vector<Endpoints>{{-0.125, 2.5}});
}

#ifdef VG_TEST_RECORDING_PLOT
void testPlotBinding() {
    Controls form;
    CHECK(probe.drag);
    probe.drag(true, 0.5);
    CHECK(form.endpoints() == Endpoints(0, 1) && form.notices.empty());
    form.panel.setManualHistogram(form.bins, 0, 100, true);
    form.panel.setManualEndpoints(20, 70);
    auto replacement = form.bins;
    replacement[9] = 12;
    form.panel.setManualHistogram(replacement, 0, 0, false);
    CHECK(probe.bins == form.bins);
    probe.echoNextWrite = true;
    form.panel.setManualHistogram(replacement, 0, 100, true);
    CHECK(probe.bins == replacement && form.notices.empty());
    probe.drag(false, Limits::quiet_NaN());
    probe.drag(true, Limits::infinity());
    form.synced(20, 70, 0, 100, true);
    CHECK(form.notices.empty());
    probe.echoNextWrite = true;
    probe.drag(true, 0.235);
    probe.drag(true, 2);
    form.panel.setManualEndpoints(20, 70);
    probe.drag(false, -2);
    form.synced(20, 21, 0, 100, true);
    CHECK(form.notices == std::vector<Endpoints>{{24, 70}, {69, 70}, {20, 21}});
    form.panel.setManualHistogram(form.bins, -1.e30f, 3, false);
    form.panel.setManualEndpoints(0, 1);
    probe.drag(false, 1);
    form.synced(0, 3, -1.e30f, 3);
    probe.drag(true, 1);
    form.synced(std::nextafter(3.0f, 0.0f), 3, -1.e30f, 3);
    form.notices.clear();
    form.panel.setOnManualChanged([&](double low, double high) {
        form.notices.emplace_back(low, high);
        form.panel.setManualEndpoints(1, 2);
    });
    probe.drag(true, 0);
    form.synced(1, 2, -1.e30f, 3);
    CHECK(form.notices == std::vector<Endpoints>{{-1.e30f, 3}});
}
#endif
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    vg::ui::applyFluentControlsStyle(app);
    try {
        testEmptyAndManualControls();
        testIntegralControls();
        testFloat32();
        testInvalidAndDrafts();
        testWheelAndLocale();
#ifdef VG_TEST_RECORDING_PLOT
        testPlotBinding();
        std::cout << "PASS: recording plot double: bins, positions, drag callback and reentrancy (no Vulkan)\n";
#else
        std::cout << "PASS: 5 offscreen panel groups, production plot linked, no Vulkan instance or rendering\n";
#endif
    } catch (const std::exception& error) {
        std::cerr << "GrayscaleWindowTests: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
