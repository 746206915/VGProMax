#pragma once

#include "GrayHistogramPlot.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSlider>
#include <QVBoxLayout>
#include <QVulkanInstance>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <utility>

namespace vg::ui {

class NoWheelLineEdit final : public QLineEdit {
public:
    explicit NoWheelLineEdit(QWidget* parent = nullptr) : QLineEdit(parent) { setFocusPolicy(Qt::StrongFocus); }

protected:
    void wheelEvent(QWheelEvent* event) override { event->ignore(); }
};

class NoWheelSlider final : public QSlider {
public:
    explicit NoWheelSlider(QWidget* parent = nullptr)
        : QSlider(Qt::Horizontal, parent) {
        setFocusPolicy(Qt::StrongFocus);
        setStyleSheet(QStringLiteral(
            "QSlider::groove:horizontal { height: 4px; border-radius: 2px; background: palette(mid); }"
            "QSlider::sub-page:horizontal { border-radius: 2px; background: palette(highlight); }"
            "QSlider::handle:horizontal { width: 12px; margin: -5px 0; border: 1px solid palette(mid);"
            " border-radius: 7px; background: palette(base); }"
            "QSlider::handle:horizontal:focus, QSlider::handle:horizontal:hover { border-color: palette(highlight); }"));
    }

protected:
    void wheelEvent(QWheelEvent* event) override { event->ignore(); }
};

class GrayscaleWindowPanel final : public QFrame {
public:
    struct Values {
        float center = 0.0f;
        float width = 1.0f;
        bool operator==(const Values&) const = default;
    };

    using OnManualChanged = std::function<void(double low, double high)>;

    explicit GrayscaleWindowPanel(QVulkanInstance* instance, QWidget* parent = nullptr)
        : QFrame(parent) {
        setObjectName(QStringLiteral("grayscaleWindowPanel"));
        setAccessibleName(QStringLiteral("灰度窗宽窗位"));
        setProperty("vgFluentForm", true);
        setProperty("vgFluentRole", QStringLiteral("card"));

        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(12, 9, 12, 10);
        layout->setSpacing(6);

        auto* heading = new QLabel(QStringLiteral("灰度调窗"), this);
        heading->setProperty("vgFluentRole", QStringLiteral("section"));
        layout->addWidget(heading);

        plot_ = new GrayHistogramPlot(instance, this);
        plot_->setMinimumHeight(120);
        layout->addWidget(plot_, 1);

        auto* minRow = new QHBoxLayout;
        auto* minLabel = new QLabel(QStringLiteral("下限"), this);
        grayMinSlider_ = new NoWheelSlider(this);
        grayMinSlider_->setObjectName(QStringLiteral("grayMinSlider"));
        grayMinSlider_->setAccessibleName(QStringLiteral("灰度下限滑块"));
        grayMinSlider_->setRange(0, sliderSteps_);
        grayMinEdit_ = new NoWheelLineEdit(this);
        grayMinEdit_->setObjectName(QStringLiteral("grayMinEdit"));
        grayMinEdit_->setAccessibleName(QStringLiteral("灰度下限输入"));
        minLabel->setBuddy(grayMinEdit_);
        minRow->addWidget(minLabel);
        minRow->addWidget(grayMinSlider_, 1);
        minRow->addWidget(grayMinEdit_);
        layout->addLayout(minRow);

        auto* maxRow = new QHBoxLayout;
        auto* maxLabel = new QLabel(QStringLiteral("上限"), this);
        grayMaxSlider_ = new NoWheelSlider(this);
        grayMaxSlider_->setObjectName(QStringLiteral("grayMaxSlider"));
        grayMaxSlider_->setAccessibleName(QStringLiteral("灰度上限滑块"));
        grayMaxSlider_->setRange(0, sliderSteps_);
        grayMaxEdit_ = new NoWheelLineEdit(this);
        grayMaxEdit_->setObjectName(QStringLiteral("grayMaxEdit"));
        grayMaxEdit_->setAccessibleName(QStringLiteral("灰度上限输入"));
        maxLabel->setBuddy(grayMaxEdit_);
        maxRow->addWidget(maxLabel);
        maxRow->addWidget(grayMaxSlider_, 1);
        maxRow->addWidget(grayMaxEdit_);
        layout->addLayout(maxRow);

        error_ = new QLabel(this);
        error_->setObjectName(QStringLiteral("grayscaleWindowError"));
        error_->setProperty("vgFluentRole", QStringLiteral("caption"));
        error_->setProperty("vgInputInvalid", true);
        error_->setWordWrap(true);
        error_->hide();
        layout->addWidget(error_);

        plot_->setOnDrag([this](bool isMinimum, double normalizedX) {
            applyPosition(isMinimum, normalizedX);
        });
        connect(grayMinSlider_, &QSlider::valueChanged, this, [this](int value) {
            applyPosition(true, static_cast<double>(value) / sliderSteps_);
        });
        connect(grayMaxSlider_, &QSlider::valueChanged, this, [this](int value) {
            applyPosition(false, static_cast<double>(value) / sliderSteps_);
        });
        connect(grayMinEdit_, &QLineEdit::editingFinished, this, [this] { commitEditor(grayMinEdit_); });
        connect(grayMaxEdit_, &QLineEdit::editingFinished, this, [this] { commitEditor(grayMaxEdit_); });

        setControlsEnabled(false);
    }

    void setOnManualChanged(OnManualChanged callback) {
        onChanged_ = std::move(callback);
    }

    void setManualHistogram(const std::array<std::uint64_t, 256>& histogram,
                            double domainMin, double domainMax, bool integral) {
        if (!std::isfinite(domainMin) || !std::isfinite(domainMax) || domainMax <= domainMin ||
            domainMin < -floatMax_ || domainMax > floatMax_ ||
            std::none_of(histogram.begin(), histogram.end(), [](auto count) { return count != 0; })) return;

        double first = integral ? std::ceil(domainMin) : static_cast<float>(domainMin);
        double last = integral ? std::floor(domainMax) : static_cast<float>(domainMax);
        if (first < domainMin) first = adjacent(first, true, integral);
        if (last > domainMax) last = adjacent(last, false, integral);
        if (first >= last) return;

        const QScopedValueRollback guard(suppress_, true);
        plot_->setHistogram(histogram);
        if (hasHistogram_ && first == domainMin_ && last == domainMax_ && integral == integral_) return;
        domainMin_ = first;
        domainMax_ = last;
        integral_ = integral;
        if (!hasHistogram_) {
            hasHistogram_ = true;
            low_ = first;
            high_ = last;
            setControlsEnabled(true);
        }
        fitPair(low_, high_);
        error_->hide();
        syncControls();
    }

    void setManualEndpoints(double low, double high) {
        if (!hasHistogram_ || !std::isfinite(low) || !std::isfinite(high) || low >= high) return;
        const auto previous = std::pair{low_, high_};
        fitPair(low, high);
        if (previous == std::pair{low_, high_}) return;
        error_->hide();
        syncControls();
    }

    double lowEndpoint() const { return low_; }
    double highEndpoint() const { return high_; }

    Values values() const {
        return Values{
            static_cast<float>((low_ + high_) / 2.0),
            static_cast<float>(std::min(floatMax_, high_ - low_))
        };
    }

private:
    static constexpr int sliderSteps_ = 100000;
    static constexpr double floatMax_ = std::numeric_limits<float>::max();

    void setControlsEnabled(bool enabled) {
        plot_->setEnabled(enabled);
        grayMinSlider_->setEnabled(enabled);
        grayMaxSlider_->setEnabled(enabled);
        grayMinEdit_->setEnabled(enabled);
        grayMaxEdit_->setEnabled(enabled);
    }

    static double adjacent(double value, bool up, bool integral) {
        const float toward = up ? std::numeric_limits<float>::infinity() : -std::numeric_limits<float>::infinity();
        if (!integral) return std::nextafter(static_cast<float>(value), toward);
        const double stepped = value + (up ? 1.0 : -1.0);
        return stepped != value ? stepped : std::nextafter(value, static_cast<double>(toward));
    }

    double quantize(double value) const {
        value = std::clamp(value, domainMin_, domainMax_);
        return integral_ ? std::round(value) : static_cast<float>(value);
    }

    void fitPair(double low, double high) {
        low_ = quantize(low);
        high_ = quantize(high);
        if (low_ == high_) {
            if (low_ < domainMax_) high_ = adjacent(low_, true, integral_);
            else low_ = adjacent(high_, false, integral_);
        }
    }

    double normalized(double value) const {
        const double range = domainMax_ - domainMin_;
        return range > 0.0 ? (value - domainMin_) / range : 0.0;
    }

    void applyPosition(bool isMinimum, double position) {
        if (suppress_ || !hasHistogram_ || !std::isfinite(position)) return;
        applyEndpoint(isMinimum, std::lerp(domainMin_, domainMax_, std::clamp(position, 0.0, 1.0)));
    }

    void applyEndpoint(bool isMinimum, double value) {
        double& endpoint = isMinimum ? low_ : high_;
        const double previous = endpoint;
        endpoint = isMinimum ? std::min(quantize(value), adjacent(high_, false, integral_))
                             : std::max(quantize(value), adjacent(low_, true, integral_));
        error_->hide();
        syncControls();
        if (endpoint != previous && onChanged_) onChanged_(low_, high_);
    }

    void commitEditor(NoWheelLineEdit* editor) {
        if (suppress_ || !hasHistogram_) return;
        bool ok = false;
        const double value = numberLocale().toDouble(editor->text(), &ok);
        if (!ok || !std::isfinite(value) || (!integral_ && !roundsToFiniteFloat(value))) {
            const QSignalBlocker blocker(editor);
            editor->setText(formatValue(editor == grayMinEdit_ ? low_ : high_));
            error_->setText(QStringLiteral("未更改灰度范围：请输入有效数值。"));
            error_->show();
            return;
        }
        applyEndpoint(editor == grayMinEdit_, value);
    }

    static bool roundsToFiniteFloat(double value) {
        const double magnitude = std::abs(value);
        const double overflowAt = floatMax_ + (floatMax_ - adjacent(floatMax_, false, false)) / 2;
        return magnitude < overflowAt && (magnitude == 0 || magnitude > std::numeric_limits<float>::denorm_min() / 2.0);
    }

    void syncControls() {
        const QScopedValueRollback guard(suppress_, true);
        const QSignalBlocker minSliderBlocker(grayMinSlider_);
        const QSignalBlocker maxSliderBlocker(grayMaxSlider_);
        const QSignalBlocker minEditBlocker(grayMinEdit_);
        const QSignalBlocker maxEditBlocker(grayMaxEdit_);

        grayMinSlider_->setValue(static_cast<int>(std::round(normalized(low_) * sliderSteps_)));
        grayMaxSlider_->setValue(static_cast<int>(std::round(normalized(high_) * sliderSteps_)));
        grayMinEdit_->setText(formatValue(low_));
        grayMaxEdit_->setText(formatValue(high_));
        plot_->setWindowPositions(normalized(low_), normalized(high_));
    }

    QLocale numberLocale() const {
        auto numbers = locale();
        numbers.setNumberOptions(numbers.numberOptions() | QLocale::OmitGroupSeparator | QLocale::RejectGroupSeparator);
        return numbers;
    }

    QString formatValue(double value) const {
        if (integral_) return numberLocale().toString(value, 'f', 0);
        const int digits = std::abs(value) == floatMax_ ? std::numeric_limits<double>::max_digits10
                                                       : std::numeric_limits<float>::max_digits10;
        return numberLocale().toString(value, 'g', digits);
    }

    void changeEvent(QEvent* event) override {
        QFrame::changeEvent(event);
        if (event->type() == QEvent::LocaleChange && hasHistogram_) syncControls();
    }

    GrayHistogramPlot* plot_ = nullptr;
    NoWheelSlider* grayMinSlider_ = nullptr;
    NoWheelSlider* grayMaxSlider_ = nullptr;
    NoWheelLineEdit* grayMinEdit_ = nullptr;
    NoWheelLineEdit* grayMaxEdit_ = nullptr;
    QLabel* error_ = nullptr;

    OnManualChanged onChanged_;
    bool hasHistogram_ = false;
    double domainMin_ = 0.0;
    double domainMax_ = 1.0;
    double low_ = 0.0;
    double high_ = 1.0;
    bool integral_ = false;
    bool suppress_ = false;
};

} // namespace vg::ui
