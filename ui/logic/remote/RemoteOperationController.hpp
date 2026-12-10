// Serialized, cancelable execution lane for remote filesystem operations.
#pragma once

#include "logic/remote/RemoteOperationTypes.hpp"

#include <QObject>

#include <functional>
#include <memory>
#include <stop_token>
#include <string>

class RemoteOperationController final : public QObject {
    Q_OBJECT

    public:
    using JobId = openscp::remote_operation::JobId;
    using SessionGeneration = openscp::remote_operation::SessionGeneration;
    using JobKind = openscp::remote_operation::JobKind;
    using Outcome = openscp::remote_operation::Outcome;
    using DeleteKind = openscp::remote_operation::DeleteKind;
    using JobKey = openscp::remote_operation::JobKey;
    using ResultHeader = openscp::remote_operation::ResultHeader;
    using RemoteEntry = openscp::remote_operation::RemoteEntry;
    using TraversalOptions = openscp::remote_operation::TraversalOptions;
    using ListRequest = openscp::remote_operation::ListRequest;
    using StatRequest = openscp::remote_operation::StatRequest;
    using MkdirRequest = openscp::remote_operation::MkdirRequest;
    using CreateFileRequest = openscp::remote_operation::CreateFileRequest;
    using RenameRequest = openscp::remote_operation::RenameRequest;
    using DeleteRequest = openscp::remote_operation::DeleteRequest;
    using ChmodRequest = openscp::remote_operation::ChmodRequest;
    using HealthCheckRequest = openscp::remote_operation::HealthCheckRequest;
    using TraverseRequest = openscp::remote_operation::TraverseRequest;
    using ChecksumRequest = openscp::remote_operation::ChecksumRequest;
    using Progress = openscp::remote_operation::Progress;
    using ListResult = openscp::remote_operation::ListResult;
    using StatResult = openscp::remote_operation::StatResult;
    using MutationResult = openscp::remote_operation::MutationResult;
    using HealthResult = openscp::remote_operation::HealthResult;
    using ChecksumResult = openscp::remote_operation::ChecksumResult;
    using EntryBatch = openscp::remote_operation::EntryBatch;
    using Completion = openscp::remote_operation::Completion;

    explicit RemoteOperationController(QObject *parent = nullptr);
    ~RemoteOperationController() override;

    RemoteOperationController(const RemoteOperationController &) = delete;
    RemoteOperationController &
    operator=(const RemoteOperationController &) = delete;

    // Opens another connection to the installed session, or returns null with
    // an error. It may run on background threads, and gives up when stopped.
    using ConnectionFactory =
        std::function<std::unique_ptr<openscp::RemoteClient>(std::stop_token,
                                                             std::string &)>;

    // The controller takes ownership of an already-connected client. Replacing
    // or clearing a session cancels all work from older generations. With
    // openConnection, long scans and searches may list directories on a few
    // extra connections; if one cannot be opened, the session stops trying.
    // It also reopens the control connection when canceling an operation
    // dropped it or the server closed it; if that fails, or without
    // openConnection, the session is lost and later jobs fail as not
    // connected.
    SessionGeneration
    installSession(std::unique_ptr<openscp::RemoteClient> connectedClient,
                   ConnectionFactory openConnection = {});
    SessionGeneration clearSession();
    // After sessionLost, lets the next job try to open the connection once
    // more, for a user who chose to stay connected.
    void keepSession();
    SessionGeneration currentGeneration() const;
    bool hasRequestedSession() const;

    JobId submit(const ListRequest &request);
    JobId submit(const StatRequest &request);
    JobId submit(const MkdirRequest &request);
    JobId submit(const CreateFileRequest &request);
    JobId submit(const RenameRequest &request);
    JobId submit(const DeleteRequest &request);
    JobId submit(const ChmodRequest &request);
    JobId submit(const HealthCheckRequest &request);
    JobId submit(const TraverseRequest &request);
    JobId submit(const ChecksumRequest &request);

    // Cancellation is cooperative. For active network calls it additionally
    // invokes RemoteClient::interrupt() from the caller's thread, which may
    // drop the control connection (SFTP does) so the next job reconnects.
    // Interrupt::No only marks the job: an active call finishes and reports
    // the job as canceled. Use it when work is replaced, not abandoned.
    enum class Interrupt { Yes, No };
    bool cancel(JobId jobId, Interrupt interrupt = Interrupt::Yes);
    bool setPaused(JobId jobId, bool paused);

    // Idempotent. Requests stop, interrupts active I/O, joins the lane, and
    // disconnects/destroys its client before returning.
    void shutdown();

    signals:
    // The connection is gone and could not be opened again. Jobs fail until
    // the session is kept or another one is installed.
    void sessionLost(const QString &reason);
    void jobStarted(const RemoteOperationController::JobKey &job);
    void jobProgress(const RemoteOperationController::Progress &progress);
    void listCompleted(const RemoteOperationController::ListResult &result);
    void statCompleted(const RemoteOperationController::StatResult &result);
    void
    mutationCompleted(const RemoteOperationController::MutationResult &result);
    void
    healthCheckCompleted(const RemoteOperationController::HealthResult &result);
    void
    checksumCompleted(const RemoteOperationController::ChecksumResult &result);
    void entriesBatchReady(const RemoteOperationController::EntryBatch &batch);
    void jobFinished(const RemoteOperationController::Completion &completion);

    private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
