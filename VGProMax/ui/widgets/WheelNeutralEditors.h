#pragma once

#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QSlider>
#include <QPainter>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QStyleOptionComboBox>
#include <QWheelEvent>

#include "FluentControlsStyle.h"

namespace vg::ui {

// Only use for application parameter editors, not sliders or other navigation
// controls. Ignoring the wheel lets Qt deliver it to a parent scroll area.
// A combo's opened popup is a separate item view and keeps its normal scrolling.
template <typename Base>
class WheelNeutralEditor : public Base {
public:
    explicit WheelNeutralEditor(QWidget* parent = nullptr) : Base(parent) {
        this->setFocusPolicy(Qt::StrongFocus); // Click and Tab, but not wheel focus.
    }

protected:
    void wheelEvent(QWheelEvent* event) override { event->ignore(); }
};

inline void setInputInvalid(QWidget& editor, bool invalid) {
    if (editor.property("vgInputInvalid").toBool() == invalid) return;
    editor.setProperty("vgInputInvalid", invalid);
    editor.style()->unpolish(&editor);
    editor.style()->polish(&editor);
    editor.update();
}

// Keep the normal Qt numeric range, precision, stepping and value interface.
// The line edit may temporarily contain no value or an invalid draft, while
// value() remains the last valid number. Forms must validate before using it.
template <typename Base>
class ParameterNumberEditor final : public WheelNeutralEditor<Base> {
public:
    explicit ParameterNumberEditor(QWidget* parent = nullptr) : WheelNeutralEditor<Base>(parent) {
        // Remove the mouse steppers without changing Qt's keyboard stepping.
        this->setButtonSymbols(QAbstractSpinBox::NoButtons);
        QObject::connect(this->lineEdit(), &QLineEdit::textChanged, this, [this] { draftEdited_ = true; });
        QObject::connect(this->lineEdit(), &QLineEdit::textEdited, this, [this] {
            if (this->hasAcceptableInput()) setInputInvalid(*this, false);
        });
    }

    void setDraftText(const QString& text) { draftEdited_ = true; this->lineEdit()->setText(text); }
    auto enteredValue() const { return this->valueFromText(this->lineEdit()->text()); } // after hasAcceptableInput()

protected:
    QValidator::State validate(QString& input, int& pos) const override {
        if (input.trimmed().isEmpty()) return QValidator::Intermediate;
        auto copy = input;
        int cursor = pos;
        // Do not let the line edit reject only the last character of an
        // out-of-range number (e.g. 100001 -> 10000). Reject the entire draft at submit.
        return Base::validate(copy, cursor) == QValidator::Acceptable
            ? QValidator::Acceptable : QValidator::Intermediate;
    }

    void fixup(QString&) const override {} // No automatic correction of an incomplete draft.

    void keyPressEvent(QKeyEvent* event) override {
        if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) && !this->hasAcceptableInput()) {
            event->ignore(); // Let a dialog's default button validate and focus the field.
            return;
        }
        Base::keyPressEvent(event);
    }

    void focusOutEvent(QFocusEvent* event) override { preserveDraft([&] { Base::focusOutEvent(event); }); }
    void showEvent(QShowEvent* event) override { preserveDraft([&] { Base::showEvent(event); }); }
    void hideEvent(QHideEvent* event) override { preserveDraft([&] { Base::hideEvent(event); }); }
    void changeEvent(QEvent* event) override {
        if (event->type() == QEvent::ActivationChange || event->type() == QEvent::LocaleChange)
            preserveDraft([&] { Base::changeEvent(event); });
        else
            Base::changeEvent(event);
    }

private:
    template <typename HandleEvent>
    void preserveDraft(HandleEvent handle) {
        // Qt may leave a never-edited minimum/default (e.g. 0) visually empty
        // until the widget is first shown. Only an actual draft stays empty.
        if (!draftEdited_ || this->hasAcceptableInput()) {
            handle();
            return;
        }
        auto* edit = this->lineEdit();
        const auto text = edit->text();
        const int cursor = edit->cursorPosition();
        const int selected = edit->selectionLength();
        const int start = edit->selectionStart();
        const QSignalBlocker block(this);
        handle(); // Keep Qt focus/visibility behavior, but not its replacement text.
        if (edit->text() != text) {
            edit->setText(text);
            if (start >= 0 && selected) edit->setSelection(start, selected);
            else edit->setCursorPosition(cursor);
        }
    }

    bool draftEdited_ = false;
};

using ParameterSpinBox = ParameterNumberEditor<QSpinBox>;
using ParameterDoubleSpinBox = ParameterNumberEditor<QDoubleSpinBox>;

class ParameterComboBox final : public WheelNeutralEditor<QComboBox> {
public:
    explicit ParameterComboBox(QWidget* parent = nullptr) : WheelNeutralEditor<QComboBox>(parent) {}

protected:
    void paintEvent(QPaintEvent* event) override {
        WheelNeutralEditor<QComboBox>::paintEvent(event);

        QStyleOptionComboBox option;
        initStyleOption(&option);
        const auto arrow = style()->subControlRect(QStyle::CC_ComboBox, &option,
                                                   QStyle::SC_ComboBoxArrow, this);
        if (arrow.isEmpty()) return;

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto theme = fluent_detail::currentTheme(*qApp);
        QColor color(fluent_detail::color(theme.neutral.text).toString());
        color.setAlpha(isEnabled() ? 220 : 130);
        painter.setPen(QPen(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const auto center = arrow.center();
        painter.drawLine(QPointF(center.x() - 3.5, center.y() - 1.5),
                         QPointF(center.x(), center.y() + 2.0));
        painter.drawLine(QPointF(center.x(), center.y() + 2.0),
                         QPointF(center.x() + 3.5, center.y() - 1.5));
    }
};

class NoWheelSlider final : public QSlider {
public:
    explicit NoWheelSlider(QWidget* parent = nullptr) : QSlider(Qt::Horizontal, parent) {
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

inline QString numberInputError(QAbstractSpinBox& editor) {
    const bool invalid = editor.isEnabled() && !editor.hasAcceptableInput();
    setInputInvalid(editor, invalid);
    if (!invalid) return {};
    const auto field = editor.accessibleName();
    return editor.text().trimmed().isEmpty()
        ? QStringLiteral("请填写「%1」。").arg(field)
        : QStringLiteral("「%1」的数值格式、精度或范围不正确。请检查输入。").arg(field);
}

inline QLabel* inputUnitLabel(const QString& unit, QWidget* parent = nullptr) {
    auto* label = new QLabel(unit, parent);
    label->setProperty("vgInputUnit", true);
    return label;
}

inline QWidget* withInputUnit(QWidget* editor, const QString& unit) {
    if (unit.isEmpty()) return editor;
    auto* row = new QWidget(editor->parentWidget());
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    layout->addWidget(editor, 1);
    layout->addWidget(inputUnitLabel(unit, row));
    row->setFocusProxy(editor);
    return row;
}

inline void addNumberRow(QFormLayout& form, const QString& caption, QAbstractSpinBox* editor, const QString& unit) {
    auto* label = new QLabel(caption);
    label->setBuddy(editor);
    editor->setAccessibleName(unit.isEmpty() ? caption : QStringLiteral("%1（%2）").arg(caption, unit));
    form.addRow(label, withInputUnit(editor, unit));
}

} // namespace vg::ui
