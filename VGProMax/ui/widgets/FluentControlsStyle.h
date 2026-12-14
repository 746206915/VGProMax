#pragma once

#include <QAbstractSpinBox>
#include <QAbstractButton>
#include <QAccessibilityHints>
#include <QApplication>
#include <QColor>
#include <QComboBox>
#include <QDynamicPropertyChangeEvent>
#include <QEvent>
#include <QFileDialog>
#include <QFont>
#include <QFontDatabase>
#include <QHash>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMessageBox>
#include <QMenu>
#include <QObject>
#include <QPainter>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QStatusBar>
#include <QString>
#include <QStyleHints>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QVariant>
#include <QWidget>

namespace vg::ui {
namespace fluent_detail {

inline constexpr char scopeProperty[] = "vgFluentForm";
inline constexpr char unitProperty[] = "vgInputUnit";
inline constexpr char invalidProperty[] = "vgInputInvalid";
inline constexpr char primaryProperty[] = "vgPrimaryAction";
inline constexpr char roleProperty[] = "vgFluentRole";
inline constexpr char appearanceProperty[] = "vgAppearanceMode";
inline constexpr char statusProperty[] = "vgStatus";
inline constexpr char fontAwesomeIconProperty[] = "vgFontAwesomeIcon";
inline constexpr char compactFontAwesomeIconProperty[] = "vgCompactFontAwesomeIcon";

struct Neutrals {
    const char* canvas;
    const char* layer;
    const char* card;
    const char* control;
    const char* text;
    const char* secondary;
    const char* disabledText;
    const char* stroke;
    const char* controlStroke;
    const char* hover;
    const char* pressed;
    const char* disabledFill;
    const char* error;
};

// Material 3 surfaces with a cool blue-gray tint.
inline constexpr Neutrals materialDark{
    "#171b27", "#1e2230", "#252a38", "#292e3d", "#f2f3fa", "#b5bfd3", "#7e879b",
    "#394153", "#6a7488", "#343b4b", "#41495a", "#282d3a", "#ffb4ab"
};

inline constexpr Neutrals materialLight{
    "#f3f5fa", "#eaedf5", "#ffffff", "#ffffff", "#20283a", "#59657c", "#8c96aa",
    "#d8dfeb", "#9caac0", "#e8eef8", "#dae5f4", "#eef1f6", "#b3261e"
};

inline QLatin1StringView color(const char* value) { return QLatin1StringView(value); }

inline QColor blend(const QColor& from, const QColor& toward, double amount) {
    const auto channel = [amount](int a, int b) { return qRound(a + (b - a) * amount); };
    return QColor(channel(from.red(), toward.red()), channel(from.green(), toward.green()),
                  channel(from.blue(), toward.blue()));
}

struct Theme {
    const Neutrals& neutral;
    bool dark;
    QString accent;
    QString onAccent;
    QString accentHover;
    QString accentPressed;
    QString buttonForeground;
    QString primaryForeground;
    QString selected;
    QString selectedForeground;
    QString progressFill;
};

enum class AppearanceMode : int { System = 0, Light = 1, Dark = 2 };

inline bool systemPrefersDark(const QApplication& app) {
    switch (app.styleHints()->colorScheme()) {
    case Qt::ColorScheme::Dark: return true;
    case Qt::ColorScheme::Light: return false;
    case Qt::ColorScheme::Unknown: break;
    }
    return app.palette().color(QPalette::Window).lightness() < 128;
}

inline AppearanceMode appearanceMode(const QApplication& app) {
    const auto raw = app.property(appearanceProperty).toInt();
    if (raw == static_cast<int>(AppearanceMode::Light)) return AppearanceMode::Light;
    if (raw == static_cast<int>(AppearanceMode::Dark)) return AppearanceMode::Dark;
    return AppearanceMode::System;
}

inline bool prefersDark(const QApplication& app) {
    switch (appearanceMode(app)) {
    case AppearanceMode::Light: return false;
    case AppearanceMode::Dark: return true;
    case AppearanceMode::System: return systemPrefersDark(app);
    }
    return false;
}

inline Theme currentTheme(const QApplication& app) {
    const bool dark = prefersDark(app);
    const auto& n = dark ? materialDark : materialLight;
    const QColor accent(dark ? QStringLiteral("#69aaff") : QStringLiteral("#356db7"));
    const QColor toward(Qt::white);
    return {n, dark, accent.name(), dark ? QStringLiteral("#062f63") : QStringLiteral("#ffffff"),
            blend(accent, toward, 0.08).name(), blend(accent, toward, 0.16).name(),
            color(n.text), dark ? QStringLiteral("#ffffff") : QStringLiteral("#ffffff"),
            dark ? QStringLiteral("#183b65") : QStringLiteral("#dbe8fb"),
            dark ? QStringLiteral("#d6e7ff") : QStringLiteral("#18365e"), accent.name()};
}

inline QString fontAwesomeFontFamily() {
    static const QString family = [] {
        const int fontId = QFontDatabase::addApplicationFont(QStringLiteral(":/fontawesome/fa-solid-900.ttf"));
        const auto families = QFontDatabase::applicationFontFamilies(fontId);
        return families.isEmpty() ? QString() : families.front();
    }();
    return family;
}

inline char32_t fontAwesomeCodepoint(const QString& name) {
    static const QHash<QString, uint> codepoints{
        {QStringLiteral("folder-open"), 0xf07c}, {QStringLiteral("file-image"), 0xf1c5},
        {QStringLiteral("sliders-h"), 0xf1de}, {QStringLiteral("angle-left"), 0xf104},
        {QStringLiteral("angle-right"), 0xf105}, {QStringLiteral("crosshairs"), 0xf05b},
        {QStringLiteral("edit"), 0xf044}, {QStringLiteral("th-large"), 0xf009},
        {QStringLiteral("adjust"), 0xf042}, {QStringLiteral("undo-alt"), 0xf2ea},
        {QStringLiteral("redo-alt"), 0xf2f9}, {QStringLiteral("times-circle"), 0xf057},
        {QStringLiteral("play-circle"), 0xf144}, {QStringLiteral("stop-circle"), 0xf28d},
        {QStringLiteral("file-import"), 0xf56f}, {QStringLiteral("file-export"), 0xf56e},
        {QStringLiteral("save"), 0xf0c7}, {QStringLiteral("cog"), 0xf013},
        {QStringLiteral("check-circle"), 0xf058}, {QStringLiteral("sync-alt"), 0xf2f1},
        {QStringLiteral("history"), 0xf1da}, {QStringLiteral("cube"), 0xf1b2},
        {QStringLiteral("image"), 0xf03e}, {QStringLiteral("search-plus"), 0xf00e},
        {QStringLiteral("search-minus"), 0xf010}, {QStringLiteral("sun"), 0xf185},
        {QStringLiteral("moon"), 0xf186}, {QStringLiteral("circle"), 0xf111},
        {QStringLiteral("eye"), 0xf06e}, {QStringLiteral("eye-slash"), 0xf070},
        {QStringLiteral("check"), 0xf00c}, {QStringLiteral("times"), 0xf00d}
    };
    return static_cast<char32_t>(codepoints.value(name, 0));
}

inline QIcon fontAwesomeIcon(const Theme& theme, const QString& name) {
    const char32_t codepoint = fontAwesomeCodepoint(name);
    if (!codepoint) return {};
    QPixmap pixmap(64, 64);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);

    QColor tile(theme.dark ? QStringLiteral("#26384f") : QStringLiteral("#dce9ff"));
    QColor glyph(theme.dark ? QStringLiteral("#8bbaff") : QStringLiteral("#245fa8"));
    painter.setPen(Qt::NoPen);
    painter.setBrush(tile);
    painter.drawRoundedRect(QRectF(4, 4, 56, 56), 12, 12);

    const auto family = fontAwesomeFontFamily();
    if (!family.isEmpty()) {
        QFont font(family);
        font.setPixelSize(31);
        font.setStyleStrategy(QFont::PreferAntialias);
        painter.setFont(font);
        painter.setPen(glyph);
        const auto text = QString::fromUcs4(&codepoint, 1);
        painter.drawText(QRectF(4, 4, 56, 56), Qt::AlignCenter, text);
    }
    return QIcon(pixmap);
}

inline QIcon compactFontAwesomeIcon(const Theme& theme, const QString& name,
                                    bool checked = false, bool enabled = true) {
    const auto glyphName = name == QStringLiteral("crosshairs") && !checked
        ? QStringLiteral("eye-slash") : name;
    const char32_t codepoint = fontAwesomeCodepoint(glyphName);
    if (!codepoint) return {};
    QPixmap pixmap(64, 64);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);
    const QString glyphColor = !enabled ? QString(color(theme.neutral.disabledText))
        : checked ? theme.onAccent : QString(color(theme.neutral.text));
    const QColor glyph(glyphColor);
    const auto family = fontAwesomeFontFamily();
    if (!family.isEmpty()) {
        QFont font(family);
        font.setPixelSize(47);
        font.setStyleStrategy(QFont::PreferAntialias);
        painter.setFont(font);
        painter.setPen(glyph);
        const auto text = QString::fromUcs4(&codepoint, 1);
        painter.drawText(QRectF(2, 2, 60, 60), Qt::AlignCenter, text);
    }
    return QIcon(pixmap);
}

inline void setCompactFontAwesomeIcon(QAbstractButton& button, const QString& name) {
    button.setProperty(compactFontAwesomeIconProperty, name);
    button.setIcon(compactFontAwesomeIcon(currentTheme(*qApp), name, button.isChecked(), button.isEnabled()));
    QObject::connect(&button, &QAbstractButton::toggled, &button, [&button, name](bool checked) {
        button.setIcon(compactFontAwesomeIcon(currentTheme(*qApp), name, checked, button.isEnabled()));
    });
}

inline void setFontAwesomeIcon(QAbstractButton& button, const QString& name, const Theme& theme) {
    button.setProperty(fontAwesomeIconProperty, name);
    button.setIcon(fontAwesomeIcon(theme, name));
}

inline void setFontAwesomeIcon(QAbstractButton& button, const QString& name) {
    setFontAwesomeIcon(button, name, currentTheme(*qApp));
}

inline QString roleOf(const QWidget& widget) { return widget.property(roleProperty).toString(); }

inline QString roleSelector(QLatin1StringView type, const QString& role) {
    return QStringLiteral("%1[vgFluentRole=\"%2\"]").arg(type, role);
}

inline QString inputSheet(const QString& type, const Theme& t, bool invalid, bool hasEditor) {
    const auto& n = t.neutral;
    const auto focus = invalid ? QString(color(n.error)) : t.accent;
    QString sheet = QStringLiteral(R"(
        %1 {
            background-color: %2; color: %3;
            border: 1px solid %4; border-radius: 9px;
            padding: 4px 10px; selection-background-color: %5; selection-color: %6;
        }
        %1:hover { background-color: %7; }
        %1:focus, %1:on { border: 2px solid %8; border-radius: 9px; }
        %1:disabled { background-color: %9; color: %10; border-color: %11; }
    )").arg(type, color(n.control), color(n.text), color(invalid ? n.error : n.controlStroke),
            t.accent, t.onAccent, color(n.hover), focus, color(n.disabledFill),
            color(n.disabledText), color(n.stroke));
    if (type == QStringLiteral("QComboBox")) {
        sheet += QStringLiteral(R"(
            QComboBox { padding-right: 6px; }
            QComboBox::drop-down {
                subcontrol-origin: border; subcontrol-position: top right;
                width: 32px; border: none; margin: 1px;
                border-top-right-radius: 8px; border-bottom-right-radius: 8px;
                background: transparent;
            }
            QComboBox::down-arrow {
                image: none; width: 0px; height: 0px;
                border: none; background: transparent;
            }
        )");
    }
    if (hasEditor) {
        // Flatten an embedded editor into its surrounding frame. Qt still owns
        // the subcontrol geometry, combo arrow, and all event handling.
        sheet += QStringLiteral(R"(
            %1 QLineEdit { background-color: transparent; border: none; padding: 0;
                color: %2; selection-background-color: %3; selection-color: %4; }
            %1 QLineEdit:disabled { color: %5; }
        )").arg(type, color(n.text), t.accent, t.onAccent, color(n.disabledText));
    }
    return sheet;
}

inline bool isNavigationButton(const QWidget& widget, const QString& role) {
    if (!role.isEmpty())
        return role == QLatin1StringView("nav");
    for (const auto* parent = widget.parentWidget(); parent; parent = parent->parentWidget()) {
        if (qobject_cast<const QTabWidget*>(parent))
            continue;
        const auto parentRole = roleOf(*parent);
        if (!parentRole.isEmpty())
            return parentRole == QLatin1StringView("nav");
        if (parent->isWindow())
            break;
    }
    return false;
}

inline QString buttonSheet(const QString& type, const Theme& t,
                           bool quiet, bool primary, bool hasDefault) {
    const auto& n = t.neutral;
    const auto primaryShape = primary || hasDefault ? type : type + QStringLiteral(":default");
    auto sheet = QStringLiteral(R"(
        %1 { background-color: %2; color: %3; border: 1px solid %4;
             border-radius: 14px; padding: 5px 10px; }
        %1:hover { background-color: %5; }
        %1:pressed { background-color: %6; }
        %1:checked { background-color: %7; border-color: %7; color: %8; }
        %1:checked:hover { background-color: %7; }
        %1:disabled, %1:checked:disabled { background-color: %9; color: %10; border-color: %11; }
        %1:focus { border-color: %12; }
        %13:enabled { color: %16; background-color: %7; border-color: %7; }
        %13:enabled:hover { color: %16; background-color: %14; border-color: %14; }
        %13:enabled:pressed { color: %16; background-color: %15; border-color: %15; }
    )").arg(type, quiet ? color("transparent") : color(n.card), color(n.text),
            quiet ? color("transparent") : color(n.controlStroke),
            color(n.hover), color(n.pressed),
            t.accent, t.primaryForeground, color(n.disabledFill), color(n.disabledText),
            quiet ? color("transparent") : color(n.stroke), t.accent,
            primaryShape, t.accentHover, t.accentPressed, t.primaryForeground);
    return sheet;
}

inline QString compactToolButtonSheet(const Theme& t) {
    const auto& n = t.neutral;
    return QStringLiteral(R"(
        QToolButton[vgFluentRole="compactNav"] {
            background: transparent; color: %1; border: 1px solid transparent;
            border-radius: 6px; padding: 0px;
        }
        QToolButton[vgFluentRole="compactNav"]:hover { background: %2; }
        QToolButton[vgFluentRole="compactNav"]:pressed { background: %3; }
        QToolButton[vgFluentRole="compactNav"]:checked {
            background: %4; border-color: %4;
        }
        QToolButton[vgFluentRole="compactNav"]:checked:hover { background: %4; }
        QToolButton[vgFluentRole="compactNav"]:disabled,
        QToolButton[vgFluentRole="compactNav"]:checked:disabled {
            background: transparent; border-color: transparent;
        }
        QToolButton[vgFluentRole="compactNav"]:focus { border-color: %5; }
    )").arg(color(n.text), color(n.hover), color(n.pressed), t.accent, t.accent);
}

inline QString segmentButtonSheet(const Theme& t) {
    const auto& n = t.neutral;
    return QStringLiteral(R"(
        QPushButton[vgFluentRole="segment"] {
            background: transparent; color: %1; border: 1px solid transparent;
            border-radius: 9px; padding: 5px 10px;
        }
        QPushButton[vgFluentRole="segment"]:hover { background: %2; }
        QPushButton[vgFluentRole="segment"]:pressed { background: %3; }
        QPushButton[vgFluentRole="segment"]:checked {
            background: %4; color: %5; border-color: transparent;
        }
        QPushButton[vgFluentRole="segment"]:checked:hover { background: %4; }
        QPushButton[vgFluentRole="segment"]:disabled,
        QPushButton[vgFluentRole="segment"]:checked:disabled {
            background: transparent; color: %6; border-color: transparent;
        }
        QPushButton[vgFluentRole="segment"]:focus { border-color: %7; }
        QPushButton[vgFluentRole="segment"]:checked:focus { border-color: %7; }
    )").arg(color(n.secondary), color(n.hover), color(n.pressed), t.selected,
            t.selectedForeground, color(n.disabledText), t.accent);
}

inline QString tabSheet(const Theme& t) {
    const auto& n = t.neutral;
    // QTabBar still uses its real tabs, scrolling, shortcuts and selection.
    return QStringLiteral(R"(
        QTabBar::tab { background: transparent; color: %1; padding: 7px 14px;
            border: 1px solid transparent; border-radius: 12px; margin: 1px 2px; }
        QTabBar::tab:hover { background: %2; }
        QTabBar::tab:selected { background: %3; color: %6; }
        QTabBar::tab:focus { border-color: %4; }
        QTabBar::tab:disabled, QTabBar::tab:selected:disabled { background: transparent; color: %5; border-color: transparent; }
    )").arg(color(n.text), color(n.hover), t.selected, t.accent, color(n.disabledText),
            t.selectedForeground);
}

inline QString labelSheet(const Theme& t, const QString& role, bool unit, bool invalid) {
    const auto& n = t.neutral;
    auto sheet = QStringLiteral(R"(
        QLabel { color: %1; background: transparent; selection-background-color: %2; selection-color: %3; }
        QLabel:disabled { color: %4; }
    )").arg(color(invalid ? n.error : unit || role == QLatin1StringView("caption") ? n.secondary : n.text),
            t.accent, t.onAccent, color(n.disabledText));
    if (role == QLatin1StringView("title")) {
        // Derive the size from the system/application font; do not pin the
        // family or break Qt's fallback for CJK. A caption keeps body size.
        const auto font = QApplication::font();
        const auto size = font.pointSizeF() > 0
            ? QString::number(qRound(font.pointSizeF() * 1.65)) + QStringLiteral("pt")
            : QString::number(qRound(font.pixelSize() * 1.65)) + QStringLiteral("px");
        sheet += QStringLiteral("QLabel { font-size: %1; font-weight: 600; }").arg(size);
    } else if (role == QLatin1StringView("section")) {
        sheet += QStringLiteral("QLabel { font-weight: 600; }");
    }
    return sheet;
}

inline bool inForm(const QWidget& widget) {
    bool inScope = false;
    for (const auto* parent = &widget; parent; parent = parent->parentWidget()) {
        if (qobject_cast<const QFileDialog*>(parent) || qobject_cast<const QMessageBox*>(parent))
            return false;
        inScope |= parent->property(scopeProperty).toBool();
    }
    return inScope;
}

inline QString sheetFor(const QWidget& widget, const Theme& t) {
    const auto& n = t.neutral;
    const auto role = roleOf(widget);
    const bool invalid = widget.property(invalidProperty).toBool();
    if (widget.objectName() == QStringLiteral("projectionStatusIndicator")) {
        const bool ready = widget.property(statusProperty).toString() == QStringLiteral("ready");
        const auto statusColor = t.dark
            ? ready ? QStringLiteral("#69d394") : QStringLiteral("#ff9288")
            : ready ? QStringLiteral("#18794e") : QStringLiteral("#b3261e");
        return QStringLiteral("QLabel { color: %1; background: transparent; font-weight: 600; padding: 1px 3px; }")
            .arg(statusColor);
    }
    if (qobject_cast<const QAbstractSpinBox*>(&widget))
        return inputSheet(QStringLiteral("QAbstractSpinBox"), t, invalid, true);
    if (qobject_cast<const QComboBox*>(&widget)) {
        return inputSheet(QStringLiteral("QComboBox"), t, invalid, true) + QStringLiteral(R"(
            QComboBox QAbstractItemView { background: %1; color: %2; border: 1px solid %3;
                selection-background-color: %4; selection-color: %5; outline: 0; }
            QComboBox QAbstractItemView::item { min-height: 24px; padding: 4px 8px; }
        )").arg(color(n.layer), color(n.text), color(n.stroke), t.selected, t.selectedForeground);
    }
    if (qobject_cast<const QMenu*>(&widget)) {
        return QStringLiteral(R"(
            QMenu { background: %1; color: %2; border: 1px solid %3;
                border-radius: 10px; padding: 5px; }
            QMenu::item { padding: 7px 24px 7px 12px; border-radius: 7px; }
            QMenu::item:selected { background: %4; color: %5; }
            QMenu::item:disabled { color: %6; }
            QMenu::separator { height: 1px; background: %3; margin: 4px 8px; }
        )").arg(color(n.card), color(n.text), color(n.stroke), t.selected,
                t.selectedForeground, color(n.disabledText));
    }
    if (qobject_cast<const QLineEdit*>(&widget)) {
        if (qobject_cast<const QAbstractSpinBox*>(widget.parentWidget()) ||
            qobject_cast<const QComboBox*>(widget.parentWidget()))
            return {}; // An internal line edit is not a second framed control.
        return inputSheet(QStringLiteral("QLineEdit"), t, invalid, false);
    }
    if (qobject_cast<const QPushButton*>(&widget)) {
        if (role == QLatin1StringView("segment"))
            return segmentButtonSheet(t);
        const bool nav = isNavigationButton(widget, role);
        const bool primary = widget.property(primaryProperty).toBool();
        const auto* button = qobject_cast<const QPushButton*>(&widget);
        const bool hasDefault = button && button->isDefault() && !nav && role != QLatin1StringView("command");
        return buttonSheet(QStringLiteral("QPushButton"), t, nav || role == QLatin1StringView("command"),
                           primary, hasDefault);
    }
    // Do not style QTabBar's own tool buttons for scrolling overflowing tabs.
    if (qobject_cast<const QToolButton*>(&widget) && !qobject_cast<const QTabBar*>(widget.parentWidget()) &&
        role == QLatin1StringView("compactNav"))
        return compactToolButtonSheet(t);
    if (qobject_cast<const QToolButton*>(&widget) && !qobject_cast<const QTabBar*>(widget.parentWidget()) &&
        isNavigationButton(widget, role))
        return buttonSheet(QStringLiteral("QToolButton"), t, true, false, false);
    if (qobject_cast<const QLabel*>(&widget))
        return labelSheet(t, role, widget.property(unitProperty).toBool(), invalid);
    if (qobject_cast<const QProgressBar*>(&widget)) {
        return QStringLiteral(R"(
            QProgressBar { background: %1; color: %2; border: 1px solid %3;
                border-radius: 8px; text-align: center; padding: 1px; }
            QProgressBar::chunk { background: %4; border: none; border-radius: 7px; }
            QProgressBar:disabled { color: %6; }
            QProgressBar::chunk:disabled { background: %5; }
        )").arg(color(n.layer), color(n.text), color(n.controlStroke), t.progressFill, color(n.pressed),
                color(n.disabledText));
    }
    if (qobject_cast<const QTabBar*>(&widget)) {
        const auto* parent = qobject_cast<const QTabWidget*>(widget.parentWidget());
        const auto parentRole = parent ? roleOf(*parent) : QString();
        if (role == QLatin1StringView("nav") || parentRole == QLatin1StringView("nav") ||
            parentRole == QLatin1StringView("page"))
            return tabSheet(t);
        return {};
    }
    if (qobject_cast<const QTabWidget*>(&widget) &&
        (role == QLatin1StringView("nav") || role == QLatin1StringView("page"))) {
        return QStringLiteral("%1::pane { background: %2; border: 1px solid %3; border-radius: 10px; }")
            .arg(roleSelector(QLatin1StringView("QTabWidget"), role), color(n.layer), color(n.stroke));
    }
    if (role == QLatin1StringView("shell") || role == QLatin1StringView("page") || role == QLatin1StringView("nav")) {
        return QStringLiteral("%1 { background-color: %2; }")
            .arg(roleSelector(QLatin1StringView("QWidget"), role), color(role == QLatin1StringView("page") ? n.layer : n.canvas));
    }
    if (role == QLatin1StringView("segmentedControl")) {
        return QStringLiteral("%1 { background-color: %2; border: 1px solid %3; border-radius: 12px; }")
            .arg(roleSelector(QLatin1StringView("QWidget"), role), color(n.control), color(n.stroke));
    }
    if (role == QLatin1StringView("card")) {
        return QStringLiteral("%1 { background-color: %2; border: 1px solid %3; border-radius: 10px; }")
            .arg(roleSelector(QLatin1StringView("QWidget"), role), color(n.card), color(n.stroke));
    }
    if (role == QLatin1StringView("statusCapsule")) {
        return QStringLiteral("%1 { background-color: %2; border: 1px solid %3; border-radius: 12px; }")
            .arg(roleSelector(QLatin1StringView("QWidget"), role), color(n.card), color(n.stroke));
    }
    if (role == QLatin1StringView("command") || role == QLatin1StringView("footer")) {
        if (qobject_cast<const QStatusBar*>(&widget)) {
            return QStringLiteral(R"(
                QStatusBar[vgFluentRole="footer"] { background: %1; color: %2; border-top: 1px solid %3; }
                QStatusBar[vgFluentRole="footer"]::item { border: none; }
            )").arg(color(n.canvas), color(n.secondary), color(n.stroke));
        }
        const auto edge = role == QLatin1StringView("command") ? QLatin1StringView("bottom") : QLatin1StringView("top");
        return QStringLiteral("%1 { background-color: %2; border-%3: 1px solid %4; }")
            .arg(roleSelector(QLatin1StringView("QWidget"), role), color(n.layer), edge, color(n.stroke));
    }
    return {};
}

class Controls final : public QObject {
public:
    explicit Controls(QApplication& app) : QObject(&app) {
        setObjectName(QStringLiteral("_vgFluentControls"));
        app.installEventFilter(this);
        connect(app.styleHints(), &QStyleHints::colorSchemeChanged, this, [this] { schedule(); });
        if (const auto* access = app.styleHints()->accessibility())
            connect(access, &QAccessibilityHints::contrastPreferenceChanged, this, [this] { schedule(); });
        schedule();
    }

private:
    struct InstalledSheet {
        QString value;
        QMetaObject::Connection destroyed;
        bool restoreTabBase = false;
    };

    static void restoreTabBase(QWidget& widget, const InstalledSheet& sheet) {
        if (sheet.restoreTabBase)
            static_cast<QTabBar&>(widget).setDrawBase(true);
    }

    bool eventFilter(QObject* watched, QEvent* event) override {
        if (updating_)
            return false;
        switch (event->type()) {
        case QEvent::DynamicPropertyChange: {
            const auto name = static_cast<const QDynamicPropertyChangeEvent*>(event)->propertyName();
            if (name == scopeProperty || name == unitProperty || name == invalidProperty ||
                name == primaryProperty || name == roleProperty || name == appearanceProperty ||
                name == statusProperty || name == fontAwesomeIconProperty || name == compactFontAwesomeIconProperty)
                schedule();
            break;
        }
        case QEvent::ApplicationFontChange:
        case QEvent::ApplicationPaletteChange:
        case QEvent::ThemeChange:
            schedule();
            break;
        case QEvent::Polish:
        case QEvent::Show:
        case QEvent::ParentChange:
        case QEvent::PaletteChange:
        case QEvent::StyleChange:
        case QEvent::EnabledChange:
            if (auto* widget = qobject_cast<QWidget*>(watched);
                widget && (inForm(*widget) || installed_.contains(widget)))
                schedule();
            break;
        default:
            break;
        }
        return false; // Never handle focus, wheel, keyboard or mouse input.
    }

    void schedule() {
        if (scheduled_)
            return;
        scheduled_ = true;
        QTimer::singleShot(0, this, [this] { refresh(); });
    }

    void refresh() {
        scheduled_ = false;
        const QScopedValueRollback guard(updating_, true);
        const auto* access = QApplication::styleHints()->accessibility();
        const bool nativeOnly = access && access->contrastPreference() == Qt::ContrastPreference::HighContrast;
        const auto theme = currentTheme(*qApp);
        QList<QPointer<QWidget>> controls;
        for (auto* widget : QApplication::allWidgets()) {
            if (installed_.contains(widget) || (!nativeOnly && inForm(*widget)))
                controls.append(widget);
        }
        for (const auto& guarded : controls) {
            auto* widget = guarded.data();
            if (!widget)
                continue;
            if (widget->property(fontAwesomeIconProperty).isValid())
                if (auto* button = qobject_cast<QAbstractButton*>(widget))
                    button->setIcon(fontAwesomeIcon(theme, widget->property(fontAwesomeIconProperty).toString()));
            if (widget->property(compactFontAwesomeIconProperty).isValid())
                if (auto* button = qobject_cast<QAbstractButton*>(widget))
                    button->setIcon(compactFontAwesomeIcon(theme,
                        widget->property(compactFontAwesomeIconProperty).toString(),
                        button->isChecked(), button->isEnabled()));
            auto entry = installed_.find(widget);
            if (entry != installed_.end() && widget->styleSheet() != entry->value) {
                // Respect an explicit stylesheet subsequently set by the owner.
                restoreTabBase(*widget, *entry);
                disconnect(entry->destroyed);
                installed_.erase(entry);
                entry = installed_.end();
            }
            if (entry == installed_.end() && !widget->styleSheet().isEmpty())
                continue;

            const QString sheet = !nativeOnly && inForm(*widget) ? sheetFor(*widget, theme) : QString();
            if (sheet.isEmpty()) {
                if (entry != installed_.end()) {
                    restoreTabBase(*widget, *entry);
                    disconnect(entry->destroyed);
                    installed_.erase(entry);
                    widget->setStyleSheet({});
                }
            } else if (entry == installed_.end()) {
                // A document-mode tab bar can draw its own native background
                // and border behind the QSS tabs. Hide only that decoration.
                auto* bar = qobject_cast<QTabBar*>(widget);
                const bool hideTabBase = bar && bar->drawBase();
                if (hideTabBase)
                    bar->setDrawBase(false);
                installed_.insert(widget, {sheet, connect(widget, &QObject::destroyed, this, [this, widget] {
                    installed_.remove(widget);
                }), hideTabBase});
                widget->setStyleSheet(sheet);
            } else if (entry->value != sheet) {
                entry->value = sheet;
                widget->setStyleSheet(sheet);
            }
        }
    }

    QHash<QWidget*, InstalledSheet> installed_;
    bool scheduled_ = false;
    bool updating_ = false;
};

} // namespace fluent_detail

// Call once on the GUI thread during startup. Set vgFluentForm=true on the
// roots of application-owned forms; their owned dialogs inherit the scope.
// Material light and dark appearances use vgFluentRole to identify shell/page/command/card/footer surfaces, title/section/
// caption labels, and navigation tabs and buttons.
// vgInputUnit marks a QLabel, vgInputInvalid marks an editor (or status label), and
// vgPrimaryAction optionally accents a QPushButton (independent of default
// status). Set vgAppearanceMode to 0 for system, 1 for light, or 2 for dark.
// vgFontAwesomeIcon names a bundled Font Awesome 5 Free Solid glyph and
// regenerates the two-tone icon when the effective appearance changes.
// Leaves QApplication's style, fonts, palette and stylesheet untouched.
inline void applyFluentControlsStyle(QApplication& app) {
    if (!app.findChild<QObject*>(QStringLiteral("_vgFluentControls"), Qt::FindDirectChildrenOnly))
        new fluent_detail::Controls(app);
}

} // namespace vg::ui
