#pragma once

#include <QAbstractSpinBox>
#include <QAbstractButton>
#include <QAccessibilityHints>
#include <QApplication>
#include <QColor>
#include <QComboBox>
#include <QCheckBox>
#include <QDynamicPropertyChangeEvent>
#include <QEvent>
#include <QFileDialog>
#include <QFont>
#include <QHash>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMessageBox>
#include <QMenu>
#include <QObject>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSlider>
#include <QScopedValueRollback>
#include <QStatusBar>
#include <QString>
#include <QSplitter>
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
inline constexpr char lineIconProperty[] = "vgLineIcon";
inline constexpr char compactLineIconProperty[] = "vgCompactLineIcon";
inline constexpr char canvasAccent[] = "#7aa7d8";
inline constexpr char lightAccent[] = "#376ca8";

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

// Neutral gray surfaces keep hierarchy in luminance. The single accent is
// reserved for focus, selection and canvas guides.
inline constexpr Neutrals neutralDark{
    "#171717", "#202020", "#282828", "#303030", "#f2f2f2", "#a8a8a8", "#707070",
    "#414141", "#5a5a5a", "#383838", "#444444", "#262626", "#b8b8b8"
};

inline constexpr Neutrals neutralLight{
    "#f4f4f4", "#ebebeb", "#ffffff", "#ffffff", "#202020", "#666666", "#969696",
    "#d4d4d4", "#aaaaaa", "#e8e8e8", "#dcdcdc", "#eeeeee", "#666666"
};

inline QLatin1StringView color(const char* value) { return QLatin1StringView(value); }

struct Theme {
    const Neutrals& neutral;
    bool dark;
    QString accent;
    QString onAccent;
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
    const auto& n = dark ? neutralDark : neutralLight;
    const QColor accent(QString::fromLatin1(dark ? canvasAccent : lightAccent));
    return {n, dark, accent.name(), dark ? QStringLiteral("#171717") : QStringLiteral("#ffffff"),
            color(n.pressed), color(n.text), accent.name()};
}

inline QString primaryFill(const Theme& theme) {
    return color(theme.dark ? "#f2f2f2" : "#202020");
}

inline QString primaryForeground(const Theme& theme) {
    return color(theme.dark ? "#171717" : "#ffffff");
}

inline void drawLineIcon(QPainter& painter, const QString& requestedName) {
    const auto line = [&painter](QPointF start, QPointF end) { painter.drawLine(start, end); };
    const auto circle = [&painter](const QRectF& bounds) { painter.drawEllipse(bounds); };
    const auto arrow = [&line](QPointF tip, bool pointsLeft) {
        const qreal direction = pointsLeft ? 1.0 : -1.0;
        line(tip, tip + QPointF(direction * 8.0, -7.0));
        line(tip, tip + QPointF(direction * 8.0, 7.0));
    };
    if (requestedName == QStringLiteral("folder-open")) {
        QPainterPath folder;
        folder.moveTo(8, 20); folder.lineTo(24, 20); folder.lineTo(30, 26);
        folder.lineTo(55, 26); folder.lineTo(50, 48); folder.lineTo(12, 48);
        folder.closeSubpath();
        painter.drawPath(folder);
    } else if (requestedName == QStringLiteral("sliders-h")) {
        line({10, 18}, {54, 18});
        line({10, 32}, {54, 32});
        line({10, 46}, {54, 46});
        circle({18, 13, 10, 10});
        circle({36, 27, 10, 10});
        circle({24, 41, 10, 10});
    } else if (requestedName == QStringLiteral("angle-left") ||
               requestedName == QStringLiteral("angle-right")) {
        const bool pointsLeft = requestedName == QStringLiteral("angle-left");
        const QPointF top = pointsLeft ? QPointF(38, 14) : QPointF(26, 14);
        const QPointF center = pointsLeft ? QPointF(24, 32) : QPointF(40, 32);
        const QPointF bottom = pointsLeft ? QPointF(38, 50) : QPointF(26, 50);
        line(top, center);
        line(center, bottom);
    } else if (requestedName == QStringLiteral("crosshairs")) {
        circle({14, 14, 36, 36});
        line({32, 6}, {32, 20});
        line({32, 44}, {32, 58});
        line({6, 32}, {20, 32});
        line({44, 32}, {58, 32});
    } else if (requestedName == QStringLiteral("th-large")) {
        painter.drawRect(QRectF(10, 10, 18, 18));
        painter.drawRect(QRectF(36, 10, 18, 18));
        painter.drawRect(QRectF(10, 36, 18, 18));
        painter.drawRect(QRectF(36, 36, 18, 18));
    } else if (requestedName == QStringLiteral("adjust")) {
        circle({10, 10, 44, 44});
        circle({26, 26, 12, 12});
        line({32, 10}, {32, 26});
    } else if (requestedName == QStringLiteral("times-circle") ||
               requestedName == QStringLiteral("play-circle") ||
               requestedName == QStringLiteral("stop-circle")) {
        circle({8, 8, 48, 48});
        if (requestedName == QStringLiteral("times-circle")) {
            line({23, 23}, {41, 41});
            line({41, 23}, {23, 41});
        } else if (requestedName == QStringLiteral("play-circle")) {
            line({26, 20}, {44, 32});
            line({44, 32}, {26, 44});
            line({26, 44}, {26, 20});
        } else {
            painter.drawRect(QRectF(24, 24, 16, 16));
        }
    } else if (requestedName == QStringLiteral("file-import")) {
        painter.drawRect(QRectF(8, 8, 36, 48));
        line({16, 18}, {32, 18});
        line({4, 40}, {24, 40});
        arrow({24, 40}, false);
    } else if (requestedName == QStringLiteral("save")) {
        painter.drawRect(QRectF(12, 8, 40, 48));
        painter.drawRect(QRectF(20, 10, 20, 15));
        painter.drawRect(QRectF(20, 38, 24, 14));
        line({20, 25}, {44, 25});
    } else if (requestedName == QStringLiteral("sync-alt")) {
        painter.drawArc(QRectF(10, 12, 44, 40), 25 * 16, 210 * 16);
        arrow({52, 24}, false);
        painter.drawArc(QRectF(10, 12, 44, 40), 205 * 16, 210 * 16);
        arrow({12, 40}, true);
    } else if (requestedName == QStringLiteral("trash")) {
        line({16, 14}, {48, 14});
        line({26, 14}, {28, 8});
        line({38, 14}, {36, 8});
        line({28, 8}, {36, 8});
        QPainterPath can;
        can.moveTo(18, 18);
        can.lineTo(21, 54);
        can.lineTo(43, 54);
        can.lineTo(46, 18);
        painter.drawPath(can);
        line({27, 24}, {28, 48});
        line({37, 24}, {36, 48});
    } else if (requestedName == QStringLiteral("layer-group")) {
        // Three stacked slice planes (3D slice indication).
        for (int index = 0; index < 3; ++index) {
            const qreal top = 12 + index * 10;
            const QPointF a(12, top + 12);
            const QPointF b(36, top + 12);
            const QPointF c(50, top);
            const QPointF d(26, top);
            line(a, b);
            line(b, c);
            line(c, d);
            line(d, a);
        }
    } else if (requestedName == QStringLiteral("cube")) {
        // Volume bounding box wireframe.
        const QRectF front(12, 24, 26, 26);
        const QRectF back(24, 12, 26, 26);
        painter.drawRect(front);
        painter.drawRect(back);
        line(front.topLeft(), back.topLeft());
        line(front.topRight(), back.topRight());
        line(front.bottomRight(), back.bottomRight());
        line(front.bottomLeft(), back.bottomLeft());
    }
}

inline QIcon lineIcon(const Theme& theme, const QString& name, const QAbstractButton& button) {
    QPixmap pixmap(64, 64);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    const auto* pushButton = qobject_cast<const QPushButton*>(&button);
    const bool primaryAction = button.property(primaryProperty).toBool();
    const bool defaultButton = pushButton && pushButton->isDefault();
    const bool compactIcon = button.property(compactLineIconProperty).isValid();
    const bool specialPrimaryStyle = primaryAction || defaultButton;
    const QString glyphColor = !button.isEnabled() ? QString(color(theme.neutral.disabledText))
        : specialPrimaryStyle ? primaryForeground(theme)
        : button.isChecked() ? (compactIcon ? theme.onAccent : theme.selectedForeground)
        : QString(color(theme.neutral.text));
    QPen pen{QColor(glyphColor)};
    pen.setWidthF(3.2); pen.setCapStyle(Qt::RoundCap); pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen); painter.setBrush(Qt::NoBrush);
    drawLineIcon(painter, name);
    QIcon icon(pixmap);
    icon.addPixmap(pixmap, QIcon::Normal, QIcon::On);
    return icon;
}

inline void refreshLineIcon(QAbstractButton& button, const char* property) {
    if (!button.property(property).isValid())
        return;
    const auto theme = currentTheme(*qApp);
    button.setIcon(lineIcon(theme, button.property(property).toString(), button));
}

inline void setCompactLineIcon(QAbstractButton& button, const QString& name) {
    button.setProperty(compactLineIconProperty, name);
    refreshLineIcon(button, compactLineIconProperty);
    QObject::connect(&button, &QAbstractButton::toggled, &button, [&button] {
        refreshLineIcon(button, compactLineIconProperty);
    });
}

inline void setLineIcon(QAbstractButton& button, const QString& name) {
    button.setProperty(lineIconProperty, name);
    refreshLineIcon(button, lineIconProperty);
    QObject::connect(&button, &QAbstractButton::toggled, &button, [&button] {
        refreshLineIcon(button, lineIconProperty);
    });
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
            border: 1px solid %4; border-radius: 6px;
            padding: 4px 8px; selection-background-color: %5; selection-color: %6;
        }
        %1:hover { background-color: %7; }
        %1:focus, %1:on { border: 2px solid %8; border-radius: 6px; }
        %1:disabled { background-color: %9; color: %10; border-color: %11; }
    )").arg(type, color(n.control), color(n.text), color(invalid ? n.error : n.controlStroke),
            t.accent, t.onAccent, color(n.hover), focus, color(n.disabledFill),
            color(n.disabledText), color(n.stroke));
    if (type == QStringLiteral("QComboBox")) {
        sheet += QStringLiteral(R"(
            QComboBox { padding-right: 32px; }
            QComboBox::drop-down {
                subcontrol-origin: border; subcontrol-position: top right;
                width: 32px; border: none; margin: 0px;
                border-top-right-radius: 6px; border-bottom-right-radius: 6px;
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
    const auto primaryShape = (primary || hasDefault) ? type : type + QStringLiteral(":default");
    auto sheet = QStringLiteral(R"(
        %1 { background-color: %2; color: %3; border: 1px solid %4;
             border-radius: 6px; padding: 4px 8px; }
        %1:hover { background-color: %5; }
        %1:pressed { background-color: %6; }
        %1:checked { background-color: %7; border-color: %7; color: %8; }
        %1:checked:hover { background-color: %7; }
        %1:disabled, %1:checked:disabled { background-color: %9; color: %10; border-color: %11; }
        %1:focus { border-color: %12; }
        %13:enabled { color: %17; background-color: %14; border-color: %14; }
        %13:enabled:hover { color: %17; background-color: %15; border-color: %15; }
        %13:enabled:pressed { color: %17; background-color: %16; border-color: %16; }
    )").arg(type, quiet ? color("transparent") : color(n.card), color(n.text),
            quiet ? color("transparent") : color(n.controlStroke),
            color(n.hover), color(n.pressed), t.selected, t.selectedForeground,
            color(n.disabledFill), color(n.disabledText),
            quiet ? color("transparent") : color(n.stroke), t.accent,
            primaryShape, primaryFill(t), color(n.hover), color(n.pressed), primaryForeground(t));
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
            border-radius: 6px; padding: 4px 8px;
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
        QTabBar::tab { background: transparent; color: %1; padding: 8px 12px;
            border: 1px solid transparent; border-radius: 6px; margin: 4px; }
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
                border-radius: 10px; padding: 4px; }
            QMenu::item { padding: 4px 24px 4px 8px; border-radius: 6px; }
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
    if (qobject_cast<const QCheckBox*>(&widget)) {
        return QStringLiteral(R"(
            QCheckBox { color: %1; spacing: 8px; }
            QCheckBox:disabled { color: %2; }
        )").arg(color(n.text), color(n.disabledText));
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
    if (qobject_cast<const QSlider*>(&widget)) {
        return QStringLiteral(R"(
            QSlider::groove:horizontal { height: 4px; background: %1; }
            QSlider::sub-page:horizontal { background: %2; }
            QSlider::add-page:horizontal { background: %1; }
            QSlider::handle:horizontal { width: 12px; margin: -4px 0; border: 1px solid %3;
                border-radius: 6px; background: %4; }
            QSlider::handle:horizontal:focus { border-color: %5; }
            QSlider::groove:horizontal:disabled { background: %6; }
            QSlider::sub-page:horizontal:disabled { background: %6; }
            QSlider::handle:horizontal:disabled { border-color: %6; background: %7; }
        )").arg(color(n.stroke), t.accent, color(n.controlStroke), color(n.card), t.accent,
                color(n.disabledFill), color(n.disabledFill));
    }
    if (qobject_cast<const QLabel*>(&widget))
        return labelSheet(t, role, widget.property(unitProperty).toBool(), invalid);
    if (qobject_cast<const QProgressBar*>(&widget)) {
        return QStringLiteral(R"(
            QProgressBar { background: %1; color: %2; border: 1px solid %3;
                border-radius: 6px; text-align: center; padding: 4px; }
            QProgressBar::chunk { background: %4; border: none; }
            QProgressBar:disabled { color: %6; }
            QProgressBar::chunk:disabled { background: %5; }
        )").arg(color(n.layer), color(n.text), color(n.controlStroke), t.progressFill, color(n.pressed),
                color(n.disabledText));
    }
    if (qobject_cast<const QSplitter*>(&widget)) {
        return QStringLiteral(R"(
            QSplitter::handle { background-color: transparent; border: none; }
            QSplitter::handle:hover { background-color: transparent; }
        )");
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
        return QStringLiteral("%1 { background-color: %2; border: 1px solid %3; border-radius: 10px; }")
            .arg(roleSelector(QLatin1StringView("QWidget"), role), color(n.control), color(n.stroke));
    }
    if (role == QLatin1StringView("card")) {
        return QStringLiteral("%1 { background-color: %2; border: 1px solid %3; border-radius: 10px; }")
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
                name == statusProperty || name == lineIconProperty || name == compactLineIconProperty)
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
            if (widget->property(lineIconProperty).isValid())
                if (auto* button = qobject_cast<QAbstractButton*>(widget))
                    refreshLineIcon(*button, lineIconProperty);
            if (widget->property(compactLineIconProperty).isValid())
                if (auto* button = qobject_cast<QAbstractButton*>(widget))
                    refreshLineIcon(*button, compactLineIconProperty);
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
// Neutral light and dark appearances use vgFluentRole to identify shell/page/command/card/footer surfaces, title/section/
// caption labels, and navigation tabs and buttons.
// vgInputUnit marks a QLabel, vgInputInvalid marks an editor (or status label), and
// vgPrimaryAction marks a high-contrast primary QPushButton (independent of default
// status). Set vgAppearanceMode to 0 for system, 1 for light, or 2 for dark.
// setLineIcon and setCompactLineIcon apply a shared line icon to buttons.
// Leaves QApplication's style, fonts, palette and stylesheet untouched.
inline void applyFluentControlsStyle(QApplication& app) {
    if (!app.findChild<QObject*>(QStringLiteral("_vgFluentControls"), Qt::FindDirectChildrenOnly))
        new fluent_detail::Controls(app);
}

} // namespace vg::ui
