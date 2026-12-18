#include "../../ui/reconstruction/ReconPanel.h"
#include "../../ui/widgets/FluentControlsStyle.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QSpinBox>
#include <QStyleOptionComboBox>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QtTest/qtestkeyboard.h>
#include <QtTest/qtestmouse.h>
#include <QtTest/qtestwheel.h>

#include <cstdio>
#include <cstdlib>
#include <utility>

#ifdef UI_WHEEL_LEGACY
using TestInteger = QSpinBox;
using TestReal = QDoubleSpinBox;
using TestCombo = QComboBox;
#else
#include "../../ui/widgets/WheelNeutralEditors.h"
using TestInteger = vg::ui::ParameterSpinBox;
using TestReal = vg::ui::ParameterDoubleSpinBox;
using TestCombo = vg::ui::ParameterComboBox;
#endif

namespace {

void require(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "FIXTURE ERROR: %s\n", message);
        std::exit(2);
    }
}

struct Results {
    int failures = 0;

    void expect(bool ok, const char* caseName, const char* detail) {
        std::printf("%s: %s / %s\n", ok ? "PASS" : "FAIL", caseName, detail);
        if (!ok) ++failures;
    }
};

template<class Widget>
Widget& child(QWidget& parent, const char* name) {
    auto* widget = parent.findChild<Widget*>(QString::fromLatin1(name));
    require(widget != nullptr, name);
    return *widget;
}

void show(QWidget& window) {
    window.show();
    window.activateWindow();
    QApplication::processEvents();
    require(window.isVisible() && window.windowHandle(), "offscreen window was not shown");
}

void wheel(QWidget& target, QPoint position, int delta = -120) {
    auto* top = target.window();
    const auto inWindow = target.mapTo(top, position);
    const auto* hit = top->childAt(inWindow);
    require(hit == &target || (hit && target.isAncestorOf(hit)), "wheel point did not hit the intended visible widget");
    QTest::wheelEvent(top->windowHandle(), inWindow, QPoint(0, delta));
}

void wheel(QWidget& target, int delta = -120) { wheel(target, target.rect().center(), delta); }

bool ownsFocus(const QWidget& widget) {
    const auto* focus = QApplication::focusWidget();
    return focus == &widget || (focus && widget.isAncestorOf(focus));
}

template<class GetState>
void checkWheel(Results& results, const char* name, QWidget& editor, QWidget& target,
                QWidget& focusSink, GetState state) {
    for (const bool focused : {false, true}) {
        (focused ? editor : focusSink).setFocus(Qt::OtherFocusReason);
        QApplication::processEvents();
        require(ownsFocus(editor) == focused && (focused || ownsFocus(focusSink)), "unexpected focus before wheel delivery");
        for (const int delta : {-120, 120}) {
            const auto before = state();
            wheel(target, delta);
            results.expect(state() == before, name, focused
                ? (delta < 0 ? "focused down" : "focused up")
                : (delta < 0 ? "unfocused down" : "unfocused up"));
        }
    }
}

auto comboState(const QComboBox& box) { return std::pair{box.currentIndex(), box.currentText()}; }

QPoint arrowCenter(const QComboBox& box) {
    QStyleOptionComboBox option;
    option.initFrom(&box);
    option.editable = box.isEditable();
    option.frame = box.hasFrame();
    return box.style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, &box).center();
}

void checkEditorControls(Results& results) {
    QWidget window;
    auto* layout = new QVBoxLayout(&window);
    auto* sink = new QPushButton(QStringLiteral("Focus sink"), &window);
    auto* integer = new TestInteger(&window);
    auto* real = new TestReal(&window);
    auto* combo = new TestCombo(&window);
    auto* editable = new TestCombo(&window);
    auto* slider = new QSlider(Qt::Horizontal, &window);
    for (auto* widget : {static_cast<QWidget*>(sink), static_cast<QWidget*>(integer), static_cast<QWidget*>(real),
                         static_cast<QWidget*>(combo), static_cast<QWidget*>(editable), static_cast<QWidget*>(slider)})
        layout->addWidget(widget);
    integer->setRange(0, 100);
    integer->setValue(40);
    real->setRange(0, 100);
    real->setValue(40.5);
    for (auto* box : {combo, editable}) {
        box->addItems({QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")});
        box->setCurrentIndex(1);
    }
    editable->setEditable(true);
    slider->setRange(0, 100);
    slider->setValue(50);
    window.resize(350, 260);
    show(window);

    auto& integerText = child<QLineEdit>(*integer, "qt_spinbox_lineedit");
    auto& realText = child<QLineEdit>(*real, "qt_spinbox_lineedit");
    checkWheel(results, "integer editor child", *integer, integerText, *sink, [&] { return integer->value(); });
    checkWheel(results, "floating editor child", *real, realText, *sink, [&] { return real->value(); });
    checkWheel(results, "closed combo", *combo, *combo, *sink, [&] { return comboState(*combo); });
    checkWheel(results, "closed editable combo child", *editable, *editable->lineEdit(), *sink,
               [&] { return comboState(*editable); });

    integer->setFocus();
    QTest::keyClick(&integerText, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClicks(&integerText, QStringLiteral("27"));
    QTest::keyClick(&integerText, Qt::Key_Return);
    results.expect(integer->value() == 27, "integer editor", "typed value still commits");
    real->setFocus();
    QTest::keyClick(&realText, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClicks(&realText, QStringLiteral("3.25"));
    QTest::keyClick(&realText, Qt::Key_Return);
    results.expect(real->value() == 3.25, "floating editor", "typed value still commits");

    wheel(*slider);
    results.expect(slider->value() != 50, "unmodified navigation slider", "wheel still navigates");

    combo->setCurrentIndex(0);
    QTest::mouseClick(combo, Qt::LeftButton, Qt::NoModifier, arrowCenter(*combo));
    QApplication::processEvents();
    require(combo->view()->isVisible(), "combo arrow click did not open popup");
    const auto item = combo->view()->visualRect(combo->model()->index(2, 0));
    require(item.isValid(), "popup row is not available");
    QTest::qWait(QApplication::doubleClickInterval() + 25);
    auto* popup = combo->view()->window();
    const auto itemPosition = combo->view()->viewport()->mapTo(popup, item.center());
    QTest::mouseMove(popup->windowHandle(), itemPosition);
    QTest::mouseClick(popup->windowHandle(), Qt::LeftButton, Qt::NoModifier, itemPosition);
    QApplication::processEvents();
    results.expect(combo->currentIndex() == 2 && !combo->view()->isVisible(), "combo", "popup click chooses an item");

}

void checkNestedScroll(Results& results) {
    QScrollArea outer;
    outer.resize(480, 400);
    auto* outerContent = new QWidget;
    outerContent->resize(450, 900);
    outer.setWidget(outerContent);
    auto* inner = new QScrollArea(outerContent);
    inner->setGeometry(25, 140, 380, 270);
    auto* innerContent = new QWidget;
    innerContent->resize(330, 800);
    inner->setWidget(innerContent);
    auto* middle = new TestInteger(innerContent);
    auto* bottom = new TestInteger(innerContent);
    middle->setGeometry(50, 250, 170, 32);
    bottom->setGeometry(50, 720, 170, 32);
    middle->setValue(50);
    bottom->setValue(50);
    show(outer);

    auto& outerBar = *outer.verticalScrollBar();
    auto& innerBar = *inner->verticalScrollBar();
    outerBar.setValue(100);
    innerBar.setValue(160);
    wheel(*inner->viewport(), QPoint(260, 50));
    const auto oneInnerStep = innerBar.value();
    require(oneInnerStep > 160 && oneInnerStep < innerBar.maximum() && outerBar.value() == 100,
            "unobstructed inner-scroll control did not scroll once");
    innerBar.setValue(160);
    wheel(child<QLineEdit>(*middle, "qt_spinbox_lineedit"));
    results.expect(middle->value() == 50 && innerBar.value() == oneInnerStep && outerBar.value() == 100,
                   "nested scroll over numeric editor", "inner gets one step, outer does not move");

    innerBar.setValue(innerBar.maximum());
    outerBar.setValue(100);
    wheel(*outer.viewport(), QPoint(420, 40));
    const auto oneOuterStep = outerBar.value();
    require(oneOuterStep > 100 && oneOuterStep < outerBar.maximum(), "unobstructed outer-scroll control did not scroll");
    outerBar.setValue(100);
    wheel(child<QLineEdit>(*bottom, "qt_spinbox_lineedit"));
    results.expect(bottom->value() == 50 && innerBar.value() == innerBar.maximum() && outerBar.value() == oneOuterStep,
                   "nested scroll at inner endpoint", "outer gets one step, inner stays at limit");
}

void checkProductionDialog(Results& results) {
    ReconPanel panel;
    show(panel);
    panel.parametersButton()->click();
    auto& dialog = child<QDialog>(panel, "reconParametersDialog");
    show(dialog);
    auto& tabs = child<QTabWidget>(dialog, "reconParameterGroups");
    auto& sink = child<QPushButton>(dialog, "acceptReconParameters");
    tabs.setCurrentIndex(0);
    auto& distance = child<QDoubleSpinBox>(dialog, "reconParamSDD");
    distance.setValue(875.25);
    checkWheel(results, "production recon distance", distance, child<QLineEdit>(distance, "qt_spinbox_lineedit"), sink,
               [&] { return distance.value(); });
    auto& direction = child<QComboBox>(dialog, "reconParamRotateDirection");
    direction.setCurrentIndex(1);
    checkWheel(results, "production recon direction", direction, direction, sink, [&] { return comboState(direction); });
    tabs.setCurrentIndex(2);
    auto& count = child<QSpinBox>(dialog, "reconParamCountX");
    checkWheel(results, "production recon voxel count", count, child<QLineEdit>(count, "qt_spinbox_lineedit"), sink,
               [&] { return count.value(); });
}

}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QLocale::setDefault(QLocale::c());
    QApplication app(argc, argv);
    require(QApplication::platformName() == QStringLiteral("offscreen"), "Qt platform must be offscreen");
    QApplication::setStyle(QStringLiteral("Fusion"));
    QApplication::setWheelScrollLines(3);
    vg::ui::applyFluentControlsStyle(app);

    Results results;
    checkEditorControls(results);
    checkNestedScroll(results);
    checkProductionDialog(results);
    std::printf("UI wheel contract: %d failures (no FDK, Vulkan or physical desktop).\n", results.failures);
    return results.failures == 0 ? 0 : 1;
}
