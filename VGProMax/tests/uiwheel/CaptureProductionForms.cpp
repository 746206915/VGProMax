#include "../../ui/widgets/FluentControlsStyle.h"
#include "../../ui/import/RawImportDialog.h"
#include "../../ui/reconstruction/ReconPanel.h"
#include "../../ui/widgets/FluentControlsStyle.h"
#include "ExternalUnitTestHelper.h"

#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFontDatabase>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QTabBar>
#include <QTabWidget>
#include <QtTest/qtestkeyboard.h>
#include <QtTest/qtestmouse.h>
#include <QtTest/qtestwheel.h>

#include <cstdio>
#include <cstdlib>

class ReconController {
public:
    static void loadSyntheticMetadata(ReconPanel& panel) { panel.setProjectionInput({64, 48, 180}, {}); }
};

namespace {

int failures = 0;

void check(bool ok, const char* message) {
    std::printf("%s: %s\n", ok ? "PASS" : "FAIL", message);
    if (!ok) ++failures;
}

void require(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "Fixture failed: %s\n", message);
        std::exit(2);
    }
}

template<class Widget>
Widget& child(QWidget& parent, const char* name) {
    auto* widget = parent.findChild<Widget*>(QString::fromLatin1(name));
    require(widget, name);
    return *widget;
}

bool within(const QWidget& ancestor, const QWidget* widget) {
    return widget == &ancestor || (widget && ancestor.isAncestorOf(widget));
}

bool fullyVisible(const QWidget& widget) {
    return widget.isVisible() && widget.visibleRegion().contains(widget.rect().topLeft()) &&
           widget.visibleRegion().contains(widget.rect().bottomRight());
}

bool wheelOn(QWidget& widget, int delta) {
    auto* top = widget.window();
    const auto point = widget.mapTo(top, widget.rect().center());
    if (!within(widget, top->childAt(point))) return false;
    QTest::wheelEvent(top->windowHandle(), point, QPoint(0, delta));
    QApplication::processEvents();
    return true;
}

void show(QWidget& window) {
    window.show();
    window.activateWindow();
    QApplication::processEvents();
    require(window.isVisible() && window.windowHandle(), "production window not shown");
}

void click(QWidget& widget) {
    require(fullyVisible(widget), "action not fully visible");
    QTest::mouseClick(&widget, Qt::LeftButton);
    QApplication::processEvents();
}

QLineEdit& editor(QAbstractSpinBox& spin) { return child<QLineEdit>(spin, "qt_spinbox_lineedit"); }

void enter(QAbstractSpinBox& spin, const char* number) {
    auto& edit = editor(spin);
    edit.setFocus(Qt::TabFocusReason);
    require(edit.hasFocus(), "number editor did not take focus");
    QTest::keyClick(&edit, Qt::Key_A, Qt::ControlModifier);
    if (*number) QTest::keyClicks(&edit, QString::fromLatin1(number));
    else QTest::keyClick(&edit, Qt::Key_Delete);
}

void checkTab(QWidget& root, QAbstractSpinBox& spin, const char* message) {
    auto* before = QApplication::focusWidget();
    if (!within(spin, before)) { check(false, message); return; }
    QTest::keyClick(before, Qt::Key_Tab);
    QApplication::processEvents();
    auto* next = QApplication::focusWidget();
    const bool moved = next && within(root, next) && !within(spin, next) && fullyVisible(*next);
    if (moved) {
        QTest::keyClick(next, Qt::Key_Backtab, Qt::ShiftModifier);
        QApplication::processEvents();
    }
    check(moved && within(spin, QApplication::focusWidget()), message);
}

void checkUnit(QAbstractSpinBox& spin, const char* unit, const char* message) {
    const auto* label = findExternalUnit(spin, QString::fromUtf8(unit));
    const auto* top = spin.window();
    const auto field = QRect(spin.mapTo(top, QPoint{}), spin.size());
    check(label && fullyVisible(*label) &&
          label->mapTo(top, QPoint{}).x() > field.right() &&
          !editor(spin).text().contains(QString::fromUtf8(unit)), message);
}

void capture(QWidget& window, const char* name, bool clearFocus = true) {
    if (clearFocus) if (auto* focus = QApplication::focusWidget()) focus->clearFocus();
    QApplication::processEvents();
    const auto png = window.grab();
    const int percent = qRound(png.devicePixelRatio() * 100.0);
    const int requestedPercent = qRound(qEnvironmentVariable("QT_SCALE_FACTOR").toDouble() * 100.0);
    require(percent == requestedPercent && (percent == 125 || percent == 150), "unexpected real grab DPR");
    const auto filename = QStringLiteral("%1-%2.png").arg(QString::fromLatin1(name)).arg(percent);
    require(!png.isNull() && png.save(filename), "could not save production screenshot");
    std::printf("PNG: %s %dx%d, DPR %.2f\n", qPrintable(filename), png.width(), png.height(), png.devicePixelRatio());
}

void select(QTabWidget& tabs, int page) {
    auto* bar = tabs.tabBar();
    const auto point = bar->tabRect(page).center();
    require(bar->rect().contains(point), "tab label not reachable by click");
    QTest::mouseClick(bar, Qt::LeftButton, Qt::NoModifier, point);
    QApplication::processEvents();
    check(tabs.currentIndex() == page, "click selects the requested real parameter page");
}

QScrollArea* scrollFor(QWidget& widget) {
    for (auto* p = widget.parentWidget(); p; p = p->parentWidget())
        if (auto* scroll = qobject_cast<QScrollArea*>(p)) return scroll;
    return nullptr;
}

void checkRecon() {
    ReconPanel panel;
    ReconController::loadSyntheticMetadata(panel);
    show(panel);
    click(*panel.parametersButton());
    auto& dialog = child<QDialog>(panel, "reconParametersDialog");
    require(dialog.isVisible() && dialog.property("vgFluentForm").toBool(), "production Recon Fluent scope missing");
    auto& tabs = child<QTabWidget>(dialog, "reconParameterGroups");
    auto& ok = child<QPushButton>(dialog, "acceptReconParameters");
    auto& cancel = child<QPushButton>(dialog, "cancelReconParameters");
    auto& browseBrightField = child<QPushButton>(dialog, "browseReconBrightField");
    check(!browseBrightField.icon().isNull() && !vg::ui::fluent_detail::fontAwesomeFontFamily().isEmpty(),
          "bundled Font Awesome glyph loads for the production controls");
    auto& sdd = child<QDoubleSpinBox>(dialog, "reconParamSDD");
    auto& angle = child<QDoubleSpinBox>(dialog, "reconParamStartAngle");
    for (const auto* button : {&ok, &cancel}) check(fullyVisible(*button), "Recon footer action is fully visible");
    enter(sdd, "875.1250");
    enter(child<QDoubleSpinBox>(dialog, "reconParamSOD"), "425.2500");
    enter(angle, "-12.3456");
    enter(child<QDoubleSpinBox>(dialog, "reconParamPxSize"), "0.230000");
    enter(child<QDoubleSpinBox>(dialog, "reconParamPySize"), "0.310000");
    checkUnit(sdd, "mm", "Recon SDD shows external mm without intersecting the input");
    checkUnit(angle, "°", "Recon start angle shows external degree label");
    capture(dialog, "recon-geometry");
    for (int page = 1; page < 4; ++page) {
        constexpr const char* names[]{"recon-geometry", "recon-correction", "recon-output", "recon-debug"};
        select(tabs, page);
        capture(dialog, names[page]);
    }
    select(tabs, 1);
    const bool hadFontAwesomeIcon = !browseBrightField.icon().isNull();
    qApp->setProperty(vg::ui::fluent_detail::appearanceProperty,
                      static_cast<int>(vg::ui::fluent_detail::AppearanceMode::Light));
    QApplication::processEvents();
    check(vg::ui::fluent_detail::currentTheme(*qApp).neutral.canvas == vg::ui::fluent_detail::materialLight.canvas,
          "production form switches to light Material appearance");
    check(hadFontAwesomeIcon && !browseBrightField.icon().isNull(),
          "Font Awesome icon remains available after appearance change");
    capture(dialog, "recon-correction-light");
    qApp->setProperty(vg::ui::fluent_detail::appearanceProperty,
                      static_cast<int>(vg::ui::fluent_detail::AppearanceMode::Dark));
    QApplication::processEvents();
    select(tabs, 0);
    enter(sdd, "");
    select(tabs, 2);
    click(ok);
    auto& error = child<QLabel>(dialog, "reconParametersError");
    check(dialog.isVisible() && error.isVisible() && within(sdd, QApplication::focusWidget()) &&
          tabs.currentIndex() == 0 && fullyVisible(sdd) && editor(sdd).text().isEmpty(),
          "Recon missing SDD rejects, selects geometry and visibly refocuses the blank editor");
    checkTab(dialog, sdd, "Recon Tab leaves the invalid editor, Shift+Tab returns");
    enter(sdd, "875.1250");
    auto* scroll = scrollFor(sdd);
    require(scroll, "geometry has no production scroll viewport");
    dialog.resize(dialog.width(), 400);
    QApplication::processEvents();
    auto* vertical = scroll->verticalScrollBar();
    vertical->setValue(0);
    check(fullyVisible(ok) && fullyVisible(cancel), "Recon footer remains visible with shortened viewport");
    if (vertical->maximum() > 0) {
        const auto text = editor(sdd).text();
        check(wheelOn(sdd, -120) && vertical->value() > 0 && editor(sdd).text() == text,
              "Recon editor wheel scrolls form without changing number");
    } else {
        check(fullyVisible(child<QDoubleSpinBox>(dialog, "reconParamAxisOffsetH")), "Recon geometry fits at effective minimum height without clipping");
    }
    click(ok);
    check(!dialog.isVisible() && dialog.result() == QDialog::Accepted && panel.startButton()->isEnabled() &&
          panel.reconstructionSettings().brightField.path.isEmpty(), "Recon valid refill commits; optional bright field stays empty");
}

void checkRaw(bool compact, bool volume) {
    const auto path = QStringLiteral("synthetic_64x48x12.raw");
    {
        QFile raw(path);
        constexpr qsizetype size = 64 * 48 * 12 * 2;
        require(raw.open(QIODevice::WriteOnly) && raw.write(QByteArray(size, '\x21')) == size, "cannot write synthetic RAW");
    }
    RawImportDialog dialog(nullptr, path, volume ? 0 : 1);
    show(dialog);
    require(dialog.property("vgFluentForm").toBool(), "production RAW Fluent scope missing");
    QAbstractSpinBox* numeric = nullptr;
    for (auto* label : dialog.findChildren<QLabel*>()) {
        if (label->text() == (volume ? QStringLiteral("体素 X 间距") : QStringLiteral("宽度")))
            numeric = qobject_cast<QAbstractSpinBox*>(label->buddy());
    }
    require(numeric, "production RAW numeric editor not found");
    if (!volume) {
        for (auto* input : dialog.findChildren<QDoubleSpinBox*>())
            require(!input->isVisible(), "projection RAW contains a visible spacing editor");
    }
    QComboBox* byteOrder = nullptr;
    for (auto* combo : dialog.findChildren<QComboBox*>()) {
        const auto index = combo->findText(QStringLiteral("UInt16"));
        if (index >= 0) combo->setCurrentIndex(index);
        if (combo->findText(QStringLiteral("小端序")) >= 0) byteOrder = combo;
    }
    require(byteOrder, "production RAW byte order selector not found");
    auto& load = child<QPushButton>(dialog, "acceptRawImport");
    QPushButton* cancel = nullptr;
    for (auto* button : dialog.findChildren<QPushButton*>()) if (button->text() == QStringLiteral("取消")) cancel = button;
    require(cancel, "RAW cancel button not found");
    check(fullyVisible(load) && fullyVisible(*cancel), "RAW footer actions are fully visible");
    const char* replacement = volume ? "0.230000" : "64";
    if (volume) {
        enter(*numeric, replacement);
        for (auto* label : dialog.findChildren<QLabel*>()) {
            if (label->text() == QStringLiteral("体素 Y 间距"))
                if (auto* y = qobject_cast<QDoubleSpinBox*>(label->buddy())) enter(*y, "0.410000");
            if (label->text() == QStringLiteral("体素 Z 间距"))
                if (auto* z = qobject_cast<QDoubleSpinBox*>(label->buddy())) enter(*z, "0.920000");
        }
    }
    checkUnit(*numeric, volume ? "mm" : "px", "RAW numeric field shows its unit outside the input");
    if (compact) {
        auto* scroll = scrollFor(*byteOrder);
        const auto workArea = dialog.screen()->availableGeometry().size();
        check(dialog.height() < workArea.height() && dialog.width() <= workArea.width() && scroll &&
              (fullyVisible(*byteOrder) || scroll->verticalScrollBar()->maximum() > 0),
              "RAW bounds the initial height to a compact work area and keeps final row reachable");
    } else {
        check(fullyVisible(*byteOrder), "RAW default form shows the complete final byte-order row");
    }
    capture(dialog, compact ? "raw-projection-import-compact" : volume ? "raw-volume-import" : "raw-projection-import");
    if (auto* scroll = scrollFor(*numeric)) {
        dialog.resize(dialog.width(), 420);
        QApplication::processEvents();
        auto* vertical = scroll->verticalScrollBar();
        scroll->ensureWidgetVisible(numeric);
        const auto at = vertical->value();
        const auto text = editor(*numeric).text();
        check(fullyVisible(load) && fullyVisible(*cancel), "RAW footer remains visible with shortened viewport");
        if (vertical->maximum() > 0) {
            check(wheelOn(*numeric, at < vertical->maximum() ? -120 : 120) && vertical->value() != at &&
                  editor(*numeric).text() == text, "RAW editor wheel scrolls form without changing number");
            vertical->setValue(vertical->maximum());
            QApplication::processEvents();
            check(fullyVisible(*byteOrder) && fullyVisible(load) && fullyVisible(*cancel),
                  "RAW final row and both footer actions are reachable in the shortened form");
        }
    }
    enter(*numeric, "");
    click(load);
    auto& error = child<QLabel>(dialog, "rawImportInputError");
    check(dialog.isVisible() && error.isVisible() && within(*numeric, QApplication::focusWidget()) && fullyVisible(*numeric) &&
          editor(*numeric).text().isEmpty() && dialog.loadRequest().path.isEmpty(), "RAW missing required field rejects and visibly refocuses blank editor");
    checkTab(dialog, *numeric, "RAW Tab leaves the invalid editor, Shift+Tab returns");
    enter(*numeric, replacement);
    click(load);
    const auto request = dialog.loadRequest();
    check(dialog.result() == QDialog::Accepted && request.width == 64 && request.height == 48 && request.depth == 12 &&
          request.type == RawScalarType::UInt16 && request.headerOffset == 0 && request.frameOffset == 0 &&
          request.spacingX == (volume ? 0.23 : 1.0) && request.spacingY == (volume ? 0.41 : 1.0) &&
          request.spacingZ == (volume ? 0.92 : 1.0),
          "RAW valid refill submits synthetic dimensions with both offsets untouched at zero");
}

} // namespace

void initializeFontAwesomeResources() {
    Q_INIT_RESOURCE(fontawesome);
}

int main(int argc, char** argv) {
    initializeFontAwesomeResources();
    QLocale::setDefault(QLocale::c());
    QApplication app(argc, argv);
    require(QApplication::platformName() == QStringLiteral("offscreen"), "Qt platform must be offscreen");
    const bool compact = app.arguments().contains(QStringLiteral("--compact"));
    const auto workArea = app.primaryScreen()->availableGeometry().size();
    std::printf("Offscreen virtual work area: %dx%d logical px\n", workArea.width(), workArea.height());
    require(compact ? workArea.height() < 600 : workArea.height() >= 640, "unexpected virtual screen geometry");
    const int font = QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR") + QStringLiteral("/Fonts/msyh.ttc"));
    const auto families = QFontDatabase::applicationFontFamilies(font);
    require(!families.isEmpty(), "CJK fallback font not available");
    QFontDatabase::addApplicationFallbackFontFamily(QChar::Script_Han, families.front());
    app.setProperty(vg::ui::fluent_detail::appearanceProperty,
                    static_cast<int>(vg::ui::fluent_detail::AppearanceMode::Dark));
    vg::ui::applyFluentControlsStyle(app);
    if (!compact) checkRecon();
    checkRaw(compact, false);
    if (!compact) checkRaw(false, true);
    std::printf("Production form review: %d failures (no Vulkan, GPU, FDK or physical desktop).\n", failures);
    return failures ? 1 : 0;
}
