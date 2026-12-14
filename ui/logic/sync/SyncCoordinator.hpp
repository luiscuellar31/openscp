// Asynchronous snapshot preparation and persistent execution for one-way sync.
#pragma once

#include "logic/remote/RemoteOperationTypes.hpp"
#include "sync/SyncTypes.hpp"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QStringList>

#include <atomic>
#include <memory>
#include <thread>

class RemoteOperationController;
class TransferManager;

struct SyncPreparationResult {
    QVector<SyncSnapshotEntry> localSnapshot;
    QVector<SyncSnapshotEntry> remoteSnapshot;
    QString localRoot;
    QString remoteRoot;
    SyncScanCoverage coverage;
    QStringList warnings;
    quint64 itemCount = 0;
    quint64 knownBytes = 0;
    quint64 skippedSymlinks = 0;
    quint64 inaccessibleFolders = 0;
    quint64 invalidNames = 0;
    quint64 unknownSizes = 0;
    quint64 depthLimits = 0;
};

Q_DECLARE_METATYPE(SyncPreparationResult)

struct SyncChecksumResult {
    QString algorithm = QStringLiteral("SHA-256");
    QHash<QString, QByteArray> localChecksums;
    QHash<QString, QByteArray> remoteChecksums;
    QStringList failures;
};

Q_DECLARE_METATYPE(SyncChecksumResult)

struct SyncCoordinatorTestAccess;

class SyncCoordinator final : public QObject {
    Q_OBJECT

    public:
    explicit SyncCoordinator(RemoteOperationController *remoteOperations,
                             TransferManager *transfers,
                             QObject *parent = nullptr);
    ~SyncCoordinator() override;

    void start(const QString &localRoot, const QString &remoteRoot);
    // Both scans wait after largeTreeConfirmationRequired: this resumes them,
    // and cancel() stops them.
    void continueLargeTree();
    void cancel();
    bool isPreparing() const;

    void startChecksums(const QString &localRoot, const QString &remoteRoot,
                        const QStringList &relativePaths);
    void cancelChecksums();
    bool isCalculatingChecksums() const;

    // Gives each entry with a checksum on both sides its own side's one.
    static void applyChecksums(const SyncChecksumResult &result,
                               QVector<SyncSnapshotEntry> &localSnapshot,
                               QVector<SyncSnapshotEntry> &remoteSnapshot);

    // Enqueues a complete execution plan as one persistent, ordered batch.
    // Returns its batch ID, or zero when no work was accepted.
    quint64 enqueuePlan(const SyncExecutionPlan &plan, const QString &localRoot,
                        const QString &remoteRoot, const QString &sessionKey,
                        qsizetype *taskCountOut = nullptr);

    signals:
    void progressChanged(quint64 itemCount, quint64 knownBytes,
                         const QString &currentPath);
    void preparationReady(const SyncPreparationResult &result);
    void preparationFailed(const QString &message);
    void preparationCanceled();
    void largeTreeConfirmationRequired(quint64 itemCount, quint64 knownBytes);
    void checksumProgressChanged(qsizetype completedChecksums,
                                 qsizetype totalChecksums,
                                 const QString &currentPath,
                                 quint64 processedBytes, quint64 totalBytes);
    void checksumReady(const SyncChecksumResult &result);
    void checksumFailed(const QString &message);
    void checksumCanceled();

    private:
    struct PreparationState;
    struct ChecksumState;

    void takeRemoteEntries(const openscp::remote_operation::EntryBatch &batch);
    void
    showRemoteProgress(const openscp::remote_operation::Progress &progress);
    void
    finishRemoteScan(const openscp::remote_operation::Completion &completion);
    void
    takeRemoteChecksum(const openscp::remote_operation::ChecksumResult &result);
    void maybeFinish(const std::shared_ptr<PreparationState> &state);
    void
    askLargeTreeConfirmation(const std::shared_ptr<PreparationState> &state);
    void stopState(bool emitCanceled);
    void maybeFinishChecksums(const std::shared_ptr<ChecksumState> &state);
    void stopChecksumState(bool emitCanceled);

    // Guarded: MainWindow destroys both before this coordinator, whose
    // destructor still cancels its jobs.
    QPointer<RemoteOperationController> remoteOperations_;
    QPointer<TransferManager> transfers_;
    std::shared_ptr<PreparationState> state_;
    std::jthread localWorker_;
    quint64 generation_ = 0;
    std::shared_ptr<ChecksumState> checksumState_;
    std::jthread checksumWorker_;
    quint64 checksumGeneration_ = 0;
    // Past these, a comparison asks before it goes on scanning.
    quint64 largeTreeItems_ = 0;
    quint64 largeTreeBytes_ = 0;

    friend struct SyncCoordinatorTestAccess;
};
