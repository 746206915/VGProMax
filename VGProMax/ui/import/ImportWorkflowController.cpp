#include "ImportWorkflowController.h"

#include "RawImportDialog.h"

#include "../../app/StartupLog.h"

#include <QDebug>
#include <QFileInfo>
#include <QLabel>
#include <QLoggingCategory>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QWidget>

#include <algorithm>
#include <exception>
#include <utility>

namespace productLog = vg::startup;
Q_LOGGING_CATEGORY(importLifecycle, "vgpromax.volume.lifecycle", QtWarningMsg)

ImportWorkflowController::ImportWorkflowController(QWidget* dialogParent, QLabel* context,
                                                   QProgressBar* progress, QPushButton* cancel, QObject* parent)
    : QObject(parent), dialogParent_(dialogParent), context_(context),
      progress_(progress), cancel_(cancel), poll_(new QTimer(this)) {
    poll_->setInterval(40);
    connect(poll_, &QTimer::timeout, this, &ImportWorkflowController::poll);
    connect(cancel_, &QPushButton::clicked, this, &ImportWorkflowController::cancelImport);
}

bool ImportWorkflowController::hasDialog() const noexcept {
    return dialog_ != nullptr;
}

bool ImportWorkflowController::isActive() const noexcept {
    return token_ != 0;
}

void ImportWorkflowController::setCanBeginCallback(std::function<bool()> callback) {
    canBegin_ = std::move(callback);
}

void ImportWorkflowController::setReconActiveCallback(std::function<bool()> callback) {
    reconActive_ = std::move(callback);
}

void ImportWorkflowController::setHasVolumeCallback(std::function<bool()> callback) {
    hasVolume_ = std::move(callback);
}

void ImportWorkflowController::setRetireCallback(std::function<bool(QString&)> callback) {
    retire_ = std::move(callback);
}

void ImportWorkflowController::setInstallCallback(InstallCallback callback) {
    install_ = std::move(callback);
}

void ImportWorkflowController::setRefreshActionsCallback(std::function<void()> callback) {
    refreshActions_ = std::move(callback);
}

void ImportWorkflowController::beginImport(int kind, const QString& path) {
    if (shuttingDown_) return;
    if (!canBegin_ || !canBegin_()) {
        Q_EMIT statusMessage(QStringLiteral("请等待当前导入或重建结束。"), 4000);
        return;
    }

    context_->parentWidget()->hide();
    auto* dialog = new RawImportDialog(dialogParent_, path, kind);
    dialog->setObjectName(QStringLiteral("dataImportOptions"));
    dialog_ = dialog;
    if (refreshActions_) refreshActions_();
    connect(dialog, &QDialog::finished, this, [this, dialog](int code) {
        dialog_ = nullptr;
        dialog->deleteLater();
        if (shuttingDown_ || code != QDialog::Accepted) {
            if (refreshActions_) refreshActions_();
            return;
        }

        auto request = dialog->loadRequest();
        importingProjection_ = dialog->isProjection();
        productLog::event(productLog::Level::Info, "import.begin", importingProjection_);
        if (importingProjection_) request.target = LoadJob::Target::Projection;
        retirementAttempted_ = false;
        importName_ = QStringLiteral("%1 · %2").arg(
            importingProjection_ ? QStringLiteral("投影") : QStringLiteral("体数据"),
            QFileInfo(request.path).fileName());
        context_->setText(QStringLiteral("%1：正在检查文件和参数…").arg(importName_));
        context_->parentWidget()->show();
        context_->setToolTip({});
        progress_->setRange(0, 0);
        progress_->show();

        QString error;
        token_ = importJob_.start(std::move(request), &error);
        if (!token_) {
            finishImport(false, QStringLiteral("导入未启动：%1").arg(error));
            return;
        }
        cancel_->setEnabled(true);
        cancel_->show();
        if (refreshActions_) refreshActions_();
        poll_->start();
    });
    dialog->open();
}

void ImportWorkflowController::startIdlePolling() {
    if (!shuttingDown_) poll_->start();
}

void ImportWorkflowController::poll() {
    if (!poll_->isActive()) return;
    if (!token_) {
        if (refreshActions_) refreshActions_();
        const auto reconActive = reconActive_ && reconActive_();
        if (!reconActive) poll_->stop();
        return;
    }

    const auto current = importJob_.snapshot();
    if (current.token != token_) return;
    switch (current.phase) {
    case LoadJob::Phase::AwaitingRetirement: {
        QString error;
        qCDebug(importLifecycle) << "Import" << current.token << "preflight complete, payload=" << current.volumeBytes;
        if (current.token != token_) return;
        if (!importingProjection_) {
            retirementAttempted_ = true;
            context_->setText(QStringLiteral("%1：正在释放旧体数据…").arg(importName_));
            if (!retire_ || !retire_(error)) {
                importJob_.cancel(token_);
                finishImport(false, error);
                return;
            }
            qCDebug(importLifecycle) << "Import" << current.token << "old volume retired";
        }
        if (current.token != token_) return;
        qCDebug(importLifecycle) << "Import" << current.token << "opening read gate";
        if (!importJob_.confirmRetired(current.token, &error)) {
            importJob_.cancelAndWait();
            finishImport(false, QStringLiteral("无法开始读取：%1").arg(error));
        } else {
            productLog::event(productLog::Level::Info, "import.read.begin", importingProjection_);
            progress_->setRange(0, 100);
            progress_->setValue(0);
            context_->setText(QStringLiteral("%1：正在读取像素…").arg(importName_));
        }
        break;
    }
    case LoadJob::Phase::Reading:
        if (current.total) {
            const auto bytes = std::min(current.completed, current.total);
            const auto percent = static_cast<int>(100.0L * bytes / current.total);
            progress_->setValue(std::min(99, percent));
            context_->setText(QStringLiteral("%1：已读取 %2 / %3 MiB").arg(importName_)
                .arg(static_cast<double>(bytes) / (1024 * 1024), 0, 'f', 2)
                .arg(static_cast<double>(current.total) / (1024 * 1024), 0, 'f', 2));
        }
        break;
    case LoadJob::Phase::Ready: {
        RawVolumeData loaded;
        vg::app::AppProjectionInput::Ptr projection;
        QString error;
        bool success = false;
        qCDebug(importLifecycle) << "Import" << token_ << "preflight/read completed";
        cancel_->setEnabled(false);
        try {
            const bool taken = importingProjection_ ? importJob_.takeProjectionResult(token_, &projection, &error)
                                                     : importJob_.takeResult(token_, &loaded, &error);
            if (taken && install_) success = install_(std::move(loaded), std::move(projection), error);
            else if (taken) error = QStringLiteral("导入安装回调不可用。");
            else if (!taken) importJob_.cancelAndWait();
        } catch (const std::exception& ex) {
            error = QString::fromUtf8(ex.what());
        } catch (...) {
            error = QStringLiteral("无法安装已读取的数据。");
        }
        loaded = {};
        if (!success && !importingProjection_ && hasVolume_ && hasVolume_()) {
            QString retirementError;
            // The installer owns the volume state. Its failed install path may
            // leave a partially installed volume that must be retired here.
            if (!retire_(retirementError) && !retirementError.isEmpty())
                error += QStringLiteral("；") + retirementError;
        }
        finishImport(success, success ? QStringLiteral("导入完成") : QStringLiteral("导入失败：%1").arg(error));
        break;
    }
    case LoadJob::Phase::Failed:
        importJob_.cancelAndWait();
        finishImport(false, QStringLiteral("导入失败：%1").arg(current.error));
        break;
    case LoadJob::Phase::Cancelled:
        cancelImport();
        break;
    default:
        break;
    }
}

void ImportWorkflowController::cancelImport() {
    if (!token_) return;
    poll_->stop();
    cancel_->setEnabled(false);
    importJob_.cancel(token_);
    const auto cancelled = importJob_.snapshot();
    importJob_.cancelAndWait();
    qCDebug(importLifecycle) << "Import" << token_ << "cancelled, probe completed="
                             << (cancelled.volumeBytes != 0) << "GUI retirement started="
                             << retirementAttempted_;
    finishImport(false, QStringLiteral("导入已取消"), true);
}

void ImportWorkflowController::finishImport(bool success, const QString& message, bool cancelled) {
    productLog::event(success || cancelled ? productLog::Level::Info : productLog::Level::Error,
                      success ? "import.installed" : cancelled ? "import.cancelled" : "error.import.failed",
                      importingProjection_);
    qCDebug(importLifecycle) << "Import" << token_ << "settled, installed=" << success;
    poll_->stop();
    token_ = 0;
    cancel_->hide();
    progress_->setRange(0, 100);
    progress_->setValue(success ? 100 : 0);
    progress_->setVisible(success);
    const auto text = QStringLiteral("%1：%2").arg(importName_, message);
    context_->setText(text);
    context_->setToolTip(text);
    if (refreshActions_) refreshActions_();
}

void ImportWorkflowController::stopForShutdown() {
    if (shuttingDown_) return;
    shuttingDown_ = true;
    poll_->stop();
    if (auto* dialog = std::exchange(dialog_, nullptr)) {
        disconnect(dialog, nullptr, this, nullptr);
        dialog->reject();
        dialog->deleteLater();
    }
    importJob_.cancelAndWait();
    token_ = 0;
}
