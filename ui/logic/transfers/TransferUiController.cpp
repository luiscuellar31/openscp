#include "logic/transfers/TransferUiController.hpp"

#include "logic/navigation/RemotePath.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

namespace openscpui {
namespace {

using Status = TransferTask::Status;
using Type = TransferTask::Type;

QString entryName(const TransferTask &task) {
    const QString &path = task.type == Type::Upload ? task.src : task.dst;
    const QString name = QFileInfo(path).fileName();
    return name.isEmpty() ? path : name;
}

// A move is done once its copy is, even if its original is still there.
bool isDone(const TransferTask &task) {
    return task.status == Status::Done ||
           (task.status == Status::Warning &&
            task.phase == TransferPhase::DeleteSource);
}

QString doneText(const TransferTask &task) {
    const QString name = entryName(task);
    switch (task.type) {
    case Type::Upload:
        return QCoreApplication::translate("MainWindow", "Uploaded %1")
            .arg(name);
    case Type::Download:
        return QCoreApplication::translate("MainWindow", "Downloaded %1")
            .arg(name);
    case Type::CreateLocalDirectory:
    case Type::CreateRemoteDirectory:
        return QCoreApplication::translate("MainWindow",
                                           "Created the folder %1")
            .arg(name);
    default:
        return QCoreApplication::translate("MainWindow", "Deleted %1")
            .arg(name);
    }
}

QString failedText(const TransferTask &task) {
    const QString name = entryName(task);
    switch (task.type) {
    case Type::Upload:
        return QCoreApplication::translate("MainWindow", "Could not upload %1")
            .arg(name);
    case Type::Download:
        return QCoreApplication::translate("MainWindow",
                                           "Could not download %1")
            .arg(name);
    case Type::CreateLocalDirectory:
    case Type::CreateRemoteDirectory:
        return QCoreApplication::translate("MainWindow",
                                           "Could not create the folder %1")
            .arg(name);
    default:
        return QCoreApplication::translate("MainWindow", "Could not delete %1")
            .arg(name);
    }
}

// For a text that does not say which one it is about. Nothing if the one that
// is known is being tried again.
QString reasonOf(const TransferTask &task) {
    return task.taskId == 0
               ? QString()
               : QStringLiteral("%1: %2").arg(entryName(task), task.error);
}

} // namespace

void TransferUiController::initialize(const QVector<TransferTask> &snapshot) {
    *this = {};
    finishedTaskIds_.reserve(snapshot.size());
    for (const TransferTask &task : snapshot) {
        if (isTerminalTransferStatus(task.status))
            finishedTaskIds_.insert(task.taskId);
    }
}

TransferUiUpdate TransferUiController::observe(
    const QVector<TransferTask> &upserts, const QVector<quint64> &removedIds,
    bool remotePanelActive, const QString &remoteRoot,
    const std::function<bool(const QString &name)> &isListed) {
    TransferUiUpdate update;
    for (const quint64 taskId : removedIds) {
        finishedTaskIds_.remove(taskId);
        downloadsToOpen_.remove(taskId);
        runningTaskIds_.remove(taskId);
    }

    bool ended = false;
    for (const TransferTask &task : upserts) {
        if (task.status == Status::Running ||
            task.status == Status::RetryWaiting)
            runningTaskIds_.insert(task.taskId);
        else
            runningTaskIds_.remove(task.taskId);

        if (downloadsToOpen_.contains(task.taskId) &&
            isTerminalTransferStatus(task.status)) {
            if (task.status == Status::Done &&
                !update.completedDownloadPathsToOpen.contains(task.dst)) {
                update.completedDownloadPathsToOpen.push_back(task.dst);
            }
            downloadsToOpen_.remove(task.taskId);
        }

        if (!isTerminalTransferStatus(task.status)) {
            if (finishedTaskIds_.remove(task.taskId))
                takeFromTally(task);
            continue;
        }
        if (finishedTaskIds_.contains(task.taskId))
            continue;
        finishedTaskIds_.insert(task.taskId);
        addToTally(task);
        ended = true;
        if (task.status != Status::Done)
            continue;

        const bool upload = task.type == Type::Upload;
        const bool addsRemoteEntry =
            upload || task.type == Type::CreateRemoteDirectory;
        const bool deletesRemoteEntry =
            task.type == Type::DeleteRemoteFile ||
            task.type == Type::DeleteRemoteDirectory;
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
    }
    if (ended)
        update.report = describeReport();
    return update;
}

void TransferUiController::openDownloadWhenCompleted(quint64 taskId) {
    if (taskId != 0)
        downloadsToOpen_.insert(taskId);
}

void TransferUiController::endReport(const QSet<quint64> &unfinishedBatches) {
    startNewReport();
    tallies_.removeIf([&](const auto &batch) {
        return !unfinishedBatches.contains(batch.key());
    });
}

void TransferUiController::reset() {
    downloadsToOpen_.clear();
    runningTaskIds_.clear();
    startNewReport();
}

void TransferUiController::Tally::add(const Tally &other) {
    // A file says more than the folders made for it.
    if (other.uploaded + other.downloaded > 0 ||
        (uploaded + downloaded == 0 && other.changed > 0))
        done = other.done;
    if (failure.taskId == 0)
        failure = other.failure;
    if (doubt.taskId == 0)
        doubt = other.doubt;
    uploaded += other.uploaded;
    downloaded += other.downloaded;
    changed += other.changed;
    failed += other.failed;
    toCheck += other.toCheck;
    canceled += other.canceled;
    skipped += other.skipped;
}

void TransferUiController::Tally::count(Ending ending, Type type, int by) {
    if (ending == Ending::Failed)
        failed += by;
    if (ending == Ending::Canceled)
        canceled += by;
    if (ending == Ending::Skipped)
        skipped += by;
    if (ending == Ending::ToCheck || ending == Ending::DoneToCheck)
        toCheck += by;
    if (ending != Ending::Done && ending != Ending::DoneToCheck)
        return;
    if (type == Type::Upload)
        uploaded += by;
    else if (type == Type::Download)
        downloaded += by;
    else
        changed += by;
}

TransferUiController::Ending
TransferUiController::endingOf(const TransferTask &task) {
    switch (task.status) {
    case Status::Done:
        return Ending::Done;
    case Status::Warning:
        return isDone(task) ? Ending::DoneToCheck : Ending::ToCheck;
    case Status::Canceled:
        return Ending::Canceled;
    case Status::Skipped:
        return skippedAfterFailure(task) ? Ending::Failed : Ending::Skipped;
    default:
        return Ending::Failed;
    }
}

void TransferUiController::addToTally(const TransferTask &task) {
    if (!reportedBatches_.contains(task.batchId))
        reportedBatches_.push_back(task.batchId);
    Tally &tally = tallies_[task.batchId];
    const Ending ending = endingOf(task);
    // A file says more than the folders made for it.
    if (isDone(task) &&
        (task.type == Type::Upload || task.type == Type::Download ||
         tally.uploaded + tally.downloaded == 0))
        tally.done = task;
    if (ending == Ending::Failed && tally.failure.taskId == 0)
        tally.failure = task;
    if (task.status == Status::Warning && tally.doubt.taskId == 0)
        tally.doubt = task;
    if (ending != Ending::Done)
        tally.endings.insert(task.taskId, ending);
    tally.count(ending, task.type, 1);
}

// What was told of one that is tried again no longer holds.
void TransferUiController::takeFromTally(const TransferTask &task) {
    const auto tally = tallies_.find(task.batchId);
    if (tally == tallies_.end() || !tally->endings.contains(task.taskId))
        return;
    tally->count(tally->endings.take(task.taskId), task.type, -1);
    for (TransferTask *named : {&tally->done, &tally->failure, &tally->doubt}) {
        if (named->taskId == task.taskId)
            *named = {};
    }
}

ActionReport TransferUiController::describeReport() const {
    Tally total;
    for (const quint64 batchId : reportedBatches_)
        total.add(tallies_.value(batchId));
    ActionReport report;
    QString &text = report.text;
    const int files = total.uploaded + total.downloaded;
    if (total.done.taskId != 0 &&
        (files == 1 || (files == 0 && total.changed == 1))) {
        text = doneText(total.done);
        report.detail = total.done.type == Type::Download
                            ? QDir::toNativeSeparators(total.done.dst)
                            : total.done.dst;
    } else if (files == 0 && total.changed > 0) {
        text = QCoreApplication::translate("MainWindow", "Made %n changes",
                                           nullptr, total.changed);
    } else if (files == 0) {
        report.result = ActionResult::Canceled;
    } else if (total.downloaded == 0) {
        text = QCoreApplication::translate("MainWindow", "Uploaded %n files",
                                           nullptr, files);
    } else if (total.uploaded == 0) {
        text = QCoreApplication::translate("MainWindow", "Downloaded %n files",
                                           nullptr, files);
    } else {
        text = QCoreApplication::translate("MainWindow", "Transferred %n files",
                                           nullptr, files);
    }

    if (total.failed > 0) {
        report.result = ActionResult::Failed;
        report.detail = total.failure.error;
        if (text.isEmpty() && total.failed == 1 && total.failure.taskId != 0) {
            text = failedText(total.failure);
        } else {
            text =
                text.isEmpty()
                    ? QCoreApplication::translate("MainWindow",
                                                  "%n transfers failed",
                                                  nullptr, total.failed)
                    : QCoreApplication::translate("MainWindow", "%1, %n failed",
                                                  nullptr, total.failed)
                          .arg(text);
            report.detail = reasonOf(total.failure);
        }
    }
    if (total.toCheck > 0) {
        // The only file that was copied can be the one to check.
        const bool named =
            total.failed == 0 && total.toCheck == 1 &&
            total.doubt.taskId != 0 &&
            (text.isEmpty() ||
             (files == 1 && total.done.taskId == total.doubt.taskId));
        if (total.failed == 0) {
            report.result = ActionResult::Warning;
            report.detail = named ? total.doubt.error : reasonOf(total.doubt);
        }
        if (!named)
            text = text.isEmpty()
                       ? QCoreApplication::translate("MainWindow",
                                                     "%n transfers to check",
                                                     nullptr, total.toCheck)
                       : QCoreApplication::translate("MainWindow",
                                                     "%1, %n to check", nullptr,
                                                     total.toCheck)
                             .arg(text);
        else if (text.isEmpty())
            text = QCoreApplication::translate("MainWindow", "Check %1")
                       .arg(entryName(total.doubt));
    }
    if (total.canceled > 0)
        text =
            text.isEmpty()
                ? QCoreApplication::translate("MainWindow",
                                              "%n transfers canceled", nullptr,
                                              total.canceled)
                : QCoreApplication::translate("MainWindow", "%1, %n canceled",
                                              nullptr, total.canceled)
                      .arg(text);
    if (total.skipped > 0)
        text =
            text.isEmpty()
                ? QCoreApplication::translate("MainWindow", "Skipped %n items",
                                              nullptr, total.skipped)
                : QCoreApplication::translate("MainWindow", "%1, %n skipped",
                                              nullptr, total.skipped)
                      .arg(text);
    return report;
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
