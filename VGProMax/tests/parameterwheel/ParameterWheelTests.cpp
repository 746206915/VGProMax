#include "../../ui/import/RawImportDialog.h"
#include "../../ui/reconstruction/ReconPanel.h"
#include "../../ui/widgets/WheelNeutralEditors.h"
#include "../../ui/widgets/FluentControlsStyle.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QLineEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QStyleOptionSpinBox>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QtTest/qtestwheel.h>
#include <QVBoxLayout>

#include <array>
#include <cstdio>
#include <cstdlib>

namespace {

using vg::ui::ParameterComboBox;
using vg::ui::ParameterDoubleSpinBox;
using vg::ui::ParameterSpinBox;

void check(bool ok, const char* message, const QWidget* widget = nullptr) {
    if (ok) return;
    const auto name = widget ? widget->objectName().toUtf8() : QByteArray{};
    std::fprintf(stderr, "FAIL: %s [%s]\n", message, name.constData());
    std::exit(1);
}

void show(QWidget& widget) {
    widget.show();
    widget.activateWindow();
    QApplication::processEvents();
}

void wheel(QWidget& target, QPoint point, QPoint angles, QPoint pixels = {}) {
    QWidget* window = target.window();
    QTest::wheelEvent(window->windowHandle(), target.mapTo(window, point), angles, pixels);
}

QPoint spinUpButton(const QAbstractSpinBox& spin) {
    if (spin.buttonSymbols() == QAbstractSpinBox::NoButtons) return spin.rect().center();
    QStyleOptionSpinBox option;
    option.initFrom(&spin);
    option.buttonSymbols = spin.buttonSymbols();
    option.frame = spin.hasFrame();
    option.subControls = QStyle::SC_All;
    return spin.style()->subControlRect(QStyle::CC_SpinBox, &option, QStyle::SC_SpinBoxUp, &spin).center();
}

void checkScrollAndInteraction() {
    QWidget window;
    window.resize(480, 300);
    auto* layout = new QVBoxLayout(&window);
    QLineEdit otherFocus;
    layout->addWidget(&otherFocus);
    QScrollArea area;
    area.setWidgetResizable(true);
    auto* contents = new QWidget;
    contents->setMinimumHeight(1500);
    area.setWidget(contents);
    layout->addWidget(&area);
    auto* rows = new QVBoxLayout(contents);
    ParameterSpinBox integer;
    ParameterDoubleSpinBox real;
    // Exercise the spin-button hit region in the fixture even though the
    // current production theme hides the buttons on these inputs.
    integer.setButtonSymbols(QAbstractSpinBox::UpDownArrows);
    real.setButtonSymbols(QAbstractSpinBox::UpDownArrows);
    integer.setObjectName(QStringLiteral("fixtureInteger"));
    real.setObjectName(QStringLiteral("fixtureReal"));
    integer.setValue(40);
    real.setValue(5.5);
    ParameterComboBox combo;
    combo.setObjectName(QStringLiteral("fixtureCombo"));
    for (int i = 0; i < 40; ++i) combo.addItem(QString::number(i));
    combo.setCurrentIndex(2);
    combo.setMaxVisibleItems(6);
    combo.view()->setMaximumHeight(180);
    QSlider slider(Qt::Horizontal); // Deliberately not a parameter editor.
    slider.setValue(30);
    for (QWidget* editor : std::array<QWidget*, 4>{&integer, &real, &combo, &slider}) rows->addWidget(editor);
    rows->addStretch();
    show(window);
    auto* scroll = area.verticalScrollBar();
    check(scroll->maximum() > 0, "scrollable parent fixture");
    class ViewportWheelObserver final : public QObject {
    public:
        int count = 0;
    private:
        bool eventFilter(QObject*, QEvent* event) override {
            if (event->type() == QEvent::Wheel) ++count;
            return false;
        }
    } observer;
    area.viewport()->installEventFilter(&observer);

    const auto checkWheel = [&](QWidget& editor, QPoint point, const char* property, bool focused, bool pixelDelta) {
        (focused ? editor : static_cast<QWidget&>(otherFocus)).setFocus(Qt::TabFocusReason);
        check(editor.hasFocus() == focused, "test focus state", &editor);
        scroll->setValue(0);
        const auto value = editor.property(property);
        const int previousCount = observer.count;
        if (pixelDelta) wheel(editor, point, {0, -120}, {0, -36});
        else wheel(editor, point, {0, -120});
        check(editor.property(property) == value, "wheel must not edit a parameter", &editor);
        check(observer.count == previousCount + 1, "wheel must reach the parent scroll area exactly once", &editor);
        check(scroll->value() > 0, "parent scroll area moves by its normal wheel step", &editor);
        scroll->setValue(0);
    };
    for (QAbstractSpinBox* spin : std::array<QAbstractSpinBox*, 2>{&integer, &real}) {
        const auto* edit = spin->findChild<QLineEdit*>();
        check(edit != nullptr, "spin editor fixture", spin);
        for (const bool focused : {false, true}) {
            for (const bool pixelDelta : {false, true}) {
                checkWheel(*spin, edit->geometry().center(), "value", focused, pixelDelta);
                checkWheel(*spin, spinUpButton(*spin), "value", focused, pixelDelta);
            }
        }
    }
    for (const bool focused : {false, true}) {
        for (const bool pixelDelta : {false, true}) {
            checkWheel(combo, combo.rect().center(), "currentIndex", focused, pixelDelta);
            checkWheel(combo, {combo.width() - 10, combo.height() / 2}, "currentIndex", focused, pixelDelta);
        }
    }

    auto* edit = integer.findChild<QLineEdit*>();
    integer.setFocus();
    edit->selectAll();
    QTest::keyClicks(edit, "54");
    check(integer.value() == 54, "direct keyboard entry remains enabled");
    QTest::keyClick(&integer, Qt::Key_Down);
    QTest::mouseClick(&integer, Qt::LeftButton, Qt::NoModifier, spinUpButton(integer));
    check(integer.value() == 54, "keyboard step down and mouse step up still work");
    QTest::keyClick(edit, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClick(edit, Qt::Key_Delete);
    otherFocus.setFocus();
    check(edit->text().isEmpty() && integer.value() == 54, "clearing a live number does not change its applied value");
    integer.setFocus();
    QApplication::clipboard()->setText(QStringLiteral("12345"));
    QTest::keyClick(edit, Qt::Key_V, Qt::ControlModifier);
    otherFocus.setFocus();
    check(edit->text() == QStringLiteral("12345") && !integer.hasAcceptableInput() && integer.value() == 54,
          "out-of-range text stays invalid, rather than truncating or applying a value");
    QTest::keyClick(&combo, Qt::Key_Down);
    check(combo.currentIndex() == 3, "closed combo keeps keyboard navigation");
    wheel(slider, slider.rect().center(), {0, 120});
    check(slider.value() > 30, "navigation slider keeps Qt wheel handling");

    QTest::mouseClick(&combo, Qt::LeftButton, Qt::NoModifier, {combo.width() - 10, combo.height() / 2});
    QApplication::processEvents();
    auto* list = combo.view();
    auto* listScroll = list->verticalScrollBar();
    check(list->isVisible() && listScroll->maximum() > 0, "mouse opens a scrollable combo popup");
    const auto before = listScroll->value();
    const auto point = list->viewport()->rect().center();
    wheel(*list->viewport(), point, {0, -120});
    check(list->isVisible() && listScroll->value() > before && combo.currentIndex() == 3,
          "opened popup scrolls without closing or committing a selection");
    const int select = list->indexAt(point).row();
    check(select >= 0 && select != combo.currentIndex(), "different visible popup item after scrolling");
    QTest::qWait(QApplication::doubleClickInterval() + 25);
    auto* popup = list->window();
    const auto inPopup = list->viewport()->mapTo(popup, point);
    QTest::mouseMove(popup->windowHandle(), inPopup);
    QTest::mouseClick(popup->windowHandle(), Qt::LeftButton, Qt::NoModifier, inPopup);
    QApplication::processEvents();
    check(!list->isVisible() && combo.currentIndex() == select, "explicit click selects a popup item");
}

void checkProductionEditorTypes(const QWidget& parent) {
    const auto spins = parent.findChildren<QAbstractSpinBox*>();
    const auto combos = parent.findChildren<QComboBox*>();
    check(!spins.isEmpty() && !combos.isEmpty(), "production input widgets found");
    for (const auto* spin : spins)
        check(dynamic_cast<const ParameterSpinBox*>(spin) || dynamic_cast<const ParameterDoubleSpinBox*>(spin),
              "production spin box uses the shared wheel policy", spin);
    for (const auto* combo : combos)
        check(dynamic_cast<const ParameterComboBox*>(combo), "production combo uses the shared wheel policy", combo);
}

void checkProductionDialogs() {
    for (const int kind : {0, 1}) {
        RawImportDialog dialog(nullptr, QStringLiteral("wheel-test-32x24x16.raw"), kind);
        show(dialog);
        checkProductionEditorTypes(dialog);
        auto* importScroll = dialog.findChild<QScrollArea*>();
        auto* loadAction = dialog.findChild<QPushButton*>(QStringLiteral("acceptRawImport"));
        QComboBox* byteOrder = nullptr;
        for (auto* combo : dialog.findChildren<QComboBox*>())
            if (combo->findData(true) >= 0 && combo->findText(QStringLiteral("小端序")) >= 0) byteOrder = combo;
        check(importScroll && loadAction && byteOrder && dialog.screen() &&
              dialog.height() <= dialog.screen()->availableGeometry().height() &&
              !importScroll->isAncestorOf(loadAction) &&
              dialog.rect().contains(loadAction->mapTo(&dialog, loadAction->rect().bottomRight())),
              "RAW fits the available height, with its footer outside the scroll region");
        const auto finalRowVisible = [&] {
            return importScroll->viewport()->rect().contains(byteOrder->mapTo(importScroll->viewport(), QPoint{})) &&
                   importScroll->viewport()->rect().contains(byteOrder->mapTo(importScroll->viewport(), byteOrder->rect().bottomRight()));
        };
        if (dialog.height() == (kind == 1 ? 550 : 575)) {
            check(finalRowVisible(), "RAW default height displays the complete byte-order row");
        } else {
            auto* vertical = importScroll->verticalScrollBar();
            check(vertical->maximum() > 0, "RAW on a short screen can scroll its form");
            vertical->setValue(vertical->maximum());
            QApplication::processEvents();
            check(finalRowVisible(), "RAW byte-order row is reachable on a short screen");
            vertical->setValue(0);
        }
        for (auto* spin : dialog.findChildren<QAbstractSpinBox*>()) {
            if (!spin->isVisible()) continue;
            spin->setFocus();
            const auto value = spin->property("value");
            wheel(*spin, spinUpButton(*spin), {0, 120});
            check(spin->property("value") == value, "non-scrollable RAW import does not change its numbers", spin);
        }
        for (auto* combo : dialog.findChildren<QComboBox*>()) {
            combo->setFocus();
            const int index = combo->currentIndex();
            wheel(*combo, combo->rect().center(), {0, index == 0 ? -120 : 120});
            check(combo->currentIndex() == index, "non-scrollable RAW import does not change its combo selection", combo);
        }
        if (kind == 1) {
            auto* card = dialog.findChild<QWidget*>(QStringLiteral("rawImportSpacingCard"));
            check(card && !card->isVisible(), "RAW projection has no physical spacing card");
            for (const auto* field : dialog.findChildren<QDoubleSpinBox*>())
                check(!field->isVisible() && !field->isEnabled(), "RAW projection has no editable or tabbable pitch", field);
            loadAction->click();
            const auto request = dialog.loadRequest();
            check(dialog.result() == QDialog::Accepted && request.width == 32 && request.height == 24 && request.depth == 16 &&
                  request.spacingX == 1.0 && request.spacingY == 1.0 && request.spacingZ == 1.0,
                  "RAW projection submits only the layout and a neutral preview ratio");
            continue;
        }
        auto* spacing = dialog.findChild<QDoubleSpinBox*>(QStringLiteral("rawVolumeSpacingX"));
        auto* edit = spacing->findChild<QLineEdit*>();
        check(spacing->suffix().isEmpty() && spacing->prefix().isEmpty(), "spacing contains only the numeric text");
        auto* unit = spacing->parentWidget()->findChild<QLabel*>();
        check(unit && unit->text() == QStringLiteral("mm") && unit->property("vgInputUnit").toBool() && unit->isVisible() &&
              !spacing->styleSheet().isEmpty(),
              "RAW unit is marked and outside the editor");
        spacing->setFocus();
        QTest::keyClick(edit, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(edit, Qt::Key_Delete);
        QTest::keyClick(edit, Qt::Key_Tab);
        loadAction->click();
        check(dialog.isVisible() && edit->text().isEmpty() && dialog.loadRequest().path.isEmpty() &&
              spacing->property("vgInputInvalid").toBool(), "RAW blank stays blank and visibly blocks a request");
        spacing->setFocus();
        QTest::keyClicks(edit, "0.000001");
        QTest::keyClick(edit, Qt::Key_Tab);
        dialog.findChild<QDoubleSpinBox*>(QStringLiteral("rawVolumeSpacingY"))->setValue(2.5);
        dialog.findChild<QDoubleSpinBox*>(QStringLiteral("rawVolumeSpacingZ"))->setValue(3.5);
        const auto request = dialog.loadRequest();
        loadAction->click();
        check(dialog.result() == QDialog::Accepted && request.spacingX == 0.000001 && request.width == 32 &&
              request.spacingY == 2.5 && request.spacingZ == 3.5 &&
              request.headerOffset == 0 && request.frameOffset == 0, "RAW submits exact positive spacing and legal zero defaults");
    }

    RawImportDialog overflow(nullptr, QStringLiteral("wheel-test-100001x24x16.raw"), 0);
    show(overflow);
    bool retainedOverflow = false;
    for (const auto* spin : overflow.findChildren<QSpinBox*>()) {
        if (spin->text() == QStringLiteral("100001") && !spin->hasAcceptableInput()) retainedOverflow = true;
    }
    overflow.findChild<QPushButton*>(QStringLiteral("acceptRawImport"))->click();
    check(retainedOverflow && overflow.isVisible() && overflow.loadRequest().path.isEmpty(),
          "RAW filename width over the limit is not silently clipped or submitted");
    overflow.reject();

    ReconPanel panel;
    show(panel);
    // Construct the parameter dialog after the panel is already shown.
    panel.parametersButton()->click();
    auto* dialog = panel.findChild<QDialog*>(QStringLiteral("reconParametersDialog"));
    check(dialog && dialog->isVisible(), "dynamically created production recon parameter dialog");
    checkProductionEditorTypes(*dialog);
    dialog->resize(dialog->width(), 300); // Force its geometry-page scroll area to scroll.
    QApplication::processEvents();
    auto* tabs = dialog->findChild<QTabWidget*>(QStringLiteral("reconParameterGroups"));
    auto* area = tabs ? qobject_cast<QScrollArea*>(tabs->currentWidget()) : nullptr;
    auto* sdd = dialog->findChild<QDoubleSpinBox*>(QStringLiteral("reconParamSDD"));
    check(area && sdd && area->verticalScrollBar()->maximum() > 0, "production geometry page is scrollable at reduced height");
    wheel(*sdd, sdd->findChild<QLineEdit*>()->geometry().center(), {0, -120});
    check(sdd->value() == 0 && area->verticalScrollBar()->value() > 0, "wheel scrolls actual reconstruction geometry page");
}

void checkRoleSwitchAndRead() {
    using Job = vg::app::AppVolumeLoadJob;
    QTemporaryDir fixture;
    check(fixture.isValid(), "isolated RAW fixture directory");
    const auto path = fixture.filePath(QStringLiteral("padded-2x2x2.raw"));
    {
        QFile raw(path);
        const auto bytes = QByteArray::fromHex("AA0001000200030004DEAD000500060007FFFF");
        check(raw.open(QIODevice::WriteOnly) && raw.write(bytes) == bytes.size(), "write small big-endian padded RAW fixture");
    }

    RawImportDialog dialog(nullptr, path, 0);
    show(dialog);
    auto* kind = dialog.findChild<QComboBox*>(QStringLiteral("rawImportKind"));
    auto* file = dialog.findChild<QLineEdit*>(QStringLiteral("rawImportPath"));
    auto* volumeX = dialog.findChild<QDoubleSpinBox*>(QStringLiteral("rawVolumeSpacingX"));
    auto* volumeY = dialog.findChild<QDoubleSpinBox*>(QStringLiteral("rawVolumeSpacingY"));
    auto* volumeZ = dialog.findChild<QDoubleSpinBox*>(QStringLiteral("rawVolumeSpacingZ"));
    auto* tiffX = dialog.findChild<QDoubleSpinBox*>(QStringLiteral("tiffProjectionSpacingX"));
    auto* tiffY = dialog.findChild<QDoubleSpinBox*>(QStringLiteral("tiffProjectionSpacingY"));
    check(kind && file && volumeX && volumeY && volumeZ && tiffX && tiffY, "find role-specific inputs");
    for (auto* field : dialog.findChildren<QSpinBox*>()) {
        if (field->accessibleName().startsWith(QStringLiteral("文件头偏移"))) field->setValue(1);
        if (field->accessibleName().startsWith(QStringLiteral("帧间偏移"))) field->setValue(2);
    }
    for (auto* combo : dialog.findChildren<QComboBox*>()) {
        const int scalar = combo->findText(QStringLiteral("UInt16"));
        const int endian = combo->findText(QStringLiteral("大端序"));
        if (scalar >= 0) combo->setCurrentIndex(scalar);
        if (endian >= 0) combo->setCurrentIndex(endian);
    }
    volumeX->findChild<QLineEdit*>()->setText(QStringLiteral("invalid"));
    volumeY->setValue(2.5);
    volumeZ->setValue(3.75);
    check(dialog.loadRequest().path.isEmpty(), "volume still rejects its invalid spacing");
    kind->setCurrentIndex(kind->findData(1));
    const auto projection = dialog.loadRequest();
    check(!projection.path.isEmpty() && projection.headerOffset == 1 && projection.frameOffset == 2 &&
          projection.type == RawScalarType::UInt16 && projection.sourceBigEndian &&
          projection.spacingX == 1.0 && projection.spacingY == 1.0 &&
          !volumeX->isEnabled() && !tiffX->isEnabled(), "RAW ignores an invalid volume draft and keeps all byte-layout fields");
    kind->setFocus();
    for (int i = 0; i < 14; ++i) {
        auto* focus = QApplication::focusWidget();
        check(focus && !dialog.findChild<QWidget*>(QStringLiteral("rawImportSpacingCard"))->isAncestorOf(focus),
              "RAW projection Tab skips all spacing entries");
        QTest::keyClick(focus, Qt::Key_Tab);
    }

    file->setText(fixture.filePath(QStringLiteral("projection.tif")));
    check(tiffX->isVisible() && tiffY->isEnabled() && !volumeX->isVisible() &&
          tiffX->value() == 1.0 && tiffY->value() == 1.0, "TIFF projection preserves independent pitch inputs");
    tiffX->setValue(0.65);
    tiffY->setValue(0.45);
    const auto tiff = dialog.loadRequest();
    check(tiff.format == Job::Format::Tiff && tiff.width == 0 && tiff.height == 0 &&
          tiff.headerOffset == 0 && tiff.spacingX == 0.65 && tiff.spacingY == 0.45,
          "TIFF keeps its aspect ratio and metadata-based layout");
    file->setText(path);
    check(dialog.loadRequest().spacingX == 1.0 && dialog.loadRequest().spacingY == 1.0,
          "a TIFF pitch draft does not become RAW detector calibration");
    kind->setCurrentIndex(kind->findData(0));
    check(volumeX->isVisible() && !volumeX->hasAcceptableInput() && volumeY->value() == 2.5 && volumeZ->value() == 3.75,
          "switching back restores the volume's independent XYZ draft");
    volumeX->setValue(0.2);
    const auto volume = dialog.loadRequest();
    dialog.reject();

    Job job;
    const auto read = [&](Job::Request request, Job::Target target) {
        request.target = target; // MainWindow selects this from the accepted role.
        const auto token = job.start(request);
        const auto waitFor = [&](Job::Phase expected) {
            QElapsedTimer timer;
            timer.start();
            for (;;) {
                const auto view = job.snapshot();
                if (view.phase == expected) return true;
                if (view.phase == Job::Phase::Failed || view.phase == Job::Phase::Cancelled || timer.elapsed() > 3000) {
                    std::fprintf(stderr, "I/O: %s\n", qPrintable(view.error));
                    return false;
                }
                QThread::msleep(1);
            }
        };
        check(token && waitFor(Job::Phase::AwaitingRetirement) && job.confirmRetired(token) && waitFor(Job::Phase::Ready),
              "synthetic RAW reaches Ready through the real app loader");
        return token;
    };
    vg::app::AppProjectionInput::Ptr pixels;
    check(job.takeProjectionResult(read(projection, Job::Target::Projection), &pixels) && pixels &&
          pixels->pixelSpacingX() == 1.0 && pixels->pixelSpacingY() == 1.0 &&
          pixels->uint16Pixels().size() == 8 && pixels->uint16Pixels()[0] == 1 &&
          pixels->uint16Pixels()[4] == 5 && pixels->uint16Pixels()[7] == 65535,
          "actual RAW projection preserves endian, offsets, first/last frame and 1:1 preview metadata");
    pixels.reset();
    RawVolumeData loaded;
    check(job.takeResult(read(volume, Job::Target::Volume), &loaded) && loaded.bytes.size() == 16 &&
          loaded.spacingX == 0.2 && loaded.spacingY == 2.5 && loaded.spacingZ == 3.75,
          "actual RAW volume retains XYZ anisotropy");
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    check(QApplication::platformName() == QStringLiteral("offscreen"), "offscreen only");
    QApplication::setStyle(QStringLiteral("Fusion"));
    vg::ui::applyFluentControlsStyle(app);
    checkScrollAndInteraction();
    checkProductionDialogs();
    checkRoleSwitchAndRead();
    std::puts("PASS: wheel-neutral forms, native popup/keyboard/click, RAW nullable/precision/range, and reconstruction parent scrolling.");
}
