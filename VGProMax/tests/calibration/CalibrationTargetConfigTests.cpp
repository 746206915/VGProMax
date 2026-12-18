#include "../../ui/calibration/CalibrationTargetConfig.h"

#include <QCoreApplication>
#include <QTemporaryDir>

#include <cmath>
#include <iostream>

namespace {

int checks = 0;
int failures = 0;

void require(bool condition, const char* description)
{
    ++checks;
    if (condition) {
        std::cout << "PASS " << description << '\n';
    } else {
        ++failures;
        std::cerr << "FAIL " << description << '\n';
    }
}

constexpr const char* referenceMatrix = R"({"CalibBalls":[
    [0,2.9903,3.2406,5.3839],
    [2.9903,0,3.4462,3.2260],
    [3.2406,3.4462,0,3.3418],
    [5.3839,3.2260,3.3418,0]
]})";

constexpr const char* referenceXyz = R"({"CalibBalls":[
    {"x":-12.2784,"y":2.1114,"z":6.3790},
    {"x":-6.4667,"y":-5.2573,"z":12.2236},
    {"x":2.8421,"y":-6.3800,"z":18.1966},
    {"x":10.2645,"y":-0.6945,"z":24.0392}
]})";

bool near(double actual, double expected)
{
    return std::abs(actual - expected) < 1.0e-10;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);
    using namespace vg::calibration;

    CalibrationTargetConfig config;
    QString error;
    require(parseCalibrationTargetJson(referenceMatrix, config, error),
        "reference project's original ball_distances.json matrix is accepted");
    require(config.distanceBased && config.ballCount() == 4 && config.distancesMm.size() == 16,
        "distance matrix has expected mode and dimensions");
    require(near(config.distancesMm.at(1), 2.9903) && near(config.distancesMm.at(4), 2.9903) &&
        near(config.distancesMm.at(14), 3.3418), "distance row and column order is retained");
    require(config.sourceUnit == QStringLiteral("mm") && near(config.distanceToleranceMm, 0.01),
        "reference matrix defaults to mm and 0.01 mm tolerance");
    require(config.points.at(0).id == QStringLiteral("1") && config.points.at(3).sourceIndex == 3,
        "matrix rows retain stable source indices and generated IDs");

    require(parseCalibrationTargetJson(referenceXyz, config, error), "reference XYZ coordinates accepted");
    require(!config.distanceBased && config.ballCount() == 4 && config.distancesMm.isEmpty(),
        "XYZ mode has points without stale matrix data");
    require(near(config.points.at(0).xMm, -12.2784) && near(config.points.at(0).zMm, 6.3790) &&
        near(config.points.at(3).yMm, -0.6945), "XYZ doubles and original array order retained");

    QJsonObject matrixRoot = QJsonDocument::fromJson(referenceMatrix).object();
    QJsonObject xyzRoot = QJsonDocument::fromJson(referenceXyz).object();
    auto parseObject = [&](const QJsonObject& object) {
        return parseCalibrationTargetJson(QJsonDocument(object).toJson(), config, error);
    };
    auto rejects = [&](const QJsonObject& object, const char* description) {
        require(!parseObject(object) && config.ballCount() == 0 && config.distancesMm.isEmpty() &&
            !error.isEmpty(), description);
    };

    QJsonObject legacy;
    legacy.insert(QStringLiteral("BallDistancesMm"), matrixRoot.value(QStringLiteral("CalibBalls")));
    require(parseObject(legacy) && config.distanceBased && config.ballCount() == 4,
        "legacy BallDistancesMm is accepted");
    legacy.insert(QStringLiteral("CalibBalls"), xyzRoot.value(QStringLiteral("CalibBalls")));
    rejects(legacy, "ambiguous simultaneous target keys rejected with cleared output");

    QJsonObject withTolerance = matrixRoot;
    withTolerance.insert(QStringLiteral("DistanceToleranceMm"), 0.0);
    require(parseObject(withTolerance) && config.distanceToleranceMm == 0.0,
        "zero tolerance is retained for DLL default handling");
    withTolerance.insert(QStringLiteral("DistanceToleranceMm"), -1.0);
    rejects(withTolerance, "negative tolerance rejected");
    withTolerance.insert(QStringLiteral("DistanceToleranceMm"), QStringLiteral("0.01"));
    rejects(withTolerance, "string tolerance rejected");

    require(!parseCalibrationTargetJson("{broken", config, error) && !error.isEmpty(),
        "malformed JSON returns a diagnostic");
    require(!parseCalibrationTargetJson("[]", config, error), "array root rejected");
    rejects(QJsonObject{}, "missing target table rejected");

    QJsonObject bad = matrixRoot;
    bad.insert(QStringLiteral("CalibBalls"), QJsonArray{});
    rejects(bad, "empty target table rejected");
    QJsonArray rows = matrixRoot.value(QStringLiteral("CalibBalls")).toArray();
    QJsonArray firstRow = rows.at(0).toArray();
    firstRow.removeLast();
    rows.replace(0, firstRow);
    bad.insert(QStringLiteral("CalibBalls"), rows);
    rejects(bad, "non-square matrix rejected");

    rows = matrixRoot.value(QStringLiteral("CalibBalls")).toArray();
    firstRow = rows.at(0).toArray();
    firstRow.replace(1, -1.0);
    rows.replace(0, firstRow);
    bad.insert(QStringLiteral("CalibBalls"), rows);
    rejects(bad, "negative distance rejected");
    firstRow.replace(1, 0.0);
    rows.replace(0, firstRow);
    bad.insert(QStringLiteral("CalibBalls"), rows);
    rejects(bad, "zero distance between separate targets rejected");
    firstRow.replace(1, 10.0);
    rows.replace(0, firstRow);
    bad.insert(QStringLiteral("CalibBalls"), rows);
    rejects(bad, "asymmetric matrix rejected");
    firstRow.replace(1, 2.9903 + 1.0e-10);
    rows.replace(0, firstRow);
    bad.insert(QStringLiteral("CalibBalls"), rows);
    require(parseObject(bad) && near(config.distancesMm.at(1), 2.9903 + 1.0e-10),
        "matrix symmetry tolerance scales from maximum target distance");
    firstRow.replace(1, 2.9903 + 1.0e-7);
    rows.replace(0, firstRow);
    bad.insert(QStringLiteral("CalibBalls"), rows);
    rejects(bad, "matrix asymmetry beyond relative 1e-10 tolerance rejected");
    firstRow.replace(1, 2.9903);
    firstRow.replace(0, 1.0e-15);
    rows.replace(0, firstRow);
    bad.insert(QStringLiteral("CalibBalls"), rows);
    rejects(bad, "nonzero matrix diagonal rejected");
    rows = matrixRoot.value(QStringLiteral("CalibBalls")).toArray();
    rows.replace(0, xyzRoot.value(QStringLiteral("CalibBalls")).toArray().at(0));
    bad.insert(QStringLiteral("CalibBalls"), rows);
    rejects(bad, "mixed XYZ and matrix entries rejected");

    QJsonArray coordinates = xyzRoot.value(QStringLiteral("CalibBalls")).toArray();
    QJsonObject point = coordinates.at(0).toObject();
    point.remove(QStringLiteral("z"));
    coordinates.replace(0, point);
    bad.insert(QStringLiteral("CalibBalls"), coordinates);
    rejects(bad, "missing XYZ coordinate rejected");
    point.insert(QStringLiteral("z"), QStringLiteral("6.3790"));
    coordinates.replace(0, point);
    bad.insert(QStringLiteral("CalibBalls"), coordinates);
    rejects(bad, "string XYZ coordinate rejected");

    QJsonObject centimeters = xyzRoot;
    centimeters.insert(QStringLiteral("Unit"), QStringLiteral("cm"));
    require(parseObject(centimeters) && config.sourceUnit == QStringLiteral("cm") &&
        near(config.points.at(0).xMm, -122.784), "source unit preserved and XYZ converted to mm");
    QJsonObject meters = matrixRoot;
    meters.insert(QStringLiteral("Units"), QStringLiteral("m"));
    require(parseObject(meters) && near(config.distancesMm.at(1), 2990.3) &&
        near(config.distanceToleranceMm, 0.01), "distance unit converted while tolerance stays in mm");
    meters.insert(QStringLiteral("Units"), QStringLiteral("inch"));
    rejects(meters, "unknown explicit unit rejected");
    meters.insert(QStringLiteral("Unit"), QStringLiteral("mm"));
    rejects(meters, "duplicate unit declarations rejected");

    QJsonObject identified = matrixRoot;
    identified.insert(QStringLiteral("TargetIds"), QJsonArray{
        QStringLiteral("top"), 20, QStringLiteral("third"), QStringLiteral("bottom")});
    require(parseObject(identified) && config.points.at(0).id == QStringLiteral("top") &&
        config.points.at(1).id == QStringLiteral("20"), "matrix optional string and numeric IDs retained");
    identified.insert(QStringLiteral("TargetIds"), QJsonArray{1, 1, 3, 4});
    rejects(identified, "duplicate IDs rejected");
    identified.insert(QStringLiteral("TargetIds"), QJsonArray{1, 2});
    rejects(identified, "ID count mismatch rejected");
    require(parseCalibrationTargetJson(R"({"CalibBalls":[{"id":9007199254740993,"x":1,"y":2,"z":3}]})",
        config, error) && config.points.at(0).id == QStringLiteral("9007199254740993"),
        "integer target ID retains precision above double integer range");
    require(parseCalibrationTargetJson(R"({"CalibBalls":[{"targetId":"A","x":1,"y":2,"z":3}]})",
        config, error) && config.points.at(0).id == QStringLiteral("A"), "targetId alias retained");
    require(!parseCalibrationTargetJson(R"({"CalibBalls":[{"id":"A","targetId":"B","x":1,"y":2,"z":3}]})",
        config, error), "conflicting per-target ID declarations rejected");
    require(!parseCalibrationTargetJson(R"({"CalibBalls":[{"id":"A","x":1,"y":2,"z":3}],"TargetIds":["B"]})",
        config, error), "conflicting root and per-target IDs rejected");

    QJsonArray tooMany;
    for (int index = 0; index < 33; ++index) {
        tooMany.push_back(QJsonObject{{QStringLiteral("x"), index}, {QStringLiteral("y"), 0},
            {QStringLiteral("z"), index}});
    }
    rejects(QJsonObject{{QStringLiteral("CalibBalls"), tooMany}}, "more than 32 targets rejected");
    require(!parseCalibrationTargetJson(R"({"CalibBalls":[{"x":1e308,"y":0,"z":0}],"Unit":"m"})",
        config, error), "overflow during unit conversion rejected");

    QTemporaryDir directory;
    require(directory.isValid(), "temporary test directory available");
    const QString filePath = directory.filePath(QStringLiteral("球靶.json"));
    QFile file(filePath);
    require(file.open(QIODevice::WriteOnly) && file.write(referenceMatrix) > 0,
        "Unicode-path JSON file created");
    file.close();
    require(loadCalibrationTargetConfig(filePath, config, error) && config.ballCount() == 4,
        "Unicode-path target file loaded");
    require(!loadCalibrationTargetConfig(directory.filePath(QStringLiteral("missing.json")), config, error) &&
        config.ballCount() == 0 && !error.isEmpty(), "unreadable target file returns cleared result and reason");

    if (argc > 1) {
        require(loadCalibrationTargetConfig(QString::fromLocal8Bit(argv[1]), config, error) &&
            config.distanceBased && config.ballCount() == 4,
            "actual reference-project matrix file loads unchanged");
    }

    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
