#include "logic/remote/RemoteActionController.hpp"

#include "logic/common/MainWindowSharedUtils.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/navigation/RemotePath.hpp"
#include "logic/remote/RemoteOperationController.hpp"

#include <QCoreApplication>
#include <QFileInfo>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QSet>
#include <QStatusBar>

#include <memory>
#include <utility>

namespace openscpui {

RemoteActionController::RemoteActionController(QObject *parent)
    : QObject(parent) {
}

void RemoteActionController::setContext(Context context) {
    context_ = std::move(context);
}

bool RemoteActionController::isReady() const {
    return context_.operations && context_.operations->hasRequestedSession() &&
           (!context_.isSessionActive || context_.isSessionActive());
}

void RemoteActionController::showStatus(const QString &message,
                                        int timeoutMs) const {
    if (context_.statusBar)
        context_.statusBar->showMessage(message, timeoutMs);
}

void RemoteActionController::reportRemoteActivity() const {
    if (context_.remoteActivitySucceeded)
        context_.remoteActivitySucceeded();
}

void RemoteActionController::refresh(const QString &path) const {
    if (context_.refreshPath)
        context_.refreshPath(path);
}

void RemoteActionController::reportEnd(const ActionReport &report) const {
    if (context_.actionEnded)
        context_.actionEnded(report);
}

std::shared_ptr<quint64> RemoteActionController::watchMutation(
    const QString &basePath, const QString &failureMessage,
    const QString &failure, const QString &success) {
    if (!isReady())
        return {};

    auto jobId = std::make_shared<quint64>(0);
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = connect(
        context_.operations, &RemoteOperationController::mutationCompleted,
        this,
        [this, jobId, connection, basePath, failureMessage, failure,
         success](const RemoteOperationController::MutationResult &result) {
            if (result.result.job.id != *jobId)
                return;
            QObject::disconnect(*connection);
            // The user is told once of a lost connection, by the window.
            if (!isReady())
                return;
            if (result.result.outcome !=
                RemoteOperationController::Outcome::Succeeded) {
                const QString reason = shortRemoteError(
                    result.result.error,
                    QCoreApplication::translate("MainWindow", "Remote error"));
                reportEnd({failure, ActionResult::Failed, reason});
                UiAlerts::critical(
                    context_.dialogParent,
                    QCoreApplication::translate("MainWindow", "Remote"),
                    failureMessage.arg(reason));
                return;
            }
            reportRemoteActivity();
            reportEnd({success});
            refresh(basePath);
        });
    return jobId;
}

void RemoteActionController::createDirectory(const QString &basePath,
                                             const QString &name) {
    const auto jobId = watchMutation(
        basePath,
        QCoreApplication::translate("MainWindow",
                                    "Could not create the remote folder.\n%1"),
        QCoreApplication::translate("MainWindow",
                                    "Could not create the folder %1")
            .arg(name),
        QCoreApplication::translate("MainWindow", "Created the folder %1")
            .arg(name));
    if (!jobId)
        return;

    RemoteOperationController::MkdirRequest request;
    request.path = joinRemotePath(basePath, name);
    request.mode = 0755;
    *jobId = context_.operations->submit(request);
    showStatus(
        QCoreApplication::translate("MainWindow", "Creating remote folder…"));
}

void RemoteActionController::createFile(const QString &basePath,
                                        const QString &name) {
    if (!isReady())
        return;
    const QString remotePath = joinRemotePath(basePath, name);

    const QString failure = QCoreApplication::translate(
                                "MainWindow", "Could not create the file %1")
                                .arg(name);
    auto submitCreate = [this, basePath, name, remotePath,
                         failure](bool overwrite) {
        const auto jobId = watchMutation(
            basePath,
            QCoreApplication::translate(
                "MainWindow", "Could not create the remote file.\n%1"),
            failure,
            QCoreApplication::translate("MainWindow", "Created the file %1")
                .arg(name));
        if (!jobId)
            return;
        RemoteOperationController::CreateFileRequest request;
        request.path = remotePath;
        request.overwrite = overwrite;
        *jobId = context_.operations->submit(request);
        showStatus(
            QCoreApplication::translate("MainWindow", "Creating remote file…"));
    };

    auto statJob = std::make_shared<quint64>(0);
    auto statConnection = std::make_shared<QMetaObject::Connection>();
    *statConnection = connect(
        context_.operations, &RemoteOperationController::statCompleted, this,
        [this, statJob, statConnection, submitCreate, remotePath,
         failure](const RemoteOperationController::StatResult &result) {
            if (result.result.job.id != *statJob)
                return;
            QObject::disconnect(*statConnection);
            if (!isReady())
                return;
            showStatus({});
            if (result.result.outcome !=
                RemoteOperationController::Outcome::Succeeded) {
                const QString reason = shortRemoteError(
                    result.result.error,
                    QCoreApplication::translate("MainWindow", "Remote error"));
                reportEnd({failure, ActionResult::Failed, reason});
                UiAlerts::critical(
                    context_.dialogParent,
                    QCoreApplication::translate("MainWindow", "Remote"),
                    QCoreApplication::translate(
                        "MainWindow",
                        "Could not check whether the remote file already "
                        "exists.\n%1")
                        .arg(reason));
                return;
            }
            reportRemoteActivity();
            if (result.found &&
                !UiAlerts::confirm(
                    context_.dialogParent, QMessageBox::NoIcon,
                    QCoreApplication::translate("MainWindow", "File exists"),
                    QCoreApplication::translate("MainWindow",
                                                "«%1» already exists.\n"
                                                "Overwriting it deletes its "
                                                "contents.")
                        .arg(remotePath),
                    QCoreApplication::translate("MainWindow", "Overwrite"))) {
                return;
            }
            submitCreate(result.found);
        });
    RemoteOperationController::StatRequest request;
    request.path = remotePath;
    *statJob = context_.operations->submit(request);
    showStatus(
        QCoreApplication::translate("MainWindow", "Checking remote file…"));
}

void RemoteActionController::rename(const QString &basePath,
                                    const QString &oldName,
                                    const QString &newName) {
    const auto jobId = watchMutation(
        basePath,
        QCoreApplication::translate("MainWindow",
                                    "Could not rename the remote item.\n%1"),
        QCoreApplication::translate("MainWindow", "Could not rename %1")
            .arg(oldName),
        QCoreApplication::translate("MainWindow", "Renamed %1 to %2")
            .arg(oldName, newName));
    if (!jobId)
        return;

    RemoteOperationController::RenameRequest request;
    request.from = joinRemotePath(basePath, oldName);
    request.to = joinRemotePath(basePath, newName);
    request.overwrite = false;
    *jobId = context_.operations->submit(request);
    showStatus(
        QCoreApplication::translate("MainWindow", "Renaming remote item…"));
}

void RemoteActionController::remove(const QString &basePath,
                                    const QVector<Entry> &entries) {
    if (!isReady() || entries.isEmpty())
        return;
    const QString question =
        entries.size() == 1
            ? QCoreApplication::translate(
                  "MainWindow",
                  "Permanently delete this item from the server?\n%1")
                  .arg(joinRemotePath(basePath, entries.front().name))
            : QCoreApplication::translate(
                  "MainWindow",
                  "Permanently delete %n items from this folder on the "
                  "server?\n%1",
                  nullptr, pluralCount(entries.size()))
                  .arg(basePath);
    if (!UiAlerts::confirm(
            context_.dialogParent, QMessageBox::Warning,
            QCoreApplication::translate("MainWindow", "Delete"), question,
            QCoreApplication::translate("MainWindow", "Delete"))) {
        return;
    }

    struct DeleteState {
        QSet<quint64> pending;
        int completedRequests = 0;
        bool partlyDeleted = false;
        EntryOutcome outcome;
        QString basePath;
        QPointer<QProgressDialog> progress;
        QMetaObject::Connection mutationConnection;
        QMetaObject::Connection progressConnection;
    };
    auto state = std::make_shared<DeleteState>();
    state->basePath = basePath;
    if (entries.size() == 1)
        state->outcome.name = entries.front().name;
    state->progress = new QProgressDialog(
        QCoreApplication::translate("MainWindow", "Deleting remote items…"),
        QCoreApplication::translate("MainWindow", "Cancel"), 0,
        static_cast<int>(entries.size()), context_.dialogParent);
    UiAlerts::showLabelAsText(*state->progress);
    state->progress->setWindowTitle(
        QCoreApplication::translate("MainWindow", "Delete"));
    state->progress->setWindowModality(Qt::NonModal);
    state->progress->setMinimumDuration(0);
    state->progress->setAutoClose(false);
    state->progress->show();

    state->mutationConnection = connect(
        context_.operations, &RemoteOperationController::mutationCompleted,
        this,
        [this, state](const RemoteOperationController::MutationResult &result) {
            if (!state->pending.remove(result.result.job.id))
                return;
            ++state->completedRequests;
            EntryOutcome &outcome = state->outcome;
            if (result.result.outcome ==
                RemoteOperationController::Outcome::Canceled) {
                outcome.canceled = true;
            } else if (result.result.outcome ==
                           RemoteOperationController::Outcome::Succeeded &&
                       result.failedEntries == 0) {
                ++outcome.succeeded;
            } else {
                ++outcome.failed;
                if (result.result.partial)
                    state->partlyDeleted = true;
                if (!result.result.error.isEmpty())
                    outcome.error = result.result.error;
            }
            if (state->progress)
                state->progress->setValue(state->completedRequests);
            if (!state->pending.isEmpty())
                return;

            QObject::disconnect(state->mutationConnection);
            QObject::disconnect(state->progressConnection);
            if (state->progress) {
                state->progress->hide();
                state->progress->deleteLater();
            }
            if (context_.isSessionActive && !context_.isSessionActive()) {
                return;
            }

            if (state->partlyDeleted) {
                outcome.error =
                    QCoreApplication::translate(
                        "MainWindow", "Part of the contents was already "
                                      "deleted.") +
                    QLatin1Char('\n') + outcome.error;
            }
            reportEnd(describe(EntryOperation::Delete, outcome));
            if (outcome.failed == 0 && outcome.succeeded > 0)
                reportRemoteActivity();
            refresh(state->basePath);
        });
    state->progressConnection = connect(
        context_.operations, &RemoteOperationController::jobProgress, this,
        [state](const RemoteOperationController::Progress &progress) {
            if (!state->pending.contains(progress.job.id) || !state->progress) {
                return;
            }
            state->progress->setLabelText(
                QCoreApplication::translate(
                    "MainWindow", "Deleting %1\nRemoved: %2  |  Failed: %3")
                    .arg(progress.currentPath,
                         QString::number(progress.affectedEntries),
                         QString::number(progress.failedEntries)));
        });
    connect(state->progress, &QProgressDialog::canceled, this, [this, state] {
        state->outcome.canceled = true;
        if (!context_.operations)
            return;
        const auto pending = state->pending;
        for (quint64 jobId : pending)
            context_.operations->cancel(jobId);
    });

    for (const Entry &entry : entries) {
        const quint64 jobId =
            context_.operations->submit(deleteRequest(basePath, entry));
        if (jobId != 0)
            state->pending.insert(jobId);
    }
    if (!state->pending.isEmpty())
        return;

    QObject::disconnect(state->mutationConnection);
    QObject::disconnect(state->progressConnection);
    state->progress->deleteLater();
    UiAlerts::warning(context_.dialogParent,
                      QCoreApplication::translate("MainWindow", "Remote"),
                      QCoreApplication::translate(
                          "MainWindow", "Could not start remote deletion."));
}

void RemoteActionController::changePermissions(const QString &basePath,
                                               const Entry &entry) {
    if (!isReady() || !context_.requestPermissions)
        return;
    const QString path = joinRemotePath(basePath, entry.name);

    auto statJob = std::make_shared<quint64>(0);
    auto statConnection = std::make_shared<QMetaObject::Connection>();
    *statConnection = connect(
        context_.operations, &RemoteOperationController::statCompleted, this,
        [this, statJob, statConnection, path, basePath,
         listedAsFolder = entry.isDirectory](
            const RemoteOperationController::StatResult &result) {
            if (result.result.job.id != *statJob)
                return;
            QObject::disconnect(*statConnection);
            if (!isReady())
                return;
            showStatus({});
            if (result.result.outcome !=
                    RemoteOperationController::Outcome::Succeeded ||
                !result.found) {
                UiAlerts::warning(
                    context_.dialogParent,
                    QCoreApplication::translate("MainWindow", "Permissions"),
                    QCoreApplication::translate(
                        "MainWindow", "Could not read permissions.\n%1")
                        .arg(shortRemoteError(
                            result.result.error,
                            QCoreApplication::translate(
                                "MainWindow",
                                "Error reading remote information."))));
                return;
            }

            // The stat follows a link, and what is behind one is not below
            // this folder: it could be the whole server.
            const bool isFolder = listedAsFolder && result.info.is_dir;
            const auto selection = context_.requestPermissions(
                path, result.info.mode & 0777u, isFolder);
            if (!selection)
                return;
            const std::uint32_t newMode =
                (result.info.mode & ~0777u) | (selection->mode & 0777u);
            const bool recursive = selection->recursive && isFolder;

            QPointer<QProgressDialog> progress;
            if (recursive) {
                progress = new QProgressDialog(
                    QCoreApplication::translate("MainWindow",
                                                "Changing remote permissions…"),
                    QCoreApplication::translate("MainWindow", "Cancel"), 0, 0,
                    context_.dialogParent);
                UiAlerts::showLabelAsText(*progress);
                progress->setWindowTitle(
                    QCoreApplication::translate("MainWindow", "Permissions"));
                progress->setWindowModality(Qt::NonModal);
                progress->setMinimumDuration(0);
                progress->setAutoClose(false);
                progress->show();
            }

            auto chmodJob = std::make_shared<quint64>(0);
            auto mutationConnection =
                std::make_shared<QMetaObject::Connection>();
            auto progressConnection =
                std::make_shared<QMetaObject::Connection>();
            *progressConnection = connect(
                context_.operations, &RemoteOperationController::jobProgress,
                this,
                [chmodJob,
                 progress](const RemoteOperationController::Progress &update) {
                    if (update.job.id != *chmodJob || !progress)
                        return;
                    progress->setLabelText(
                        QCoreApplication::translate(
                            "MainWindow",
                            "Changing permissions for %1\nUpdated: %2  |  "
                            "Failed: %3")
                            .arg(update.currentPath,
                                 QString::number(update.affectedEntries),
                                 QString::number(update.failedEntries)));
                });
            *mutationConnection = connect(
                context_.operations,
                &RemoteOperationController::mutationCompleted, this,
                [this, chmodJob, mutationConnection, progressConnection,
                 progress, path, basePath](
                    const RemoteOperationController::MutationResult &mutation) {
                    if (mutation.result.job.id != *chmodJob)
                        return;
                    QObject::disconnect(*mutationConnection);
                    QObject::disconnect(*progressConnection);
                    if (progress) {
                        progress->hide();
                        progress->deleteLater();
                    }
                    if (!isReady())
                        return;
                    if (mutation.result.outcome ==
                        RemoteOperationController::Outcome::Canceled) {
                        reportEnd(
                            {QCoreApplication::translate(
                                 "MainWindow", "Canceled before finishing"),
                             ActionResult::Canceled});
                        refresh(basePath);
                        return;
                    }
                    QString item = QFileInfo(path).fileName();
                    if (item.isEmpty())
                        item = path;
                    if (mutation.result.outcome !=
                        RemoteOperationController::Outcome::Succeeded) {
                        const QString reason = shortRemoteError(
                            mutation.result.error,
                            QCoreApplication::translate(
                                "MainWindow", "Error applying changes."));
                        reportEnd({QCoreApplication::translate(
                                       "MainWindow", "Could not change the "
                                                     "permissions of %1")
                                       .arg(item),
                                   ActionResult::Failed, reason});
                        UiAlerts::critical(
                            context_.dialogParent,
                            QCoreApplication::translate("MainWindow",
                                                        "Permissions"),
                            QCoreApplication::translate(
                                "MainWindow", "Could not apply permissions to "
                                              "\"%1\".\n%2")
                                .arg(item, reason));
                        return;
                    }
                    reportRemoteActivity();
                    reportEnd(
                        {QCoreApplication::translate(
                             "MainWindow", "Changed the permissions of %1")
                             .arg(item)});
                    refresh(basePath);
                });

            RemoteOperationController::ChmodRequest request;
            request.path = path;
            request.mode = newMode;
            request.recursive = recursive;
            request.traversal.includeHidden = true;
            request.traversal.skipSymlinks = true;
            request.traversal.maxDepth = 32;
            request.traversal.batchSize = 250;
            *chmodJob = context_.operations->submit(request);
            if (progress) {
                connect(progress, &QProgressDialog::canceled, this,
                        [this, chmodJob] {
                            if (context_.operations && *chmodJob != 0)
                                context_.operations->cancel(*chmodJob);
                        });
            }
        });

    RemoteOperationController::StatRequest request;
    request.path = path;
    *statJob = context_.operations->submit(request);
    showStatus(QCoreApplication::translate("MainWindow",
                                           "Reading remote permissions…"));
}

RemoteActionController::Availability RemoteActionController::availability(
    const openscp::ProtocolCapabilities &capabilities, bool sessionActive) {
    Availability result;
    if (!sessionActive)
        return result;
    result.canUpload = capabilities.can_upload;
    result.canCreateDirectory = capabilities.can_mkdir;
    result.canCreateFile = capabilities.can_upload;
    result.canRename = capabilities.can_rename;
    result.canDelete = capabilities.can_delete;
    result.canMoveToLocal =
        capabilities.can_download && capabilities.can_delete;
    result.canMutate = result.canUpload || result.canCreateDirectory ||
                       result.canDelete || result.canRename;
    return result;
}

openscp::remote_operation::DeleteRequest
RemoteActionController::deleteRequest(const QString &basePath,
                                      const Entry &entry) {
    RemoteOperationController::DeleteRequest request;
    request.path = joinRemotePath(basePath, entry.name);
    request.kind = entry.isDirectory
                       ? RemoteOperationController::DeleteKind::Directory
                       : RemoteOperationController::DeleteKind::File;
    request.recursive = entry.isDirectory;
    request.traversal.includeHidden = true;
    // Links inside the folder are deleted themselves and never followed, as
    // rm -r does; skipping them would leave the folder impossible to remove.
    request.traversal.skipSymlinks = false;
    request.traversal.maxDepth = 32;
    request.traversal.batchSize = 250;
    return request;
}

} // namespace openscpui
