#include "../../ui/reconstruction/ReconPanel.h"
#include "../uiwheel/ExternalUnitTestHelper.h"

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTemporaryDir>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>

class ReconController {
public:
    static void loadMetadata(ReconPanel& panel, unsigned int width, unsigned int height, unsigned int frames) {
        panel.setProjectionInput({width, height, frames}, {});
    }
};

namespace {

using Backend = ReconPanel::BackendSelection;

constexpr unsigned int width = 37, height = 23, frames = 41;
constexpr std::array directions{1, 0};
constexpr std::array dataTypes{RECON_DATA_UINT16, RECON_DATA_FLOAT32};
constexpr std::array backends{Backend::ForceCuda, Backend::Automatic};
constexpr std::array headers{29, 57};
constexpr std::array bigEndian{true, false};

enum class Unit { Millimetres, Degrees };

struct RealField {
    const char* control;
    float ReconParam::*member;
    Unit unit;
    int decimals;
    std::array<double, 2> values;
};

constexpr RealField realFields[]{
    {"reconParamStartAngle", &ReconParam::StartAngle, Unit::Degrees, 4, {-12.3456, 100000.0000}},
    {"reconParamAngleExtent", &ReconParam::AngleExtent, Unit::Degrees, 4, {427.6543, 0.0001}},
    {"reconParamSDD", &ReconParam::SDD, Unit::Millimetres, 4, {987.4321, 1000000.0000}},
    {"reconParamSOD", &ReconParam::SOD, Unit::Millimetres, 4, {412.3456, 600001.1234}},
    {"reconParamDetectorOffsetV", &ReconParam::DetectorOffsetV, Unit::Millimetres, 4, {4.6789, -100000.0000}},
    {"reconParamDetectorOffsetH", &ReconParam::DetectorOffsetH, Unit::Millimetres, 4, {-7.6543, 100000.0000}},
    {"reconParamAxisRotateX", &ReconParam::AxisRotateX, Unit::Degrees, 4, {-5.4321, 1.2345}},
    {"reconParamAxisRotateY", &ReconParam::AxisRotateY, Unit::Degrees, 4, {3.2109, -2.3456}},
    {"reconParamAxisOffsetH", &ReconParam::AxisOffsetH, Unit::Millimetres, 4, {-9.8765, 100000.0000}},
    {"reconParamPxSize", &ReconParam::PxSize, Unit::Millimetres, 6, {0.172839, 0.000001}},
    {"reconParamPySize", &ReconParam::PySize, Unit::Millimetres, 6, {0.263547, 10000.000000}},
    {"reconParamSpacingX", &ReconParam::RxStep, Unit::Millimetres, 8, {0.1123, 0.0009}},
    {"reconParamSpacingY", &ReconParam::RyStep, Unit::Millimetres, 8, {0.0008, 1000.0000}},
    {"reconParamSpacingZ", &ReconParam::RzStep, Unit::Millimetres, 8, {0.0007, 0.7654}},
    {"reconParamOffsetX", &ReconParam::VoxelxOffset, Unit::Millimetres, 4, {-0.6543, 100000.0000}},
    {"reconParamOffsetY", &ReconParam::VoxelyOffset, Unit::Millimetres, 4, {2.3456, -100000.0000}},
    {"reconParamOffsetZ", &ReconParam::VoxelzOffset, Unit::Millimetres, 4, {-3.4567, 42.7654}},
    {"reconParamRotationX", &ReconParam::VoxelxRotate, Unit::Degrees, 4, {12.3457, -360.0000}},
    {"reconParamRotationY", &ReconParam::VoxelyRotate, Unit::Degrees, 4, {-23.4568, 360.0000}},
    {"reconParamRotationZ", &ReconParam::VoxelzRotate, Unit::Degrees, 4, {34.5679, -72.6543}},
};

struct CountField {
    const char* control;
    unsigned int ReconParam::*member;
    std::array<unsigned int, 2> values;
};

constexpr CountField countFields[]{
    {"reconParamCountX", &ReconParam::Rxn, {13, 1}},
    {"reconParamCountY", &ReconParam::Ryn, {17, 16384}},
    {"reconParamCountZ", &ReconParam::Rzn, {19, 31}},
};

struct ProjectionField {
    const char* control;
    unsigned int ReconParam::*member;
    unsigned int value;
    bool fullFrame = false;
};

constexpr ProjectionField projectionFields[]{
    {"reconParamImageWidth", &ReconParam::ImageWidth, width},
    {"reconParamImageHeight", &ReconParam::ImageHeight, height},
    {"reconParamImageFullWidth", &ReconParam::ImageFullWidth, width, true},
    {"reconParamImageFullHeight", &ReconParam::ImageFullHeight, height, true},
    {"reconParamImageQuantity", &ReconParam::ImageQuantity, frames},
};

void check(bool ok, const char* field, const char* stage) {
    if (ok) return;
    std::fprintf(stderr, "FAIL [%s]: %s\n", stage, field);
    std::exit(EXIT_FAILURE);
}

template<class Widget>
Widget& control(QWidget& parent, const char* name) {
    auto* widget = parent.findChild<Widget*>(QString::fromLatin1(name));
    check(widget != nullptr, name, "find production widget");
    return *widget;
}

void select(QDialog& dialog, const char* name, const QVariant& value) {
    auto& box = control<QComboBox>(dialog, name);
    const auto index = box.findData(value);
    check(box.isEnabled() && index >= 0, name, "editable enum / value exists");
    box.setCurrentIndex(index);
}

QDialog& openParameters(ReconPanel& panel) {
    control<QPushButton>(panel, "openReconParameters").click();
    return control<QDialog>(panel, "reconParametersDialog");
}

void accept(QDialog& dialog) {
    control<QPushButton>(dialog, "acceptReconParameters").click();
    if (dialog.result() != QDialog::Accepted)
        std::fprintf(stderr, "Dialog message: %s\n", qPrintable(control<QLabel>(dialog, "reconParametersError").text()));
    check(dialog.result() == QDialog::Accepted, "acceptReconParameters", "confirm values");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void setRealInput(QDoubleSpinBox& box, const QString& text) {
    control<QLineEdit>(box, "qt_spinbox_lineedit").setText(text);
}

void enterValues(QDialog& dialog, std::size_t profile, const QString& path) {
    for (const auto& field : realFields) {
        auto& box = control<QDoubleSpinBox>(dialog, field.control);
        const auto unit = field.unit == Unit::Millimetres ? QStringLiteral("mm") : QStringLiteral("°");
        check(box.isEnabled() && !box.isReadOnly(), field.control, "editable real");
        check(box.suffix().isEmpty() && findExternalUnit(box, unit) && box.decimals() == field.decimals,
              field.control, "external unit / decimal precision");
        setRealInput(box, QLocale::c().toString(field.values[profile], 'f', field.decimals));
        check(box.hasAcceptableInput(), field.control, "typed value / sign / boundary");
    }
    for (const auto& field : countFields) {
        auto& box = control<QSpinBox>(dialog, field.control);
        check(box.isEnabled() && !box.isReadOnly(), field.control, "editable count");
        box.setValue(static_cast<int>(field.values[profile]));
    }
    select(dialog, "reconParamRotateDirection", directions[profile]);
    select(dialog, "reconParamDataType", dataTypes[profile]);
    auto& pathEdit = control<QLineEdit>(dialog, "reconBrightFieldPath");
    check(pathEdit.isEnabled() && !pathEdit.isReadOnly(), "brightField.path", "editable path");
    pathEdit.setText(QStringLiteral("  %1  ").arg(QDir::current().relativeFilePath(path)));
    auto& header = control<QSpinBox>(dialog, "reconBrightFieldHeader");
    check(header.isEnabled() && !header.isReadOnly(), "brightField.headerOffset", "editable RAW header");
    header.setValue(headers[profile]);
    select(dialog, "reconBrightFieldEndian", bigEndian[profile]);
    select(dialog, "reconParamBackend", static_cast<int>(backends[profile]));
}

void checkSnapshot(const ReconPanel::ReconstructionSettings& settings, std::size_t profile, const QString& path) {
    constexpr auto stage = "confirmed reconstructionSettings()";
    const auto& parameters = settings.parameters;
    for (const auto& field : realFields)
        check(parameters.*field.member == static_cast<float>(field.values[profile]), field.control, stage);
    for (const auto& field : countFields)
        check(parameters.*field.member == field.values[profile], field.control, stage);
    for (const auto& field : projectionFields)
        check(parameters.*field.member == field.value, field.control, stage);
    check(parameters.RotateDirection == directions[profile], "RotateDirection", stage);
    check(parameters.DataType == dataTypes[profile], "DataType", stage);
    check(parameters.lightImage == nullptr, "lightImage not materialized by UI", stage);
    check(parameters.deviceId == 0, "default CUDA ordinal (not backend policy)", stage);
    check(settings.backend == backends[profile], "backend", stage);
    const auto& bright = settings.brightField;
    check(bright.path == path && !bright.isTiff(), "brightField.path (absolute RAW)", stage);
    check(bright.width == width && bright.height == height, "brightField.width/height from projection", stage);
    check(bright.headerOffset == static_cast<std::uint64_t>(headers[profile]), "brightField.headerOffset (bytes)", stage);
    check(bright.sourceBigEndian == bigEndian[profile], "brightField.sourceBigEndian", stage);
}

bool editable(const QAbstractSpinBox* box) { return box && box->isEnabled() && !box->isReadOnly(); }

void checkReopened(QDialog& dialog, std::size_t profile, const QString& path) {
    constexpr auto stage = "reopened dialog";
    for (const auto& field : realFields) {
        const auto& box = control<QDoubleSpinBox>(dialog, field.control);
        bool parsed = false;
        const auto displayed = QLocale::c().toDouble(box.cleanText(), &parsed);
        check(parsed && displayed == field.values[profile] && box.value() == field.values[profile], field.control, stage);
    }
    for (const auto& field : countFields)
        check(control<QSpinBox>(dialog, field.control).value() == static_cast<int>(field.values[profile]), field.control, stage);
    for (const auto& field : projectionFields) {
        const auto* widget = dialog.findChild<QWidget*>(QString::fromLatin1(field.control));
        if (!widget && field.fullFrame) continue;
        const auto* spin = qobject_cast<const QSpinBox*>(widget);
        const auto* label = qobject_cast<const QLabel*>(widget);
        const auto* text = qobject_cast<const QLineEdit*>(widget);
        const auto displayed = QString::number(field.value);
        check((spin && spin->value() == static_cast<int>(field.value)) ||
              (label && label->text() == displayed) || (text && text->text() == displayed),
              field.control, "loaded full-frame projection dimensions must be displayed exactly");
        if (!field.fullFrame)
            check(!editable(spin) && (!text || !text->isEnabled() || text->isReadOnly()),
                  field.control, "actual projection dimensions must be read-only");
    }
    const auto& direction = control<QComboBox>(dialog, "reconParamRotateDirection");
    check(direction.currentData().toInt() == directions[profile] && direction.currentText() ==
          (directions[profile] == 1 ? QStringLiteral("逆时针") : QStringLiteral("顺时针")), "RotateDirection label / value", stage);
    const auto& dataType = control<QComboBox>(dialog, "reconParamDataType");
    const QString expectedDataType = dataTypes[profile] == RECON_DATA_UINT16
        ? QStringLiteral("UInt16 · 自动灰度窗") : QStringLiteral("Float32");
    check(dataType.currentData().toInt() == dataTypes[profile] && dataType.currentText() == expectedDataType,
          "DataType label / value", stage);
    check(control<QComboBox>(dialog, "reconParamBackend").currentData().toInt() == static_cast<int>(backends[profile]), "backend", stage);
    check(control<QLineEdit>(dialog, "reconBrightFieldPath").text() == path, "brightField.path", stage);
    check(control<QLabel>(dialog, "reconBrightFieldWidth").text() == QString::number(width) &&
          control<QLabel>(dialog, "reconBrightFieldHeight").text() == QString::number(height), "read-only RAW width/height", stage);
    check(control<QSpinBox>(dialog, "reconBrightFieldHeader").value() == headers[profile], "brightField.headerOffset", stage);
    check(control<QComboBox>(dialog, "reconBrightFieldEndian").currentData().toBool() == bigEndian[profile], "brightField.sourceBigEndian", stage);
}

void checkTiffSuffix(QDialog& dialog, const QString& rawPath) {
    auto& path = control<QLineEdit>(dialog, "reconBrightFieldPath");
    path.setText(QStringLiteral("synthetic.TIFF"));
    check(!control<QSpinBox>(dialog, "reconBrightFieldHeader").isEnabled() &&
          !control<QComboBox>(dialog, "reconBrightFieldEndian").isEnabled(), "TIFF does not offer RAW layout edits", "TIFF suffix / UI only");
    path.setText(rawPath);
}

void rejectDraft(ReconPanel& panel, QDialog& dialog, const QString& rawPath, const char* stage) {
    QObject context;
    int saves = 0, starts = 0;
    QObject::connect(&panel, &ReconPanel::parametersChanged, &context, [&] { ++saves; });
    QObject::connect(&panel, &ReconPanel::startRequested, &context, [&] { ++starts; });
    control<QSpinBox>(dialog, "reconParamCountX").setValue(83);
    auto& error = control<QLabel>(dialog, "reconParametersError");
    error.clear();
    control<QPushButton>(dialog, "acceptReconParameters").click();
    check(dialog.result() != QDialog::Accepted && !error.text().isEmpty(), "invalid draft requires a validation error", stage);
    QCoreApplication::processEvents();
    check(saves == 0 && starts == 0, "must neither commit the draft nor submit the previous snapshot", stage);
    checkSnapshot(panel.reconstructionSettings(), 1, rawPath);
}

void checkFullFrameRequired(ReconPanel& panel, QDialog& dialog, const QString& rawPath) {
    for (const auto& field : projectionFields) {
        if (!field.fullFrame) continue;
        const auto name = QString::fromLatin1(field.control);
        auto* spin = dialog.findChild<QSpinBox*>(name);
        auto* text = dialog.findChild<QLineEdit*>(name);
        if (editable(spin))
            spin->setValue(static_cast<int>(field.value + 1));
        else if (text && text->isEnabled() && !text->isReadOnly())
            text->setText(QString::number(field.value + 1));
        else
            continue;
        rejectDraft(panel, dialog, rawPath, field.control);
        if (spin) spin->setValue(static_cast<int>(field.value));
        else text->setText(QString::number(field.value));
    }
}

void checkGeometryBoundaries(ReconPanel& panel, QDialog& dialog, const QString& rawPath) {
    setRealInput(control<QDoubleSpinBox>(dialog, "reconParamSpacingX"), QStringLiteral("0.0000"));
    rejectDraft(panel, dialog, rawPath, "zero voxel step");
    enterValues(dialog, 1, rawPath);
    setRealInput(control<QDoubleSpinBox>(dialog, "reconParamAxisRotateX"), QStringLiteral("100.0000"));
    setRealInput(control<QDoubleSpinBox>(dialog, "reconParamAxisRotateY"), QStringLiteral("0.0000"));
    rejectDraft(panel, dialog, rawPath, "axis tilt (100, 0) degrees");
}

std::array<unsigned int, 5> projectionFrom(const ReconParam& parameters) {
    return {parameters.ImageWidth, parameters.ImageHeight, parameters.ImageFullWidth,
            parameters.ImageFullHeight, parameters.ImageQuantity};
}

void checkProjectionLimits(const QString& rawPath) {
    constexpr auto signedLimit = static_cast<unsigned int>((std::numeric_limits<int>::max)());
    constexpr auto largest = (std::numeric_limits<unsigned int>::max)();
    constexpr struct {
        std::array<unsigned int, 3> dimensions;
        bool mustReject;
    } cases[]{
        {{65536u, height, frames}, false},
        {{width, 65537u, frames}, false},
        {{width, height, 1000001u}, false},
        {{signedLimit + 1, height, frames}, false},
        {{signedLimit, signedLimit, 2u}, true},
        {{largest, largest, largest}, true},
    };
    for (const auto& [dimensions, mustReject] : cases) {
        ReconPanel panel;
        ReconController::loadMetadata(panel, width, height, frames);
        auto& dialog = openParameters(panel);
        enterValues(dialog, 1, rawPath);
        accept(dialog);
        check(panel.startButton()->isEnabled(), "valid projection metadata baseline", "projection bounds");
        const auto baseline = projectionFrom(panel.reconstructionSettings().parameters);

        const auto [inputWidth, inputHeight, inputFrames] = dimensions;
        ReconController::loadMetadata(panel, inputWidth, inputHeight, inputFrames);
        const auto settings = panel.reconstructionSettings();
        const auto observed = projectionFrom(settings.parameters);
        const std::array expected{inputWidth, inputHeight, inputWidth, inputHeight, inputFrames};
        if (panel.startButton()->isEnabled()) {
            check(!mustReject, "unaddressable UInt16 stack must not be submittable", "projection bounds");
            check(observed == expected && settings.brightField.width == inputWidth && settings.brightField.height == inputHeight,
                  "accepted projection and bright-field dimensions must preserve the source", "projection bounds");
        } else {
            check(!panel.errorLabel()->text().isEmpty(), "rejected projection needs a diagnostic", "projection bounds");
            check(observed == expected || observed == baseline || observed == std::array<unsigned int, 5>{},
                  "rejection must not manufacture truncated projection dimensions", "projection bounds");
        }
    }
}

}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QLocale::setDefault(QLocale::c());
    QApplication app(argc, argv);
    check(QApplication::platformName() == QStringLiteral("offscreen"), "Qt platform", "offscreen only");

    QTemporaryDir fixture(QDir::current().filePath(QStringLiteral("recon-all-fields-XXXXXX")));
    check(fixture.isValid(), "isolated fixture directory", "prepare synthetic bright fields");
    std::array<QString, 2> paths;
    for (std::size_t profile = 0; profile < paths.size(); ++profile) {
        paths[profile] = fixture.filePath(QStringLiteral("bright-%1.raw").arg(profile));
        QFile file(paths[profile]);
        const QByteArray bytes(headers[profile] + static_cast<qsizetype>(width * height * sizeof(uint16_t)), '\x42');
        check(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "single-frame RAW fixture", "prepare synthetic bright fields");
    }

    ReconPanel panel;
    ReconController::loadMetadata(panel, width, height, frames);
    auto* dialog = &openParameters(panel);
    check(control<QTabWidget>(*dialog, "reconParameterGroups").count() == 4, "parameter groups", "four tabs");
    std::array<ReconPanel::ReconstructionSettings, 2> confirmed;
    for (std::size_t profile = 0; profile < paths.size(); ++profile) {
        enterValues(*dialog, profile, paths[profile]);
        accept(*dialog);
        confirmed[profile] = panel.reconstructionSettings();
        checkSnapshot(confirmed[profile], profile, paths[profile]);
        dialog = &openParameters(panel);
        checkReopened(*dialog, profile, paths[profile]);
    }
    checkSnapshot(confirmed[0], 0, paths[0]);
    checkTiffSuffix(*dialog, paths.back());
    checkFullFrameRequired(panel, *dialog, paths.back());
    checkGeometryBoundaries(panel, *dialog, paths.back());
    checkProjectionLimits(paths.back());
    enterValues(*dialog, 1, paths[1]);
    select(*dialog, "reconParamDataType", RECON_DATA_UINT16);
    control<QLineEdit>(*dialog, "reconBrightFieldPath").setText(paths[1]);
    accept(*dialog);
    check(panel.reconstructionSettings().parameters.DataType == RECON_DATA_UINT16,
          "UInt16 automatic-window output selection", "UInt16 output choice");
    dialog = &openParameters(panel);
    check(control<QComboBox>(*dialog, "reconParamDataType").currentData().toInt() == RECON_DATA_UINT16 &&
          control<QComboBox>(*dialog, "reconParamDataType").currentText() == QStringLiteral("UInt16 · 自动灰度窗"),
          "UInt16 output choice survives reopening", "UInt16 output choice");
    std::puts("PASS: 32-field offscreen round trips, projection bounds and geometry rejection (no FDK or image decoding).");
}
