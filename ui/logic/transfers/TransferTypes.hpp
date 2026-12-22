// Value types shared by the transfer queue, persistence, and views.
#pragma once

#include "logic/transfers/ConflictCoordinator.hpp"
#include "openscp/Protocol.hpp"
#include "openscp/SafeLocalFile.hpp"

#include <QString>

#include <optional>
#include <string_view>

enum class TransferOperation { Copy, Move };
enum class TransferPostAction { None, DeleteSource };
enum class TransferPhase { Transfer, DeleteSource, Finished };

struct TransferBatchOptions {
    quint64 batchId = 0;
    QString sessionKey;
    TransferOperation operation = TransferOperation::Copy;
    TransferConflictPolicy conflictPolicy = TransferConflictPolicy::Ask;
    quint64 dependsOnTaskId = 0;
    // The task runs only once every task of its batch that does not wait for
    // the batch has succeeded, and is skipped if one of them fails. Tasks
    // that wait for their batch do not wait for each other.
    bool waitForBatch = false;
};

struct TransferTask {
    enum class Type {
        Upload,
        Download,
        CreateLocalDirectory,
        CreateRemoteDirectory,
        DeleteLocalFile,
        DeleteLocalDirectory,
        DeleteRemoteFile,
        DeleteRemoteDirectory
    } type = Type::Download;

    quint64 taskId = 0;
    quint64 batchId = 0;
    quint64 dependsOnTaskId = 0;
    bool waitsForBatch = false;
    QString sessionKey;
    // For a deletion, the outermost folder that goes with it, or the entry
    // itself.
    QString src;
    QString dst;
    // What an upload's session adds to the name of its partial file, empty if
    // it writes the destination itself. A task restored before its site
    // connects still needs it, to remove its own file and no other.
    QString partialSuffix;
    bool resumeHint = false;
    int speedLimitKBps = 0;
    int progress = 0;
    quint64 bytesDone = 0;
    quint64 bytesTotal = 0;
    double currentSpeedKBps = 0.0;
    int etaSeconds = -1;
    int attempts = 0;
    int maxAttempts = 3;
    qint64 queuedAtMs = 0;
    qint64 startedAtMs = 0;
    qint64 nextRetryAtMs = 0;
    qint64 finishedAtMs = 0;
    TransferOperation operation = TransferOperation::Copy;
    TransferConflictPolicy conflictPolicy = TransferConflictPolicy::Ask;
    TransferPostAction postAction = TransferPostAction::None;
    TransferPhase phase = TransferPhase::Transfer;
    // Process-local proof for a completed upload. Restored cleanup fails
    // closed because filesystem identities can be reused after a restart.
    std::optional<openscp::localfiles::LocalFileIdentity> localSourceIdentity;
    bool commitUncertain = false;
    bool skippedByFailedDependency = false;

    enum class Status {
        Queued,
        Running,
        Paused,
        Done,
        Error,
        Canceled,
        WaitingForConnection,
        RetryWaiting,
        Skipped,
        Warning
    } status = Status::Queued;
    QString error;
};

// One task for TransferManager::enqueueTasks. Directory creation and deletes
// act on destination; uploads and downloads copy source to destination.
struct TransferRequest {
    TransferTask::Type type = TransferTask::Type::Download;
    QString source;
    QString destination;
    TransferBatchOptions options;
    // An earlier request of the same call whose task this one depends on,
    // in place of options.dependsOnTaskId.
    qsizetype dependsOnRequest = -1;
};

[[nodiscard]] constexpr bool
isTerminalTransferStatus(TransferTask::Status status) {
    using Status = TransferTask::Status;
    return status == Status::Done || status == Status::Error ||
           status == Status::Canceled || status == Status::Skipped ||
           status == Status::Warning;
}

// A task skipped because a prerequisite failed never ran, so it is a failure
// that can be retried rather than completed work.
[[nodiscard]] inline bool skippedAfterFailure(const TransferTask &task) {
    return task.status == TransferTask::Status::Skipped &&
           task.skippedByFailedDependency;
}

// The partial file a transfer to `destination` writes, as the core names it.
[[nodiscard]] inline QString
partialPathFor(const QString &destination,
               std::string_view suffix = openscp::kPartialSuffix) {
    return QString::fromStdString(
        openscp::partialPathFor(destination.toStdString(), suffix));
}

// Only an upload or download that has not finished its transfer can have left
// its partial file behind.
[[nodiscard]] inline bool mayHavePartialData(const TransferTask &task) {
    using Status = TransferTask::Status;
    return (task.type == TransferTask::Type::Upload ||
            task.type == TransferTask::Type::Download) &&
           task.phase == TransferPhase::Transfer &&
           task.status != Status::Done && task.status != Status::Skipped;
}
