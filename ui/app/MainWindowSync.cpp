#include "app/MainWindow.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/connections/SessionController.hpp"
#include "logic/remote/RemoteModel.hpp"
#include "logic/remote/RemoteOperationController.hpp"
#include "logic/sync/SyncCoordinator.hpp"
#include "logic/transfers/TransferManager.hpp"
#include "widgets/dialogs/SyncDialog.hpp"
#include "widgets/navigation/PathNavigationBar.hpp"

#include <QDialog>
#include <QLocale>
#include <QMessageBox>
#include <QProgressDialog>
#include <QStatusBar>

#include <algorithm>
#include <limits>

namespace {

void closeSyncProgress(QPointer<QProgressDialog> &progress) {
    if (!progress)
        return;
    progress->hide();
    progress->deleteLater();
    progress.clear();
}

qint64 displayableByteCount(quint64 bytes) {
    return static_cast<qint64>(std::min<quint64>(
        bytes, static_cast<quint64>(std::numeric_limits<qint64>::max())));
}

} // namespace

QProgressDialog *MainWindow::makeComparisonProgress(const QString &label) {
    auto *progress = new QProgressDialog(label, tr("Cancel"), 0, 0, this);
    UiAlerts::showLabelAsText(*progress);
    progress->setWindowTitle(tr("Compare folders"));
    progress->setWindowModality(Qt::NonModal);
    progress->setMinimumDuration(0);
    progress->setAutoClose(false);
    syncProgress_ = progress;
    connect(progress, &QProgressDialog::canceled, syncCoordinator_,
            &SyncCoordinator::cancel);
    progress->show();
    return progress;
}

void MainWindow::initializeSyncCoordinator() {
    if (syncCoordinator_ || !remoteOps_ || !transferMgr_)
        return;
    syncCoordinator_ = new SyncCoordinator(remoteOps_, transferMgr_, this);

    connect(
        syncCoordinator_, &SyncCoordinator::progressChanged, this,
        [this](quint64 items, quint64 bytes, const QString &path) {
            if (!syncProgress_)
                return;
            syncProgress_->setLabelText(
                tr("Comparing folders… %Ln items, %1\n%2", nullptr,
                   pluralCount(items))
                    .arg(QLocale().formattedDataSize(
                             static_cast<qint64>(std::min<quint64>(
                                 bytes,
                                 quint64(std::numeric_limits<qint64>::max())))),
                         path));
        });
    connect(
        syncCoordinator_, &SyncCoordinator::preparationCanceled, this, [this] {
            closeSyncProgress(syncProgress_);
            statusBar()->showMessage(tr("Folder comparison canceled"), 4000);
        });
    connect(syncCoordinator_, &SyncCoordinator::preparationFailed, this,
            [this](const QString &message) {
                closeSyncProgress(syncProgress_);
                UiAlerts::warning(this, tr("Compare folders"), message);
            });
    connect(
        syncCoordinator_, &SyncCoordinator::largeTreeConfirmationRequired, this,
        [this](quint64 items, quint64 bytes) {
            closeSyncProgress(syncProgress_);
            const auto answer = UiAlerts::question(
                this, tr("Very large comparison"),
                tr("The two trees contain more than the safe review "
                   "threshold:\n\n%1 items\n%2 of known data\n\n"
                   "Continue scanning without this limit?")
                    .arg(
                        QLocale().toString(items),
                        QLocale().formattedDataSize(
                            static_cast<qint64>(std::min<quint64>(
                                bytes,
                                quint64(std::numeric_limits<qint64>::max()))))),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            // Losing the connection meanwhile stopped the comparison.
            if (!syncCoordinator_->isPreparing())
                return;
            if (answer != QMessageBox::Yes) {
                syncCoordinator_->cancel();
                return;
            }
            makeComparisonProgress(tr("Preparing a large folder comparison…"));
            syncCoordinator_->continueLargeTree();
        });
    connect(syncCoordinator_, &SyncCoordinator::preparationReady, this,
            &MainWindow::onSyncPreparationReady);
}

void MainWindow::onSyncPreparationReady(const SyncPreparationResult &prepared) {
    closeSyncProgress(syncProgress_);
    if (!rightIsRemote_ || !transferMgr_)
        return;

    if (!prepared.warnings.isEmpty()) {
        UiAlerts::warning(
            this, tr("Partial comparison"),
            tr("The preview is available with these warnings:\n%1")
                .arg(prepared.warnings.join(QLatin1Char('\n'))));
    }

    // The plan, deletions included, is for the session that was compared.
    const QString sessionKey = transferMgr_->sessionIdentity();
    SyncDialog dialog(this);
    QVector<SyncSnapshotEntry> localSnapshot = prepared.localSnapshot;
    QVector<SyncSnapshotEntry> remoteSnapshot = prepared.remoteSnapshot;
    dialog.setRootPaths(prepared.localRoot, prepared.remoteRoot);
    dialog.setScanCoverage(prepared.coverage);
    dialog.setSnapshots(localSnapshot, remoteSnapshot);
    const openscp::ProtocolCapabilities capabilities =
        sessionController_->options()
            ? openscp::capabilitiesForProtocol(
                  sessionController_->options()->protocol)
            : openscp::ProtocolCapabilities{};
    dialog.setChecksumAvailable(capabilities.can_checksum);
    connectChecksumFlow(dialog, prepared.localRoot, prepared.remoteRoot,
                        localSnapshot, remoteSnapshot);

    if (dialog.exec() != QDialog::Accepted) {
        if (syncCoordinator_->isCalculatingChecksums())
            syncCoordinator_->cancelChecksums();
        closeSyncProgress(syncProgress_);
        return;
    }
    // The dialog is modal, but the connection can still close while it is
    // open; its plan must not wait to run on the next connection.
    if (!rightIsRemote_ || !remoteOps_ || !remoteOps_->hasRequestedSession() ||
        transferMgr_->sessionIdentity() != sessionKey) {
        UiAlerts::warning(this, tr("Compare folders"),
                          tr("The connection closed while the comparison was "
                             "open, so nothing was queued. Compare the folders "
                             "again once connected."));
        return;
    }

    const SyncExecutionPlan plan = dialog.executionPlan();
    qsizetype taskCount = 0;
    const quint64 batchId = syncCoordinator_->enqueuePlan(
        plan, prepared.localRoot, prepared.remoteRoot, sessionKey, &taskCount);
    if (batchId == 0 || taskCount == 0) {
        statusBar()->showMessage(
            tr("No synchronization operations were selected"), 4000);
        return;
    }
    statusBar()->showMessage(tr("Queued %n synchronization operations", nullptr,
                                pluralCount(taskCount)),
                             6000);
    maybeShowTransferQueue();
}

void MainWindow::connectChecksumFlow(
    SyncDialog &dialog, const QString &localRoot, const QString &remoteRoot,
    QVector<SyncSnapshotEntry> &localSnapshot,
    QVector<SyncSnapshotEntry> &remoteSnapshot) {
    connect(&dialog, &SyncDialog::checksumRequested, &dialog,
            [this, &dialog, localRoot,
             remoteRoot](const QStringList &relativePaths) {
                if (!syncCoordinator_ ||
                    syncCoordinator_->isCalculatingChecksums()) {
                    return;
                }
                dialog.setChecksumBusy(true);
                auto *progress = new QProgressDialog(
                    tr("Calculating SHA-256 checksums…"), tr("Cancel"), 0,
                    std::max(1, static_cast<int>(std::min<qsizetype>(
                                    relativePaths.size() * 2,
                                    std::numeric_limits<int>::max()))),
                    &dialog);
                UiAlerts::showLabelAsText(*progress);
                progress->setWindowTitle(tr("Compare checksums"));
                progress->setWindowModality(Qt::WindowModal);
                progress->setMinimumDuration(0);
                progress->setAutoClose(false);
                syncProgress_ = progress;
                connect(progress, &QProgressDialog::canceled, syncCoordinator_,
                        &SyncCoordinator::cancelChecksums);
                progress->show();
                syncCoordinator_->startChecksums(localRoot, remoteRoot,
                                                 relativePaths);
            });

    connect(
        syncCoordinator_, &SyncCoordinator::checksumProgressChanged, &dialog,
        [this](qsizetype completed, qsizetype total, const QString &path,
               quint64 processedBytes, quint64 totalBytes) {
            if (!syncProgress_)
                return;
            syncProgress_->setMaximum(
                std::max(1, static_cast<int>(std::min<qsizetype>(
                                total, std::numeric_limits<int>::max()))));
            syncProgress_->setValue(static_cast<int>(std::min<qsizetype>(
                completed, std::numeric_limits<int>::max())));
            QString byteProgress;
            if (processedBytes > 0 || totalBytes > 0) {
                byteProgress =
                    totalBytes > 0
                        ? tr("%1 of %2")
                              .arg(QLocale().formattedDataSize(
                                       displayableByteCount(processedBytes)),
                                   QLocale().formattedDataSize(
                                       displayableByteCount(totalBytes)))
                        : QLocale().formattedDataSize(
                              displayableByteCount(processedBytes));
            }
            syncProgress_->setLabelText(
                tr("Calculating SHA-256 checksums…\n"
                   "%1 of %2 completed\n%3\n%4")
                    .arg(QLocale().toString(static_cast<qlonglong>(completed)),
                         QLocale().toString(static_cast<qlonglong>(total)),
                         path, byteProgress));
        });

    connect(syncCoordinator_, &SyncCoordinator::checksumReady, &dialog,
            [this, &dialog, &localSnapshot,
             &remoteSnapshot](const SyncChecksumResult &result) {
                closeSyncProgress(syncProgress_);
                SyncCoordinator::applyChecksums(result, localSnapshot,
                                                remoteSnapshot);
                dialog.setSnapshots(localSnapshot, remoteSnapshot);
                dialog.setChecksumBusy(false);
                if (!result.failures.isEmpty()) {
                    UiAlerts::warning(
                        &dialog, tr("Partial checksum comparison"),
                        tr("Some checksums could not be calculated:\n"
                           "%1")
                            .arg(result.failures.join(QLatin1Char('\n'))));
                }
            });
    connect(syncCoordinator_, &SyncCoordinator::checksumFailed, &dialog,
            [this, &dialog](const QString &message) {
                closeSyncProgress(syncProgress_);
                dialog.setChecksumBusy(false);
                UiAlerts::warning(&dialog, tr("Compare checksums"), message);
            });
    connect(syncCoordinator_, &SyncCoordinator::checksumCanceled, &dialog,
            [this, &dialog] {
                closeSyncProgress(syncProgress_);
                dialog.setChecksumBusy(false);
                statusBar()->showMessage(tr("Checksum comparison canceled"),
                                         4000);
            });
}

void MainWindow::showSyncDialog() {
    if (!rightIsRemote_ || !rightRemoteModel_ || !remoteOps_ ||
        !remoteOps_->hasRequestedSession()) {
        UiAlerts::warning(this, tr("Compare folders"),
                          tr("Connect to a browsable remote server first."));
        return;
    }
    if (!syncCoordinator_)
        initializeSyncCoordinator();
    if (!syncCoordinator_)
        return;
    if (syncCoordinator_->isPreparing()) {
        if (syncProgress_) {
            syncProgress_->show();
            syncProgress_->raise();
            syncProgress_->activateWindow();
        }
        return;
    }

    makeComparisonProgress(tr("Preparing folder comparison…"));
    syncCoordinator_->start(leftPath_->path(), rightRemoteModel_->rootPath());
}
