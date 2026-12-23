#include "logic/transfers/TransferUiController.hpp"

#include "logic/navigation/RemotePath.hpp"

#include <QCoreApplication>
#include <QFileInfo>

namespace openscpui {

void TransferUiController::initialize(const QVector<TransferTask> &snapshot) {
    reset();
    completedTaskIds_.reserve(snapshot.size());
    for (const TransferTask &task : snapshot) {
        if (task.status == TransferTask::Status::Done)
            completedTaskIds_.insert(task.taskId);
    }
}

TransferUiUpdate TransferUiController::observe(
    const QVector<TransferTask> &upserts, const QVector<quint64> &removedIds,
    bool remotePanelActive, const QString &remoteRoot,
    const std::function<bool(const QString &name)> &isListed) {
    TransferUiUpdate update;
    for (const quint64 taskId : removedIds) {
        completedTaskIds_.remove(taskId);
        downloadsToOpen_.remove(taskId);
        runningTaskIds_.remove(taskId);
    }

    int completedTransfers = 0;
    QString firstCompletionMessage;

    for (const TransferTask &task : upserts) {
        if (task.status == TransferTask::Status::Running ||
            task.status == TransferTask::Status::RetryWaiting)
            runningTaskIds_.insert(task.taskId);
        else
            runningTaskIds_.remove(task.taskId);

        if (downloadsToOpen_.contains(task.taskId) &&
            isTerminalTransferStatus(task.status)) {
            if (task.status == TransferTask::Status::Done &&
                !update.completedDownloadPathsToOpen.contains(task.dst)) {
                update.completedDownloadPathsToOpen.push_back(task.dst);
            }
            downloadsToOpen_.remove(task.taskId);
        }

        if (task.status != TransferTask::Status::Done ||
            completedTaskIds_.contains(task.taskId))
            continue;
        completedTaskIds_.insert(task.taskId);

        const bool upload = task.type == TransferTask::Type::Upload;
        const bool addsRemoteEntry =
            upload || task.type == TransferTask::Type::CreateRemoteDirectory;
        const bool deletesRemoteEntry =
            task.type == TransferTask::Type::DeleteRemoteFile ||
            task.type == TransferTask::Type::DeleteRemoteDirectory;
        if (remotePanelActive && (addsRemoteEntry || deletesRemoteEntry)) {
            const QString below = pathBelowRemoteRoot(task.dst, remoteRoot);
            const qsizetype slash = below.indexOf(QLatin1Char('/'));
            const bool listed = isListed && isListed(below.left(slash));
            if (upload && !below.isEmpty() && slash < 0) {
                update.uploadsInRemoteRoot.push_back(
                    ::normalizeRemotePath(task.dst));
            } else if ((addsRemoteEntry && !below.isEmpty() && !listed) ||
                       (deletesRemoteEntry && slash < 0 && listed)) {
                update.scheduleRemoteRefresh = true;
            }
        }

        // Folders and deletions belong to a copy or a synchronization, whose
        // files say how far it is.
        if (!upload && task.type != TransferTask::Type::Download)
            continue;
        ++completedTransfers;
        if (completedTransfers != 1)
            continue;

        const QString path = upload ? task.src : task.dst;
        QString name = QFileInfo(path).fileName();
        if (name.isEmpty())
            name = path;
        firstCompletionMessage =
            upload ? QCoreApplication::translate("MainWindow",
                                                 "Upload completed: %1")
                         .arg(name)
                   : QCoreApplication::translate("MainWindow",
                                                 "Download completed: %1")
                         .arg(name);
    }

    if (completedTransfers == 1) {
        update.completionMessage = firstCompletionMessage;
    } else if (completedTransfers > 1) {
        update.completionMessage =
            QCoreApplication::translate("MainWindow", "%1 transfers completed")
                .arg(completedTransfers);
    }
    return update;
}

void TransferUiController::openDownloadWhenCompleted(quint64 taskId) {
    if (taskId != 0)
        downloadsToOpen_.insert(taskId);
}

void TransferUiController::reset() {
    completedTaskIds_.clear();
    downloadsToOpen_.clear();
    runningTaskIds_.clear();
}

QString TransferUiController::pathBelowRemoteRoot(const QString &candidatePath,
                                                  const QString &rootPath) {
    const QString candidate = ::normalizeRemotePath(candidatePath);
    const QString root = ::normalizeRemotePath(rootPath);
    const QString prefix =
        root == QStringLiteral("/") ? root : root + QStringLiteral("/");
    if (!candidate.startsWith(prefix))
        return {};
    return candidate.mid(prefix.size());
}

} // namespace openscpui
