#include "../../ui/reconstruction/ReconPanel.h"
#include "../../ui/widgets/FluentControlsStyle.h"

#include <QAccessible>
#include <QApplication>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QVBoxLayout>

#include <cstdio>
#include <cstdlib>

// Friend fixture; this binary deliberately does not link the controller or FDK.
class ReconController {
public:
    static void setProjection(ReconPanel& panel, unsigned int width, unsigned int height, unsigned int count) {
        panel.setProjectionDimensions(width, height, width, height, count);
        panel.setProjectionInput({width, height, count}, {});
    }
};

static void check(bool ok, const char* message) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

template<class Widget> static Widget* control(const QObject& parent, const char* name) {
    auto* object = parent.findChild<Widget*>(QString::fromLatin1(name));
    check(object != nullptr, name);
    return object;
}

static QDialog& openParameters(ReconPanel& panel) {
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    check(panel.parametersButton()->isEnabled(), "parameter button enabled while idle");
    panel.parametersButton()->click();
    auto* dialog = control<QDialog>(panel, "reconParametersDialog");
    check(dialog->isVisible() && !panel.parametersButton()->isEnabled() && !panel.startButton()->isEnabled(),
          "one dialog, start cannot be used while editing");
    return *dialog;
}

static void createFixture(const QString& path, qint64 size) {
    QFile file(path);
    check(file.open(QIODevice::WriteOnly) && file.resize(size), "create small test fixture");
}

static void checkOptionalBrightField(const QString& rawPath) {
    ReconPanel panel;
    panel.show();
    ReconController::setProjection(panel, 16, 12, 24);
    int starts = 0;
    ReconPanel::ReconstructionSettings submitted;
    QObject::connect(&panel, &ReconPanel::startRequested, &panel, [&] { ++starts; submitted = panel.reconstructionSettings(); });

    auto& geometry = openParameters(panel);
    control<QDoubleSpinBox>(geometry, "reconParamSDD")->setValue(900);
    control<QDoubleSpinBox>(geometry, "reconParamSOD")->setValue(400);
    control<QDoubleSpinBox>(geometry, "reconParamPxSize")->setValue(0.2);
    control<QDoubleSpinBox>(geometry, "reconParamPySize")->setValue(0.2);
    check(control<QTabWidget>(geometry, "reconParameterGroups")->currentIndex() == 0 &&
          control<QLineEdit>(geometry, "reconBrightFieldPath")->text().isEmpty() &&
          !control<QSpinBox>(geometry, "reconBrightFieldHeader")->isEnabled() &&
          !control<QPushButton>(geometry, "clearReconBrightField")->isEnabled(),
          "new projection has no bright field and disables unused RAW layout");
    control<QPushButton>(geometry, "acceptReconParameters")->click();
    check(!geometry.isVisible() && panel.startButton()->isEnabled() && starts == 0,
          "valid geometry saves without visiting Correction, and OK does not start");
    panel.startButton()->click();
    check(starts == 1 && submitted.brightField.path.isEmpty() && submitted.parameters.lightImage == nullptr,
          "no bright-field file emits a start with the default light-image descriptor");

    createFixture(rawPath, 32 + 16 * 12 * 2);
    const auto chooseRaw = [&] {
        auto& dialog = openParameters(panel);
        control<QTabWidget>(dialog, "reconParameterGroups")->setCurrentIndex(1);
        control<QLineEdit>(dialog, "reconBrightFieldPath")->setText(rawPath);
        control<QSpinBox>(dialog, "reconBrightFieldHeader")->setValue(32);
        control<QPushButton>(dialog, "acceptReconParameters")->click();
    };
    chooseRaw();
    check(!panel.reconstructionSettings().brightField.path.isEmpty(), "explicit bright-field file saved");
    ReconController::setProjection(panel, 16, 12, 24);
    check(panel.reconstructionSettings().brightField.path.isEmpty() && panel.startButton()->isEnabled(),
          "same-size replacement starts with no bright field");
    chooseRaw();
    const auto selected = panel.reconstructionSettings().brightField;
    check(!selected.path.isEmpty() && selected.headerOffset == 32 && QFile::remove(rawPath), "remove only the test's selected RAW file");
    panel.startButton()->click();
    check(starts == 1 && panel.errorLabel()->text().contains(QStringLiteral("明场文件不存在")),
          "a vanished selected file reports an error instead of silently starting with the default");

    auto& cancelled = openParameters(panel);
    control<QPushButton>(cancelled, "clearReconBrightField")->click();
    check(control<QLineEdit>(cancelled, "reconBrightFieldPath")->text().isEmpty(), "Clear edits the draft path");
    control<QPushButton>(cancelled, "cancelReconParameters")->click();
    check(panel.reconstructionSettings().brightField.path == selected.path && !panel.startButton()->isEnabled(),
          "cancelling Clear keeps the previously selected path and its error");

    auto& cleared = openParameters(panel);
    control<QTabWidget>(cleared, "reconParameterGroups")->setCurrentIndex(1);
    control<QPushButton>(cleared, "clearReconBrightField")->click();
    auto* header = control<QSpinBox>(cleared, "reconBrightFieldHeader");
    header->findChild<QLineEdit*>()->setText(QStringLiteral("invalid"));
    check(!header->isEnabled() && !header->hasAcceptableInput(), "unused RAW field is disabled with an invalid editor value");
    control<QPushButton>(cleared, "acceptReconParameters")->click();
    const auto empty = panel.reconstructionSettings().brightField;
    check(!cleared.isVisible() && empty.path.isEmpty() && empty.headerOffset == 0 &&
          panel.startButton()->isEnabled() && starts == 1, "confirming Clear ignores unused RAW fields and does not start");
    panel.startButton()->click();
    check(starts == 2 && submitted.brightField.path.isEmpty() && submitted.parameters.lightImage == nullptr,
          "cleared stale path no longer blocks a start without a bright-field file");
}

static void checkFdkOnlyConfiguration(const QString& parameterPath) {
    ReconPanel panel;
    ReconController::setProjection(panel, 16, 12, 2);
    auto& dialog = openParameters(panel);
    control<QDoubleSpinBox>(dialog, "reconParamSDD")->setValue(900);
    control<QDoubleSpinBox>(dialog, "reconParamSOD")->setValue(400);
    control<QDoubleSpinBox>(dialog, "reconParamPxSize")->setValue(0.2);
    control<QDoubleSpinBox>(dialog, "reconParamPySize")->setValue(0.2);
    control<QPushButton>(dialog, "acceptReconParameters")->click();
    check(!dialog.isVisible() && panel.validateParameters(),
          "valid FDK geometry is accepted");

    auto& fdk = openParameters(panel);
    auto* tabs = control<QTabWidget>(fdk, "reconParameterGroups");
    tabs->setCurrentIndex(3);
    check(!fdk.findChild<QComboBox*>(QStringLiteral("reconParamAlgorithm")) &&
          !fdk.findChild<QSpinBox*>(QStringLiteral("reconParamIterations")) &&
          !fdk.findChild<QDoubleSpinBox*>(QStringLiteral("reconParamRelaxation")) &&
          !fdk.findChild<QSpinBox*>(QStringLiteral("reconParamSubsetCount")),
          "reconstruction settings expose no algorithm or iteration controls");
    auto* backend = control<QComboBox>(fdk, "reconParamBackend");
    auto* filter = control<QComboBox>(fdk, "reconParamFilterType");
    auto* parker = control<QCheckBox>(fdk, "reconParamEnableParkerWeighting");
    backend->setCurrentIndex(backend->findData(static_cast<int>(ReconPanel::BackendSelection::ForceCpu)));
    filter->setCurrentIndex(filter->findData(RECON_FILTER_HANN_RAM_LAK));
    parker->setChecked(true);
    control<QPushButton>(fdk, "acceptReconParameters")->click();
    const auto settings = panel.reconstructionSettings();
    check(!fdk.isVisible() && panel.validateParameters() &&
          settings.backend == ReconPanel::BackendSelection::ForceCpu &&
          settings.filterType == RECON_FILTER_HANN_RAM_LAK && settings.parkerWeighting,
          "FDK filter, Parker weighting, and backend settings are committed");

    QString error;
    check(panel.saveParametersJson(parameterPath, error), "save FDK parameters as JSON");
    QFile saved(parameterPath);
    check(saved.open(QIODevice::ReadOnly), "read saved FDK JSON");
    const auto jsonText = saved.readAll();
    saved.close();
    check(jsonText.contains("\"fdk\"") && !jsonText.contains("\"algorithm\"") &&
          !jsonText.contains("\"iterations\"") && !jsonText.contains("\"subsetCount\""),
          "saved JSON contains FDK settings without iteration parameters");

    ReconPanel loaded;
    ReconController::setProjection(loaded, 16, 12, 2);
    check(loaded.loadParametersJson(parameterPath, error) &&
          loaded.reconstructionSettings().backend == settings.backend &&
          loaded.reconstructionSettings().filterType == settings.filterType &&
          loaded.reconstructionSettings().parkerWeighting == settings.parkerWeighting,
          "FDK JSON round trip restores FDK settings");

    QByteArray algorithmJson = jsonText;
    algorithmJson.replace("\"fdk\"", "\"algorithm\"");
    QFile algorithm(parameterPath);
    check(algorithm.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
          algorithm.write(algorithmJson) == algorithmJson.size(), "write JSON with the retired algorithm group");
    algorithm.close();
    check(!loaded.loadParametersJson(parameterPath, error) && error.contains(QStringLiteral("必要参数分组")),
          "reject JSON that contains an algorithm settings group instead of FDK settings");
}

void initializeFontAwesomeResources() {
    Q_INIT_RESOURCE(fontawesome);
}

int main(int argc, char** argv) {
    initializeFontAwesomeResources();
    QApplication app(argc, argv);
    check(QApplication::platformName() == QStringLiteral("offscreen"), "offscreen platform only");
    QApplication::setStyle(QStringLiteral("Fusion"));
    app.setProperty(vg::ui::fluent_detail::appearanceProperty,
                    static_cast<int>(vg::ui::fluent_detail::AppearanceMode::Dark));
    vg::ui::applyFluentControlsStyle(app);
    if (argc > 1) {
        // The Windows offscreen plugin does not always discover system fonts.
        const QDir system(qEnvironmentVariable("SystemRoot"));
        const auto fontId = QFontDatabase::addApplicationFont(system.filePath(QStringLiteral("Fonts/msyh.ttc")));
        const auto families = QFontDatabase::applicationFontFamilies(fontId);
        check(!families.isEmpty(), "load an offscreen font with CJK coverage");
        QApplication::setFont(QFont(families.first(), 9));
    }

    QTemporaryDir fixture;
    check(fixture.isValid(), "temporary fixture directory");
    const auto rawPath = fixture.filePath(QStringLiteral("sample-bright.raw"));
    const auto tiffPath = fixture.filePath(QStringLiteral("sample-bright.TIFF"));
    createFixture(rawPath, 32 + 16 * 12 * 2);
    createFixture(tiffPath, 1); // Panel tests extension routing, not TIFF decoding.

    QWidget example;
    example.resize(340, 420);
    auto* layout = new QVBoxLayout(&example);
    auto* caption = new QLabel(QStringLiteral("离屏示例 · 设备名和运行状态为模拟，未执行重建"), &example);
    caption->setWordWrap(true);
    layout->addWidget(caption);
    ReconPanel panel(&example);
    layout->addWidget(&panel, 1);
    example.show(); // Qt offscreen widget; no desktop window or screen capture.
    QApplication::processEvents();

    app.setProperty(vg::ui::fluent_detail::appearanceProperty,
                    static_cast<int>(vg::ui::fluent_detail::AppearanceMode::Light));
    QApplication::processEvents();
    check(vg::ui::fluent_detail::currentTheme(app).neutral.canvas == vg::ui::fluent_detail::materialLight.canvas,
          "light Material appearance selected at runtime");
    app.setProperty(vg::ui::fluent_detail::appearanceProperty,
                    static_cast<int>(vg::ui::fluent_detail::AppearanceMode::Dark));
    QApplication::processEvents();
    check(vg::ui::fluent_detail::currentTheme(app).neutral.canvas == vg::ui::fluent_detail::materialDark.canvas,
          "dark Material appearance restored at runtime");

    using Selection = ReconPanel::BackendSelection;
    auto* actual = panel.actualBackendLabel();
    auto* policy = control<QLabel>(panel, "reconBackendPolicy");
    check(actual->isVisible() && actual->focusPolicy() == Qt::StrongFocus &&
          panel.backendSelection() == Selection::Automatic && !panel.debugBackendOverride() &&
          policy->text().contains(QStringLiteral("自动（优先 CUDA）")), "visible actual backend and Automatic default");
    check(actual->text() == QStringLiteral("尚未开始") && !panel.startButton()->isEnabled(), "initial state");
    int starts = 0;
    int cancels = 0;
    int changes = 0;
    ReconPanel::ReconstructionSettings submitted;
    QObject::connect(&panel, &ReconPanel::startRequested, &panel, [&] { ++starts; submitted = panel.reconstructionSettings(); });
    QObject::connect(&panel, &ReconPanel::cancelRequested, &panel, [&] { ++cancels; });
    QObject::connect(&panel, &ReconPanel::parametersChanged, &panel, [&] { ++changes; });

    auto& unloaded = openParameters(panel);
    check(control<QLabel>(unloaded, "reconBrightFieldWidth")->text() == QStringLiteral("尚未加载投影"),
          "no synthetic RAW frame size before projection import");
    unloaded.reject();
    ReconController::setProjection(panel, 16, 12, 24);
    changes = 0;
    auto& draft = openParameters(panel);
    auto* tabs = control<QTabWidget>(draft, "reconParameterGroups");
    check(tabs->count() == 4 && tabs->tabText(0) == QStringLiteral("探测器与扫描几何") &&
          tabs->tabText(1) == QStringLiteral("校正") && tabs->tabText(2) == QStringLiteral("输出体") &&
          tabs->tabText(3) == QStringLiteral("重建方式"), "all four groups are in one dialog");
    auto* ok = control<QPushButton>(draft, "acceptReconParameters");
    auto* draftError = control<QLabel>(draft, "reconParametersError");
    auto* path = control<QLineEdit>(draft, "reconBrightFieldPath");
    auto* header = control<QSpinBox>(draft, "reconBrightFieldHeader");
    auto* endian = control<QComboBox>(draft, "reconBrightFieldEndian");
    auto* policyEdit = control<QComboBox>(draft, "reconParamBackend");
    check(tabs->widget(3)->isAncestorOf(policyEdit) && policyEdit->currentData().toInt() == static_cast<int>(Selection::Automatic),
          "forced backend choices are only on the debug tab");
    const auto initialSize = draft.size();
    draft.resize(620, 335);
    QApplication::processEvents();
    auto* geometryScroll = qobject_cast<QScrollArea*>(tabs->widget(0));
    check(geometryScroll && geometryScroll->verticalScrollBar()->maximum() > 0 &&
          !geometryScroll->isAncestorOf(ok) && draft.rect().contains(ok->mapTo(&draft, ok->rect().bottomRight())),
          "compact dialog scrolls its page and keeps the primary action outside and visible");
    draft.resize(initialSize);
    check(control<QLabel>(draft, "reconBrightFieldWidth")->text() == QStringLiteral("16") &&
          control<QLabel>(draft, "reconBrightFieldHeight")->text() == QStringLiteral("12"),
          "RAW width and height are read-only and come from the loaded projection");

    control<QDoubleSpinBox>(draft, "reconParamSDD")->setValue(300);
    control<QDoubleSpinBox>(draft, "reconParamSOD")->setValue(400);
    ok->click();
    check(draft.isVisible() && draftError->text().contains(QStringLiteral("SDD > SOD")) && changes == 0 &&
          panel.reconstructionSettings().parameters.SDD == 0, "invalid geometry leaves the draft open and does not commit");
    control<QDoubleSpinBox>(draft, "reconParamSDD")->setValue(900.1234);
    control<QDoubleSpinBox>(draft, "reconParamPxSize")->setValue(0.123456);
    control<QDoubleSpinBox>(draft, "reconParamPySize")->setValue(0.2);
    control<QDoubleSpinBox>(draft, "reconParamStartAngle")->setValue(-45.125);
    control<QComboBox>(draft, "reconParamRotateDirection")->setCurrentIndex(1);
    control<QDoubleSpinBox>(draft, "reconParamDetectorOffsetV")->setValue(-1.2345);
    control<QDoubleSpinBox>(draft, "reconParamAxisRotateY")->setValue(-2.25);
    control<QSpinBox>(draft, "reconParamCountZ")->setValue(32);
    control<QDoubleSpinBox>(draft, "reconParamSpacingX")->setValue(0.1123);
    control<QDoubleSpinBox>(draft, "reconParamOffsetY")->setValue(-3.4567);
    control<QDoubleSpinBox>(draft, "reconParamRotationZ")->setValue(-6.5);
    auto* dataType = control<QComboBox>(draft, "reconParamDataType");
    dataType->setCurrentIndex(dataType->findData(RECON_DATA_UINT16));
    tabs->setCurrentIndex(1);
    path->setText(fixture.filePath(QStringLiteral("missing.raw")));
    ok->click();
    check(draft.isVisible() && draftError->text().contains(QStringLiteral("不存在")) && changes == 0,
          "missing bright-field file rejected");
    path->setText(tiffPath);
    check(!header->isEnabled() && !endian->isEnabled(), "TIFF disables RAW layout editors");
    path->setText(rawPath);
    check(header->isEnabled() && endian->isEnabled() && panel.reconstructionSettings().brightField.path.isEmpty(),
          "RAW layout active; draft path is not published before OK");
    header->setValue(32);
    endian->setCurrentIndex(endian->findData(true));
    check(control<QLabel>(draft, "reconParamImageWidth")->text() == QStringLiteral("16") &&
          control<QLabel>(draft, "reconParamImageHeight")->text() == QStringLiteral("12") &&
          control<QLabel>(draft, "reconParamImageQuantity")->text() == QStringLiteral("24"),
          "read-only projection width, height and frame count match the loaded stack");
    auto* fullWidth = control<QSpinBox>(draft, "reconParamImageFullWidth");
    fullWidth->setValue(15);
    ok->click();
    check(draft.isVisible() && draftError->text().contains(QStringLiteral("全幅投影")) && changes == 0,
          "edited full detector width cannot disagree with the loaded stack");
    fullWidth->setValue(16);
    ok->click();
    const auto confirmed = panel.reconstructionSettings();
    const auto& p = confirmed.parameters;
    const auto& bright = confirmed.brightField;
    check(!draft.isVisible() && panel.startButton()->isEnabled() && changes == 1 && starts == 0 && panel.validateParameters(),
          "OK validates and commits exactly once without starting");
    check(p.ImageWidth == 16 && p.ImageHeight == 12 && p.ImageQuantity == 24 &&
          p.SDD == 900.1234f && p.SOD == 400.0f && p.PxSize == 0.123456f && p.PySize == 0.2f &&
          p.StartAngle == -45.125f && p.RotateDirection == 1 && p.DetectorOffsetV == -1.2345f && p.AxisRotateY == -2.25f &&
          p.Rzn == 32 && p.RxStep == 0.1123f && p.VoxelyOffset == -3.4567f && p.VoxelzRotate == -6.5f &&
          p.DataType == RECON_DATA_UINT16 && p.lightImage == nullptr, "snapshot maps signed and precise settings to FDK fields");
    check(bright.path == QFileInfo(rawPath).absoluteFilePath() && !bright.isTiff() && bright.width == 16 &&
          bright.height == 12 && bright.headerOffset == 32 && bright.sourceBigEndian &&
          confirmed.backend == Selection::Automatic, "snapshot has one RAW descriptor and Automatic; no pixels read");

    for (const auto method : {0, 1, 2}) {
        auto& edited = openParameters(panel);
        auto* sdd = control<QDoubleSpinBox>(edited, "reconParamSDD");
        auto* editingPath = control<QLineEdit>(edited, "reconBrightFieldPath");
        check(sdd->value() == 900.1234 && editingPath->text() == bright.path &&
              control<QSpinBox>(edited, "reconBrightFieldHeader")->value() == 32,
              "reopen uses accepted draft at original UI precision");
        sdd->setValue(1200);
        editingPath->clear();
        if (method == 0) control<QPushButton>(edited, "cancelReconParameters")->click();
        if (method == 1) {
            QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QApplication::sendEvent(&edited, &escape);
        }
        if (method == 2) edited.close(); // Same QCloseEvent path as the title bar.
        check(!edited.isVisible() && panel.reconstructionSettings().parameters.SDD == p.SDD &&
              panel.reconstructionSettings().brightField.path == bright.path && changes == 1 && starts == 0,
              "button, Esc and title-bar close discard rather than save or start");
    }

    auto& residentDialog = openParameters(panel);
    auto* residentType = control<QComboBox>(residentDialog, "reconParamDataType");
    residentType->setCurrentIndex(residentType->findData(RECON_DATA_UINT16));
    control<QPushButton>(residentDialog, "acceptReconParameters")->click();
    check(!residentDialog.isVisible() && panel.reconstructionSettings().parameters.DataType == RECON_DATA_UINT16,
          "UInt16 automatic-window output choice is committed by OK");
    auto& reopenedResidentDialog = openParameters(panel);
    check(control<QComboBox>(reopenedResidentDialog, "reconParamDataType")->currentData().toInt() == RECON_DATA_UINT16 &&
          control<QComboBox>(reopenedResidentDialog, "reconParamDataType")->currentText() == QStringLiteral("UInt16 · 自动灰度窗"),
          "UInt16 output choice is restored when the parameter dialog is reopened");
    control<QPushButton>(reopenedResidentDialog, "cancelReconParameters")->click();

    panel.startButton()->click();
    check(starts == 1 && submitted.backend == Selection::Automatic && submitted.brightField.path == bright.path,
          "separate Start emits once and allows controller to copy confirmed settings");
    auto& inflight = openParameters(panel);
    control<QDoubleSpinBox>(inflight, "reconParamSDD")->setValue(1200);
    panel.beginReconRequest(41);
    panel.parametersButton()->click();
    panel.setBackendSelection(Selection::ForceCpu);
    inflight.accept();
    check(panel.isRunning() && !inflight.isVisible() && !panel.parametersButton()->isEnabled() &&
          !panel.startButton()->isEnabled() && panel.cancelButton()->isEnabled() &&
          panel.reconstructionSettings().parameters.SDD == submitted.parameters.SDD && !panel.debugBackendOverride(),
          "begin discards any draft; in-flight editing and start remain locked");
    panel.cancelButton()->click();
    check(cancels == 1 && actual->text() == QStringLiteral("正在选择…"), "cancel wired; begin shows pending");
    panel.setReconActualBackend(40, QStringLiteral("CPU"), {});
    panel.setReconActualBackend(41, QStringLiteral("Automatic"), {});
    check(actual->text() == QStringLiteral("正在选择…"), "stale ID and policy placeholder ignored");
    const auto device = QStringLiteral("CUDA · NVIDIA GeForce RTX 4060 Laptop GPU");
    panel.setReconActualBackend(41, device, {});
    check(actual->text() == device && panel.isRunning(), "actual device shown before finish");
    const auto* accessible = QAccessible::queryAccessibleInterface(actual);
    check(accessible && accessible->text(QAccessible::Name).contains(device), "accessible name includes actual selection");
    panel.finishReconRequest(40, QStringLiteral("stale result"));
    check(panel.isRunning(), "stale finish cannot stop active request");
    panel.finishReconRequest(41, QStringLiteral("重建完成"));
    panel.setReconActualBackend(41, QStringLiteral("CPU"), {});
    panel.finishReconRequest(41, QStringLiteral("late result"));
    panel.beginReconRequest(41);
    check(!panel.isRunning() && actual->text() == device && panel.statusLabel()->text() == QStringLiteral("重建完成"),
          "success retains actual backend and rejects late or repeated events");

    panel.beginReconRequest(42);
    check(actual->text() == QStringLiteral("正在选择…"), "new request clears old device");
    const auto noCuda = QStringLiteral("未检测到支持 CUDA 的设备");
    panel.setReconActualBackend(42, QStringLiteral("CPU"),
                                QStringLiteral("CUDA unavailable: no CUDA-capable device is detected"));
    panel.setReconActualBackend(41, device, {});
    panel.finishReconRequest(42, QStringLiteral("重建失败"));
    check(actual->text() == QStringLiteral("CPU · ") + noCuda &&
          panel.statusLabel()->text() == QStringLiteral("重建失败"), "failure preserves actual fallback and its reason");

    auto& debug = openParameters(panel);
    auto* debugBackend = control<QComboBox>(debug, "reconParamBackend");
    debugBackend->setCurrentIndex(debugBackend->findData(static_cast<int>(Selection::ForceCpu)));
    control<QLineEdit>(debug, "reconBrightFieldPath")->setText(tiffPath);
    check(!panel.debugBackendOverride() && !panel.reconstructionSettings().brightField.isTiff(), "debug/TIFF edits are draft only");
    control<QPushButton>(debug, "acceptReconParameters")->click();
    check(panel.reconstructionSettings().brightField.isTiff() && panel.debugBackendOverride() && starts == 1 &&
          panel.backendSelection() == Selection::ForceCpu && policy->text().contains(QStringLiteral("调试指定 CPU")),
          "confirmed debug selection is visible in policy and TIFF uses extension routing");
    panel.beginReconRequest(43);
    panel.setReconActualBackend(43, QStringLiteral("CPU"), QStringLiteral("调试覆盖：显式选择 CPU"));
    panel.finishReconRequest(43, QStringLiteral("已取消"));
    panel.setDebugBackendOverride(false); // Same one-shot cleanup used by the controller.
    check(!panel.debugBackendOverride() && actual->text() == QStringLiteral("CPU · 调试指定CPU") &&
          panel.statusLabel()->text() == QStringLiteral("已取消"), "debug cleanup does not erase cancelled actual backend");

    panel.beginReconRequest(44);
    panel.finishReconRequest(44, QStringLiteral("已取消"));
    check(actual->text() == QStringLiteral("未选定后端"), "cancel before selection does not invent an actual backend");
    panel.beginReconRequest(45);
    const auto unavailable = QStringLiteral("CUDA backend not built");
    panel.setReconActualBackend(45, QStringLiteral("CPU"), unavailable);
    check(actual->text() == QStringLiteral("CPU · ") + unavailable, "build failure is not called absence of hardware");
    panel.finishReconRequest(45, QStringLiteral("重建完成"));

    panel.setProjectionDimensions(0, 0, 0, 0, 0);
    check(panel.reconstructionSettings().parameters.ImageWidth == 16 && panel.reconstructionSettings().parameters.SDD == p.SDD,
          "empty projection notifications do not overwrite confirmed values");
    auto& stale = openParameters(panel);
    ReconController::setProjection(panel, 24, 18, 25);
    const auto replacement = panel.reconstructionSettings();
    check(!stale.isVisible() && replacement.brightField.width == 24 && replacement.brightField.height == 18 &&
          replacement.brightField.path.isEmpty() &&
          replacement.parameters.ImageQuantity == 25 && replacement.parameters.SDD == p.SDD &&
          submitted.parameters.ImageWidth == 16 && submitted.brightField.width == 16,
          "replacement starts without a bright field, derives RAW dimensions and does not mutate the old snapshot");

    checkOptionalBrightField(fixture.filePath(QStringLiteral("optional-bright.raw")));
    checkFdkOnlyConfiguration(fixture.filePath(QStringLiteral("reconstruction-parameters.json")));

    if (argc > 1) {
        const auto panelImagePath = QString::fromLocal8Bit(argv[1]);
        auto& dialog = openParameters(panel);
        dialog.setWindowTitle(QStringLiteral("重建参数…（离屏示例，模拟值）"));
        control<QTabWidget>(dialog, "reconParameterGroups")->setCurrentIndex(1);
        control<QLineEdit>(dialog, "reconBrightFieldPath")->setText(QStringLiteral("example-bright-field.raw"));
        // QWidget::grab omits OS window decorations: compose the title for the example.
        QWidget preview;
        auto* imageLayout = new QVBoxLayout(&preview);
        imageLayout->addWidget(new QLabel(dialog.windowTitle(), &preview));
        auto* image = new QLabel(&preview);
        image->setPixmap(dialog.grab());
        imageLayout->addWidget(image);
        preview.adjustSize();
        const auto imagePath = QFileInfo(panelImagePath).dir().filePath(QStringLiteral("recon-parameters-offscreen.png"));
        check(preview.grab().save(imagePath), "save offscreen parameter dialog example");
        dialog.reject();

        panel.beginReconRequest(46);
        panel.setReconActualBackend(46, device, {});
        panel.setProgress(42, QStringLiteral("正在重建…"));
        panel.cancelButton()->setFocus();
        QApplication::processEvents();
        check(example.grab().save(panelImagePath), "save offscreen panel example");
    }
    std::puts("PASS: offscreen draft validation/commit/discard, FDK-only settings and JSON import/export, optional bright field, RAW/TIFF routing, and backend lifecycle.");
}
