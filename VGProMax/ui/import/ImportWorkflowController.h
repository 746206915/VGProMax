#pragma once

#include "../../app/AppVolumeLoadJob.h"

#include <QObject>
#include <QString>

#include <functional>

class QLabel;
class QProgressBar;
class QPushButton;
class QTimer;
class QWidget;
class RawImportDialog;

class ImportWorkflowController final : public QObject {
    Q_OBJECT

public:
    using LoadJob = vg::app::AppVolumeLoadJob;
    using InstallCallback = std::function<bool(RawVolumeData, vg::app::AppProjectionInput::Ptr, QString&)>;

    ImportWorkflowController(QWidget* dialogParent, QLabel* context,
                             QProgressBar* progress, QPushButton* cancel, QObject* parent = nullptr);

    bool hasDialog() const noexcept;
    bool isActive() const noexcept;
    void beginImport(int kind, const QString& path = {});
    void cancelImport();
    void startIdlePolling();
    void stopForShutdown();

    void setCanBeginCallback(std::function<bool()> callback);
    void setReconActiveCallback(std::function<bool()> callback);
    void setHasVolumeCallback(std::function<bool()> callback);
    void setRetireCallback(std::function<bool(QString&)> callback);
    void setInstallCallback(InstallCallback callback);
    void setRefreshActionsCallback(std::function<void()> callback);

Q_SIGNALS:
    void statusMessage(const QString& message, int timeoutMs);

private:
    void poll();
    void finishImport(bool success, const QString& message, bool cancelled = false);

    QWidget* dialogParent_ = nullptr;
    QLabel* context_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QPushButton* cancel_ = nullptr;
    QTimer* poll_ = nullptr;
    RawImportDialog* dialog_ = nullptr;
    LoadJob importJob_;
    LoadJob::Token token_ = 0;
    QString importName_;
    bool importingProjection_ = false;
    bool retirementAttempted_ = false;
    bool shuttingDown_ = false;
    std::function<bool()> canBegin_;
    std::function<bool()> reconActive_;
    std::function<bool()> hasVolume_;
    std::function<bool(QString&)> retire_;
    InstallCallback install_;
    std::function<void()> refreshActions_;
};
