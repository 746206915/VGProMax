#include "UserSettings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

namespace vg::app {
namespace {

Q_LOGGING_CATEGORY(userSettingsLog, "vgpromax.settings")

QString settingsPath() {
    const auto directory = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    if (directory.isEmpty()) return {};
    return QDir(directory).filePath(QStringLiteral("settings.json"));
}

} // namespace

int loadAppearanceMode() {
    const auto path = settingsPath();
    if (!path.isEmpty()) {
        QFile input(path);
        if (input.open(QIODevice::ReadOnly)) {
            QJsonParseError parseError{};
            const auto document = QJsonDocument::fromJson(input.readAll(), &parseError);
            if (parseError.error == QJsonParseError::NoError && document.isObject()) {
                const auto value = document.object().value(QStringLiteral("appearanceMode"));
                if (value.isDouble()) {
                    const int mode = value.toInt(-1);
                    if (mode >= 0 && mode <= 2) return mode;
                }
            }
            return 0;
        }
    }

    QSettings legacySettings;
    if (!legacySettings.contains(QStringLiteral("appearanceMode"))) return 0;
    const int legacyMode = legacySettings.value(QStringLiteral("appearanceMode"), 0).toInt();
    const int mode = legacyMode >= 0 && legacyMode <= 2 ? legacyMode : 0;
    if (saveAppearanceMode(mode)) legacySettings.remove(QStringLiteral("appearanceMode"));
    return mode;
}

bool saveAppearanceMode(int mode) {
    if (mode < 0 || mode > 2) return false;
    const auto path = settingsPath();
    if (path.isEmpty()) {
        qCWarning(userSettingsLog) << "Application config directory is unavailable.";
        return false;
    }

    const QFileInfo existingFile(path);
    QJsonObject settings;
    if (existingFile.isFile()) {
        QFile input(path);
        if (input.open(QIODevice::ReadOnly)) {
            QJsonParseError parseError{};
            const auto document = QJsonDocument::fromJson(input.readAll(), &parseError);
            if (parseError.error == QJsonParseError::NoError && document.isObject())
                settings = document.object();
        }
    }
    settings.insert(QStringLiteral("appearanceMode"), mode);

    const QFileInfo pathInfo(path);
    if (!QDir().mkpath(pathInfo.absolutePath())) {
        qCWarning(userSettingsLog).noquote() << "Unable to create application config directory:" << pathInfo.absolutePath();
        return false;
    }
    QSaveFile output(path);
    const auto bytes = QJsonDocument(settings).toJson(QJsonDocument::Indented);
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
        qCWarning(userSettingsLog).noquote() << "Unable to save application JSON settings:" << path;
        return false;
    }
    return true;
}

} // namespace vg::app
