#include "../../ui/widgets/FluentControlsStyle.h"
#include "../../ui/reconstruction/ReconPanel.h"
#include "ExternalUnitTestHelper.h"

#include <QApplication>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QtTest/qtestkeyboard.h>

#include <cstdio>
#include <cstdlib>

class ReconController {
public:
    static void loadSyntheticMetadata(ReconPanel& panel) { panel.setProjectionInput({64, 48, 180}, {}); }
};

namespace {

void require(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "Capture failed: %s\n", message);
        std::exit(2);
    }
}

template<class Widget>
Widget& child(QWidget& parent, const char* name) {
    auto* widget = parent.findChild<Widget*>(QString::fromLatin1(name));
    require(widget != nullptr, name);
    return *widget;
}

void focus(QLineEdit& editor) {
    editor.setFocus(Qt::TabFocusReason);
    editor.deselect();
    QApplication::processEvents();
    require(editor.hasFocus(), "real editor did not receive focus");
}

void clear(QLineEdit& editor) {
    focus(editor);
    QTest::keyClick(&editor, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClick(&editor, Qt::Key_Delete);
    require(editor.text().isEmpty(), "keyboard clear did not leave empty text");
}

void capture(QDialog& dialog, const char* name) {
    QApplication::processEvents();
    const auto image = dialog.grab();
    require(!image.isNull() && image.save(QString::fromLatin1(name)), name);
    std::printf("%s: %dx%d, DPR %.2f\n", name, image.width(), image.height(), image.devicePixelRatio());
}

}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QLocale::setDefault(QLocale::c());
    QApplication app(argc, argv);
    require(QApplication::platformName() == QStringLiteral("offscreen"), "Qt platform must be offscreen");
    const auto font = QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR") + QStringLiteral("/Fonts/msyh.ttc"));
    const auto families = QFontDatabase::applicationFontFamilies(font);
    require(!families.isEmpty(), "Windows CJK font not available to the offscreen platform");
    auto uiFont = app.font();
    uiFont.setFamilies(families);
    app.setFont(uiFont);
    vg::ui::applyFluentControlsStyle(app);

    ReconPanel panel;
    ReconController::loadSyntheticMetadata(panel);
    panel.show();
    panel.parametersButton()->click();
    auto& dialog = child<QDialog>(panel, "reconParametersDialog");
    dialog.activateWindow();
    QApplication::processEvents();
    require(dialog.isVisible() && dialog.property("vgFluentForm").toBool(), "production form or Fluent scope missing");
    auto& sdd = child<QDoubleSpinBox>(dialog, "reconParamSDD");
    auto& sod = child<QDoubleSpinBox>(dialog, "reconParamSOD");
    auto& angle = child<QDoubleSpinBox>(dialog, "reconParamStartAngle");
    sdd.setValue(875.125);
    sod.setValue(425.25);
    angle.setValue(-12.3456);
    child<QDoubleSpinBox>(dialog, "reconParamPxSize").setValue(0.23);
    child<QDoubleSpinBox>(dialog, "reconParamPySize").setValue(0.31);

    auto& sddText = child<QLineEdit>(sdd, "qt_spinbox_lineedit");
    auto& angleText = child<QLineEdit>(angle, "qt_spinbox_lineedit");
    const auto* millimetres = findExternalUnit(sdd, QStringLiteral("mm"));
    const auto* degrees = findExternalUnit(angle, QStringLiteral("°"));
    require(millimetres && millimetres->isVisible() && degrees && degrees->isVisible(), "external units not visible");
    if (auto* focused = QApplication::focusWidget()) focused->clearFocus();
    capture(dialog, "recon-parameters-normal.png");
    focus(sddText);
    capture(dialog, "recon-parameters-focused.png");
    clear(sddText);
    clear(angleText);
    focus(sddText);
    require(angleText.text().isEmpty() && sddText.text().isEmpty() && millimetres->isVisible() && degrees->isVisible(),
            "both drafts must stay empty with units outside");
    capture(dialog, "recon-parameters-cleared.png");
}
