#pragma once

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QFileInfo>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>

#include <cmath>

namespace vg::calibration {

struct CalibrationTargetPoint {
    QString id;
    int sourceIndex = 0;
    double xMm = 0.0;
    double yMm = 0.0;
    double zMm = 0.0;
};

struct CalibrationTargetConfig {
    bool distanceBased = false;
    QVector<CalibrationTargetPoint> points;
    QVector<double> distancesMm;
    double distanceToleranceMm = 0.01;
    QString sourceUnit = QStringLiteral("mm");

    int ballCount() const { return static_cast<int>(points.size()); }
};

namespace detail {

inline bool readFiniteNumber(const QJsonValue& value, double& output)
{
    if (!value.isDouble()) {
        return false;
    }

    output = value.toDouble();
    return std::isfinite(output);
}

inline bool readUnitScale(const QJsonObject& root, QString& sourceUnit, double& scale,
    QString& error)
{
    const bool hasUnit = root.contains(QStringLiteral("Unit"));
    const bool hasUnits = root.contains(QStringLiteral("Units"));
    if (hasUnit && hasUnits) {
        error = QStringLiteral("请只填写 Unit 或 Units 其中一个单位字段");
        return false;
    }

    const QJsonValue value = root.value(hasUnit ? QStringLiteral("Unit") : QStringLiteral("Units"));
    if (!hasUnit && !hasUnits) {
        sourceUnit = QStringLiteral("mm");
        scale = 1.0;
        return true;
    }
    if (!value.isString() || value.toString().trimmed().isEmpty()) {
        error = QStringLiteral("Unit 必须是 mm、cm 或 m 字符串");
        return false;
    }

    sourceUnit = value.toString().trimmed();
    const QString normalized = sourceUnit.toLower();
    if (normalized == QStringLiteral("mm") || normalized == QStringLiteral("millimeter") ||
        normalized == QStringLiteral("millimeters")) {
        scale = 1.0;
    } else if (normalized == QStringLiteral("cm") || normalized == QStringLiteral("centimeter") ||
        normalized == QStringLiteral("centimeters")) {
        scale = 10.0;
    } else if (normalized == QStringLiteral("m") || normalized == QStringLiteral("meter") ||
        normalized == QStringLiteral("meters")) {
        scale = 1000.0;
    } else {
        error = QStringLiteral("暂不支持单位“%1”，请使用 mm、cm 或 m").arg(sourceUnit);
        return false;
    }
    return true;
}

inline bool readTargetId(const QJsonValue& value, QString& id)
{
    if (value.isString()) {
        id = value.toString().trimmed();
        return !id.isEmpty();
    }
    if (value.isDouble() && std::isfinite(value.toDouble())) {
        const QVariant number = value.toVariant();
        id = number.metaType().id() == QMetaType::LongLong
            ? QString::number(value.toInteger())
            : QString::number(value.toDouble(), 'g', 17);
        return true;
    }
    return false;
}

inline CalibrationTargetPoint makePoint(int index)
{
    CalibrationTargetPoint point;
    point.id = QString::number(index + 1);
    point.sourceIndex = index;
    return point;
}

} // namespace detail

inline bool parseCalibrationTargetJson(const QByteArray& jsonBytes, CalibrationTargetConfig& output,
    QString& error)
{
    output = CalibrationTargetConfig{};
    error.clear();

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        error = parseError.error == QJsonParseError::NoError
            ? QStringLiteral("标靶 JSON 顶层必须是对象")
            : QStringLiteral("标靶 JSON 格式错误：%1（字节位置 %2）")
                .arg(parseError.errorString()).arg(parseError.offset);
        return false;
    }

    const QJsonObject root = document.object();
    const bool hasCalibBalls = root.contains(QStringLiteral("CalibBalls"));
    const bool hasLegacyDistances = root.contains(QStringLiteral("BallDistancesMm"));
    if (hasCalibBalls && hasLegacyDistances) {
        error = QStringLiteral("同一文件不能同时填写 CalibBalls 和 BallDistancesMm");
        return false;
    }

    const QString targetKey = hasLegacyDistances
        ? QStringLiteral("BallDistancesMm") : QStringLiteral("CalibBalls");
    const QJsonValue targetValue = root.value(targetKey);
    if (!targetValue.isArray() || targetValue.toArray().isEmpty()) {
        error = QStringLiteral("%1 必须是非空数组，内容为球心距矩阵或 XYZ 坐标对象")
            .arg(targetKey);
        return false;
    }

    QString sourceUnit;
    double unitScale = 1.0;
    if (!detail::readUnitScale(root, sourceUnit, unitScale, error)) {
        return false;
    }

    const QJsonArray targets = targetValue.toArray();
    const bool distanceBased = hasLegacyDistances || targets.first().isArray();
    if (targets.size() > 32) {
        error = QStringLiteral("标靶最多支持 32 颗球");
        return false;
    }
    const int targetCount = static_cast<int>(targets.size());
    if (distanceBased && (targetCount < 4 || targetCount > 32)) {
        error = QStringLiteral("球心距矩阵要求 4 至 32 颗球");
        return false;
    }
    if (!distanceBased && (targetCount < 1 || targetCount > 32)) {
        error = QStringLiteral("XYZ 坐标表要求 1 至 32 颗球");
        return false;
    }

    CalibrationTargetConfig parsed;
    parsed.distanceBased = distanceBased;
    parsed.sourceUnit = sourceUnit;
    parsed.points.reserve(targetCount);

    if (distanceBased) {
        if (root.contains(QStringLiteral("DistanceToleranceMm"))) {
            double tolerance = 0.0;
            if (!detail::readFiniteNumber(root.value(QStringLiteral("DistanceToleranceMm")), tolerance) ||
                tolerance < 0.0) {
                error = QStringLiteral("DistanceToleranceMm 必须是有限非负数（mm）");
                return false;
            }
            parsed.distanceToleranceMm = tolerance;
        }

        parsed.distancesMm.reserve(targetCount * targetCount);
        for (int rowIndex = 0; rowIndex < targetCount; ++rowIndex) {
            const QJsonValue rowValue = targets.at(rowIndex);
            if (!rowValue.isArray() || rowValue.toArray().size() != targetCount) {
                error = QStringLiteral("球心距矩阵第 %1 行长度必须为 %2")
                    .arg(rowIndex + 1).arg(targetCount);
                return false;
            }

            const QJsonArray row = rowValue.toArray();
            for (int columnIndex = 0; columnIndex < targetCount; ++columnIndex) {
                double distance = 0.0;
                if (!detail::readFiniteNumber(row.at(columnIndex), distance) || distance < 0.0) {
                    error = QStringLiteral("球心距矩阵第 %1 行第 %2 列必须是有限非负数")
                        .arg(rowIndex + 1).arg(columnIndex + 1);
                    return false;
                }
                const double distanceMm = distance * unitScale;
                if (!std::isfinite(distanceMm)) {
                    error = QStringLiteral("球心距矩阵第 %1 行第 %2 列换算为 mm 后超出数值范围")
                        .arg(rowIndex + 1).arg(columnIndex + 1);
                    return false;
                }
                parsed.distancesMm.push_back(distanceMm);
            }
            parsed.points.push_back(detail::makePoint(rowIndex));
        }

        double maximumDistance = 0.0;
        for (const double distance : parsed.distancesMm) {
            maximumDistance = std::max(maximumDistance, distance);
        }
        const double symmetryTolerance = maximumDistance * 1.0e-10;
        for (int rowIndex = 0; rowIndex < targetCount; ++rowIndex) {
            const double diagonal = parsed.distancesMm.at(rowIndex * targetCount + rowIndex);
            if (diagonal != 0.0) {
                error = QStringLiteral("球心距矩阵第 %1 个对角值必须为 0")
                    .arg(rowIndex + 1);
                return false;
            }
            for (int columnIndex = rowIndex + 1; columnIndex < targetCount; ++columnIndex) {
                const double forward = parsed.distancesMm.at(rowIndex * targetCount + columnIndex);
                const double reverse = parsed.distancesMm.at(columnIndex * targetCount + rowIndex);
                if (forward <= 0.0 || reverse <= 0.0) {
                    error = QStringLiteral("不同球之间的距离必须大于 0");
                    return false;
                }
                if (std::abs(forward - reverse) > symmetryTolerance) {
                    error = QStringLiteral("球心距矩阵第 %1 行第 %2 列与对称位置不一致")
                        .arg(rowIndex + 1).arg(columnIndex + 1);
                    return false;
                }
            }
        }
    } else {
        for (int index = 0; index < targetCount; ++index) {
            const QJsonValue targetValueAtIndex = targets.at(index);
            if (!targetValueAtIndex.isObject()) {
                error = QStringLiteral("XYZ 坐标表中不能混入球心距矩阵行");
                return false;
            }

            const QJsonObject object = targetValueAtIndex.toObject();
            CalibrationTargetPoint point = detail::makePoint(index);
            const QJsonValue objectId = object.value(QStringLiteral("id"));
            const QJsonValue targetId = object.value(QStringLiteral("targetId"));
            if (!objectId.isUndefined() && !targetId.isUndefined()) {
                error = QStringLiteral("第 %1 颗球不能同时填写 id 和 targetId").arg(index + 1);
                return false;
            }

            const QJsonValue explicitId = !objectId.isUndefined() ? objectId : targetId;
            if (!explicitId.isUndefined() && !detail::readTargetId(explicitId, point.id)) {
                error = QStringLiteral("第 %1 颗球的 id 必须是非空字符串或有限数值").arg(index + 1);
                return false;
            }
            if (!detail::readFiniteNumber(object.value(QStringLiteral("x")), point.xMm) ||
                !detail::readFiniteNumber(object.value(QStringLiteral("y")), point.yMm) ||
                !detail::readFiniteNumber(object.value(QStringLiteral("z")), point.zMm)) {
                error = QStringLiteral("XYZ 坐标表第 %1 颗球必须包含有限数值 x、y、z")
                    .arg(index + 1);
                return false;
            }
            point.xMm *= unitScale;
            point.yMm *= unitScale;
            point.zMm *= unitScale;
            if (!std::isfinite(point.xMm) || !std::isfinite(point.yMm) || !std::isfinite(point.zMm)) {
                error = QStringLiteral("第 %1 颗球的坐标换算为 mm 后超出数值范围")
                    .arg(index + 1);
                return false;
            }
            parsed.points.push_back(point);
        }
    }

    const QJsonValue targetIdsValue = root.value(QStringLiteral("TargetIds"));
    const QJsonArray targetIds = targetIdsValue.toArray();
    if (!targetIdsValue.isUndefined() &&
        (!targetIdsValue.isArray() || targetIds.size() != targetCount)) {
        error = QStringLiteral("TargetIds 必须是与 CalibBalls 球数相同长度的数组");
        return false;
    }
    if (!targetIdsValue.isUndefined()) {
        for (int index = 0; index < targetCount; ++index) {
            QString id;
            if (!detail::readTargetId(targetIds.at(index), id)) {
                error = QStringLiteral("TargetIds 第 %1 项必须是非空字符串或有限数值")
                    .arg(index + 1);
                return false;
            }
            if (!distanceBased) {
                const QJsonObject object = targets.at(index).toObject();
                if ((object.contains(QStringLiteral("id")) ||
                    object.contains(QStringLiteral("targetId"))) && parsed.points.at(index).id != id) {
                    error = QStringLiteral("第 %1 颗球的 id 与 TargetIds 不一致").arg(index + 1);
                    return false;
                }
            }
            parsed.points[index].id = id;
        }
    }
    for (int index = 0; index < targetCount; ++index) {
        for (int previous = 0; previous < index; ++previous) {
            if (parsed.points.at(index).id == parsed.points.at(previous).id) {
                error = QStringLiteral("第 %1 颗球与第 %2 颗球的 id 重复")
                    .arg(index + 1).arg(previous + 1);
                return false;
            }
        }
    }

    output = parsed;
    return true;
}

inline bool parseCalibrationTargetCsv(const QByteArray& csvBytes, CalibrationTargetConfig& output,
    QString& error)
{
    output = CalibrationTargetConfig{};
    error.clear();
    const QString text = QString::fromUtf8(csvBytes);
    const QStringList lines = text.split(QRegularExpression(QStringLiteral("[\\r\\n]+")),
                                         Qt::SkipEmptyParts);
    if (lines.size() != 3) {
        error = QStringLiteral("标靶 CSV 必须是 3 行，依次为 x、y、z 坐标");
        return false;
    }

    const QRegularExpression separator(QStringLiteral("[,;\\s]+"));
    QStringList rows[3];
    for (int rowIndex = 0; rowIndex < 3; ++rowIndex) {
        rows[rowIndex] = lines.at(rowIndex).trimmed().split(separator, Qt::SkipEmptyParts);
        if (rows[rowIndex].isEmpty()) {
            error = QStringLiteral("标靶 CSV 第 %1 行不能为空").arg(rowIndex + 1);
            return false;
        }
    }
    const int targetCount = rows[0].size();
    if (targetCount < 1 || targetCount > 32 || rows[1].size() != targetCount ||
        rows[2].size() != targetCount) {
        error = QStringLiteral("标靶 CSV 三行必须有相同数量的坐标，支持 1 至 32 个球");
        return false;
    }

    CalibrationTargetConfig parsed;
    parsed.sourceUnit = QStringLiteral("mm");
    parsed.points.reserve(targetCount);
    for (int index = 0; index < targetCount; ++index) {
        bool xOk = false;
        bool yOk = false;
        bool zOk = false;
        const double x = rows[0].at(index).toDouble(&xOk);
        const double y = rows[1].at(index).toDouble(&yOk);
        const double z = rows[2].at(index).toDouble(&zOk);
        if (!xOk || !yOk || !zOk || !std::isfinite(x) || !std::isfinite(y) ||
            !std::isfinite(z)) {
            error = QStringLiteral("标靶 CSV 第 %1 列必须包含有限数值 x、y、z").arg(index + 1);
            return false;
        }
        auto point = detail::makePoint(index);
        point.xMm = x;
        point.yMm = y;
        point.zMm = z;
        parsed.points.push_back(point);
    }
    output = parsed;
    return true;
}

inline bool loadCalibrationTargetConfig(const QString& filePath, CalibrationTargetConfig& output,
    QString& error)
{
    output = CalibrationTargetConfig{};
    error.clear();

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        error = QStringLiteral("无法读取标靶文件“%1”：%2").arg(filePath, file.errorString());
        return false;
    }
    const QByteArray bytes = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        error = QStringLiteral("读取标靶文件“%1”失败：%2").arg(filePath, file.errorString());
        return false;
    }
    if (QFileInfo(filePath).suffix().compare(QStringLiteral("csv"), Qt::CaseInsensitive) == 0)
        return parseCalibrationTargetCsv(bytes, output, error);
    return parseCalibrationTargetJson(bytes, output, error);
}

} // namespace vg::calibration
