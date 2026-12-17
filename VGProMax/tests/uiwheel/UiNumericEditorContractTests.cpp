#include "../../ui/import/RawImportDialog.h"
#include "../../ui/reconstruction/ReconPanel.h"
#include "../../ui/widgets/FluentControlsStyle.h"
#include "ExternalUnitTestHelper.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFile>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QSet>
#include <QSpinBox>
#include <QStyleOptionComboBox>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QtTest/qtestkeyboard.h>
#include <QtTest/qtestmouse.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <tuple>

class ReconController {
public:
    static void loadSyntheticMetadata(ReconPanel& panel, const std::array<unsigned int, 3>& dimensions = {23, 17, 41}) {
        panel.setProjectionInput(dimensions, {});
    }
};

namespace {

void require(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "FIXTURE ERROR: %s\n", message);
        std::exit(2);
    }
}

struct Results {
    int failures = 0;

    void expect(bool ok, const char* name, const char* assertion) {
        std::printf("%s: %s / %s\n", ok ? "PASS" : "FAIL", name, assertion);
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
}

QDialog& open(ReconPanel& panel) {
    panel.parametersButton()->click();
    auto& dialog = child<QDialog>(panel, "reconParametersDialog");
    show(dialog);
    return dialog;
}

QLineEdit& textEditor(QAbstractSpinBox& editor) { return child<QLineEdit>(editor, "qt_spinbox_lineedit"); }

void selectTab(QDialog& dialog, int page) {
    child<QTabWidget>(dialog, "reconParameterGroups").setCurrentIndex(page);
    QApplication::processEvents();
}

void typeText(QLineEdit& edit, const QString& text) {
    edit.setFocus(Qt::OtherFocusReason);
    QTest::keyClick(&edit, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClicks(&edit, text);
}

bool inside(const QWidget& parent, const QWidget* widget) {
    return widget == &parent || (widget && parent.isAncestorOf(widget));
}

void checkFormerStepper(Results& results, QAbstractSpinBox& editor, const char* name) {
    auto* window = editor.window();
    require(window->windowHandle() && editor.isVisible(), "offscreen numeric input not reachable");
    int changes = 0;
    QObject listener;
    if (auto* integer = qobject_cast<QSpinBox*>(&editor))
        QObject::connect(integer, &QSpinBox::valueChanged, &listener, [&] { ++changes; });
    else
        QObject::connect(qobject_cast<QDoubleSpinBox*>(&editor), &QDoubleSpinBox::valueChanged,
                         &listener, [&] { ++changes; });
    results.expect(editor.buttonSymbols() == QAbstractSpinBox::NoButtons, name, "production spinbox requests no mouse steppers");
    const auto original = textEditor(editor).text();
    for (const int inset : {6, 12}) {
        for (const int y : {editor.height() / 4, editor.height() * 3 / 4}) {
            const auto point = editor.mapTo(window, QPoint(editor.width() - inset, y));
            require(inside(editor, window->childAt(point)), "old stepper test point does not hit the actual input");
            QTest::mouseClick(window->windowHandle(), Qt::LeftButton, Qt::NoModifier, point);
            QApplication::processEvents();
            results.expect(textEditor(editor).text() == original && changes == 0, name, "former stepper position does not change text or value");
        }
    }
}

void checkUnitAndCopy(Results& results, QAbstractSpinBox& editor, const QString& unit, const char* name) {
    auto& edit = textEditor(editor);
    bool isNumeric = false;
    QLocale::c().toDouble(edit.text(), &isNumeric);
    edit.setFocus(Qt::OtherFocusReason);
    QApplication::clipboard()->clear();
    QTest::keyClick(&edit, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClick(&edit, Qt::Key_C, Qt::ControlModifier);
    results.expect(isNumeric && QApplication::clipboard()->text() == edit.text(), name, "entry and Ctrl+C are numbers only");
    if (!unit.isEmpty()) {
        const auto* label = findExternalUnit(editor, unit);
        results.expect(label && label->isVisible(), name, "matching external unit is visible");
    }
}

bool clearAndLeave(Results& results, QAbstractSpinBox& editor, const QString& unit, const char* name) {
    auto& edit = textEditor(editor);
    edit.setFocus(Qt::OtherFocusReason);
    QTest::keyClick(&edit, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClick(&edit, Qt::Key_Delete);
    const bool cleared = edit.text().isEmpty();
    results.expect(cleared, name, "Ctrl+A/Delete clears all text");
    QTest::keyClick(&edit, Qt::Key_Tab);
    QApplication::processEvents();
    const auto* focus = QApplication::focusWidget();
    results.expect(focus && focus != &editor && !editor.isAncestorOf(focus), name, "Tab really leaves the field");
    results.expect(edit.text().isEmpty(), name, "field stays empty after focus loss");
    if (!unit.isEmpty()) {
        const auto* label = findExternalUnit(editor, unit);
        results.expect(label && label->isVisible(), name, "unit stays visible when the field is empty");
    }
    return cleared && edit.text().isEmpty();
}

struct TestCase {
    const char* name;
    int page;
    double oldAngle;
    const char* unit;
    const char* replacement;
    double expected;
    int decimals;
    double (*read)(const ReconParam&);
};

auto snapshotKey(const ReconPanel::ReconstructionSettings& settings) {
    const auto& param = settings.parameters;
    const auto& field = settings.brightField;
    return std::tuple{param.lightImage, param.ImageWidth, param.ImageHeight, param.ImageFullWidth, param.ImageFullHeight,
                      param.ImageQuantity, param.RotateDirection, param.StartAngle, param.AngleExtent, param.SDD, param.SOD,
                      param.DetectorOffsetV, param.DetectorOffsetH, param.AxisRotateX, param.AxisRotateY, param.AxisOffsetH,
                      param.PxSize, param.PySize, param.DataType, param.Rxn, param.Ryn, param.Rzn, param.RxStep, param.RyStep,
                      param.RzStep, param.VoxelxOffset, param.VoxelyOffset, param.VoxelzOffset, param.VoxelxRotate,
                      param.VoxelyRotate, param.VoxelzRotate, param.deviceId, settings.backend,
                      field.path, field.width, field.height, field.sourceBigEndian, field.headerOffset};
}

void checkRecon(Results& results, const TestCase& test) {
    ReconPanel panel;
    show(panel);
    ReconController::loadSyntheticMetadata(panel);
    auto& initial = open(panel);
    child<QDoubleSpinBox>(initial, "reconParamSDD").setValue(900.25);
    child<QDoubleSpinBox>(initial, "reconParamSOD").setValue(500.25);
    child<QDoubleSpinBox>(initial, "reconParamPxSize").setValue(0.000001);
    child<QDoubleSpinBox>(initial, "reconParamPySize").setValue(0.125);
    child<QDoubleSpinBox>(initial, "reconParamStartAngle").setValue(test.oldAngle);
    child<QPushButton>(initial, "acceptReconParameters").click();
    require(initial.result() == QDialog::Accepted && panel.startButton()->isEnabled(), "valid no-bright-field baseline did not confirm");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    const auto baseline = panel.reconstructionSettings();
    require(baseline.brightField.path.isEmpty(), "baseline unexpectedly selected a bright field");

    int saves = 0, starts = 0;
    QObject context;
    QObject::connect(&panel, &ReconPanel::parametersChanged, &context, [&] { ++saves; });
    QObject::connect(&panel, &ReconPanel::startRequested, &context, [&] { ++starts; });
    auto& dialog = open(panel);
    selectTab(dialog, test.page);
    auto& editor = child<QAbstractSpinBox>(dialog, test.name);
    const auto unit = QString::fromUtf8(test.unit);
    if (const auto* real = qobject_cast<QDoubleSpinBox*>(&editor))
        results.expect(real->decimals() == test.decimals, test.name, "original decimal precision retained");
    if (qstrcmp(test.name, "reconParamCountX") == 0 || qstrcmp(test.name, "reconParamSDD") == 0)
        checkFormerStepper(results, editor, test.name);
    checkUnitAndCopy(results, editor, unit, test.name);
    clearAndLeave(results, editor, unit, test.name);
    selectTab(dialog, 1);
    selectTab(dialog, test.page);
    results.expect(textEditor(editor).text().isEmpty(), test.name, "switching tabs does not restore the old value");

    auto& accept = child<QPushButton>(dialog, "acceptReconParameters");
    accept.click();
    const auto afterRejected = panel.reconstructionSettings();
    const bool rejected = dialog.result() != QDialog::Accepted;
    results.expect(rejected && saves == 0 && starts == 0 && !panel.startButton()->isEnabled() &&
                       snapshotKey(afterRejected) == snapshotKey(baseline),
                   test.name, "missing required field cannot save or start and keeps the confirmed snapshot");
    if (!rejected) return;

    typeText(textEditor(editor), QString::fromLatin1(test.replacement));
    QTest::keyClick(&textEditor(editor), Qt::Key_Tab);
    QApplication::processEvents();
    accept.click();
    const auto repaired = panel.reconstructionSettings();
    const double expected = test.decimals == 0 ? test.expected : static_cast<float>(test.expected);
    results.expect(dialog.result() == QDialog::Accepted && saves == 1 && starts == 0 && panel.startButton()->isEnabled() &&
                       test.read(repaired.parameters) == expected && repaired.brightField.path.isEmpty() &&
                       repaired.parameters.PxSize == static_cast<float>(0.000001),
                   test.name, "replacement confirms without bright field and preserves a positive spacing boundary");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

QComboBox& rawCombo(RawImportDialog& dialog, const QString& item) {
    for (auto* combo : dialog.findChildren<QComboBox*>()) {
        if (combo->findText(item) >= 0) return *combo;
    }
    require(false, "RAW selector missing");
    std::abort();
}

void showRaw(RawImportDialog& dialog) {
    show(dialog);
    auto& scalar = rawCombo(dialog, QStringLiteral("UInt16"));
    scalar.setCurrentIndex(scalar.findText(QStringLiteral("UInt16")));
}

void chooseByArrow(Results& results, QComboBox& combo, const QString& choice, const char* name) {
    QStyleOptionComboBox options;
    options.initFrom(&combo);
    options.frame = combo.hasFrame();
    options.editable = combo.isEditable();
    const auto arrow = combo.style()->subControlRect(QStyle::CC_ComboBox, &options, QStyle::SC_ComboBoxArrow, &combo);
    require(arrow.isValid() && combo.rect().contains(arrow.center()), "combo does not expose arrow geometry");
    auto* window = combo.window();
    const auto click = combo.mapTo(window, arrow.center());
    require(inside(combo, window->childAt(click)), "actual combo arrow is not reachable");
    QTest::mouseClick(window->windowHandle(), Qt::LeftButton, Qt::NoModifier, click);
    QApplication::processEvents();
    auto* view = combo.view();
    const bool opened = view && view->isVisible();
    results.expect(opened, name, "clicking production dropdown arrow opens popup");
    if (!opened) return;
    const auto index = combo.model()->index(combo.findText(choice), combo.modelColumn(), combo.rootModelIndex());
    const auto rect = view->visualRect(index);
    require(index.isValid() && rect.isValid(), "requested combo item not rendered");
    QTest::qWait(QApplication::doubleClickInterval() + 25);
    auto* popup = view->window();
    const auto itemPosition = view->viewport()->mapTo(popup, rect.center());
    QTest::mouseMove(popup->windowHandle(), itemPosition);
    QTest::mouseClick(popup->windowHandle(), Qt::LeftButton, Qt::NoModifier, itemPosition);
    QApplication::processEvents();
    results.expect(combo.currentText() == choice && !view->isVisible(), name, "production popup click changes selection and closes it");
}

QList<QSpinBox*> rawOffsets(RawImportDialog& dialog) {
    QList<QSpinBox*> offsets;
    for (auto* field : dialog.findChildren<QSpinBox*>()) {
        if (findExternalUnit(*field, QStringLiteral("B"))) offsets.append(field);
    }
    require(offsets.size() == 2, "RAW byte-offset fields missing");
    return offsets;
}

QDoubleSpinBox& rawVolumeSpacing(RawImportDialog& dialog, QChar axis) {
    for (const auto* label : dialog.findChildren<QLabel*>()) {
        if (label->text() != QStringLiteral("体素 %1 间距").arg(axis)) continue;
        if (auto* spacing = qobject_cast<QDoubleSpinBox*>(label->buddy())) return *spacing;
    }
    require(false, "RAW volume spacing editor missing");
    std::abort();
}

QSpinBox& rawWidth(RawImportDialog& dialog) {
    for (const auto* label : dialog.findChildren<QLabel*>()) {
        if (label->text() != QStringLiteral("宽度")) continue;
        if (auto* spin = qobject_cast<QSpinBox*>(label->buddy())) return *spin;
    }
    require(false, "RAW width editor missing");
    std::abort();
}

void checkRawDefaults(Results& results, const QString& path) {
    RawImportDialog dialog(nullptr, path, 0);
    showRaw(dialog);
    const auto offsets = rawOffsets(dialog);
    for (auto* field : offsets)
        results.expect(textEditor(*field).text() == QStringLiteral("0") && field->hasAcceptableInput() && field->value() == 0,
                       qPrintable(field->accessibleName()), "first open has valid, untouched zero");
    checkFormerStepper(results, rawWidth(dialog), "RAW width");
    for (const auto axis : QStringLiteral("XYZ")) {
        auto& spacing = rawVolumeSpacing(dialog, axis);
        results.expect(spacing.isVisible() && spacing.decimals() == 6, "RAW volume spacing", "enabled role has six decimals and a visible field");
        if (axis == QLatin1Char('X')) {
            checkFormerStepper(results, spacing, "RAW volume X spacing");
            checkUnitAndCopy(results, spacing, QStringLiteral("mm"), "RAW volume X spacing");
        }
        typeText(textEditor(spacing), axis == QLatin1Char('X') ? QStringLiteral("0.000001") :
                                     axis == QLatin1Char('Y') ? QStringLiteral("0.123456") : QStringLiteral("2.345678"));
        QTest::keyClick(&textEditor(spacing), Qt::Key_Tab);
    }
    child<QPushButton>(dialog, "acceptRawImport").click();
    const auto request = dialog.loadRequest();
    results.expect(!dialog.isProjection() && dialog.result() == QDialog::Accepted && request.path == path && request.width == 3 &&
                       request.height == 2 && request.depth == 4 && request.type == RawScalarType::UInt16 && request.spacingX == 0.000001 &&
                       request.spacingY == 0.123456 && request.spacingZ == 2.345678 && request.headerOffset == 0 && request.frameOffset == 0,
                   "RAW volume minimum spacing", "Load preserves three non-equal values and both untouched zero offsets");
}

void checkRawCleared(Results& results, const QString& path, int offsetIndex) {
    RawImportDialog dialog(nullptr, path, offsetIndex < 0 ? 0 : 1);
    showRaw(dialog);
    auto& field = offsetIndex < 0 ? static_cast<QAbstractSpinBox&>(rawVolumeSpacing(dialog, QLatin1Char('X')))
                                  : static_cast<QAbstractSpinBox&>(*rawOffsets(dialog)[offsetIndex]);
    const auto unit = offsetIndex < 0 ? QStringLiteral("mm") : QStringLiteral("B");
    const auto name = field.accessibleName().toUtf8();
    checkUnitAndCopy(results, field, unit, name.constData());
    clearAndLeave(results, field, unit, name.constData());
    auto& load = child<QPushButton>(dialog, "acceptRawImport");
    load.click();
    results.expect(dialog.result() != QDialog::Accepted && textEditor(field).text().isEmpty() && dialog.loadRequest().path.isEmpty(),
                   name.constData(), "deliberately deleted value stays empty and cannot make a request");
}

void checkProjectionFocus(Results& results, RawImportDialog& dialog) {
    const auto spacing = dialog.findChildren<QDoubleSpinBox*>();
    bool spacingVisible = false;
    for (const auto* field : spacing) spacingVisible |= field->isVisible();
    for (const auto* label : dialog.findChildren<QLabel*>()) {
        if (!label->isVisible()) continue;
        spacingVisible |= label->text() == QStringLiteral("物理间距") || label->text() == QStringLiteral("mm") ||
                          label->text().contains(QStringLiteral("列间距")) || label->text().contains(QStringLiteral("行间距"));
    }
    results.expect(!spacingVisible, "RAW projection", "no spacing input, label or container is visible");
    auto& start = rawCombo(dialog, QStringLiteral("投影图"));
    for (const bool backwards : {false, true}) {
        start.setFocus(Qt::OtherFocusReason);
        QSet<QWidget*> visited;
        bool spacingFocused = false, fullCycle = false;
        while (auto* focus = QApplication::focusWidget()) {
            if (!inside(dialog, focus) || visited.contains(focus)) { fullCycle = focus == &start; break; }
            visited.insert(focus);
            for (const auto* field : spacing) spacingFocused |= inside(*field, focus);
            QTest::keyClick(focus, backwards ? Qt::Key_Backtab : Qt::Key_Tab, backwards ? Qt::ShiftModifier : Qt::NoModifier);
            QApplication::processEvents();
        }
        results.expect(fullCycle && visited.size() >= 8 && !spacingFocused, "RAW projection",
                       backwards ? "complete Shift+Tab cycle skips spacing" : "complete Tab cycle skips spacing");
    }
}

void checkProjection(Results& results, const QString& path, bool padded) {
    RawImportDialog dialog(nullptr, path, padded ? 0 : 1);
    showRaw(dialog);
    auto& load = child<QPushButton>(dialog, "acceptRawImport");
    if (padded) {
        typeText(textEditor(rawVolumeSpacing(dialog, QLatin1Char('X'))), QStringLiteral("0.345678"));
        auto& y = textEditor(rawVolumeSpacing(dialog, QLatin1Char('Y')));
        typeText(y, QString{});
        QTest::keyClick(&y, Qt::Key_Delete);
        require(y.text().isEmpty(), "volume-only draft was not cleared");
        chooseByArrow(results, rawCombo(dialog, QStringLiteral("投影图")), QStringLiteral("投影图"), "RAW role");
        chooseByArrow(results, rawCombo(dialog, QStringLiteral("大端序")), QStringLiteral("大端序"), "RAW byte order");
        const auto offsets = rawOffsets(dialog);
        typeText(textEditor(*offsets[0]), QStringLiteral("13"));
        typeText(textEditor(*offsets[1]), QStringLiteral("5"));
    }
    checkProjectionFocus(results, dialog);
    for (auto* editor : rawOffsets(dialog))
        if (!padded) results.expect(textEditor(*editor).text() == QStringLiteral("0"), "RAW projection", "untouched offset displays zero");
    load.click();
    const auto request = dialog.loadRequest();
    results.expect(dialog.isProjection() && dialog.result() == QDialog::Accepted && request.path == path &&
                   request.format == vg::app::AppVolumeLoadJob::Format::Raw && request.width == 3 && request.height == 2 && request.depth == 4 &&
                   request.type == RawScalarType::UInt16 && request.sourceBigEndian == padded && request.headerOffset == (padded ? 13U : 0U) &&
                   request.frameOffset == (padded ? 5U : 0U) && request.spacingX == 1.0 && request.spacingY == 1.0 && request.spacingZ == 1.0,
                   "RAW projection", padded ? "switched role ignores blank and non-default volume spacing and preserves byte layout"
                                            : "first open accepts a legal RAW with default offsets and no spacing entry");
    const RawVolumeLayout layout{request.width, request.height, request.depth, request.type, request.sourceBigEndian,
                                 request.headerOffset, request.frameOffset};
    RawVolumeData decoded;
    const bool read = ReadRawVolume(request.path, layout, &decoded, nullptr) == RawVolumeReadStatus::Success;
    std::uint16_t first = 0, last = 0;
    if (decoded.bytes.size() == 48) {
        std::memcpy(&first, decoded.bytes.constData(), sizeof(first));
        std::memcpy(&last, decoded.bytes.constData() + 46, sizeof(last));
    }
    results.expect(read && decoded.bytes.size() == 48 && first == 0x1201 && last == 0x1218, "RAW projection",
                   "production RAW reader decodes the synthetic file with the submitted layout");

    if (padded) {
        ReconPanel panel;
        ReconController::loadSyntheticMetadata(panel, {request.width, request.height, request.depth});
        show(panel);
        auto& parameters = open(panel);
        child<QDoubleSpinBox>(parameters, "reconParamSDD").setValue(900.0);
        child<QDoubleSpinBox>(parameters, "reconParamSOD").setValue(500.0);
        typeText(textEditor(child<QDoubleSpinBox>(parameters, "reconParamPxSize")), QStringLiteral("0.251234"));
        typeText(textEditor(child<QDoubleSpinBox>(parameters, "reconParamPySize")), QStringLiteral("0.432109"));
        child<QPushButton>(parameters, "acceptReconParameters").click();
        const auto p = panel.reconstructionSettings().parameters;
        results.expect(parameters.result() == QDialog::Accepted && p.ImageWidth == request.width && p.ImageHeight == request.height &&
                       p.ImageQuantity == request.depth && p.PxSize == 0.251234F && p.PySize == 0.432109F,
                       "FDK calibration source", "projection dimensions and independently typed detector pitch in real ReconPanel snapshot");
    }
}

void writeRaw(const QString& path, bool padded) {
    QByteArray contents(padded ? 13 : 0, '\x67');
    for (int sample = 1; sample <= 24; ++sample) {
        if (padded && sample > 1 && (sample - 1) % 6 == 0) contents.append(QByteArray(5, '\x53'));
        contents.append(padded ? '\x12' : static_cast<char>(sample));
        contents.append(padded ? static_cast<char>(sample) : '\x12');
    }
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size(), "cannot write small UInt16 RAW fixture");
}

void checkRaw(Results& results) {
    QTemporaryDir fixture(QDir::current().filePath(QStringLiteral("raw-editor-XXXXXX")));
    require(fixture.isValid(), "cannot create RAW fixture directory");
    const auto path = fixture.filePath(QStringLiteral("synthetic_3x2x4.raw"));
    const auto paddedPath = fixture.filePath(QStringLiteral("padded_3x2x4.raw"));
    writeRaw(path, false);
    writeRaw(paddedPath, true);
    checkRawDefaults(results, path);
    checkRawCleared(results, path, -1);
    checkRawCleared(results, path, 0);
    checkRawCleared(results, path, 1);
    checkProjection(results, path, false);
    checkProjection(results, paddedPath, true);
}

}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QLocale::setDefault(QLocale::c());
    QApplication app(argc, argv);
    require(QApplication::platformName() == QStringLiteral("offscreen"), "Qt platform must be offscreen");
    vg::ui::applyFluentControlsStyle(app);
    Results results;
    constexpr TestCase cases[]{
        {"reconParamCountX", 2, 0, "", "27", 27, 0, [](const ReconParam& settings) -> double { return settings.Rxn; }},
        {"reconParamSDD", 0, 0, "mm", "987.4321", 987.4321, 4, [](const ReconParam& settings) -> double { return settings.SDD; }},
        {"reconParamStartAngle", 0, 0, "°", "0", 0, 4, [](const ReconParam& settings) -> double { return settings.StartAngle; }},
        {"reconParamStartAngle", 0, -12.3456, "°", "-21.2501", -21.2501, 4,
         [](const ReconParam& settings) -> double { return settings.StartAngle; }},
    };
    if (!app.arguments().contains(QStringLiteral("--raw-only")))
        for (const auto& test : cases) checkRecon(results, test);
    checkRaw(results);
    std::printf("UI numeric editor contract: %d failures (form and synthetic RAW decoder only; no MainWindow, FDK, Vulkan or physical desktop).\n", results.failures);
    return results.failures ? 1 : 0;
}
