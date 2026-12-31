// Persistent transfer queue with a fixed worker pool and per-slot connections.
#include "logic/transfers/TransferManager.hpp"

#include "logic/common/MainWindowSharedUtils.hpp"
#include "logic/common/TimeUtils.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/navigation/RemotePath.hpp"
#include "logic/transfers/MarkOfTheWeb.hpp"
#include "openscp/RemoteClient.hpp"
#include "openscp/SafeLocalFile.hpp"

#include <QAbstractButton>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <array>
#include <functional>
#include <thread>
#include <tuple>
#include <utility>

Q_LOGGING_CATEGORY(ocXfer, "openscp.transfer")

namespace {

using Status = TransferTask::Status;
using Policy = TransferConflictPolicy;
using Clock = std::chrono::steady_clock;

std::string localReservationKey(const QString &path) {
    // Conservatively serialize case/Unicode aliases even on case-sensitive
    // volumes. This also works for names that do not exist yet, without disk
    // probes while holding the queue mutex. It does not change the actual path.
    const QString local = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    return (QStringLiteral("local:") +
            local.normalized(QString::NormalizationForm_D).toCaseFolded())
        .toStdString();
}

bool canRetry(const TransferTask &task) {
    return task.status == Status::Error || task.status == Status::Canceled ||
           task.status == Status::Warning || skippedAfterFailure(task);
}

// A transfer that already wrote part of its destination, which its next run
// continues; the precheck drops the resume where the backend cannot.
bool keepsPartialData(const TransferTask &task) {
    return task.phase == TransferPhase::Transfer && task.bytesDone > 0 &&
           (task.type == TransferTask::Type::Download ||
            task.type == TransferTask::Type::Upload);
}

ConflictFile conflictFile(const QFileInfo &local) {
    if (!local.exists())
        return {};
    return {static_cast<quint64>(local.size()),
            local.lastModified().toSecsSinceEpoch()};
}

ConflictFile conflictFile(const openscp::FileInfo &remote) {
    ConflictFile file;
    if (remote.has_size)
        file.size = remote.size;
    if (remote.mtime)
        file.mtime = static_cast<qint64>(remote.mtime);
    return file;
}

const char *statusName(Status status) {
    switch (status) {
    case Status::Queued:
        return "Queued";
    case Status::Running:
        return "Running";
    case Status::Paused:
        return "Paused";
    case Status::Done:
        return "Done";
    case Status::Error:
        return "Error";
    case Status::Canceled:
        return "Canceled";
    case Status::WaitingForConnection:
        return "WaitingForConnection";
    case Status::RetryWaiting:
        return "RetryWaiting";
    case Status::Skipped:
        return "Skipped";
    case Status::Warning:
        return "Warning";
    }
    return "Unknown";
}

QString errorForUi(const std::string &rawError,
                   const openscp::RemoteError &error,
                   const TransferTask &task) {
    const QString message = QString::fromStdString(rawError).trimmed();
    const QString lower = message.toLower();
    if (lower.contains("untrusted symbolic link")) {
        return QCoreApplication::translate(
            "TransferManager",
            "The path on this computer goes through a symbolic link. Choose "
            "the real folder and try again.");
    }
    if (lower.contains("checksum mismatch")) {
        return QCoreApplication::translate(
            "TransferManager", "The copy is not the same as the original, so "
                               "the transfer was stopped. Try it again.");
    }
    if (lower.contains("prefix does not match")) {
        return QCoreApplication::translate(
            "TransferManager",
            "What was already copied is not the same as the original, so the "
            "transfer was stopped. Try it again to start over.");
    }
    if (lower.contains("could not verify final integrity") ||
        lower.contains("could not validate resume integrity")) {
        return QCoreApplication::translate(
                   "TransferManager", "This site always checks the copies, and "
                                      "this one could not be checked.") +
               "\n" + message;
    }
    return remoteProblem(
        error, rawError,
        task.type == TransferTask::Type::Upload
            ? QCoreApplication::translate("TransferManager",
                                          "It may have no space left.")
            : QString());
}

QString numberedPath(const QString &path, int suffix) {
    const QFileInfo info(path);
    const QString directory = info.path();
    QString name = numberedFileName(info.fileName(), suffix);
    if (directory.isEmpty() || directory == QStringLiteral("."))
        return name;
    return QDir(directory).filePath(name);
}

QString numberedRemotePath(const QString &path, int suffix) {
    const qsizetype slash = path.lastIndexOf('/');
    const QString directory = slash >= 0 ? path.left(slash + 1) : QString();
    const QString filename = slash >= 0 ? path.mid(slash + 1) : path;
    return directory + numberedFileName(filename, suffix);
}

// Whether the local entry `info` names exists only under another name, as
// "Makefile" for "makefile" on a volume that ignores case, as Windows, macOS
// and exFAT volumes do: it is then another file, not the destination as
// spelled. Names that differ only in Unicode normalization count as the same
// name.
bool existsUnderAnotherName(const QFileInfo &info) {
    if (!info.exists())
        return false;
#ifdef Q_OS_LINUX
    // Linux has no call for the stored name, so it is looked for in the
    // folder. Most volumes there distinguish case, so the folder is read only
    // if the name also exists with its case swapped, as on exFAT or a network
    // share. FAT ignores the case of ASCII letters only.
    const QDir folder = info.dir();
    const QString name = info.fileName();
    QString swapped = name;
    for (QChar &letter : swapped) {
        if (letter.unicode() < 0x80)
            letter = letter.isLower() ? letter.toUpper() : letter.toLower();
    }
    const bool hasLetters = name.toLower() != name.toUpper();
    if (!hasLetters || !folder.exists(swapped))
        return false;
    const QStringList entries = folder.entryList(
        QDir::AllEntries | QDir::Hidden | QDir::System, QDir::Unsorted);
    return !entries.contains(name) &&
           entries.contains(name, Qt::CaseInsensitive);
#else
    const QString actual =
        QString::fromStdString(openscp::localfiles::localEntryName(
            info.absoluteFilePath().toStdString()));
    return !actual.isEmpty() &&
           actual.normalized(QString::NormalizationForm_C) !=
               info.fileName().normalized(QString::NormalizationForm_C);
#endif
}

// The folder of a download's destination that exists only under another
// name, as "docs" stored as "Docs": two remote folders would merge into one.
// Only folders named after the remote path are checked, so the folder the
// user chose to download into may be spelled in any case, unless it has the
// name of a remote folder in the path.
QString folderUnderAnotherName(const TransferTask &task) {
    QStringList remoteFolders = task.src.split('/', Qt::SkipEmptyParts);
    if (!remoteFolders.isEmpty())
        remoteFolders.removeLast();
    QFileInfo folder(QFileInfo(task.dst).path());
    while (!remoteFolders.isEmpty()) {
        if (folder.fileName() != remoteFolders.takeLast())
            break;
        if (existsUnderAnotherName(folder))
            return folder.fileName();
        folder = QFileInfo(folder.path());
    }
    return {};
}

// A failure of the local file system. The worker connection's last error may
// belong to an earlier task, and a transient one would retry this one.
openscp::RemoteError localFailure(const std::string &message) {
    openscp::RemoteError error;
    error.kind = openscp::RemoteErrorKind::LocalIo;
    error.message = message;
    return error;
}

} // namespace

// The single arg() call keeps a "%1" in the name from being replaced.
QString numberedFileName(const QString &filename, int suffix) {
    const qsizetype dot = filename.lastIndexOf(QLatin1Char('.'));
    const bool hasExtension = dot > 0;
    const QString base = hasExtension ? filename.left(dot) : filename;
    const QString extension = hasExtension ? filename.mid(dot) : QString();
    return QStringLiteral("%1 (%2)%3")
        .arg(base, QString::number(suffix), extension);
}

struct TransferManager::WorkerSlot {
    explicit WorkerSlot(std::size_t slotIndex) : index(slotIndex) {}

    std::size_t index = 0;
    std::jthread thread;
    std::mutex clientMutex;
    std::shared_ptr<openscp::RemoteClient> client;
    quint64 clientGeneration = 0;
    std::atomic<quint64> activeTaskId{0};
    // Signals of the task this slot runs; only its worker thread uses them.
    std::shared_ptr<const TransferTaskControls::Signals> taskSignals;
    // Session generation in which this slot could not connect while other
    // workers could; the slot stays idle for it. Guarded by mtx_.
    quint64 parkedGeneration = 0;
};

TransferManager::TransferManager(QObject *parent) : QObject(parent) {
    qRegisterMetaType<QVector<quint64>>("QVector<quint64>");

    persistenceWriter_.setWarningHandler([this](const QString &warning) {
        QMetaObject::invokeMethod(
            this, [this, warning] { emit persistenceWarning(warning); },
            Qt::QueuedConnection);
    });
    persistenceTimer_ = new QTimer(this);
    persistenceTimer_->setSingleShot(true);
    persistenceTimer_->setInterval(kPersistenceDelayMs);
    connect(persistenceTimer_, &QTimer::timeout, this,
            &TransferManager::writeQueueSnapshot);
    persistenceRetryTimer_ = new QTimer(this);
    persistenceRetryTimer_->setSingleShot(true);
    connect(persistenceRetryTimer_, &QTimer::timeout, this,
            &TransferManager::schedulePersistence);
    // A snapshot that was not saved, as when an antivirus holds the file on
    // Windows, is not the saved state: its fingerprint is forgotten and the
    // save is tried again later, in case the queue stays as it is. One retry
    // waits at a time, longer after each failure in a row, so that a queue
    // that cannot be saved, on a full or read-only volume, is not copied and
    // written every few seconds for as long as OpenSCP runs.
    persistenceWriter_.setFailureHandler([this](int failuresInARow) {
        QMetaObject::invokeMethod(
            this,
            [this, failuresInARow] {
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    lastPersistedFingerprint_.reset();
                }
                if (!persistenceRetryTimer_->isActive()) {
                    persistenceRetryTimer_->start(std::min(
                        kPersistenceRetryMs << std::min(failuresInARow - 1, 6),
                        kPersistenceMaxRetryMs));
                }
            },
            Qt::QueuedConnection);
    });
    workerSlots_.reserve(kWorkerSlots);
    for (int index = 0; index < kWorkerSlots; ++index)
        workerSlots_.push_back(std::make_unique<WorkerSlot>(index));
    for (auto &slot : workerSlots_) {
        WorkerSlot *rawSlot = slot.get();
        rawSlot->thread =
            std::jthread([this, rawSlot](std::stop_token stopToken) {
                workerLoop(rawSlot->index, stopToken);
            });
    }
}

void TransferManager::shutdown() {
    bool expected = false;
    if (!shuttingDown_.compare_exchange_strong(expected, true))
        return;
    paused_.store(true);
    {
        std::lock_guard<std::mutex> lock(mtx_);
        connectionStop_.request_stop();
    }

    // Persist a recoverable paused representation before stopping workers.
    persistNow();
    persistenceWriter_.shutdown();
    {
        std::lock_guard<std::mutex> lock(mtx_);
        for (quint64 taskId : activeTaskIds_)
            taskControls_.pause(taskId);
    }
    interruptAllActive();
    for (auto &slot : workerSlots_)
        slot->thread.request_stop();
    workCv_.notify_all();
    retryCv_.notify_all();
    idleCv_.notify_all();
    bandwidthLimiter_.wakeAll();

    // Destroying jthread joins it. Do this while every manager member used by a
    // worker is still alive.
    for (auto &slot : workerSlots_) {
        if (slot->thread.joinable())
            slot->thread.join();
        std::shared_ptr<openscp::RemoteClient> cached;
        {
            std::lock_guard<std::mutex> lock(slot->clientMutex);
            cached = std::move(slot->client);
            slot->clientGeneration = 0;
        }
        if (cached)
            cached->disconnect();
    }
}

TransferManager::~TransferManager() {
    shutdown();
    workerSlots_.clear();
}

// Session and queue configuration

void TransferManager::setSessionIdentity(const QString &sessionKey) {
    QVector<quint64> changed;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (currentSessionKey_ == sessionKey)
            return;
        currentSessionKey_ = sessionKey;
        ++sessionGeneration_;
        resetConnectionFailuresLocked();
        for (auto &taskNode : queueStore_.nodes()) {
            auto &task = *taskNode;
            // Another session's queued work waits for its connection; paused
            // work stays paused, so the user's pause survives the switch.
            if (task.status == Status::Queued && !task.sessionKey.isEmpty() &&
                task.sessionKey != currentSessionKey_) {
                setTaskStatusLocked(task, Status::WaitingForConnection);
                changed.push_back(task.taskId);
            }
        }
        wakeCurrentSessionLocked(changed);
    }
    if (!changed.isEmpty())
        publishUpdated(changed);
    workCv_.notify_all();
}

void TransferManager::wakeCurrentSessionLocked(QVector<quint64> &changed) {
    for (auto &taskNode : queueStore_.nodes()) {
        auto &task = *taskNode;
        if (task.status != Status::WaitingForConnection ||
            (!task.sessionKey.isEmpty() &&
             task.sessionKey != currentSessionKey_)) {
            continue;
        }
        // Drops the pause that clearSession used to stop it.
        taskControls_.resume(task.taskId);
        task.resumeHint = task.resumeHint || keepsPartialData(task);
        setTaskStatusLocked(task, Status::Queued);
        changed.push_back(task.taskId);
    }
}

QString TransferManager::sessionIdentity() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return currentSessionKey_;
}

void TransferManager::setDownloadOrigin(const QString &originUrl) {
    std::lock_guard<std::mutex> lock(mtx_);
    downloadOrigin_ = originUrl;
}

void TransferManager::setConnectionFactory(
    ConnectionFactory openConnection, std::string_view uploadPartialSuffix) {
    QVector<quint64> changed;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        openConnection_ = std::move(openConnection);
        connectionStop_.request_stop();
        connectionStop_ = std::stop_source();
        const QString suffix = QString::fromUtf8(
            uploadPartialSuffix.data(),
            static_cast<qsizetype>(uploadPartialSuffix.size()));
        uploadPartialSuffixes_.insert(currentSessionKey_, suffix);
        // The site may have changed protocol since they were queued.
        for (auto &taskNode : queueStore_.nodes()) {
            if (taskNode->type == TransferTask::Type::Upload &&
                taskNode->sessionKey == currentSessionKey_)
                taskNode->partialSuffix = suffix;
        }
        ++sessionGeneration_;
        resetConnectionFailuresLocked();
        // Reconnecting to the same site keeps its session key, so its waiting
        // work resumes here rather than in setSessionIdentity.
        if (openConnection_)
            wakeCurrentSessionLocked(changed);
    }
    if (!changed.isEmpty())
        publishUpdated(changed);
    workCv_.notify_all();
}

void TransferManager::resetConnectionFailuresLocked() {
    consecutiveConnectionFailures_ = 0;
    connectionSuspended_ = false;
}

void TransferManager::clearSession() {
    if (shuttingDown_.load())
        return;
    QVector<quint64> changed;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        openConnection_ = {};
        connectionStop_.request_stop();
        connectionStop_ = std::stop_source();
        ++sessionGeneration_;
        resetConnectionFailuresLocked();
        for (auto &taskNode : queueStore_.nodes()) {
            auto &task = *taskNode;
            if (task.status == Status::Running ||
                task.status == Status::RetryWaiting ||
                task.status == Status::Queued) {
                if (activeTaskIds_.count(task.taskId))
                    taskControls_.pause(task.taskId);
                setTaskStatusLocked(task, Status::WaitingForConnection);
                task.currentSpeedKBps = 0;
                task.etaSeconds = -1;
                changed.push_back(task.taskId);
            }
        }
    }
    if (!changed.isEmpty())
        publishUpdated(changed);
    interruptAllActive();
    workCv_.notify_all();
    retryCv_.notify_all();
    bandwidthLimiter_.wakeAll();

    {
        std::unique_lock<std::mutex> lock(mtx_);
        idleCv_.wait(lock, [this] {
            return activeTaskIds_.empty() || shuttingDown_.load();
        });
    }

    if (shuttingDown_.load())
        return;

    for (auto &slot : workerSlots_)
        invalidateWorkerClient(*slot);
}

void TransferManager::setMaxConcurrent(int maxConcurrent) {
    const int bounded = std::clamp(maxConcurrent, 1, kWorkerSlots);
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (maxConcurrent_.exchange(bounded) == bounded)
            return;
    }
    emit queueSettingsChanged();
    workCv_.notify_all();
}

void TransferManager::setGlobalSpeedLimitKBps(int kbps) {
    const int bounded = std::max(0, kbps);
    if (bandwidthLimiter_.limitKBps() == bounded)
        return;
    bandwidthLimiter_.setLimitKBps(bounded);
    emit queueSettingsChanged();
}

TransferTask *TransferManager::taskForIdLocked(quint64 taskId) {
    return queueStore_.find(taskId);
}

const TransferTask *TransferManager::taskForIdLocked(quint64 taskId) const {
    return queueStore_.find(taskId);
}

void TransferManager::appendTaskLocked(TransferTask task) {
    if (dependencyFailedLocked(task)) {
        skipForFailedDependencyLocked(task,
                                      QDateTime::currentMSecsSinceEpoch());
    }
    const quint64 taskId = task.taskId;
    queueStore_.append(std::move(task));
    adjustBatchWorkLocked(*taskForIdLocked(taskId), true);
    adjustDependencyIndexesLocked(*taskForIdLocked(taskId), true);
    adjustLocalPathUsersLocked(*taskForIdLocked(taskId), true);
}

quint64 TransferManager::enqueueRequest(TransferRequest request) {
    return enqueueTasks({std::move(request)}).front();
}

QVector<quint64>
TransferManager::enqueueTasks(const QVector<TransferRequest> &requests) {
    QVector<quint64> ids;
    if (requests.isEmpty())
        return ids;
    ids.reserve(requests.size());
    {
        std::lock_guard<std::mutex> lock(mtx_);
        const qint64 queuedAt = QDateTime::currentMSecsSinceEpoch();
        quint64 sharedBatchId = 0;
        queueStore_.nodes().reserve(queueStore_.nodes().size() +
                                    static_cast<std::size_t>(requests.size()));
        for (const TransferRequest &request : requests) {
            const TransferBatchOptions &options = request.options;
            TransferTask task{};
            task.type = request.type;
            task.operation = TransferOperation::Copy;
            task.conflictPolicy = Policy::Skip;
            switch (request.type) {
            case TransferTask::Type::Upload:
            case TransferTask::Type::Download:
                task.src = request.source;
                task.dst = request.destination;
                task.operation = options.operation;
                task.conflictPolicy = options.conflictPolicy;
                task.postAction = options.operation == TransferOperation::Move
                                      ? TransferPostAction::DeleteSource
                                      : TransferPostAction::None;
                break;
            case TransferTask::Type::CreateLocalDirectory:
            case TransferTask::Type::CreateRemoteDirectory:
                task.dst = request.destination;
                break;
            case TransferTask::Type::DeleteLocalFile:
            case TransferTask::Type::DeleteLocalDirectory:
            case TransferTask::Type::DeleteRemoteFile:
            case TransferTask::Type::DeleteRemoteDirectory:
                task.src = request.source.isEmpty() ? request.destination
                                                    : request.source;
                task.dst = request.destination;
                break;
            }

            task.taskId = nextId_++;
            if (options.batchId != 0) {
                task.batchId = normalizedBatchIdLocked(options.batchId);
            } else {
                if (sharedBatchId == 0)
                    sharedBatchId = normalizedBatchIdLocked(0);
                task.batchId = sharedBatchId;
            }
            task.dependsOnTaskId = options.dependsOnTaskId;
            if (request.dependsOnRequest >= 0 &&
                request.dependsOnRequest < ids.size())
                task.dependsOnTaskId = ids[request.dependsOnRequest];
            task.waitsForBatch = options.waitForBatch;
            task.sessionKey = options.sessionKey.isEmpty() ? currentSessionKey_
                                                           : options.sessionKey;
            if (task.type == TransferTask::Type::Upload) {
                task.partialSuffix = uploadPartialSuffixes_.value(
                    task.sessionKey,
                    QString::fromLatin1(openscp::kPartialSuffix));
            }
            initializeConnectionStatusLocked(task);
            // Resuming another task must not start this one.
            if (paused_.load())
                task.status = Status::Paused;
            task.queuedAtMs = queuedAt;
            conflictCoordinator_.ensureBatchPolicy(task.batchId,
                                                   options.conflictPolicy);
            // Copies follow their batch's conflict choice; directory and
            // delete tasks always skip.
            if (task.type == TransferTask::Type::Upload ||
                task.type == TransferTask::Type::Download) {
                task.conflictPolicy = conflictCoordinator_.batchPolicy(
                    task.batchId, options.conflictPolicy);
            }
            ids.push_back(task.taskId);
            appendTaskLocked(std::move(task));
        }
    }
    publishAdded(ids);
    schedule();
    return ids;
}

void TransferManager::rebuildTaskLookupLocked() {
    queueStore_.rebuildIndex();
    batchWorkById_.clear();
    dependentsByTaskId_.clear();
    batchWaitersById_.clear();
    localPathUsers_.clear();
    terminalTaskCount_ = 0;
    for (const auto &taskNode : queueStore_.nodes()) {
        const TransferTask &task = *taskNode;
        adjustBatchWorkLocked(task, true);
        adjustDependencyIndexesLocked(task, true);
        adjustLocalPathUsersLocked(task, true);
        if (isTerminalTransferStatus(task.status))
            ++terminalTaskCount_;
    }
    scheduler_.normalizeForSize(queueStore_.nodes().size());
}

TransferQueueStore::Nodes TransferManager::removeInactiveTasksLocked(
    const std::function<bool(const TransferTask &)> &shouldRemove) {
    TransferQueueStore::Nodes removed =
        queueStore_.removeIf([&](const TransferTask &task) {
            return !activeTaskIds_.count(task.taskId) && shouldRemove(task);
        });
    if (removed.empty())
        return removed;

    QSet<quint64> unusedBatches;
    for (const auto &taskNode : removed) {
        const TransferTask &task = *taskNode;
        adjustBatchWorkLocked(task, false);
        if (canRetry(task) && !task.waitsForBatch &&
            batchWaitersById_.count(task.batchId) != 0)
            batchWorkById_[task.batchId].lost = true;
        adjustDependencyIndexesLocked(task, false);
        adjustLocalPathUsersLocked(task, false);
        if (isTerminalTransferStatus(task.status) && terminalTaskCount_ > 0)
            --terminalTaskCount_;
        taskControls_.forget(task.taskId);
        resumeRequestedTasks_.erase(task.taskId);
        releaseTaskPathsLocked(task.taskId);
        unusedBatches.insert(task.batchId);
    }
    for (const auto &taskNode : queueStore_.nodes()) {
        if (unusedBatches.isEmpty())
            break;
        unusedBatches.remove(taskNode->batchId);
    }
    for (quint64 batchId : std::as_const(unusedBatches))
        conflictCoordinator_.forgetBatch(batchId);
    for (quint64 batchId : std::as_const(unusedBatches))
        batchWorkById_.erase(batchId);
    scheduler_.normalizeForSize(queueStore_.nodes().size());
    return removed;
}

quint64 TransferManager::normalizedBatchIdLocked(quint64 requested) {
    if (requested != 0) {
        nextBatchId_ = std::max(nextBatchId_, requested + 1);
        return requested;
    }
    return nextBatchId_++;
}

void TransferManager::initializeConnectionStatusLocked(TransferTask &task) {
    if (connectionSuspended_ ||
        (!task.sessionKey.isEmpty() && task.sessionKey != currentSessionKey_)) {
        setTaskStatusLocked(task, Status::WaitingForConnection);
    }
}

// Task creation and batch policy

std::string TransferManager::destinationKey(const TransferTask &task,
                                            bool partial) const {
    QString path = task.dst;
    if (partial && task.type != TransferTask::Type::Upload)
        path = partialPathFor(task.dst);
    else if (partial && !task.partialSuffix.isEmpty())
        path = partialPathFor(task.dst, task.partialSuffix.toStdString());
    if (task.type == TransferTask::Type::Upload ||
        task.type == TransferTask::Type::CreateRemoteDirectory ||
        task.type == TransferTask::Type::DeleteRemoteFile ||
        task.type == TransferTask::Type::DeleteRemoteDirectory) {
        return ("remote:" + QDir::cleanPath(path)).toStdString();
    }
    return localReservationKey(path);
}

std::vector<std::string>
TransferManager::destinationKeys(const TransferTask &task) const {
    std::vector<std::string> keys{destinationKey(task)};
    if (task.type == TransferTask::Type::Download ||
        task.type == TransferTask::Type::Upload)
        keys.push_back(destinationKey(task, true));
    return keys;
}

std::string
TransferManager::localUploadSourceKey(const TransferTask &task) const {
    return localReservationKey(task.src);
}

std::vector<std::string>
TransferManager::localPathUserKeys(const TransferTask &task) const {
    if (task.phase != TransferPhase::Transfer)
        return {};
    switch (task.type) {
    case TransferTask::Type::Upload:
        return {localUploadSourceKey(task)};
    case TransferTask::Type::Download:
    case TransferTask::Type::CreateLocalDirectory:
    case TransferTask::Type::DeleteLocalFile:
    case TransferTask::Type::DeleteLocalDirectory:
        return destinationKeys(task);
    case TransferTask::Type::CreateRemoteDirectory:
    case TransferTask::Type::DeleteRemoteFile:
    case TransferTask::Type::DeleteRemoteDirectory:
        return {};
    }
    return {};
}

void TransferManager::adjustLocalPathUsersLocked(const TransferTask &task,
                                                 bool add) {
    for (const auto &key : localPathUserKeys(task)) {
        if (add) {
            localPathUsers_[key].insert(task.taskId);
            continue;
        }
        const auto found = localPathUsers_.find(key);
        if (found == localPathUsers_.end())
            continue;
        found->second.erase(task.taskId);
        if (found->second.empty())
            localPathUsers_.erase(found);
    }
}

void TransferManager::setTaskPhaseLocked(TransferTask &task,
                                         TransferPhase phase) {
    if (task.phase == phase)
        return;
    const bool tracked = taskForIdLocked(task.taskId) == &task;
    if (tracked)
        adjustLocalPathUsersLocked(task, false);
    task.phase = phase;
    if (tracked)
        adjustLocalPathUsersLocked(task, true);
}

bool TransferManager::hasOtherLocalSourceUserLocked(
    const TransferTask &task) const {
    const auto users = localPathUsers_.find(localUploadSourceKey(task));
    if (users == localPathUsers_.end())
        return false;

    // Each ancestor is examined at most once per query, including shared
    // chains. A tentative false entry detects cycles without recursion.
    std::unordered_map<quint64, bool> waitsForMoveByTask;
    const auto waitsForMove = [&](quint64 taskId) {
        std::vector<quint64> path;
        bool waits = false;
        while (taskId != 0) {
            if (taskId == task.taskId) {
                waits = true;
                break;
            }
            const auto [known, inserted] =
                waitsForMoveByTask.emplace(taskId, false);
            if (!inserted) {
                waits = known->second;
                break;
            }
            path.push_back(taskId);
            const TransferTask *parent = taskForIdLocked(taskId);
            taskId = parent ? parent->dependsOnTaskId : 0;
        }
        for (quint64 ancestor : path)
            waitsForMoveByTask[ancestor] = waits;
        return waits;
    };

    for (quint64 taskId : users->second) {
        const TransferTask *candidate = taskForIdLocked(taskId);
        if (!candidate)
            continue;
        const TransferTask &other = *candidate;
        if (other.taskId == task.taskId ||
            other.phase != TransferPhase::Transfer ||
            (isTerminalTransferStatus(other.status) &&
             !activeTaskIds_.count(other.taskId)))
            continue;
        // A task waiting for this move cannot read the source before the move
        // finishes, so waiting for it here would deadlock the queue.
        if (other.waitsForBatch && other.batchId == task.batchId)
            continue;
        if (waitsForMove(other.dependsOnTaskId))
            continue;
        return true;
    }
    return false;
}

bool TransferManager::hasOtherLocalPathUserLocked(const std::string &key,
                                                  quint64 taskId) const {
    const auto users = localPathUsers_.find(key);
    if (users == localPathUsers_.end())
        return false;
    return std::any_of(
        users->second.cbegin(), users->second.cend(), [&](quint64 userId) {
            const TransferTask *user = taskForIdLocked(userId);
            return userId != taskId && user && user->status != Status::Done;
        });
}

bool TransferManager::canReserveTaskLocked(const TransferTask &task) const {
    for (const auto &key : destinationKeys(task))
        if (reservedPaths_.count(key))
            return false;
    if (task.type != TransferTask::Type::Upload)
        return true;
    const std::string source = localUploadSourceKey(task);
    if (reservedPaths_.count(source))
        return false;
    return task.phase != TransferPhase::DeleteSource ||
           !hasOtherLocalSourceUserLocked(task);
}

bool TransferManager::reserveTaskPathsLocked(const TransferTask &task) {
    if (!canReserveTaskLocked(task))
        return false;
    auto &keys = reservationByTask_[task.taskId];
    keys = destinationKeys(task);
    for (const auto &key : keys)
        reservedPaths_.insert(key);
    if (task.type == TransferTask::Type::Upload &&
        task.phase == TransferPhase::DeleteSource)
        reserveCleanupSourceLocked(task);
    return true;
}

void TransferManager::reserveCleanupSourceLocked(const TransferTask &task) {
    auto &keys = reservationByTask_[task.taskId];
    keys.push_back(localUploadSourceKey(task));
    reservedPaths_.insert(keys.back());
}

void TransferManager::releaseTaskPathsLocked(quint64 taskId) {
    const auto found = reservationByTask_.find(taskId);
    if (found == reservationByTask_.end())
        return;
    for (const auto &key : found->second)
        reservedPaths_.erase(key);
    reservationByTask_.erase(found);
}

namespace {

bool succeeded(const TransferTask &task) {
    return task.status == TransferTask::Status::Done ||
           (task.status == TransferTask::Status::Skipped &&
            !task.skippedByFailedDependency);
}

bool failed(Status status, bool skippedByFailedDependency) {
    return status == Status::Error || status == Status::Canceled ||
           status == Status::Warning || skippedByFailedDependency;
}

bool failed(const TransferTask &task) {
    return failed(task.status, task.skippedByFailedDependency);
}

} // namespace

void TransferManager::adjustDependencyIndexesLocked(const TransferTask &task,
                                                    bool add) {
    const auto adjust = [&](auto &index, quint64 key) {
        if (add) {
            index[key].insert(task.taskId);
            return;
        }
        const auto found = index.find(key);
        if (found == index.end())
            return;
        found->second.erase(task.taskId);
        if (found->second.empty())
            index.erase(found);
    };
    if (task.dependsOnTaskId != 0)
        adjust(dependentsByTaskId_, task.dependsOnTaskId);
    if (task.waitsForBatch)
        adjust(batchWaitersById_, task.batchId);
}

void TransferManager::adjustBatchWorkLocked(const TransferTask &task,
                                            bool add) {
    if (task.waitsForBatch)
        return;
    auto &state = batchWorkById_[task.batchId];
    if (failed(task)) {
        if (add)
            ++state.failed;
        else {
            Q_ASSERT(state.failed > 0);
            --state.failed;
        }
    }
    if (!isTerminalTransferStatus(task.status)) {
        if (add)
            ++state.unfinished;
        else {
            Q_ASSERT(state.unfinished > 0);
            --state.unfinished;
        }
    }
}

void TransferManager::setTaskStatusLocked(
    TransferTask &task, Status status,
    std::optional<bool> skippedByFailedDependency) {
    const bool skipped =
        skippedByFailedDependency.value_or(task.skippedByFailedDependency);
    if (task.status == status && task.skippedByFailedDependency == skipped)
        return;
    const bool sameBatchContribution =
        failed(task) == failed(status, skipped) &&
        isTerminalTransferStatus(task.status) ==
            isTerminalTransferStatus(status);
    if (task.waitsForBatch || sameBatchContribution) {
        task.status = status;
        task.skippedByFailedDependency = skipped;
        return;
    }
    const bool tracked = taskForIdLocked(task.taskId) == &task;
    if (tracked)
        adjustBatchWorkLocked(task, false);
    task.status = status;
    task.skippedByFailedDependency = skipped;
    if (tracked)
        adjustBatchWorkLocked(task, true);
}

bool TransferManager::dependencySatisfiedLocked(
    const TransferTask &task) const {
    if (task.dependsOnTaskId != 0) {
        // Terminal prerequisites are intentionally pruned and are not written
        // to the non-terminal persistence file.
        const TransferTask *dependency = taskForIdLocked(task.dependsOnTaskId);
        if (dependency && !succeeded(*dependency))
            return false;
    }
    return !task.waitsForBatch ||
           batchWorkLocked(task.batchId) == BatchWork::Succeeded;
}

bool TransferManager::dependencyFailedLocked(const TransferTask &task) const {
    if (task.dependsOnTaskId != 0) {
        const TransferTask *dependency = taskForIdLocked(task.dependsOnTaskId);
        if (dependency && failed(*dependency))
            return true;
    }
    return task.waitsForBatch &&
           batchWorkLocked(task.batchId) == BatchWork::Failed;
}

TransferManager::BatchWork
TransferManager::batchWorkLocked(quint64 batchId) const {
    const auto found = batchWorkById_.find(batchId);
    if (found == batchWorkById_.end())
        return BatchWork::Succeeded;
    if (found->second.failed > 0)
        return BatchWork::Failed;
    return found->second.unfinished > 0 ? BatchWork::Unfinished
                                        : BatchWork::Succeeded;
}

bool TransferManager::waitsForLostWorkLocked(const TransferTask &task) const {
    const auto batch = batchWorkById_.find(task.batchId);
    return task.waitsForBatch && batch != batchWorkById_.end() &&
           batch->second.lost;
}

void TransferManager::skipForFailedDependencyLocked(TransferTask &task,
                                                    qint64 now) {
    if (isTerminalTransferStatus(task.status))
        return;
    taskControls_.forget(task.taskId);
    resumeRequestedTasks_.erase(task.taskId);
    setTaskStatusLocked(task, Status::Skipped, true);
    setTaskPhaseLocked(task, TransferPhase::Finished);
    task.error = QCoreApplication::translate(
        "TransferManager", "Skipped because a step before it failed.");
    task.currentSpeedKBps = 0;
    task.etaSeconds = -1;
    task.finishedAtMs = now;
    ++terminalTaskCount_;
}

QVector<quint64>
TransferManager::skipDependentsOfFailedLocked(std::vector<quint64> failedTasks,
                                              qint64 now) {
    QVector<quint64> skipped;
    std::unordered_set<quint64> visitedBatches;
    const auto skip = [&](quint64 taskId) {
        TransferTask *candidate = taskForIdLocked(taskId);
        // Active membership matters even if a pause/cancel has changed status.
        // Terminal and active tasks stop propagation through this branch.
        if (!candidate || isTerminalTransferStatus(candidate->status) ||
            activeTaskIds_.count(taskId)) {
            return;
        }
        skipForFailedDependencyLocked(*candidate, now);
        skipped.push_back(taskId);
        failedTasks.push_back(taskId);
    };

    // Marking a task terminal before queuing it prevents duplicate visits and
    // cycles. Expand each batch once, even when many of its tasks fail.
    for (std::size_t offset = 0; offset < failedTasks.size(); ++offset) {
        const quint64 taskId = failedTasks[offset];
        const auto dependents = dependentsByTaskId_.find(taskId);
        if (dependents != dependentsByTaskId_.end()) {
            for (quint64 dependentId : dependents->second)
                skip(dependentId);
        }
        const TransferTask *task = taskForIdLocked(taskId);
        if (!task || task->waitsForBatch ||
            !visitedBatches.insert(task->batchId).second) {
            continue;
        }
        const auto waiters = batchWaitersById_.find(task->batchId);
        if (waiters != batchWaitersById_.end()) {
            for (quint64 waiterId : waiters->second)
                skip(waiterId);
        }
    }
    return skipped;
}

quint64 TransferManager::enqueueUpload(const QString &local,
                                       const QString &remote,
                                       const TransferBatchOptions &options) {
    return enqueueRequest(
        {TransferTask::Type::Upload, local, remote, options, -1});
}

quint64 TransferManager::enqueueDownload(const QString &remote,
                                         const QString &local,
                                         const TransferBatchOptions &options) {
    return enqueueRequest(
        {TransferTask::Type::Download, remote, local, options, -1});
}

quint64
TransferManager::enqueueLocalDirectory(const QString &localDirectory,
                                       const TransferBatchOptions &options) {
    return enqueueRequest({TransferTask::Type::CreateLocalDirectory,
                           {},
                           localDirectory,
                           options,
                           -1});
}

quint64
TransferManager::enqueueRemoteDirectory(const QString &remoteDirectory,
                                        const TransferBatchOptions &options) {
    return enqueueRequest({TransferTask::Type::CreateRemoteDirectory,
                           {},
                           remoteDirectory,
                           options,
                           -1});
}

quint64
TransferManager::enqueueLocalDelete(const QString &localPath, bool directory,
                                    const TransferBatchOptions &options) {
    return enqueueRequest({directory ? TransferTask::Type::DeleteLocalDirectory
                                     : TransferTask::Type::DeleteLocalFile,
                           {},
                           localPath,
                           options,
                           -1});
}

quint64
TransferManager::enqueueRemoteDelete(const QString &remotePath, bool directory,
                                     const TransferBatchOptions &options) {
    return enqueueRequest({directory ? TransferTask::Type::DeleteRemoteDirectory
                                     : TransferTask::Type::DeleteRemoteFile,
                           {},
                           remotePath,
                           options,
                           -1});
}

quint64 TransferManager::createBatch(const TransferBatchOptions &options) {
    std::lock_guard<std::mutex> lock(mtx_);
    const quint64 batchId = normalizedBatchIdLocked(options.batchId);
    conflictCoordinator_.setBatchPolicy(batchId, options.conflictPolicy);
    return batchId;
}

void TransferManager::cancelBatch(quint64 batchId) {
    QVector<quint64> changed;
    QVector<quint64> active;
    QVector<quint64> removed;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (auto &taskNode : queueStore_.nodes()) {
            auto &task = *taskNode;
            if (task.batchId != batchId ||
                isTerminalTransferStatus(task.status))
                continue;
            taskControls_.cancel(task.taskId);
            resumeRequestedTasks_.erase(task.taskId);
            if (activeTaskIds_.count(task.taskId))
                active.push_back(task.taskId);
            transitionToCanceled(task, now);
            changed.push_back(task.taskId);
        }
        removed = pruneTerminalHistoryLocked(changed);
    }
    if (!changed.isEmpty())
        publishUpdated(changed);
    if (!removed.isEmpty())
        publishRemoved(removed);
    for (quint64 taskId : active)
        interruptTask(taskId);
}

int TransferManager::enqueueDownloads(
    const QVector<QPair<QString, QString>> &remoteLocalPairs,
    const TransferBatchOptions &options) {
    QVector<TransferRequest> requests;
    requests.reserve(remoteLocalPairs.size());
    for (const auto &pair : remoteLocalPairs) {
        requests.push_back({TransferTask::Type::Download, pair.first,
                            pair.second, options, -1});
    }
    return static_cast<int>(enqueueTasks(requests).size());
}

QVector<TransferTask> TransferManager::tasksSnapshot() const {
    QVector<TransferTask> result;
    std::lock_guard<std::mutex> lock(mtx_);
    result.reserve(static_cast<qsizetype>(queueStore_.nodes().size()));
    for (const auto &taskNode : queueStore_.nodes())
        result.push_back(*taskNode);
    return result;
}

QVector<TransferTask>
TransferManager::tasksSnapshot(const QVector<quint64> &taskIds) const {
    QVector<TransferTask> result;
    result.reserve(taskIds.size());
    std::lock_guard<std::mutex> lock(mtx_);
    for (quint64 id : taskIds) {
        const TransferTask *task = taskForIdLocked(id);
        if (task)
            result.push_back(*task);
    }
    return result;
}

std::optional<TransferTask>
TransferManager::taskSnapshot(quint64 taskId) const {
    std::lock_guard<std::mutex> lock(mtx_);
    const TransferTask *task = taskForIdLocked(taskId);
    if (!task)
        return std::nullopt;
    return *task;
}

std::optional<quint64>
TransferManager::activeTaskIdForPaths(TransferTask::Type type,
                                      const QString &source,
                                      const QString &destination) const {
    std::lock_guard<std::mutex> lock(mtx_);
    for (const auto &taskNode : queueStore_.nodes()) {
        const TransferTask &task = *taskNode;
        const bool belongsToCurrentSession =
            currentSessionKey_.isEmpty() || task.sessionKey.isEmpty() ||
            task.sessionKey == currentSessionKey_;
        if (belongsToCurrentSession && task.type == type &&
            task.src == source && task.dst == destination &&
            !isTerminalTransferStatus(task.status)) {
            return task.taskId;
        }
    }
    return std::nullopt;
}

QVector<quint64>
TransferManager::activeTaskIdsForSession(const QString &sessionKey) const {
    QVector<quint64> result;
    std::lock_guard<std::mutex> lock(mtx_);
    for (const auto &taskNode : queueStore_.nodes()) {
        const auto &task = *taskNode;
        const bool belongsToSession = sessionKey.isEmpty() ||
                                      task.sessionKey.isEmpty() ||
                                      task.sessionKey == sessionKey;
        const bool active = task.status == Status::Queued ||
                            task.status == Status::Running ||
                            task.status == Status::RetryWaiting;
        if (belongsToSession && active)
            result.push_back(task.taskId);
    }
    return result;
}

// Worker scheduling and cancellation

bool TransferManager::slotMayWorkLocked(std::size_t slotIndex) const {
    const auto refused = [this](std::size_t index) {
        return workerSlots_[index]->parkedGeneration == sessionGeneration_;
    };
    if (refused(slotIndex))
        return false;
    if (slotIndex < static_cast<std::size_t>(maxConcurrent_.load()))
        return true;
    // When the server refused every slot inside the limit, the first one it
    // did not refuse works in their place.
    for (std::size_t index = 0; index < slotIndex; ++index) {
        if (!refused(index))
            return false;
    }
    return true;
}

std::optional<TransferTask>
TransferManager::pickRunnableTaskLocked(std::size_t slotIndex) {
    if (shuttingDown_.load() || paused_.load() || !openConnection_ ||
        connectionSuspended_ || !slotMayWorkLocked(slotIndex) ||
        queueStore_.nodes().empty())
        return std::nullopt;
    const auto taskIndex = scheduler_.nextRunnable(
        queueStore_.nodes(), [this](TransferTask &task) {
            if (task.status != Status::Queued ||
                !dependencySatisfiedLocked(task)) {
                return false;
            }
            if (!task.sessionKey.isEmpty() &&
                task.sessionKey != currentSessionKey_) {
                // Enqueue and session changes already mark these tasks as
                // WaitingForConnection; selection only observes their state.
                return false;
            }
            return reserveTaskPathsLocked(task);
        });
    if (!taskIndex)
        return std::nullopt;

    TransferTask &task = *queueStore_.nodes()[*taskIndex];
    markTaskRunningLocked(task, QDateTime::currentMSecsSinceEpoch());
    return task;
}

void TransferManager::markTaskRunningLocked(TransferTask &task, qint64 nowMs) {
    setTaskStatusLocked(task, Status::Running);
    task.error.clear();
    task.startedAtMs = nowMs;
    task.finishedAtMs = 0;
    task.nextRetryAtMs = 0;
    activeTaskIds_.insert(task.taskId);
    taskControls_.startRunning(task.taskId, task.speedLimitKBps);
    running_.fetch_add(1);
}

void TransferManager::releaseRunningTaskLocked(quint64 taskId) {
    activeTaskIds_.erase(taskId);
    taskControls_.finishRunning(taskId);
    releaseTaskPathsLocked(taskId);
    int running = running_.load();
    while (running > 0 &&
           !running_.compare_exchange_weak(running, running - 1)) {
    }
}

void TransferManager::workerLoop(std::size_t slotIndex,
                                 std::stop_token stopToken) {
    WorkerSlot &slot = *workerSlots_[slotIndex];
    while (!stopToken.stop_requested() && !shuttingDown_.load()) {
        std::optional<TransferTask> task;
        bool idle = false;
        {
            std::unique_lock<std::mutex> lock(mtx_);
            idle = !workCv_.wait_for(
                lock, idleConnectionTimeout_,
                [this, slotIndex, &stopToken, &task] {
                    if (stopToken.stop_requested() || shuttingDown_.load())
                        return true;
                    task = pickRunnableTaskLocked(slotIndex);
                    return task.has_value();
                });
            if (!idle && !task)
                break;
            if (task)
                slot.taskSignals = taskControls_.runningSignals(task->taskId);
        }
        if (idle) {
            // The next task, if any, connects again.
            invalidateWorkerClient(slot);
            continue;
        }
        {
            // An interrupt for the previous task must not stop this one;
            // interruptTask() reaches this one once activeTaskId names it.
            std::lock_guard<std::mutex> lock(slot.clientMutex);
            if (slot.client)
                slot.client->clearInterrupt();
        }
        slot.activeTaskId.store(task->taskId);
        executeTask(slot, std::move(*task), stopToken);
        slot.activeTaskId.store(0);
    }
}

std::shared_ptr<openscp::RemoteClient>
TransferManager::workerClient(WorkerSlot &slot, quint64 taskId,
                              quint64 generation, std::string &err,
                              bool &connectionFailed) {
    connectionFailed = false;
    {
        std::lock_guard<std::mutex> lock(slot.clientMutex);
        if (slot.client && slot.clientGeneration == generation &&
            slot.client->isConnected()) {
            err.clear();
            return slot.client;
        }
    }
    invalidateWorkerClient(slot);

    const auto stoppedError = [] {
        return QCoreApplication::translate(
                   "TransferManager", "Transfer queue paused or disconnected")
            .toUtf8()
            .toStdString();
    };
    ConnectionFactory openConnection;
    std::stop_token connectionStop;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (generation != sessionGeneration_ || paused_.load() ||
            taskControls_.isCanceled(taskId) ||
            taskControls_.isPaused(taskId)) {
            err = stoppedError();
            return {};
        }
        if (connectionSuspended_) {
            err =
                QCoreApplication::translate(
                    "TransferManager", "Waiting for a connection to the server")
                    .toUtf8()
                    .toStdString();
            connectionFailed = true;
            return {};
        }
        openConnection = openConnection_;
        connectionStop = connectionStop_.get_token();
    }
    if (!openConnection) {
        err = QCoreApplication::translate("TransferManager",
                                          "No transfer connection is available")
                  .toUtf8()
                  .toStdString();
        return {};
    }
    // No lock is held during the handshake, so workers connect in parallel.
    std::unique_ptr<openscp::RemoteClient> created =
        openConnection(connectionStop, err);
    if (!created) {
        connectionFailed = true;
        return {};
    }
    bool sessionChanged = false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        sessionChanged = generation != sessionGeneration_;
        if (!sessionChanged)
            consecutiveConnectionFailures_ = 0;
    }
    if (sessionChanged) {
        // The session was cleared or replaced during the handshake.
        created->disconnect();
        err = stoppedError();
        return {};
    }

    auto shared = std::shared_ptr<openscp::RemoteClient>(std::move(created));
    {
        std::lock_guard<std::mutex> lock(slot.clientMutex);
        slot.client = shared;
        slot.clientGeneration = generation;
    }
    return shared;
}

void TransferManager::handleWorkerConnectionFailure(WorkerSlot &slot,
                                                    quint64 taskId,
                                                    quint64 generation,
                                                    const std::string &error) {
    const bool otherWorkerConnected = std::any_of(
        workerSlots_.cbegin(), workerSlots_.cend(), [&](const auto &other) {
            if (other.get() == &slot)
                return false;
            std::lock_guard<std::mutex> lock(other->clientMutex);
            return other->client && other->clientGeneration == generation &&
                   other->client->isConnected();
        });
    QVector<quint64> changed;
    bool suspended = false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        TransferTask *storedTask = taskForIdLocked(taskId);
        // A pause, a cancel or a session change while connecting already
        // decided what becomes of the task.
        if (!storedTask || storedTask->status != Status::Running)
            return;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        // An automatic retry reconnects after an earlier attempt of this run
        // wrote part of the file.
        const bool resume =
            storedTask->resumeHint || keepsPartialData(*storedTask);
        changed.push_back(taskId);
        const bool sameSession = generation == sessionGeneration_;
        if (sameSession && otherWorkerConnected && !connectionSuspended_) {
            // The server takes fewer connections than there are workers. Keep
            // this slot idle for the session; a connected one takes the task.
            slot.parkedGeneration = generation;
            transitionToQueued(*storedTask, now, resume);
        } else if (!sameSession ||
                   (!connectionSuspended_ && ++consecutiveConnectionFailures_ <
                                                 kConnectionFailureLimit)) {
            transitionToQueued(*storedTask, now, resume);
        } else {
            suspended = !connectionSuspended_;
            connectionSuspended_ = true;
            for (auto &taskNode : queueStore_.nodes()) {
                TransferTask &pending = *taskNode;
                if (pending.taskId != taskId &&
                    pending.status != Status::Queued)
                    continue;
                if (!pending.sessionKey.isEmpty() &&
                    pending.sessionKey != currentSessionKey_)
                    continue;
                setTaskStatusLocked(pending, Status::WaitingForConnection);
                if (pending.taskId != taskId)
                    changed.push_back(pending.taskId);
            }
            storedTask->error =
                connectionProblem(QString::fromStdString(error));
            storedTask->currentSpeedKBps = 0;
            storedTask->etaSeconds = -1;
        }
    }
    publishUpdated(changed);
    if (suspended)
        emit transfersWaitingForConnection(QString::fromStdString(error));
    workCv_.notify_all();
}

void TransferManager::invalidateWorkerClient(WorkerSlot &slot) {
    std::shared_ptr<openscp::RemoteClient> stale;
    {
        std::lock_guard<std::mutex> lock(slot.clientMutex);
        stale = std::move(slot.client);
        slot.clientGeneration = 0;
    }
    if (stale)
        stale->disconnect();
}

void TransferManager::interruptTask(quint64 taskId) {
    for (auto &slot : workerSlots_) {
        if (slot->activeTaskId.load() != taskId)
            continue;
        std::shared_ptr<openscp::RemoteClient> active;
        {
            std::lock_guard<std::mutex> lock(slot->clientMutex);
            active = slot->client;
        }
        if (active)
            active->interrupt();
    }
    retryCv_.notify_all();
    bandwidthLimiter_.wakeAll();
    workCv_.notify_all();
}

void TransferManager::interruptAllActive() {
    for (auto &slot : workerSlots_) {
        if (slot->activeTaskId.load() == 0)
            continue;
        std::shared_ptr<openscp::RemoteClient> active;
        {
            std::lock_guard<std::mutex> lock(slot->clientMutex);
            active = slot->client;
        }
        if (active)
            active->interrupt();
    }
    retryCv_.notify_all();
    bandwidthLimiter_.wakeAll();
    workCv_.notify_all();
}

bool TransferManager::shouldCancel(quint64 taskId) const {
    if (shuttingDown_.load() || paused_.load())
        return true;
    std::lock_guard<std::mutex> lock(mtx_);
    return taskControls_.isCanceled(taskId) || taskControls_.isPaused(taskId);
}

// Task state transitions and queue controls

void TransferManager::transitionToQueued(TransferTask &task, qint64 nowMs,
                                         bool resume) {
    setTaskStatusLocked(task, Status::Queued);
    task.resumeHint = resume;
    task.queuedAtMs = nowMs;
    task.startedAtMs = 0;
    task.finishedAtMs = 0;
    task.nextRetryAtMs = 0;
    task.currentSpeedKBps = 0;
    task.etaSeconds = -1;
}

void TransferManager::transitionToPaused(TransferTask &task) {
    setTaskStatusLocked(task, Status::Paused);
    task.currentSpeedKBps = 0;
    task.etaSeconds = -1;
    task.nextRetryAtMs = 0;
    task.finishedAtMs = 0;
}

void TransferManager::transitionToCanceled(TransferTask &task, qint64 nowMs) {
    const bool wasTerminal = isTerminalTransferStatus(task.status);
    setTaskStatusLocked(task, Status::Canceled);
    task.error.clear();
    task.currentSpeedKBps = 0;
    task.etaSeconds = -1;
    task.nextRetryAtMs = 0;
    task.finishedAtMs = nowMs;
    if (!wasTerminal)
        ++terminalTaskCount_;
}

void TransferManager::transitionToError(TransferTask &task,
                                        const QString &reason, qint64 nowMs) {
    const bool wasTerminal = isTerminalTransferStatus(task.status);
    setTaskStatusLocked(task, Status::Error);
    task.error = reason;
    task.currentSpeedKBps = 0;
    task.etaSeconds = -1;
    task.nextRetryAtMs = 0;
    task.finishedAtMs = nowMs;
    if (!wasTerminal)
        ++terminalTaskCount_;
}

void TransferManager::transitionToDone(TransferTask &task, qint64 nowMs) {
    const bool wasTerminal = isTerminalTransferStatus(task.status);
    setTaskStatusLocked(task, Status::Done);
    setTaskPhaseLocked(task, TransferPhase::Finished);
    task.progress = 100;
    if (task.bytesTotal > 0)
        task.bytesDone = task.bytesTotal;
    task.currentSpeedKBps = 0;
    task.etaSeconds = 0;
    task.nextRetryAtMs = 0;
    task.finishedAtMs = nowMs;
    if (!wasTerminal)
        ++terminalTaskCount_;
}

void TransferManager::resetForRetry(TransferTask &task, qint64 nowMs) {
    if (isTerminalTransferStatus(task.status) && terminalTaskCount_ > 0)
        --terminalTaskCount_;
    if (task.skippedByFailedDependency) {
        // Skipping moved the task, which never ran, out of its transfer.
        setTaskStatusLocked(task, task.status, false);
        setTaskPhaseLocked(task, TransferPhase::Transfer);
    }
    task.attempts = 0;
    task.error.clear();
    task.finishedAtMs = 0;
    task.nextRetryAtMs = 0;
    if (task.phase == TransferPhase::Transfer) {
        task.progress = 0;
        task.bytesDone = 0;
        task.bytesTotal = 0;
    }
    transitionToQueued(task, nowMs, task.resumeHint);
    initializeConnectionStatusLocked(task);
}

void TransferManager::pauseAll() {
    paused_.store(true);
    QVector<quint64> changed;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        for (auto &taskNode : queueStore_.nodes()) {
            auto &task = *taskNode;
            if (task.status == Status::Queued ||
                task.status == Status::Running ||
                task.status == Status::RetryWaiting ||
                task.status == Status::WaitingForConnection) {
                taskControls_.pause(task.taskId);
                transitionToPaused(task);
                changed.push_back(task.taskId);
            }
        }
    }
    if (!changed.isEmpty())
        publishUpdated(changed);
    else
        emit queueSettingsChanged();
    interruptAllActive();
}

void TransferManager::resumeAll() {
    paused_.store(false);
    QVector<quint64> changed;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        resetConnectionFailuresLocked();
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (auto &taskNode : queueStore_.nodes()) {
            auto &task = *taskNode;
            if (task.status != Status::Paused &&
                task.status != Status::WaitingForConnection) {
                continue;
            }
            if (!task.sessionKey.isEmpty() &&
                task.sessionKey != currentSessionKey_) {
                if (task.status != Status::WaitingForConnection) {
                    setTaskStatusLocked(task, Status::WaitingForConnection);
                    changed.push_back(task.taskId);
                }
                continue;
            }
            if (activeTaskIds_.count(task.taskId)) {
                resumeRequestedTasks_.insert(task.taskId);
                continue;
            }
            taskControls_.resume(task.taskId);
            transitionToQueued(task, now, true);
            changed.push_back(task.taskId);
        }
    }
    if (!changed.isEmpty())
        publishUpdated(changed);
    emit queueSettingsChanged();
    workCv_.notify_all();
}

void TransferManager::pauseTask(quint64 taskId) {
    bool interrupt = false;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        TransferTask *task = taskForIdLocked(taskId);
        if (task && (task->status == Status::Queued ||
                     task->status == Status::Running ||
                     task->status == Status::RetryWaiting ||
                     task->status == Status::WaitingForConnection)) {
            interrupt = activeTaskIds_.count(taskId);
            taskControls_.pause(taskId);
            resumeRequestedTasks_.erase(taskId);
            transitionToPaused(*task);
            changed = true;
        }
    }
    if (changed)
        publishUpdated({taskId});
    if (interrupt)
        interruptTask(taskId);
}

void TransferManager::resumeTask(quint64 taskId) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        TransferTask *storedTask = taskForIdLocked(taskId);
        if (!storedTask)
            return;
        auto &task = *storedTask;
        if (task.status != Status::Paused &&
            task.status != Status::WaitingForConnection) {
            return;
        }
        // Every other task of a paused queue is paused too, and stays so.
        paused_.store(false);
        if (!task.sessionKey.isEmpty() &&
            task.sessionKey != currentSessionKey_) {
            changed = task.status != Status::WaitingForConnection;
            setTaskStatusLocked(task, Status::WaitingForConnection);
        } else {
            resetConnectionFailuresLocked();
            if (activeTaskIds_.count(taskId)) {
                resumeRequestedTasks_.insert(taskId);
            } else {
                taskControls_.resume(taskId);
                transitionToQueued(task, QDateTime::currentMSecsSinceEpoch(),
                                   true);
                changed = true;
            }
        }
    }
    if (changed)
        publishUpdated({taskId});
    workCv_.notify_all();
}

void TransferManager::cancelTask(quint64 taskId) {
    bool active = false;
    bool changed = false;
    QVector<quint64> dependencySkipped;
    QVector<quint64> removed;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        TransferTask *task = taskForIdLocked(taskId);
        if (task && !isTerminalTransferStatus(task->status)) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            active = activeTaskIds_.count(taskId);
            taskControls_.cancel(taskId);
            resumeRequestedTasks_.erase(taskId);
            transitionToCanceled(*task, now);
            // An active task reaches finishWorkerTask(), which skips its
            // dependents once the worker stops.
            if (!active)
                dependencySkipped = skipDependentsOfFailedLocked({taskId}, now);
            changed = true;
            removed = pruneTerminalHistoryLocked({taskId});
        }
    }
    if (changed)
        publishUpdated({taskId});
    if (!dependencySkipped.isEmpty())
        publishUpdated(dependencySkipped);
    if (!removed.isEmpty())
        publishRemoved(removed);
    if (active)
        interruptTask(taskId);
}

void TransferManager::cancelAll() {
    QVector<quint64> changed;
    QVector<quint64> removed;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        resumeRequestedTasks_.clear();
        for (auto &taskNode : queueStore_.nodes()) {
            auto &task = *taskNode;
            if (isTerminalTransferStatus(task.status))
                continue;
            taskControls_.cancel(task.taskId);
            transitionToCanceled(task, now);
            changed.push_back(task.taskId);
        }
        removed = pruneTerminalHistoryLocked(changed);
    }
    if (!changed.isEmpty())
        publishUpdated(changed);
    if (!removed.isEmpty())
        publishRemoved(removed);
    interruptAllActive();
}

void TransferManager::setTaskSpeedLimit(quint64 taskId, int kbps) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        TransferTask *task = taskForIdLocked(taskId);
        if (task) {
            const int bounded = std::max(0, kbps);
            changed = task->speedLimitKBps != bounded;
            task->speedLimitKBps = bounded;
            taskControls_.setSpeedLimit(taskId, bounded);
        }
    }
    if (changed)
        publishUpdated({taskId});
}

bool TransferManager::retryLocked(TransferTask &task, qint64 nowMs) {
    // A skipped task waits for its prerequisites to be retried first.
    if (!canRetry(task) || task.commitUncertain ||
        activeTaskIds_.count(task.taskId) ||
        (task.skippedByFailedDependency && dependencyFailedLocked(task)))
        return false;
    taskControls_.forget(task.taskId);
    resetForRetry(task, nowMs);
    return true;
}

void TransferManager::retryDependentsLocked(QVector<quint64> &retried,
                                            qint64 nowMs) {
    // The reverse of skipDependentsOfFailedLocked: a retried task brings back
    // the tasks skipped for it whose other prerequisites have not failed. A
    // mirror's deletions come back this way only if none of the copies they
    // wait for has left the queue undone.
    std::unordered_set<quint64> visitedBatches;
    for (qsizetype offset = 0; offset < retried.size(); ++offset) {
        const TransferTask *task = taskForIdLocked(retried[offset]);
        if (!task)
            continue;
        std::vector<quint64> candidates;
        const auto dependents = dependentsByTaskId_.find(task->taskId);
        if (dependents != dependentsByTaskId_.end())
            candidates.assign(dependents->second.cbegin(),
                              dependents->second.cend());
        if (!task->waitsForBatch &&
            visitedBatches.insert(task->batchId).second) {
            const auto waiters = batchWaitersById_.find(task->batchId);
            if (waiters != batchWaitersById_.end())
                candidates.insert(candidates.end(), waiters->second.cbegin(),
                                  waiters->second.cend());
        }
        for (quint64 candidateId : candidates) {
            TransferTask *candidate = taskForIdLocked(candidateId);
            if (candidate && skippedAfterFailure(*candidate) &&
                (task->waitsForBatch || !waitsForLostWorkLocked(*candidate)) &&
                retryLocked(*candidate, nowMs)) {
                retried.push_back(candidateId);
            }
        }
    }
}

void TransferManager::retryFoldersLocked(const TransferTask &task,
                                         QVector<quint64> &retried,
                                         qint64 nowMs) {
    // Folders canceled with their files would hold back the retried one. The
    // walk ends at the first that did not fail, or at the size of the queue if
    // its saved copy was damaged into a cycle.
    std::vector<TransferTask *> folders;
    TransferTask *folder = taskForIdLocked(task.dependsOnTaskId);
    while (folder &&
           (folder->type == TransferTask::Type::CreateLocalDirectory ||
            folder->type == TransferTask::Type::CreateRemoteDirectory) &&
           canRetry(*folder) && folders.size() < queueStore_.nodes().size()) {
        folders.push_back(folder);
        folder = taskForIdLocked(folder->dependsOnTaskId);
    }
    // One skipped for the folder that holds it can only follow it.
    for (auto outermost = folders.rbegin(); outermost != folders.rend();
         ++outermost) {
        if (retryLocked(**outermost, nowMs))
            retried.push_back((*outermost)->taskId);
    }
}

void TransferManager::retryFailed() {
    QVector<quint64> changed;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        resetConnectionFailuresLocked();
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (auto &taskNode : queueStore_.nodes()) {
            if (!waitsForLostWorkLocked(*taskNode) &&
                retryLocked(*taskNode, now))
                changed.push_back(taskNode->taskId);
        }
        retryDependentsLocked(changed, now);
    }
    if (!changed.isEmpty())
        publishUpdated(changed);
    workCv_.notify_all();
}

void TransferManager::retryTask(quint64 taskId) {
    QVector<quint64> changed;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        TransferTask *task = taskForIdLocked(taskId);
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        resetConnectionFailuresLocked();
        if (task && retryLocked(*task, now)) {
            changed.push_back(taskId);
            retryFoldersLocked(*task, changed, now);
            retryDependentsLocked(changed, now);
        }
    }
    if (!changed.isEmpty()) {
        publishUpdated(changed);
        workCv_.notify_all();
    }
}

void TransferManager::removeTask(quint64 taskId, bool removePartialData) {
    removeTasks({taskId}, removePartialData);
}

void TransferManager::removeTasks(const QVector<quint64> &taskIds,
                                  bool removePartialData) {
    if (taskIds.isEmpty())
        return;
    const QSet<quint64> selected(taskIds.cbegin(), taskIds.cend());
    TransferQueueStore::Nodes removed;
    // Remote partial files that remaining uploads can still resume from.
    QSet<QString> remotePartialsInUse;
    QVector<quint64> skipped;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        // Work removed before it ended never happened, so what waits for it,
        // such as a mirror's deletions, is skipped as when it is canceled.
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        std::vector<quint64> unfinished;
        for (quint64 taskId : taskIds) {
            TransferTask *task = taskForIdLocked(taskId);
            if (!task || task->waitsForBatch || activeTaskIds_.count(taskId) ||
                isTerminalTransferStatus(task->status))
                continue;
            transitionToCanceled(*task, now);
            unfinished.push_back(taskId);
        }
        skipped = skipDependentsOfFailedLocked(std::move(unfinished), now);
        removed =
            removeInactiveTasksLocked([&selected](const TransferTask &task) {
                return selected.contains(task.taskId);
            });
        if (removePartialData && !removed.empty()) {
            for (const auto &taskNode : queueStore_.nodes()) {
                if (taskNode->type == TransferTask::Type::Upload &&
                    mayHavePartialData(*taskNode)) {
                    remotePartialsInUse.insert(taskNode->sessionKey +
                                               QLatin1Char('\n') +
                                               taskNode->dst);
                }
            }
        }
    }
    if (!skipped.isEmpty())
        publishUpdated(skipped);
    if (removed.empty())
        return;

    QVector<quint64> removedIds;
    removedIds.reserve(static_cast<qsizetype>(removed.size()));
    for (const auto &taskNode : removed) {
        removedIds.push_back(taskNode->taskId);
        if (removePartialData &&
            taskNode->type == TransferTask::Type::Download &&
            mayHavePartialData(*taskNode)) {
            bool reserved = false;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                // Another download to the same destination, running or not,
                // may resume from this partial file.
                reserved =
                    !hasOtherLocalPathUserLocked(
                        destinationKey(*taskNode, true), taskNode->taskId) &&
                    reserveTaskPathsLocked(*taskNode);
            }
            // A removed task no longer owns its partial file if another task
            // has reserved that publication path. Never unlink that task's
            // data.
            if (reserved) {
                std::string cleanupError;
                (void)openscp::localfiles::removeLocalPath(
                    partialPathFor(taskNode->dst).toStdString(), false,
                    cleanupError);
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    releaseTaskPathsLocked(taskNode->taskId);
                }
                workCv_.notify_all();
            }
        }
    }
    publishRemoved(removedIds);
    if (!removePartialData)
        return;
    // Remote cleanup must stay off the UI thread. Represent it as normal
    // persistent queue operations so each can wait for the matching session,
    // queued together so that thousands of uploads are one addition.
    QVector<TransferRequest> cleanups;
    for (const auto &taskNode : removed) {
        const TransferTask &task = *taskNode;
        if (task.type != TransferTask::Type::Upload ||
            !mayHavePartialData(task) || task.partialSuffix.isEmpty() ||
            remotePartialsInUse.contains(task.sessionKey + QLatin1Char('\n') +
                                         task.dst)) {
            continue;
        }
        TransferBatchOptions cleanup;
        cleanup.batchId = task.batchId;
        cleanup.sessionKey = task.sessionKey;
        cleanup.conflictPolicy = Policy::Skip;
        cleanups.push_back(
            {TransferTask::Type::DeleteRemoteFile,
             {},
             partialPathFor(task.dst, task.partialSuffix.toStdString()),
             cleanup,
             -1});
    }
    enqueueTasks(cleanups);
}

void TransferManager::removeInactiveTasks(
    const std::function<bool(const TransferTask &)> &shouldRemove) {
    QVector<quint64> removed;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        for (const auto &taskNode : removeInactiveTasksLocked(shouldRemove))
            removed.push_back(taskNode->taskId);
    }
    if (!removed.isEmpty())
        publishRemoved(removed);
}

void TransferManager::clearCompleted() {
    removeInactiveTasks([](const TransferTask &task) {
        return task.status == Status::Done ||
               (task.status == Status::Skipped && !skippedAfterFailure(task));
    });
}

void TransferManager::clearFailedCanceled() {
    removeInactiveTasks([](const TransferTask &task) {
        return task.status == Status::Error ||
               task.status == Status::Canceled ||
               task.status == Status::Warning || task.status == Status::Skipped;
    });
}

void TransferManager::clearFinishedOlderThan(int minutes, bool clearDone,
                                             bool clearFailedCanceled) {
    if (minutes <= 0 || (!clearDone && !clearFailedCanceled))
        return;
    const qint64 cutoff = QDateTime::currentMSecsSinceEpoch() -
                          static_cast<qint64>(minutes) * 60 * 1000;
    removeInactiveTasks([=](const TransferTask &task) {
        // A task skipped because its prerequisite failed counts as a
        // failure, as in the queue's counters and clear actions.
        const bool done =
            task.status == Status::Done ||
            (task.status == Status::Skipped && !skippedAfterFailure(task));
        const bool failed =
            task.status == Status::Error || task.status == Status::Canceled ||
            task.status == Status::Warning || skippedAfterFailure(task);
        const bool selected =
            (clearDone && done) || (clearFailedCanceled && failed);
        return selected && task.finishedAtMs > 0 && task.finishedAtMs <= cutoff;
    });
}

void TransferManager::setAutoClear(const TransferAutoClearRule &rule) {
    autoClearRule_ = rule;
    if (!autoClearTimer_) {
        autoClearTimer_ = new QTimer(this);
        autoClearTimer_->setInterval(60 * 1000);
        connect(autoClearTimer_, &QTimer::timeout, this,
                &TransferManager::applyAutoClear);
    }
    if (rule.mode == TransferAutoClearMode::Off) {
        autoClearTimer_->stop();
        return;
    }
    autoClearTimer_->start();
    applyAutoClear();
}

void TransferManager::applyAutoClear() {
    const TransferAutoClearMode mode = autoClearRule_.mode;
    clearFinishedOlderThan(autoClearRule_.minutes,
                           mode == TransferAutoClearMode::Completed ||
                               mode == TransferAutoClearMode::Finished,
                           mode == TransferAutoClearMode::FailedCanceled ||
                               mode == TransferAutoClearMode::Finished);
}

void TransferManager::schedule() {
    if (!paused_.load())
        workCv_.notify_all();
}

// Retry and conflict policy

bool TransferManager::waitForRetry(quint64 taskId, int delayMs,
                                   std::stop_token stopToken) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(delayMs);
    while (Clock::now() < deadline) {
        if (stopToken.stop_requested() || shouldCancel(taskId))
            return false;
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                  Clock::now());
        std::unique_lock<std::mutex> lock(retryMutex_);
        retryCv_.wait_for(lock,
                          std::min(remaining, std::chrono::milliseconds(50)));
    }
    return !stopToken.stop_requested() && !shouldCancel(taskId);
}

bool TransferManager::shouldRetryError(
    const openscp::RemoteError &structuredError, const std::string &rawError,
    int &retryAfterMs) const {
    retryAfterMs = -1;
    if (structuredError.commit_uncertain)
        return false;
    if (structuredError.retry_after_seconds.has_value()) {
        const quint64 delay =
            static_cast<quint64>(*structuredError.retry_after_seconds) * 1000;
        retryAfterMs = static_cast<int>(std::min<quint64>(delay, 60000));
    }

    using ErrorKind = openscp::RemoteErrorKind;
    if (structuredError.kind != ErrorKind::None &&
        structuredError.kind != ErrorKind::Unknown) {
        // These categories are never safe automatic retries even if a backend
        // accidentally marked them transient.
        switch (structuredError.kind) {
        case ErrorKind::Canceled:
        case ErrorKind::InvalidRequest:
        case ErrorKind::Unsupported:
        case ErrorKind::NotFound:
        case ErrorKind::Authentication:
        case ErrorKind::PermissionDenied:
        case ErrorKind::Certificate:
        case ErrorKind::Conflict:
        case ErrorKind::Integrity:
        case ErrorKind::InsufficientSpace:
        case ErrorKind::LocalIo:
            return false;
        case ErrorKind::None:
        case ErrorKind::Unknown:
            break;
        case ErrorKind::Timeout:
        case ErrorKind::Connection:
        case ErrorKind::RateLimited:
        case ErrorKind::RemoteIo:
        case ErrorKind::Protocol:
            return structuredError.transient;
        }
        return false;
    }

    // Compatibility fallback for backends that have not populated structured
    // metadata yet. It deliberately defaults to no retry.
    const QString lower = QString::fromStdString(rawError).trimmed().toLower();
    if (lower.isEmpty())
        return false;

    static const QStringList permanent = {
        QStringLiteral("authentication"),
        QStringLiteral("permission denied"),
        QStringLiteral("access denied"),
        QStringLiteral("certificate"),
        QStringLiteral("host key"),
        QStringLiteral("checksum"),
        QStringLiteral("integrity"),
        QStringLiteral("no space"),
        QStringLiteral("disk full"),
        QStringLiteral("read-only"),
        QStringLiteral("invalid path"),
        QStringLiteral("not a directory"),
        QStringLiteral("is a directory"),
        QStringLiteral("commit uncertain"),
        QStringLiteral("result is uncertain"),
        QStringLiteral("unknown whether"),
    };
    for (const QString &needle : permanent) {
        if (lower.contains(needle))
            return false;
    }

    const QRegularExpression retryAfterPattern(
        QStringLiteral("retry[- ]after\\s*[:=]?\\s*(\\d+)"));
    const auto match = retryAfterPattern.match(lower);
    if (match.hasMatch()) {
        bool ok = false;
        const qint64 seconds = match.captured(1).toLongLong(&ok);
        if (ok)
            retryAfterMs =
                static_cast<int>(std::clamp<qint64>(seconds, 0, 60) * 1000);
    }

    static const QStringList transient = {
        QStringLiteral("timeout"),
        QStringLiteral("timed out"),
        QStringLiteral("temporar"),
        QStringLiteral("try again"),
        QStringLiteral("retry-after"),
        QStringLiteral("connection reset"),
        QStringLiteral("connection refused"),
        QStringLiteral("connection closed"),
        QStringLiteral("could not connect"),
        QStringLiteral("no transfer connection"),
        QStringLiteral("network"),
        QStringLiteral("broken pipe"),
        QStringLiteral("unavailable"),
        QStringLiteral("resolve host"),
        QStringLiteral("eof"),
    };
    for (const QString &needle : transient) {
        if (lower.contains(needle))
            return true;
    }
    return false;
}

bool TransferManager::isTransportFailure(
    const openscp::RemoteError &structuredError,
    const std::string &rawError) const {
    using ErrorKind = openscp::RemoteErrorKind;
    if (structuredError.commit_uncertain)
        return true;
    switch (structuredError.kind) {
    case ErrorKind::Timeout:
    case ErrorKind::Connection:
    case ErrorKind::Protocol:
        return true;
    case ErrorKind::None:
    case ErrorKind::Unknown:
        break;
    case ErrorKind::Canceled:
    case ErrorKind::InvalidRequest:
    case ErrorKind::Unsupported:
    case ErrorKind::NotFound:
    case ErrorKind::Authentication:
    case ErrorKind::PermissionDenied:
    case ErrorKind::Certificate:
    case ErrorKind::RateLimited:
    case ErrorKind::Conflict:
    case ErrorKind::Integrity:
    case ErrorKind::InsufficientSpace:
    case ErrorKind::LocalIo:
    case ErrorKind::RemoteIo:
        return false;
    }

    const QString lower = QString::fromStdString(rawError).trimmed().toLower();
    static const QStringList transportMarkers = {
        QStringLiteral("timeout"),
        QStringLiteral("timed out"),
        QStringLiteral("connection reset"),
        QStringLiteral("connection refused"),
        QStringLiteral("connection closed"),
        QStringLiteral("could not connect"),
        QStringLiteral("no transfer connection"),
        QStringLiteral("broken pipe"),
        QStringLiteral("resolve host"),
        QStringLiteral("network unreachable"),
        QStringLiteral("unexpected eof"),
    };
    return std::any_of(
        transportMarkers.cbegin(), transportMarkers.cend(),
        [&lower](const QString &marker) { return lower.contains(marker); });
}

ConflictResolution TransferManager::resolveConflict(
    TransferTask &task, bool allowResume, const QString &name,
    const ConflictFile &source, const ConflictFile &destination) {
    const ConflictRequest request{
        task.batchId,
        allowResume,
        source.mtime,
        destination.mtime,
    };
    // Two sizes that differ should not read the same.
    const bool everyByte =
        source.size && destination.size && *source.size != *destination.size &&
        formatByteSize(*source.size) == formatByteSize(*destination.size);
    const auto details = [everyByte](const ConflictFile &file) {
        const QString size =
            !file.size
                ? QCoreApplication::translate("TransferManager", "unknown size")
            : everyByte ? formatExactByteSize(*file.size)
                        : formatByteSize(*file.size);
        const QString date =
            file.mtime ? openscpui::localShortTime(quint64(*file.mtime))
                       : QCoreApplication::translate("TransferManager",
                                                     "unknown date");
        return QStringLiteral("%1, %2").arg(size, date);
    };
    const QString question =
        (task.type == TransferTask::Type::Upload
             ? QCoreApplication::translate(
                   "TransferManager",
                   "“%1” already exists on the server.\nOn this computer: %2\n"
                   "On the server: %3")
             : QCoreApplication::translate(
                   "TransferManager",
                   "“%1” already exists on this computer.\nOn the server: %2\n"
                   "On this computer: %3"))
            .arg(name, details(source), details(destination));
    const auto promptResolver = [this, taskId = task.taskId, question](
                                    const ConflictRequest &promptRequest) {
        struct PromptState {
            std::mutex mutex;
            std::condition_variable cv;
            ConflictResolution decision;
            bool complete = false;
            std::atomic<bool> abandoned{false};
        };
        auto state = std::make_shared<PromptState>();
        QPointer<TransferManager> safeThis(this);
        const bool invoked = QMetaObject::invokeMethod(
            this,
            [state, safeThis, question, promptRequest]() {
                if (!safeThis || state->abandoned.load()) {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    state->decision.canceled = true;
                    state->complete = true;
                    state->cv.notify_one();
                    return;
                }

                QMessageBox message(nullptr);
                UiAlerts::configure(message, Qt::ApplicationModal);
                message.setWindowTitle(QCoreApplication::translate(
                    "TransferManager", "Already exists"));
                UiAlerts::setText(message, question);
                auto *overwrite = message.addButton(
                    QCoreApplication::translate("TransferManager", "Overwrite"),
                    QMessageBox::AcceptRole);
                QAbstractButton *resume = nullptr;
                if (promptRequest.allowResume) {
                    resume = message.addButton(QCoreApplication::translate(
                                                   "TransferManager", "Resume"),
                                               QMessageBox::ActionRole);
                }
                auto *keepBoth = message.addButton(
                    QCoreApplication::translate("TransferManager", "Keep both"),
                    QMessageBox::ActionRole);
                QAbstractButton *newer = nullptr;
                if (promptRequest.sourceMtime.has_value() &&
                    promptRequest.destinationMtime.has_value()) {
                    newer = message.addButton(
                        QCoreApplication::translate("TransferManager",
                                                    "Copy if newer"),
                        QMessageBox::ActionRole);
                }
                auto *skip = message.addButton(
                    QCoreApplication::translate("TransferManager", "Skip"),
                    QMessageBox::RejectRole);
                message.setDefaultButton(skip);
                auto *apply = new QCheckBox(
                    QCoreApplication::translate("TransferManager",
                                                "Do the same with the rest"),
                    &message);
                message.setCheckBox(apply);
                message.exec();

                ConflictResolution decision;
                decision.applyToRemaining = apply->isChecked();
                if (message.clickedButton() == overwrite)
                    decision.policy = Policy::Overwrite;
                else if (resume && message.clickedButton() == resume)
                    decision.policy = Policy::Resume;
                else if (message.clickedButton() == keepBoth)
                    decision.policy = Policy::Rename;
                else if (newer && message.clickedButton() == newer)
                    decision.policy = Policy::NewerOnly;
                else if (message.clickedButton() == skip)
                    decision.policy = Policy::Skip;
                else
                    decision.canceled = true;

                {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    state->decision = decision;
                    state->complete = true;
                }
                state->cv.notify_one();
            },
            Qt::QueuedConnection);
        if (!invoked)
            return ConflictResolution{Policy::Skip, false, true};

        std::unique_lock<std::mutex> stateLock(state->mutex);
        while (!state->complete) {
            if (state->cv.wait_for(stateLock, std::chrono::milliseconds(50)) ==
                    std::cv_status::timeout &&
                shouldCancel(taskId)) {
                state->abandoned.store(true);
                return ConflictResolution{Policy::Skip, false, true};
            }
        }
        return state->decision;
    };

    ConflictResolution decision = conflictCoordinator_.resolve(
        request, task.conflictPolicy, promptResolver,
        [this, taskId = task.taskId] { return shouldCancel(taskId); });
    const Policy stored =
        conflictCoordinator_.batchPolicy(task.batchId, task.conflictPolicy);
    task.conflictPolicy = stored;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (decision.applyToRemaining && !decision.canceled) {
            for (auto &queuedNode : queueStore_.nodes()) {
                auto &queued = *queuedNode;
                if (queued.batchId == task.batchId &&
                    !isTerminalTransferStatus(queued.status)) {
                    queued.conflictPolicy = stored;
                }
            }
        } else {
            TransferTask *storedTask = taskForIdLocked(task.taskId);
            if (storedTask)
                storedTask->conflictPolicy = stored;
        }
    }
    return decision;
}

bool TransferManager::chooseRenamedDestination(
    TransferTask &task,
    const std::shared_ptr<openscp::RemoteClient> &workerClient,
    std::string &err) {
    for (int suffix = 1; suffix <= 9999; ++suffix) {
        const QString candidate = task.type == TransferTask::Type::Download
                                      ? numberedPath(task.dst, suffix)
                                      : numberedRemotePath(task.dst, suffix);
        if (task.type == TransferTask::Type::Download) {
            if (QFileInfo::exists(candidate))
                continue;
        } else {
            bool isDirectory = false;
            std::string existsError;
            const bool exists = workerClient->exists(candidate.toStdString(),
                                                     isDirectory, existsError);
            if (!existsError.empty()) {
                err = existsError;
                return false;
            }
            if (exists)
                continue;
        }

        std::lock_guard<std::mutex> lock(mtx_);
        TransferTask candidateTask = task;
        candidateTask.dst = candidate;
        if (!canReserveTaskLocked(candidateTask))
            continue;
        releaseTaskPathsLocked(task.taskId);
        if (!reserveTaskPathsLocked(candidateTask)) {
            err = QCoreApplication::translate(
                      "TransferManager",
                      "Could not find a free name for the copy")
                      .toUtf8()
                      .toStdString();
            return false;
        }
        TransferTask *storedTask = taskForIdLocked(task.taskId);
        if (storedTask) {
            adjustLocalPathUsersLocked(*storedTask, false);
            storedTask->dst = candidate;
            adjustLocalPathUsersLocked(*storedTask, true);
        }
        task.dst = candidate;
        return true;
    }
    err = QCoreApplication::translate("TransferManager",
                                      "Could not find a free name for the copy")
              .toUtf8()
              .toStdString();
    return false;
}

// Transfer execution

TransferManager::PrecheckOutcome TransferManager::precheckTask(
    TransferTask &task,
    const std::shared_ptr<openscp::RemoteClient> &workerClient,
    const openscp::ProtocolCapabilities &caps, bool &resume, std::string &err) {
    resume = task.resumeHint;
    if (task.type == TransferTask::Type::Upload) {
        if (caps.can_stat && caps.can_read_metadata) {
            // stat() reports a missing path as false with an empty error, so
            // one call both detects a conflict and describes the destination.
            openscp::FileInfo remoteInfo{};
            std::string statError;
            const bool exists = workerClient->stat(task.dst.toStdString(),
                                                   remoteInfo, statError);
            if (!statError.empty()) {
                err = statError;
                return PrecheckOutcome::Error;
            }
            if (exists) {
                const QFileInfo localInfo(task.src);
                const auto decision = resolveConflict(
                    task, caps.can_resume_upload, localInfo.fileName(),
                    conflictFile(localInfo), conflictFile(remoteInfo));
                if (decision.canceled)
                    return PrecheckOutcome::Canceled;
                if (decision.policy == Policy::Skip)
                    return PrecheckOutcome::Skipped;
                if (decision.policy == Policy::Rename) {
                    if (!chooseRenamedDestination(task, workerClient, err))
                        return PrecheckOutcome::Error;
                    publishUpdated({task.taskId});
                }
                // Overwriting the destination still continues the partial
                // file that an earlier run of this task wrote.
                resume =
                    decision.policy == Policy::Resume ||
                    (decision.policy == Policy::Overwrite && task.resumeHint);
            }

            const QString parent = QFileInfo(task.dst).path();
            // A completed directory task for this exact parent already proved
            // it exists, so walking its path again would only repeat round
            // trips. Any other dependency, or a pruned one, keeps the walk.
            const bool parentCreatedByDependency = [&] {
                std::lock_guard<std::mutex> lock(mtx_);
                const TransferTask *dependency =
                    taskForIdLocked(task.dependsOnTaskId);
                return dependency &&
                       dependency->type ==
                           TransferTask::Type::CreateRemoteDirectory &&
                       dependency->status == Status::Done &&
                       normalizeRemotePath(dependency->dst) ==
                           normalizeRemotePath(parent);
            }();
            // One stat of the parent usually settles it; the path is walked
            // from the root, creating what is missing, only when it is not
            // there. The root always is, and so is the folder of a file that
            // was just found.
            bool parentExists = exists || parent == QStringLiteral("/");
            if (caps.can_mkdir && !parentExists && !parent.isEmpty() &&
                parent != QStringLiteral(".") && !parentCreatedByDependency) {
                openscp::FileInfo parentInfo{};
                std::string parentError;
                parentExists = workerClient->stat(parent.toStdString(),
                                                  parentInfo, parentError);
                if (!parentError.empty()) {
                    err = parentError;
                    return PrecheckOutcome::Error;
                }
                if (parentExists && !parentInfo.is_dir) {
                    err = QCoreApplication::translate(
                              "TransferManager",
                              "This is not a folder on the server: %1")
                              .arg(parent)
                              .toUtf8()
                              .toStdString();
                    return PrecheckOutcome::Error;
                }
            }
            if (caps.can_mkdir && !parent.isEmpty() &&
                parent != QStringLiteral(".") && !parentCreatedByDependency &&
                !parentExists) {
                QString current = QStringLiteral("/");
                const QStringList pieces =
                    parent.split('/', Qt::SkipEmptyParts);
                for (const QString &piece : pieces) {
                    const QString next =
                        current == QStringLiteral("/")
                            ? current + piece
                            : current + QStringLiteral("/") + piece;
                    bool componentIsDirectory = false;
                    std::string componentExistsError;
                    const bool componentExists = workerClient->exists(
                        next.toStdString(), componentIsDirectory,
                        componentExistsError);
                    if (!componentExistsError.empty()) {
                        err = componentExistsError;
                        return PrecheckOutcome::Error;
                    }
                    if (!componentExists) {
                        if (!workerClient->mkdir(next.toStdString(), err, 0755))
                            return PrecheckOutcome::Error;
                    } else if (!componentIsDirectory) {
                        err = QCoreApplication::translate(
                                  "TransferManager",
                                  "This is not a folder on the server: %1")
                                  .arg(next)
                                  .toUtf8()
                                  .toStdString();
                        return PrecheckOutcome::Error;
                    }
                    current = next;
                }
            }
        }
    } else {
        std::string directoryError;
        if (!openscp::localfiles::ensureLocalDirectories(
                QFileInfo(task.dst).dir().absolutePath().toStdString(),
                directoryError)) {
            err = QCoreApplication::translate(
                      "TransferManager",
                      "Could not create the folder on this computer")
                      .toUtf8()
                      .toStdString() +
                  ": " + directoryError;
            return PrecheckOutcome::LocalError;
        }
        // Checked once the folders exist, because another download may have
        // just created one of them under its own spelling.
        if (const QString folder = folderUnderAnotherName(task);
            !folder.isEmpty()) {
            err = QCoreApplication::translate(
                      "TransferManager",
                      "The folder “%1” would merge with another one. Their "
                      "names differ only in capital letters, and this disk "
                      "takes them as the same.")
                      .arg(folder)
                      .toUtf8()
                      .toStdString();
            return PrecheckOutcome::LocalError;
        }
        const QFileInfo localInfo(task.dst);
        if (existsUnderAnotherName(localInfo)) {
            // Two remote names that differ only in case meet in one local
            // file on a volume that ignores case. Whatever the policy, the
            // download takes a free name, so that neither file replaces the
            // other.
            if (!chooseRenamedDestination(task, workerClient, err))
                return PrecheckOutcome::LocalError;
            publishUpdated({task.taskId});
            resume = false;
        } else if (localInfo.exists()) {
            openscp::FileInfo remoteInfo{};
            std::string statError;
            const bool hasRemoteInfo =
                caps.can_stat && caps.can_read_metadata &&
                workerClient->stat(task.src.toStdString(), remoteInfo,
                                   statError);
            const auto decision = resolveConflict(
                task, caps.can_resume_download, localInfo.fileName(),
                hasRemoteInfo ? conflictFile(remoteInfo) : ConflictFile{},
                conflictFile(localInfo));
            if (decision.canceled)
                return PrecheckOutcome::Canceled;
            if (decision.policy == Policy::Skip)
                return PrecheckOutcome::Skipped;
            if (decision.policy == Policy::Rename) {
                if (!chooseRenamedDestination(task, workerClient, err))
                    return PrecheckOutcome::LocalError;
                publishUpdated({task.taskId});
            }
            resume = decision.policy == Policy::Resume ||
                     (decision.policy == Policy::Overwrite && task.resumeHint);
        }
    }
    const bool canResume = task.type == TransferTask::Type::Upload
                               ? caps.can_resume_upload
                               : caps.can_resume_download;
    if (resume && !canResume)
        resume = false;
    return PrecheckOutcome::Continue;
}

void TransferManager::updateProgress(quint64 taskId, std::size_t done,
                                     std::size_t total, double measuredKBps,
                                     int etaSeconds) {
    std::lock_guard<std::mutex> lock(mtx_);
    TransferTask *task = taskForIdLocked(taskId);
    if (!task)
        return;
    task->progress = total > 0 ? static_cast<int>((done * 100) / total) : 0;
    task->bytesDone = done;
    task->bytesTotal = total;
    if (measuredKBps > 0)
        task->currentSpeedKBps = measuredKBps;
    task->etaSeconds = etaSeconds;
}

// Some servers list a link as the folder it leads to, and deleting the files
// it seems to hold would empty that other folder. So the folders that go with
// an entry are first deleted as links, from the outermost. Behind a link that
// went, the entry is not found, which counts as deleted.
bool TransferManager::deleteFoldersThatAreLinks(const TransferTask &task,
                                                openscp::RemoteClient &client,
                                                std::string &err) const {
    const auto parentOf = [](const QString &path) {
        return path.left(path.lastIndexOf(QLatin1Char('/')));
    };
    QStringList folders;
    QString folder = task.type == TransferTask::Type::DeleteRemoteDirectory
                         ? task.dst
                         : parentOf(task.dst);
    while (folder == task.src ||
           folder.startsWith(task.src + QLatin1Char('/'))) {
        folders.prepend(folder);
        folder = parentOf(folder);
    }

    // The deletion before this one did it for the folders that both share.
    QString previous;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        const TransferTask *dependency = taskForIdLocked(task.dependsOnTaskId);
        if (dependency && dependency->status == Status::Done &&
            dependency->src == task.src)
            previous = dependency->dst;
    }
    for (const QString &path : std::as_const(folders)) {
        if (previous.startsWith(path + QLatin1Char('/')) ||
            client.removeLink(path.toStdString(), err) || err.empty())
            continue;
        if (client.lastOperationError().kind !=
            openscp::RemoteErrorKind::NotFound)
            return false;
        err.clear();
    }
    return true;
}

bool TransferManager::runTransferAttempt(
    TransferTask &task,
    const std::shared_ptr<openscp::RemoteClient> &workerClient,
    const std::shared_ptr<const TransferTaskControls::Signals> &taskSignals,
    bool resume, std::string &err) {
    if ((task.type == TransferTask::Type::DeleteRemoteFile ||
         task.type == TransferTask::Type::DeleteRemoteDirectory) &&
        !deleteFoldersThatAreLinks(task, *workerClient, err))
        return false;

    // The executor asks these for every chunk, so they read the running
    // task's signals instead of taking the queue mutex.
    const auto stopRequested = [this, taskSignals] {
        return shuttingDown_.load() || paused_.load() ||
               taskSignals->stopRequested.load();
    };
    TransferExecutor::Callbacks callbacks;
    callbacks.shouldCancel = stopRequested;
    callbacks.acquireGlobalBandwidth = [this, stopRequested](quint64 bytes) {
        return bandwidthLimiter_.acquire(bytes, stopRequested);
    };
    callbacks.taskSpeedLimitKBps = [taskSignals] {
        return taskSignals->speedLimitKBps.load();
    };

    // Progress stays on this worker until the executor publishes it, and the
    // last report is stored once the attempt ends.
    struct {
        std::size_t done = 0;
        std::size_t total = 0;
        double measuredKBps = 0;
        int etaSeconds = -1;
        bool unstored = false;
    } latest;
    callbacks.progress = [this, &latest, taskId = task.taskId](
                             std::size_t done, std::size_t total,
                             double measuredKBps, int etaSeconds,
                             bool publishNow) {
        latest.done = done;
        latest.total = total;
        if (measuredKBps > 0)
            latest.measuredKBps = measuredKBps;
        latest.etaSeconds = etaSeconds;
        latest.unstored = !publishNow;
        if (!publishNow)
            return;
        updateProgress(taskId, done, total, latest.measuredKBps, etaSeconds);
        publishProgress({taskId});
    };
    const QString origin = [this] {
        std::lock_guard<std::mutex> lock(mtx_);
        return downloadOrigin_;
    }();
    callbacks.downloaded = [&origin, &task] {
        openscpui::markDownloadedFile(task.dst, origin);
    };
    const bool succeeded =
        TransferExecutor::run(task, workerClient, resume, err, callbacks);
    if (latest.unstored) {
        updateProgress(task.taskId, latest.done, latest.total,
                       latest.measuredKBps, latest.etaSeconds);
    }
    return succeeded;
}

void TransferManager::executeTask(WorkerSlot &slot, TransferTask task,
                                  std::stop_token stopToken) {
    const qint64 precheckStarted = QDateTime::currentMSecsSinceEpoch();
    qint64 precheckDone = precheckStarted;
    qint64 transferStarted = 0;
    quint64 generation = 0;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        generation = sessionGeneration_;
    }

    auto finish = [&]() {
        finishWorkerTask(task.taskId, precheckDone - precheckStarted,
                         transferStarted);
    };
    auto markStopped = [&]() {
        // interrupt() leaves backend-specific connection state undefined.
        // Never hand an interrupted client to the next task in this slot.
        invalidateWorkerClient(slot);
        std::lock_guard<std::mutex> lock(mtx_);
        TransferTask *storedTask = taskForIdLocked(task.taskId);
        if (!storedTask)
            return;
        if (taskControls_.isCanceled(task.taskId))
            transitionToCanceled(*storedTask,
                                 QDateTime::currentMSecsSinceEpoch());
        else if (storedTask->status != Status::WaitingForConnection)
            transitionToPaused(*storedTask);
    };
    // A retry continues the partial data of the run, unless the data is what
    // failed. A run that the connection stopped before it moved anything
    // keeps the partial data of an earlier one; after any other failure the
    // next run starts over, since resuming may be what failed, as with a
    // partial file larger than the one it continues.
    auto markError = [&](const QString &reason, bool resumable,
                         bool connectionLost) {
        std::lock_guard<std::mutex> lock(mtx_);
        TransferTask *storedTask = taskForIdLocked(task.taskId);
        if (storedTask) {
            transitionToError(*storedTask, reason,
                              QDateTime::currentMSecsSinceEpoch());
            storedTask->resumeHint =
                resumable && (keepsPartialData(*storedTask) ||
                              (connectionLost && storedTask->resumeHint));
        }
    };

    std::shared_ptr<openscp::RemoteClient> client;
    openscp::ProtocolCapabilities caps{};
    bool prechecked = task.phase != TransferPhase::Transfer ||
                      task.type == TransferTask::Type::CreateLocalDirectory ||
                      task.type == TransferTask::Type::CreateRemoteDirectory ||
                      task.type == TransferTask::Type::DeleteLocalFile ||
                      task.type == TransferTask::Type::DeleteLocalDirectory ||
                      task.type == TransferTask::Type::DeleteRemoteFile ||
                      task.type == TransferTask::Type::DeleteRemoteDirectory;
    bool resume = task.resumeHint;

    constexpr int maxAutomaticAttempts = 3;
    task.maxAttempts = maxAutomaticAttempts;
    // Each run gets its own automatic retries. Pausing, reconnecting or
    // restarting must not spend the attempts of the next run.
    for (int attempt = 1; attempt <= maxAutomaticAttempts; ++attempt) {
        if (stopToken.stop_requested() || shouldCancel(task.taskId)) {
            markStopped();
            publishUpdated({task.taskId});
            finish();
            return;
        }
        bool taskMissing = false;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            TransferTask *storedTask = taskForIdLocked(task.taskId);
            if (!storedTask) {
                // Active tasks cannot normally disappear; leave the lock
                // before finalization in case an embedding removed one.
                taskMissing = true;
            } else {
                setTaskStatusLocked(*storedTask, Status::Running);
                storedTask->attempts = attempt;
                storedTask->maxAttempts = maxAutomaticAttempts;
                storedTask->nextRetryAtMs = 0;
                storedTask->error.clear();
                task.attempts = attempt;
            }
        }
        if (taskMissing) {
            finish();
            return;
        }
        publishUpdated({task.taskId});

        std::string error;
        openscp::RemoteError operationError{};
        bool connectionFailed = false;
        client = workerClient(slot, task.taskId, generation, error,
                              connectionFailed);
        if (!client && connectionFailed && !shouldCancel(task.taskId)) {
            // A connection failure is not the task's: it keeps its attempts,
            // and an outage stops the queue instead of failing every task.
            handleWorkerConnectionFailure(slot, task.taskId, generation, error);
            finish();
            return;
        }
        bool failed = !client;
        if (client)
            caps = client->capabilities();

        if (!failed && !prechecked) {
            const PrecheckOutcome outcome =
                precheckTask(task, client, caps, resume, error);
            precheckDone = QDateTime::currentMSecsSinceEpoch();
            if (outcome == PrecheckOutcome::Canceled) {
                markStopped();
                publishUpdated({task.taskId});
                finish();
                return;
            }
            if (outcome == PrecheckOutcome::Skipped) {
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    TransferTask *storedTask = taskForIdLocked(task.taskId);
                    if (storedTask) {
                        if (!isTerminalTransferStatus(storedTask->status))
                            ++terminalTaskCount_;
                        setTaskStatusLocked(*storedTask, Status::Skipped);
                        setTaskPhaseLocked(*storedTask,
                                           TransferPhase::Finished);
                        storedTask->finishedAtMs =
                            QDateTime::currentMSecsSinceEpoch();
                        storedTask->error.clear();
                    }
                }
                publishUpdated({task.taskId});
                finish();
                return;
            }
            failed = outcome == PrecheckOutcome::Error ||
                     outcome == PrecheckOutcome::LocalError;
            prechecked = !failed;
            if (failed && client)
                operationError = outcome == PrecheckOutcome::LocalError
                                     ? localFailure(error)
                                     : client->lastOperationError();
        }

        if (!failed && task.phase == TransferPhase::Transfer) {
            transferStarted = QDateTime::currentMSecsSinceEpoch();
            failed = !runTransferAttempt(task, client, slot.taskSignals, resume,
                                         error);
            const bool localTask =
                task.type == TransferTask::Type::CreateLocalDirectory ||
                task.type == TransferTask::Type::DeleteLocalFile ||
                task.type == TransferTask::Type::DeleteLocalDirectory;
            if (failed)
                operationError = localTask ? localFailure(error)
                                           : client->lastOperationError();
            if (failed &&
                (task.type == TransferTask::Type::DeleteRemoteFile ||
                 task.type == TransferTask::Type::DeleteRemoteDirectory) &&
                operationError.kind == openscp::RemoteErrorKind::None) {
                // A backend without structured failure metadata cannot prove
                // whether a failed remote mutation reached the server. Never
                // retry it blindly.
                operationError.kind = openscp::RemoteErrorKind::RemoteIo;
                operationError.message = error;
                operationError.commit_uncertain = true;
            }
            if (!failed) {
                task.phase = task.postAction == TransferPostAction::DeleteSource
                                 ? TransferPhase::DeleteSource
                                 : TransferPhase::Finished;
                bool deferredCleanup = false;
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    TransferTask *storedTask = taskForIdLocked(task.taskId);
                    if (storedTask) {
                        setTaskPhaseLocked(*storedTask, task.phase);
                        storedTask->localSourceIdentity =
                            task.localSourceIdentity;
                        if (task.type == TransferTask::Type::Upload &&
                            task.phase == TransferPhase::DeleteSource) {
                            const std::string source =
                                localUploadSourceKey(task);
                            if (reservedPaths_.count(source) ||
                                hasOtherLocalSourceUserLocked(task)) {
                                // Let queued and running users finish before
                                // the move can remove their local source.
                                storedTask->attempts = 0;
                                transitionToQueued(
                                    *storedTask,
                                    QDateTime::currentMSecsSinceEpoch(), false);
                                deferredCleanup = true;
                            } else {
                                reserveCleanupSourceLocked(task);
                            }
                        }
                    }
                }
                if (deferredCleanup) {
                    // The worker releases its destination reservation before
                    // the cleanup phase is scheduled again.
                    publishUpdated({task.taskId});
                    finish();
                    return;
                }
            }
        }

        if (!failed && shouldCancel(task.taskId)) {
            markStopped();
            publishUpdated({task.taskId});
            finish();
            return;
        }

        if (!failed && task.phase == TransferPhase::DeleteSource) {
            if (!TransferExecutor::runPostAction(task, client,
                                                 transferStarted == 0, error)) {
                operationError = client ? client->lastOperationError()
                                        : openscp::RemoteError{};
                if (isTransportFailure(operationError, error))
                    invalidateWorkerClient(slot);
                QString reason = errorForUi(error, operationError, task);
                // The server only says why it did not delete the original.
                if (task.type == TransferTask::Type::Download &&
                    error == operationError.message)
                    reason = QCoreApplication::translate(
                                 "TransferManager",
                                 "The download is done, but the original could "
                                 "not be deleted from the server.") +
                             "\n" + reason;
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    TransferTask *storedTask = taskForIdLocked(task.taskId);
                    if (storedTask) {
                        if (!isTerminalTransferStatus(storedTask->status))
                            ++terminalTaskCount_;
                        setTaskStatusLocked(*storedTask, Status::Warning);
                        setTaskPhaseLocked(*storedTask,
                                           TransferPhase::DeleteSource);
                        storedTask->commitUncertain =
                            operationError.commit_uncertain;
                        storedTask->error =
                            operationError.commit_uncertain
                                ? QCoreApplication::translate(
                                      "TransferManager",
                                      "The copy is done, but it is not known "
                                      "whether the original was deleted. "
                                      "Refresh both folders and check it "
                                      "before you try again.")
                                : reason;
                        storedTask->finishedAtMs =
                            QDateTime::currentMSecsSinceEpoch();
                    }
                }
                publishUpdated({task.taskId});
                finish();
                return;
            }
            task.phase = TransferPhase::Finished;
        }

        if (!failed) {
            if (shouldCancel(task.taskId)) {
                markStopped();
                publishUpdated({task.taskId});
                finish();
                return;
            }
            bool stoppedDuringCompletion = false;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                TransferTask *storedTask = taskForIdLocked(task.taskId);
                if (storedTask) {
                    if (taskControls_.isCanceled(task.taskId)) {
                        transitionToCanceled(
                            *storedTask, QDateTime::currentMSecsSinceEpoch());
                        stoppedDuringCompletion = true;
                    } else if (taskControls_.isPaused(task.taskId)) {
                        transitionToPaused(*storedTask);
                        stoppedDuringCompletion = true;
                    } else {
                        transitionToDone(*storedTask,
                                         QDateTime::currentMSecsSinceEpoch());
                    }
                }
            }
            if (stoppedDuringCompletion)
                invalidateWorkerClient(slot);
            publishUpdated({task.taskId});
            finish();
            return;
        }

        if (shouldCancel(task.taskId)) {
            markStopped();
            publishUpdated({task.taskId});
            finish();
            return;
        }

        if (operationError.commit_uncertain) {
            if (isTransportFailure(operationError, error))
                invalidateWorkerClient(slot);
            {
                std::lock_guard<std::mutex> lock(mtx_);
                TransferTask *storedTask = taskForIdLocked(task.taskId);
                if (storedTask) {
                    if (!isTerminalTransferStatus(storedTask->status))
                        ++terminalTaskCount_;
                    setTaskStatusLocked(*storedTask, Status::Warning);
                    storedTask->commitUncertain = true;
                    storedTask->error = QCoreApplication::translate(
                        "TransferManager",
                        "The server did not confirm the end of this. It may "
                        "already be done: refresh the folder and check it. "
                        "OpenSCP will not repeat it by itself.");
                    storedTask->currentSpeedKBps = 0;
                    storedTask->etaSeconds = -1;
                    storedTask->finishedAtMs =
                        QDateTime::currentMSecsSinceEpoch();
                }
            }
            publishUpdated({task.taskId});
            finish();
            return;
        }

        int retryAfterMs = -1;
        const bool retryable =
            attempt < maxAutomaticAttempts &&
            shouldRetryError(operationError, error, retryAfterMs);
        if (!retryable) {
            const bool connectionLost =
                isTransportFailure(operationError, error);
            if (connectionLost)
                invalidateWorkerClient(slot);
            markError(
                error.empty() ? QCoreApplication::translate("TransferManager",
                                                            "Transfer failed")
                              : errorForUi(error, operationError, task),
                operationError.kind != openscp::RemoteErrorKind::Integrity,
                connectionLost);
            publishUpdated({task.taskId});
            finish();
            return;
        }

        if (isTransportFailure(operationError, error))
            invalidateWorkerClient(slot);
        const int exponentialMs = attempt == 1 ? 1000 : 2000;
        const int backoffMs =
            exponentialMs + (QRandomGenerator::global()->bounded(251));
        const int delayMs =
            retryAfterMs >= 0
                ? std::max(backoffMs, std::min(retryAfterMs, 60000))
                : backoffMs;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            TransferTask *storedTask = taskForIdLocked(task.taskId);
            if (storedTask) {
                setTaskStatusLocked(*storedTask, Status::RetryWaiting);
                storedTask->error =
                    QCoreApplication::translate(
                        "TransferManager",
                        "Temporary failure. Retrying automatically…") +
                    "\n" + errorForUi(error, operationError, task);
                storedTask->nextRetryAtMs =
                    QDateTime::currentMSecsSinceEpoch() + delayMs;
            }
        }
        publishUpdated({task.taskId});
        if (!waitForRetry(task.taskId, delayMs, stopToken)) {
            markStopped();
            publishUpdated({task.taskId});
            finish();
            return;
        }
        const bool canResume = task.type == TransferTask::Type::Upload
                                   ? caps.can_resume_upload
                                   : (task.type == TransferTask::Type::Download
                                          ? caps.can_resume_download
                                          : false);
        if (canResume)
            resume = true;
    }

    markError(QCoreApplication::translate("TransferManager", "Transfer failed"),
              true, true);
    publishUpdated({task.taskId});
    finish();
}

QVector<quint64> TransferManager::pruneTerminalHistoryLocked(
    const QVector<quint64> &justCanceled) {
    if (terminalTaskCount_ <= terminalHistoryPruneAt_)
        return {};

    // Each kind keeps its own newest entries, so a burst of successes or
    // cancellations does not evict the errors the user has not seen yet.
    enum History : std::size_t { Completed, Failed, Canceled, KindCount };
    struct Finished {
        qint64 finishedAtMs = 0;
        quint64 taskId = 0;
    };
    const QSet<quint64> keep(justCanceled.cbegin(), justCanceled.cend());
    std::array<std::size_t, KindCount> counts{};
    std::array<std::vector<Finished>, KindCount> candidates;
    for (const auto &taskNode : queueStore_.nodes()) {
        const TransferTask &task = *taskNode;
        if (!isTerminalTransferStatus(task.status))
            continue;
        // A failed source cleanup or an uncertain commit needs the user.
        if (task.commitUncertain || (task.status == Status::Warning &&
                                     task.phase == TransferPhase::DeleteSource))
            continue;
        const History history =
            task.status == Status::Done || (task.status == Status::Skipped &&
                                            !task.skippedByFailedDependency)
                ? Completed
                : (task.status == Status::Canceled ? Canceled : Failed);
        ++counts[history];
        if (!activeTaskIds_.count(task.taskId) && !keep.contains(task.taskId))
            candidates[history].push_back({task.finishedAtMs, task.taskId});
    }

    QSet<quint64> expired;
    for (std::size_t history = 0; history < KindCount; ++history) {
        const std::size_t limit = kMaxTerminalHistory;
        if (counts[history] <= limit)
            continue;
        auto &entries = candidates[history];
        const std::size_t excess =
            std::min(counts[history] - limit, entries.size());
        const auto oldestEnd =
            entries.begin() + static_cast<std::ptrdiff_t>(excess);
        std::nth_element(entries.begin(), oldestEnd, entries.end(),
                         [](const Finished &left, const Finished &right) {
                             return std::tie(left.finishedAtMs, left.taskId) <
                                    std::tie(right.finishedAtMs, right.taskId);
                         });
        for (auto entry = entries.begin(); entry != oldestEnd; ++entry)
            expired.insert(entry->taskId);
    }

    QVector<quint64> removed;
    if (!expired.isEmpty()) {
        for (const auto &taskNode :
             removeInactiveTasksLocked([&expired](const TransferTask &task) {
                 return expired.contains(task.taskId);
             })) {
            removed.push_back(taskNode->taskId);
        }
    }
    // Walk the queue again only after another batch has finished, even when
    // kept entries leave the history above its bound.
    terminalHistoryPruneAt_ =
        std::max(kMaxTerminalHistory, terminalTaskCount_) +
        kTerminalHistoryPruneBatch;
    return removed;
}

void TransferManager::finishWorkerTask(quint64 taskId, qint64 precheckMs,
                                       qint64 transferStartedMs) {
    Status finalStatus = Status::Error;
    quint64 bytesDone = 0;
    qint64 queueLatency = 0;
    QVector<quint64> removed;
    QVector<quint64> dependencySkipped;
    bool requeued = false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        TransferTask *storedTask = taskForIdLocked(taskId);
        if (storedTask) {
            auto &task = *storedTask;
            finalStatus = task.status;
            bytesDone = task.bytesDone;
            if (task.queuedAtMs > 0 && task.startedAtMs >= task.queuedAtMs) {
                queueLatency = task.startedAtMs - task.queuedAtMs;
            }
            // A resume can arrive while the task is still active, after its
            // pause or after a failed connection left it waiting; unless the
            // connection failed again since, it runs once more.
            if (resumeRequestedTasks_.erase(taskId) &&
                (task.status == Status::Paused ||
                 (task.status == Status::WaitingForConnection &&
                  !connectionSuspended_))) {
                taskControls_.resume(taskId);
                transitionToQueued(task, QDateTime::currentMSecsSinceEpoch(),
                                   true);
                requeued = true;
            }
        }
        releaseRunningTaskLocked(taskId);
        if (finalStatus == Status::Error || finalStatus == Status::Canceled ||
            finalStatus == Status::Warning) {
            dependencySkipped = skipDependentsOfFailedLocked(
                {taskId}, QDateTime::currentMSecsSinceEpoch());
        }
        removed = pruneTerminalHistoryLocked();
    }
    idleCv_.notify_all();
    workCv_.notify_all();
    if (requeued)
        publishUpdated({taskId});
    if (!dependencySkipped.isEmpty())
        publishUpdated(dependencySkipped);
    if (!removed.isEmpty())
        publishRemoved(removed);

    const qint64 transferMs =
        transferStartedMs > 0
            ? QDateTime::currentMSecsSinceEpoch() - transferStartedMs
            : 0;
    if (finalStatus != Status::Queued)
        recordCompletionMetrics(taskId, finalStatus, bytesDone, queueLatency,
                                precheckMs, transferMs);
}

void TransferManager::recordCompletionMetrics(quint64 taskId, Status status,
                                              quint64 bytesDone,
                                              qint64 queueLatencyMs,
                                              qint64 precheckMs,
                                              qint64 transferMs) {
    queueLatencyMs = std::max<qint64>(0, queueLatencyMs);
    precheckMs = std::max<qint64>(0, precheckMs);
    transferMs = std::max<qint64>(0, transferMs);
    qCInfo(ocXfer) << "task metrics"
                   << "taskId=" << taskId << "status=" << statusName(status)
                   << "queueLatencyMs=" << queueLatencyMs
                   << "precheckMs=" << precheckMs << "transferMs=" << transferMs
                   << "bytesDone=" << bytesDone;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    std::lock_guard<std::mutex> lock(perfMtx_);
    ++perfCompletedTasks_;
    if (now - perfLastLogAtMs_ < 10000 && perfCompletedTasks_ % 10 != 0) {
        return;
    }
    perfLastLogAtMs_ = now;
    qCInfo(ocXfer) << "queue metrics aggregate"
                   << "completedTasks=" << perfCompletedTasks_
                   << "runningCounter=" << running_.load();
}

// Notifications and persistence

void TransferManager::publishAdded(const QVector<quint64> &ids) {
    if (ids.isEmpty())
        return;
    emit tasksAdded(ids);
    schedulePersistence();
}

void TransferManager::publishUpdated(const QVector<quint64> &ids) {
    if (ids.isEmpty())
        return;
    emit tasksUpdated(ids);
    schedulePersistence();
}

void TransferManager::publishProgress(const QVector<quint64> &ids) {
    if (ids.isEmpty())
        return;
    emit tasksUpdated(ids);
}

void TransferManager::publishRemoved(const QVector<quint64> &ids) {
    if (ids.isEmpty())
        return;
    emit tasksRemoved(ids);
    schedulePersistence();
}

void TransferManager::schedulePersistence() {
    {
        std::lock_guard<std::mutex> lock(persistenceMutex_);
        if (!persistenceEnabled_ || persistenceBlocked_ || !persistenceTimer_) {
            return;
        }
    }
    if (QThread::currentThread() == thread()) {
        restartPersistenceTimer();
        return;
    }
    QMetaObject::invokeMethod(
        this, [this] { restartPersistenceTimer(); }, Qt::QueuedConnection);
}

void TransferManager::restartPersistenceTimer() {
    std::lock_guard<std::mutex> lock(persistenceMutex_);
    if (!persistenceEnabled_ || persistenceBlocked_ || !persistenceTimer_)
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!persistenceTimer_->isActive()) {
        persistencePendingSinceMs_ = now;
        persistenceTimer_->start();
        return;
    }
    // Waiting for a pause in the changes, unless the deadline has passed and
    // the save that is already due should just happen.
    const qint64 deadlineMs = std::clamp<qint64>(
        persistedTaskCount_, kPersistenceDeadlineMs, kPersistenceMaxDeadlineMs);
    if (now - persistencePendingSinceMs_ < deadlineMs)
        persistenceTimer_->start();
}

void TransferManager::writeQueueSnapshot() {
    // The writer thread serializes and writes, so this only copies.
    auto snapshot = persistedSnapshot(true);
    if (!snapshot)
        return;
    {
        std::lock_guard<std::mutex> lock(persistenceMutex_);
        persistedTaskCount_ = snapshot->size();
    }
    persistenceWriter_.save(std::move(*snapshot));
}

bool TransferManager::enablePersistence(const QString &path) {
    QString resolved = path;
    if (resolved.isEmpty()) {
        // The queue names this computer's paths, so on Windows it stays out
        // of the roaming profile; elsewhere both locations are the same.
        const QString dataDir = QStandardPaths::writableLocation(
            QStandardPaths::AppLocalDataLocation);
        if (dataDir.isEmpty()) {
            emit persistenceWarning(
                tr("There is no folder to save the transfers in."));
            return false;
        }
        resolved =
            QDir(dataDir).filePath(QStringLiteral("transfer-queue-v1.json"));
    }
    {
        std::lock_guard<std::mutex> lock(persistenceMutex_);
        persistencePath_ = QDir::cleanPath(resolved);
        persistenceEnabled_ = true;
        persistenceBlocked_ = false;
        persistenceWriter_.setPath(persistencePath_);
    }
    {
        // A new file has seen no snapshot yet.
        std::lock_guard<std::mutex> lock(mtx_);
        lastPersistedFingerprint_.reset();
    }

    QString warning;
    const bool restored = restorePersistenceFile(warning);
    if (!warning.isEmpty())
        emit persistenceWarning(warning);
    return restored;
}

bool TransferManager::restorePersistenceFile(QString &warning) {
    QString path;
    {
        std::lock_guard<std::mutex> lock(persistenceMutex_);
        path = persistencePath_;
    }
    auto result = TransferQueuePersistence::load(path);
    if (result.shouldBlockWrites()) {
        std::lock_guard<std::mutex> lock(persistenceMutex_);
        persistenceBlocked_ = true;
    }
    warning = result.warning;
    if (!result.succeeded())
        return false;

    QVector<quint64> ids;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!queueStore_.nodes().empty()) {
            warning = tr("The saved transfers were not added, because there "
                         "are already others in the queue.");
            return false;
        }
        queueStore_.nodes().reserve(
            static_cast<std::size_t>(result.tasks.size()));
        for (auto &task : result.tasks)
            appendTaskLocked(std::move(task));
        for (const auto &taskNode : queueStore_.nodes()) {
            const TransferTask &task = *taskNode;
            ids.push_back(task.taskId);
            nextId_ = std::max(nextId_, task.taskId + 1);
            nextBatchId_ = std::max(nextBatchId_, task.batchId + 1);
            // Only copies carry their batch's conflict choice.
            if (task.type == TransferTask::Type::Upload ||
                task.type == TransferTask::Type::Download) {
                conflictCoordinator_.ensureBatchPolicy(task.batchId,
                                                       task.conflictPolicy);
            }
            taskControls_.pause(task.taskId);
        }
        rebuildTaskLookupLocked();
    }
    if (!ids.isEmpty())
        publishAdded(ids);
    return true;
}

std::optional<QVector<TransferTask>>
TransferManager::persistedSnapshot(bool onlyIfChanged) {
    {
        std::lock_guard<std::mutex> lock(persistenceMutex_);
        if (!persistenceEnabled_ || persistenceBlocked_)
            return std::nullopt;
    }
    std::lock_guard<std::mutex> lock(mtx_);
    // Hashing the saved fields is far cheaper than copying, serializing and
    // writing the queue. attempts is left out: a retry alone is not worth a
    // rewrite, and the next save carries it.
    std::size_t fingerprint = 0;
    for (const auto &taskNode : queueStore_.nodes()) {
        const TransferTask &task = *taskNode;
        if (!TransferQueuePersistence::isPersisted(task))
            continue;
        fingerprint = qHashMulti(
            fingerprint, task.taskId, task.batchId, task.dependsOnTaskId,
            task.waitsForBatch, static_cast<int>(task.type), task.sessionKey,
            task.src, task.dst, task.partialSuffix, task.resumeHint,
            task.speedLimitKBps, task.maxAttempts,
            static_cast<int>(task.operation),
            static_cast<int>(task.conflictPolicy), static_cast<int>(task.phase),
            task.commitUncertain, task.queuedAtMs);
    }
    if (onlyIfChanged && lastPersistedFingerprint_ == fingerprint)
        return std::nullopt;
    lastPersistedFingerprint_ = fingerprint;
    QVector<TransferTask> snapshot;
    for (const auto &taskNode : queueStore_.nodes()) {
        if (TransferQueuePersistence::isPersisted(*taskNode))
            snapshot.push_back(*taskNode);
    }
    return snapshot;
}

void TransferManager::persistNow() {
    if (auto snapshot = persistedSnapshot())
        persistenceWriter_.saveAndWait(std::move(*snapshot));
}
