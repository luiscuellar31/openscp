#include "logic/transfers/TransferQueuePersistence.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QSet>

#include <chrono>
#include <limits>
#include <optional>
#include <thread>

namespace {

using Policy = TransferConflictPolicy;
using Status = TransferTask::Status;

// Room for kMaxPersistedTasks tasks with paths of about 170 characters.
constexpr qint64 kMaxPersistenceBytes = 64 * 1024 * 1024;
constexpr qsizetype kMaxPersistedTasks = 100'000;
// Fewer bytes than a task takes besides its paths and session key, so a
// queue that cannot fit is rejected without serializing it.
constexpr qint64 kMinSerializedTaskBytes = 200;
constexpr int kSchemaVersion = 1;
// Written only when a task waits for its batch, so builds that predate batch
// waiting preserve the file instead of running those tasks without waiting.
constexpr int kBatchWaitSchemaVersion = 2;

QString policyName(Policy policy) {
    switch (policy) {
    case Policy::Overwrite:
        return QStringLiteral("overwrite");
    case Policy::Skip:
        return QStringLiteral("skip");
    case Policy::Resume:
        return QStringLiteral("resume");
    case Policy::Rename:
        return QStringLiteral("rename");
    case Policy::NewerOnly:
        return QStringLiteral("newer-only");
    case Policy::Ask:
        return QStringLiteral("ask");
    }
    return QStringLiteral("ask");
}

std::optional<Policy> policyFromName(const QString &name) {
    if (name == QStringLiteral("overwrite"))
        return Policy::Overwrite;
    if (name == QStringLiteral("skip"))
        return Policy::Skip;
    if (name == QStringLiteral("resume"))
        return Policy::Resume;
    if (name == QStringLiteral("rename"))
        return Policy::Rename;
    if (name == QStringLiteral("newer-only"))
        return Policy::NewerOnly;
    if (name == QStringLiteral("ask"))
        return Policy::Ask;
    return std::nullopt;
}

QString operationName(TransferOperation operation) {
    return operation == TransferOperation::Move ? QStringLiteral("move")
                                                : QStringLiteral("copy");
}

std::optional<TransferOperation> operationFromName(const QString &name) {
    if (name == QStringLiteral("copy"))
        return TransferOperation::Copy;
    if (name == QStringLiteral("move"))
        return TransferOperation::Move;
    return std::nullopt;
}

QString phaseName(TransferPhase phase) {
    switch (phase) {
    case TransferPhase::DeleteSource:
        return QStringLiteral("delete-source");
    case TransferPhase::Finished:
        return QStringLiteral("finished");
    case TransferPhase::Transfer:
        return QStringLiteral("transfer");
    }
    return QStringLiteral("transfer");
}

std::optional<TransferPhase> phaseFromName(const QString &name) {
    if (name == QStringLiteral("delete-source"))
        return TransferPhase::DeleteSource;
    if (name == QStringLiteral("finished"))
        return TransferPhase::Finished;
    if (name == QStringLiteral("transfer"))
        return TransferPhase::Transfer;
    return std::nullopt;
}

std::optional<quint64> parseTaskId(const QJsonValue &value) {
    if (!value.isString())
        return std::nullopt;
    bool parsedSuccessfully = false;
    const quint64 parsed = value.toString().toULongLong(&parsedSuccessfully);
    constexpr quint64 maxRestorableId =
        static_cast<quint64>((std::numeric_limits<qint64>::max)()) - 1;
    return parsedSuccessfully && parsed != 0 && parsed <= maxRestorableId
               ? std::optional<quint64>(parsed)
               : std::nullopt;
}

// The suffix of a saved upload that names none.
QString defaultPartialSuffix() {
    return QString::fromLatin1(openscp::kPartialSuffix);
}

bool hasCurrentTaskFormat(const QJsonObject &object) {
    return object.value(QStringLiteral("id")).isString() &&
           object.value(QStringLiteral("batchId")).isString() &&
           object.value(QStringLiteral("type")).isString() &&
           object.value(QStringLiteral("sessionKey")).isString() &&
           object.value(QStringLiteral("source")).isString() &&
           object.value(QStringLiteral("destination")).isString() &&
           object.value(QStringLiteral("resumeHint")).isBool() &&
           object.value(QStringLiteral("speedLimitKBps")).isDouble() &&
           object.value(QStringLiteral("attempts")).isDouble() &&
           object.value(QStringLiteral("maxAttempts")).isDouble() &&
           object.value(QStringLiteral("operation")).isString() &&
           object.value(QStringLiteral("conflictPolicy")).isString() &&
           object.value(QStringLiteral("phase")).isString() &&
           object.value(QStringLiteral("commitUncertain")).isBool() &&
           object.value(QStringLiteral("queuedAtMs")).isString() &&
           (!object.contains(QStringLiteral("dependsOnTaskId")) ||
            object.value(QStringLiteral("dependsOnTaskId")).isString()) &&
           (!object.contains(QStringLiteral("waitsForBatch")) ||
            object.value(QStringLiteral("waitsForBatch")).isBool()) &&
           (!object.contains(QStringLiteral("partialSuffix")) ||
            object.value(QStringLiteral("partialSuffix")).isString());
}

QString typeName(TransferTask::Type type) {
    switch (type) {
    case TransferTask::Type::Upload:
        return QStringLiteral("upload");
    case TransferTask::Type::Download:
        return QStringLiteral("download");
    case TransferTask::Type::CreateLocalDirectory:
        return QStringLiteral("local-directory");
    case TransferTask::Type::CreateRemoteDirectory:
        return QStringLiteral("remote-directory");
    case TransferTask::Type::DeleteLocalFile:
        return QStringLiteral("delete-local-file");
    case TransferTask::Type::DeleteLocalDirectory:
        return QStringLiteral("delete-local-directory");
    case TransferTask::Type::DeleteRemoteFile:
        return QStringLiteral("delete-remote-file");
    case TransferTask::Type::DeleteRemoteDirectory:
        return QStringLiteral("delete-remote-directory");
    }
    return QStringLiteral("download");
}

std::optional<TransferTask::Type> typeFromName(const QString &name) {
    if (name == QStringLiteral("upload"))
        return TransferTask::Type::Upload;
    if (name == QStringLiteral("local-directory"))
        return TransferTask::Type::CreateLocalDirectory;
    if (name == QStringLiteral("remote-directory"))
        return TransferTask::Type::CreateRemoteDirectory;
    if (name == QStringLiteral("delete-local-file"))
        return TransferTask::Type::DeleteLocalFile;
    if (name == QStringLiteral("delete-local-directory"))
        return TransferTask::Type::DeleteLocalDirectory;
    if (name == QStringLiteral("delete-remote-file"))
        return TransferTask::Type::DeleteRemoteFile;
    if (name == QStringLiteral("delete-remote-directory"))
        return TransferTask::Type::DeleteRemoteDirectory;
    if (name == QStringLiteral("download"))
        return TransferTask::Type::Download;
    return std::nullopt;
}

std::optional<TransferTask> deserializeTask(const QJsonObject &object,
                                            quint64 taskId,
                                            const QString &currentSessionKey) {
    const auto type =
        typeFromName(object.value(QStringLiteral("type")).toString());
    const auto operation =
        operationFromName(object.value(QStringLiteral("operation")).toString());
    const auto conflictPolicy = policyFromName(
        object.value(QStringLiteral("conflictPolicy")).toString());
    const auto phase =
        phaseFromName(object.value(QStringLiteral("phase")).toString());
    if (!type || !operation || !conflictPolicy || !phase)
        return std::nullopt;

    const auto batchId = parseTaskId(object.value(QStringLiteral("batchId")));
    if (!batchId)
        return std::nullopt;

    quint64 dependencyId = 0;
    const QJsonValue dependencyValue =
        object.value(QStringLiteral("dependsOnTaskId"));
    if (!dependencyValue.isUndefined()) {
        const auto parsedDependency = parseTaskId(dependencyValue);
        if (!parsedDependency || *parsedDependency == taskId)
            return std::nullopt;
        dependencyId = *parsedDependency;
    }

    const int attempts = object.value(QStringLiteral("attempts")).toInt(-1);
    const int maxAttempts =
        object.value(QStringLiteral("maxAttempts")).toInt(-1);
    const int speedLimit =
        object.value(QStringLiteral("speedLimitKBps")).toInt(-1);
    bool validQueuedAt = false;
    const qint64 queuedAt = object.value(QStringLiteral("queuedAtMs"))
                                .toString()
                                .toLongLong(&validQueuedAt);
    if (attempts < 0 || maxAttempts <= 0 || attempts > maxAttempts ||
        speedLimit < 0 || !validQueuedAt || queuedAt <= 0) {
        return std::nullopt;
    }

    TransferTask task{};
    task.type = *type;
    task.taskId = taskId;
    task.batchId = *batchId;
    task.dependsOnTaskId = dependencyId;
    task.waitsForBatch = object.value(QStringLiteral("waitsForBatch")).toBool();
    task.sessionKey = object.value(QStringLiteral("sessionKey")).toString();
    task.src = object.value(QStringLiteral("source")).toString();
    task.dst = object.value(QStringLiteral("destination")).toString();
    if (task.type == TransferTask::Type::Upload) {
        task.partialSuffix = object.value(QStringLiteral("partialSuffix"))
                                 .toString(defaultPartialSuffix());
    }
    task.resumeHint = object.value(QStringLiteral("resumeHint")).toBool();
    task.speedLimitKBps = speedLimit;
    task.attempts = attempts;
    task.maxAttempts = maxAttempts;
    task.operation = *operation;
    task.conflictPolicy = *conflictPolicy;
    task.postAction = task.operation == TransferOperation::Move
                          ? TransferPostAction::DeleteSource
                          : TransferPostAction::None;
    task.phase = *phase;
    task.commitUncertain =
        object.value(QStringLiteral("commitUncertain")).toBool();
    task.queuedAtMs = queuedAt;
    task.restored = true;
    task.status = !currentSessionKey.isEmpty() && !task.sessionKey.isEmpty() &&
                          task.sessionKey != currentSessionKey
                      ? Status::WaitingForConnection
                      : Status::Paused;
    return task;
}

void markCorrupt(TransferQueuePersistence::LoadResult &result) {
    result.status = TransferQueuePersistence::LoadStatus::Corrupt;
    result.tasks.clear();
    result.warning = QCoreApplication::translate(
        "TransferManager",
        "The saved transfer queue is corrupt and was preserved without "
        "changes.");
}

QJsonObject serializeTask(const TransferTask &task) {
    QJsonObject object;
    object.insert(QStringLiteral("id"), QString::number(task.taskId));
    object.insert(QStringLiteral("batchId"), QString::number(task.batchId));
    if (task.dependsOnTaskId != 0) {
        object.insert(QStringLiteral("dependsOnTaskId"),
                      QString::number(task.dependsOnTaskId));
    }
    if (task.waitsForBatch)
        object.insert(QStringLiteral("waitsForBatch"), true);
    object.insert(QStringLiteral("type"), typeName(task.type));
    object.insert(QStringLiteral("sessionKey"), task.sessionKey);
    object.insert(QStringLiteral("source"), task.src);
    object.insert(QStringLiteral("destination"), task.dst);
    if (task.type == TransferTask::Type::Upload &&
        task.partialSuffix != defaultPartialSuffix())
        object.insert(QStringLiteral("partialSuffix"), task.partialSuffix);
    object.insert(QStringLiteral("resumeHint"), task.resumeHint);
    object.insert(QStringLiteral("speedLimitKBps"), task.speedLimitKBps);
    object.insert(QStringLiteral("attempts"), task.attempts);
    object.insert(QStringLiteral("maxAttempts"), task.maxAttempts);
    object.insert(QStringLiteral("operation"), operationName(task.operation));
    object.insert(QStringLiteral("conflictPolicy"),
                  policyName(task.conflictPolicy));
    object.insert(QStringLiteral("phase"), phaseName(task.phase));
    object.insert(QStringLiteral("commitUncertain"), task.commitUncertain);
    object.insert(QStringLiteral("queuedAtMs"),
                  QString::number(task.queuedAtMs));
    return object;
}

} // namespace

TransferQueuePersistence::LoadResult
TransferQueuePersistence::load(const QString &path,
                               const QString &currentSessionKey) {
    LoadResult result;
    QFile file(path);
    if (!file.exists())
        return result;
    if (!file.open(QIODevice::ReadOnly)) {
        result.status = LoadStatus::IoError;
        result.warning = QCoreApplication::translate(
                             "TransferManager",
                             "The saved transfer queue could not be read: %1")
                             .arg(file.errorString());
        return result;
    }

    if (file.size() > kMaxPersistenceBytes) {
        markCorrupt(result);
        return result;
    }
    const QByteArray serialized = file.read(kMaxPersistenceBytes + 1);
    if (serialized.size() > kMaxPersistenceBytes) {
        markCorrupt(result);
        return result;
    }
    if (file.error() != QFileDevice::NoError) {
        result.status = LoadStatus::IoError;
        result.warning = QCoreApplication::translate(
                             "TransferManager",
                             "The saved transfer queue could not be read: %1")
                             .arg(file.errorString());
        return result;
    }

    QJsonParseError parseError;
    const QJsonDocument document =
        QJsonDocument::fromJson(serialized, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        result.status = LoadStatus::Corrupt;
        result.warning = QCoreApplication::translate(
            "TransferManager",
            "The saved transfer queue is corrupt and was preserved without "
            "changes.");
        return result;
    }
    const QJsonObject root = document.object();
    const int schemaVersion =
        root.value(QStringLiteral("schemaVersion")).toInt(-1);
    if (schemaVersion != kSchemaVersion &&
        schemaVersion != kBatchWaitSchemaVersion) {
        result.status = LoadStatus::UnsupportedSchema;
        result.warning = QCoreApplication::translate(
            "TransferManager",
            "The saved transfer queue uses a newer format and was preserved "
            "without changes.");
        return result;
    }

    const QJsonValue tasksValue = root.value(QStringLiteral("tasks"));
    if (!tasksValue.isArray()) {
        markCorrupt(result);
        return result;
    }
    const QJsonArray tasks = tasksValue.toArray();
    if (tasks.size() > kMaxPersistedTasks) {
        markCorrupt(result);
        return result;
    }
    result.tasks.reserve(tasks.size());
    QSet<quint64> taskIds;
    for (const auto &value : tasks) {
        if (!value.isObject()) {
            markCorrupt(result);
            return result;
        }
        const QJsonObject object = value.toObject();
        if (!hasCurrentTaskFormat(object)) {
            markCorrupt(result);
            return result;
        }
        const auto taskId = parseTaskId(object.value(QStringLiteral("id")));
        if (!taskId || taskIds.contains(*taskId)) {
            markCorrupt(result);
            return result;
        }
        auto task = deserializeTask(object, *taskId, currentSessionKey);
        if (!task) {
            markCorrupt(result);
            return result;
        }
        const bool requiresSource = task->type == TransferTask::Type::Upload ||
                                    task->type == TransferTask::Type::Download;
        if (task->dst.isEmpty() || (requiresSource && task->src.isEmpty())) {
            markCorrupt(result);
            return result;
        }
        taskIds.insert(*taskId);
        result.tasks.push_back(std::move(*task));
    }
    result.status = LoadStatus::Loaded;
    return result;
}

bool TransferQueuePersistence::isPersisted(const TransferTask &task) {
    const bool cleanupPending = task.status == Status::Warning &&
                                task.phase == TransferPhase::DeleteSource;
    return !isTerminalTransferStatus(task.status) || cleanupPending;
}

TransferQueuePersistence::SaveResult
TransferQueuePersistence::save(const QString &path,
                               const QVector<TransferTask> &tasks) {
    SaveResult result;
    // An older file left in place would be restored on the next start and
    // repeat work that has finished since, so a queue too large to save
    // removes it.
    const auto rejectTooLarge = [&path, &result] {
        QFile previous(path);
        if (previous.exists() && !previous.remove()) {
            result.warning =
                QCoreApplication::translate(
                    "TransferManager",
                    "The transfer queue is too large to be saved, and "
                    "its previous copy could not be removed: %1")
                    .arg(previous.errorString());
        } else {
            result.warning = QCoreApplication::translate(
                "TransferManager",
                "The transfer queue is too large to be saved, so it "
                "will not be restored after a restart.");
        }
        return result;
    };

    qsizetype persistedCount = 0;
    qint64 minimumBytes = 0;
    for (const TransferTask &task : tasks) {
        if (!isPersisted(task))
            continue;
        ++persistedCount;
        minimumBytes += kMinSerializedTaskBytes + task.src.size() +
                        task.dst.size() + task.sessionKey.size();
    }
    if (persistedCount > kMaxPersistedTasks ||
        minimumBytes > kMaxPersistenceBytes)
        return rejectTooLarge();

    QJsonArray serialized;
    bool waitsForBatch = false;
    for (const TransferTask &task : tasks) {
        if (!isPersisted(task))
            continue;
        serialized.append(serializeTask(task));
        waitsForBatch = waitsForBatch || task.waitsForBatch;
    }

    QJsonObject root;
    root.insert(QStringLiteral("schemaVersion"),
                waitsForBatch ? kBatchWaitSchemaVersion : kSchemaVersion);
    root.insert(QStringLiteral("tasks"), serialized);
    const QByteArray data = QJsonDocument(root).toJson(QJsonDocument::Compact);
    if (data.size() > kMaxPersistenceBytes)
        return rejectTooLarge();

    const QFileInfo fileInfo(path);
    if (!QDir().mkpath(fileInfo.dir().absolutePath())) {
        result.warning = QCoreApplication::translate(
            "TransferManager",
            "The transfer queue storage directory could not be created.");
        return result;
    }
    // On Windows, any program that has the queue open, as QFile and many
    // antivirus scanners open files, makes the final rename fail until it
    // closes it, so a failed rename is tried again for a moment.
    const auto renameDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
        QSaveFile saveFile(path);
        saveFile.setDirectWriteFallback(false);
        if (!saveFile.open(QIODevice::WriteOnly)) {
            result.warning = QCoreApplication::translate(
                                 "TransferManager",
                                 "The transfer queue could not be saved: %1")
                                 .arg(saveFile.errorString());
            return result;
        }
        saveFile.setPermissions(QFileDevice::ReadOwner |
                                QFileDevice::WriteOwner);
        if (saveFile.write(data) == data.size() && saveFile.commit())
            break;
        if (saveFile.error() != QFileDevice::RenameError ||
            std::chrono::steady_clock::now() >= renameDeadline) {
            result.warning = QCoreApplication::translate(
                                 "TransferManager",
                                 "The transfer queue could not be saved: %1")
                                 .arg(saveFile.errorString());
            return result;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    QFile::setPermissions(path,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    result.succeeded = true;
    return result;
}
