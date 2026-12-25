#pragma once

#include "FluentControlsStyle.h"

#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QSize>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <functional>

namespace vg::ui {

// A single horizontal track carrying two draggable handles (lower/upper bound).
// Header-only and signal-free so it needs neither a .cpp nor a moc entry; the
// owner observes changes through the onChanged callback. Values are expressed in
// the [minimum, maximum] domain configured with setRange().
class RangeSlider final : public QWidget {
public:
    explicit RangeSlider(QWidget* parent = nullptr) : QWidget(parent) {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setMinimumSize(120, 26);
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
        updateTooltip();
    }

    // Called with (low, high) whenever either bound changes.
    std::function<void(double, double)> onChanged;

    void setRange(double minimum, double maximum) {
        if (!(std::isfinite(minimum) && std::isfinite(maximum)))
            return;
        if (maximum <= minimum)
            maximum = minimum + 1.0;
        minimum_ = minimum;
        maximum_ = maximum;
        low_ = std::clamp(low_, minimum_, maximum_);
        high_ = std::clamp(high_, minimum_, maximum_);
        if (high_ < low_)
            std::swap(low_, high_);
        update();
        updateTooltip();
    }

    void setValues(double low, double high) {
        low_ = std::clamp(low, minimum_, maximum_);
        high_ = std::clamp(high, minimum_, maximum_);
        if (high_ < low_)
            std::swap(low_, high_);
        update();
        updateTooltip();
    }

    [[nodiscard]] double low() const noexcept { return low_; }
    [[nodiscard]] double high() const noexcept { return high_; }

    QSize sizeHint() const override { return {160, 26}; }

protected:
    void paintEvent(QPaintEvent*) override {
        if (width() < 2 * handleRadius_ + 8)
            return;
        const auto theme = fluent_detail::currentTheme(*qApp);
        const QColor groove = theme.dark ? QColor(QString::fromLatin1(theme.neutral.stroke))
                                         : QColor(QString::fromLatin1(theme.neutral.controlStroke));
        const QColor accent(theme.accent);
        const QColor handleFill = theme.dark ? QColor(QStringLiteral("#f2f2f2"))
                                             : QColor(QStringLiteral("#ffffff"));
        const QColor labelColor = QColor(QString::fromLatin1(theme.neutral.secondary));

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const double trackY = height() - 10.0;
        const double left = handleRadius_ + 1.0;
        const double right = width() - handleRadius_ - 1.0;
        const double lowX = xForValue(low_, left, right);
        const double highX = xForValue(high_, left, right);

        painter.setPen(Qt::NoPen);
        painter.setBrush(groove);
        painter.drawRoundedRect(QRectF(left, trackY - 2.0, right - left, 4.0), 2.0, 2.0);
        painter.setBrush(accent);
        painter.drawRoundedRect(QRectF(lowX, trackY - 2.0, std::max(0.0, highX - lowX), 4.0), 2.0, 2.0);

        const auto drawHandle = [&](double x, bool highlighted) {
            const double radius = highlighted ? handleRadius_ + 1.0 : handleRadius_;
            painter.setBrush(handleFill);
            painter.setPen(QPen(accent, highlighted ? 2.4 : 2.0));
            painter.drawEllipse(QPointF(x, trackY), radius, radius);
        };
        drawHandle(lowX, dragging_ && active_ == 0);
        drawHandle(highX, dragging_ && active_ == 1);

        // Small percentage labels above each handle stay legible on both themes.
        painter.setPen(labelColor);
        QFont font = painter.font();
        font.setPointSizeF(7.5);
        painter.setFont(font);
        const auto label = [&](double x, double value) {
            const QString text = QString::number(qRound(normalized(value) * 100.0)) + QLatin1Char('%');
            const double textWidth = painter.fontMetrics().horizontalAdvance(text);
            const double clampedX = std::clamp(x, textWidth * 0.5, width() - textWidth * 0.5);
            painter.drawText(QRectF(clampedX - textWidth * 0.5, 0.0, textWidth, height() - 16.0),
                             Qt::AlignCenter, text);
        };
        label(lowX, low_);
        label(highX, high_);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton) {
            QWidget::mousePressEvent(event);
            return;
        }
        const double x = event->position().x();
        const double left = handleRadius_ + 1.0;
        const double right = width() - handleRadius_ - 1.0;
        const double lowX = xForValue(low_, left, right);
        const double highX = xForValue(high_, left, right);
        // Grab whichever handle is nearer the press; clicking the empty track
        // drags that handle to the pointer, which is the usual range behaviour.
        active_ = std::abs(x - lowX) <= std::abs(x - highX) ? 0 : 1;
        dragging_ = true;
        setFocus(Qt::MouseFocusReason);
        setHandle(active_, valueForX(x, left, right), true);
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (dragging_ && active_ >= 0) {
            const double left = handleRadius_ + 1.0;
            const double right = width() - handleRadius_ - 1.0;
            setHandle(active_, valueForX(event->position().x(), left, right), true);
            event->accept();
            return;
        }
        QWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && dragging_) {
            dragging_ = false;
            update();
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void keyPressEvent(QKeyEvent* event) override {
        const int handle = active_ >= 0 ? active_ : 1;
        const double step = (maximum_ - minimum_) / 100.0;
        if (event->key() == Qt::Key_Left) {
            active_ = handle;
            setHandle(handle, (handle == 0 ? low_ : high_) - step, true);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Right) {
            active_ = handle;
            setHandle(handle, (handle == 0 ? low_ : high_) + step, true);
            event->accept();
            return;
        }
        QWidget::keyPressEvent(event);
    }

private:
    [[nodiscard]] double normalized(double value) const noexcept {
        return maximum_ > minimum_ ? (value - minimum_) / (maximum_ - minimum_) : 0.0;
    }
    [[nodiscard]] double xForValue(double value, double left, double right) const noexcept {
        return left + normalized(value) * (right - left);
    }
    [[nodiscard]] double valueForX(double x, double left, double right) const noexcept {
        if (right <= left)
            return minimum_;
        const double fraction = std::clamp((x - left) / (right - left), 0.0, 1.0);
        return minimum_ + fraction * (maximum_ - minimum_);
    }

    void setHandle(int handle, double value, bool notify) {
        const double gap = (maximum_ - minimum_) * 0.001;
        if (handle == 0)
            low_ = std::clamp(value, minimum_, std::max(minimum_, high_ - gap));
        else
            high_ = std::clamp(value, std::min(maximum_, low_ + gap), maximum_);
        update();
        updateTooltip();
        if (notify && onChanged)
            onChanged(low_, high_);
    }

    void updateTooltip() {
        setToolTip(QStringLiteral("3D 灰度范围：下限 %1%，上限 %2%\n拖动两个手柄调整灰度窗口，增强 3D 对比")
            .arg(qRound(normalized(low_) * 100.0)).arg(qRound(normalized(high_) * 100.0)));
    }

    static constexpr double handleRadius_ = 6.0;
    double minimum_ = 0.0;
    double maximum_ = 1.0;
    double low_ = 0.0;
    double high_ = 1.0;
    int active_ = -1;
    bool dragging_ = false;
};

} // namespace vg::ui
