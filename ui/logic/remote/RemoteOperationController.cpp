// Serialized, cancelable execution lane for remote filesystem operations.
#include "logic/remote/RemoteOperationController.hpp"

#include "logic/common/MainWindowSharedUtils.hpp"
#include "logic/navigation/RemotePath.hpp"
#include "logic/remote/RemoteTreeWalker.hpp"

#include <QCoreApplication>
#include <QMetaObject>
#include <QTemporaryFile>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <iterator>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>
#include <unordered_map>
#include <utility>
#include <variant>

namespace {

// Extra connections a long scan may open to list directories.
constexpr int kExtraListingConnections = 3;

int safeBatchSize(int requested) {
    return std::clamp(requested, 1, 1000);
}

RemoteTreeWalker::Options
walkerOptionsFrom(const openscp::remote_operation::TraversalOptions &traversal,
                  RemoteTreeWalker::DepthPolicy depthPolicy =
                      RemoteTreeWalker::DepthPolicy::StopBeforeLimit) {
    RemoteTreeWalker::Options options;
    options.includeHidden = traversal.includeHidden;
    options.skipSymlinks = traversal.skipSymlinks;
    options.skipLinksShownAsFolders = traversal.skipLinksShownAsFolders;
    options.maxDepth = traversal.maxDepth;
    options.depthPolicy = depthPolicy;
    return options;
}

QString nameMayBeTaken() {
    return QCoreApplication::translate(
        "RemoteOperationController",
        "There may already be something with that name.");
}

QString chosenLinkError(const QString &path) {
    return QCoreApplication::translate(
               "RemoteOperationController",
               "%1 is a symbolic link to another folder. Choose that folder "
               "instead.")
        .arg(path);
}

} // namespace

class RemoteOperationController::Impl {
    public:
    using Request =
        std::variant<ListRequest, StatRequest, MkdirRequest, CreateFileRequest,
                     RenameRequest, DeleteRequest, ChmodRequest,
                     HealthCheckRequest, TraverseRequest, ChecksumRequest>;

    struct Job {
        JobKey key;
        Request request;
        std::shared_ptr<std::atomic_bool> canceled =
            std::make_shared<std::atomic_bool>(false);
        std::shared_ptr<std::atomic_bool> paused =
            std::make_shared<std::atomic_bool>(false);
    };

    struct InstallSessionCommand {
        SessionGeneration generation = 0;
        std::unique_ptr<openscp::RemoteClient> client;
        ConnectionFactory openConnection;
    };

    struct JobRegistration {
        std::shared_ptr<std::atomic_bool> canceled;
        std::shared_ptr<std::atomic_bool> paused;
    };

    using Command = std::variant<InstallSessionCommand, Job>;

    struct RunSummary {
        Outcome outcome = Outcome::Failed;
        QString error;
        openscp::RemoteError remoteError;
        bool partial = false;
        quint64 visitedEntries = 0;
        quint64 affectedEntries = 0;
        quint64 failedEntries = 0;
        quint64 skippedSymlinks = 0;
        quint64 depthLimits = 0;
        quint64 invalidNames = 0;
        quint64 unknownSizes = 0;
        QStringList unscannedPaths;
    };

    explicit Impl(RemoteOperationController *owner) : owner_(owner) {
        worker_ =
            std::jthread([this](std::stop_token stopToken) { run(stopToken); });
    }

    ~Impl() { shutdown(); }

    SessionGeneration
    installSession(std::unique_ptr<openscp::RemoteClient> client,
                   ConnectionFactory openConnection) {
        std::unique_lock lock(mutex_);
        if (stopping_)
            return desiredGeneration_.load(std::memory_order_relaxed);

        const SessionGeneration generation =
            desiredGeneration_.fetch_add(1, std::memory_order_relaxed) + 1;
        requestedSession_.store(client != nullptr, std::memory_order_relaxed);

        for (const auto &[id, registration] : jobs_) {
            Q_UNUSED(id);
            registration.canceled->store(true, std::memory_order_relaxed);
        }
        interruptActiveLocked();

        commands_.push_back(InstallSessionCommand{generation, std::move(client),
                                                  std::move(openConnection)});
        lock.unlock();
        wake_.notify_one();
        return generation;
    }

    JobId enqueue(Request request, JobKind kind) {
        std::unique_lock lock(mutex_);
        if (stopping_)
            return 0;
        const JobId id = nextJobId_++;
        const SessionGeneration generation =
            desiredGeneration_.load(std::memory_order_relaxed);
        auto canceled = std::make_shared<std::atomic_bool>(false);
        auto paused = std::make_shared<std::atomic_bool>(false);
        jobs_.emplace(id, JobRegistration{canceled, paused});
        Job job{JobKey{id, generation, kind}, std::move(request),
                std::move(canceled), std::move(paused)};
        if (kind == JobKind::HealthCheck) {
            commands_.push_back(std::move(job));
        } else {
            // Health probes are deliberately low priority. New user work for
            // the same installed session may pass queued probes, but never an
            // InstallSession command (which is an ordering barrier).
            auto insertion = commands_.end();
            while (insertion != commands_.begin()) {
                auto previous = std::prev(insertion);
                const auto *queued = std::get_if<Job>(&*previous);
                if (!queued || queued->key.kind != JobKind::HealthCheck ||
                    queued->key.generation != generation) {
                    break;
                }
                insertion = previous;
            }
            commands_.insert(insertion, std::move(job));
        }
        lock.unlock();
        wake_.notify_one();
        return id;
    }

    bool cancel(JobId jobId, bool interruptActive) {
        if (jobId == 0)
            return false;

        std::lock_guard lock(mutex_);
        const auto registration = jobs_.find(jobId);
        if (registration == jobs_.end())
            return false;
        registration->second.canceled->store(true, std::memory_order_relaxed);
        if (interruptActive && activeJobId_ == jobId)
            interruptActiveLocked();
        wake_.notify_one();
        return true;
    }

    bool setPaused(JobId jobId, bool paused) {
        if (jobId == 0)
            return false;
        std::lock_guard lock(mutex_);
        const auto registration = jobs_.find(jobId);
        if (registration == jobs_.end())
            return false;
        registration->second.paused->store(paused, std::memory_order_relaxed);
        wake_.notify_all();
        return true;
    }

    void shutdown() {
        {
            std::lock_guard lock(mutex_);
            if (stopping_)
                return;
            stopping_ = true;
            for (const auto &[id, registration] : jobs_) {
                Q_UNUSED(id);
                registration.canceled->store(true, std::memory_order_relaxed);
            }
            interruptActiveLocked();
            // Under the lock, so the stop cannot fall between the worker's
            // check for it and its wait, where the wake below would be missed
            // and the join would never return.
            worker_.request_stop();
        }
        wake_.notify_all();
        if (worker_.joinable())
            worker_.join();
    }

    SessionGeneration currentGeneration() const {
        return desiredGeneration_.load(std::memory_order_relaxed);
    }

    void keepSession() {
        requestedSession_.store(true, std::memory_order_relaxed);
    }

    bool hasRequestedSession() const {
        return requestedSession_.load(std::memory_order_relaxed);
    }

    private:
    RemoteOperationController *owner_ = nullptr;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Command> commands_;
    std::unordered_map<JobId, JobRegistration> jobs_;
    bool stopping_ = false;
    JobId nextJobId_ = 1;
    std::atomic<SessionGeneration> desiredGeneration_{0};
    std::atomic_bool requestedSession_{false};

    // client_ is created, used, disconnected, and destroyed by worker_.
    std::unique_ptr<openscp::RemoteClient> client_;
    SessionGeneration installedGeneration_ = 0;
    // Used by worker_ only. The flag is shared with helper threads, which set
    // it when an extra connection cannot be opened.
    ConnectionFactory openConnection_;
    std::shared_ptr<std::atomic_bool> extraConnectionsFailed_ =
        std::make_shared<std::atomic_bool>(false);

    // The following active-operation fields are guarded by mutex_. A backend's
    // interrupt() is explicitly allowed to run concurrently with its operation.
    openscp::RemoteClient *interruptTarget_ = nullptr;
    // Stops the active job's attempt to open its connection again.
    std::stop_source reopening_;
    JobId activeJobId_ = 0;

    std::jthread worker_;

    template <typename Callback> void postToUi(Callback callback) {
        auto *receiver = owner_;
        QMetaObject::invokeMethod(
            receiver,
            [receiver, callback = std::move(callback)]() mutable {
                callback(receiver);
            },
            Qt::QueuedConnection);
    }

    void interruptActiveLocked() {
        (void)reopening_.request_stop();
        if (interruptTarget_)
            interruptTarget_->interrupt();
    }

    static ResultHeader makeHeader(const JobKey &job,
                                   const RunSummary &summary) {
        return ResultHeader{job, summary.outcome, summary.error,
                            summary.remoteError, summary.partial};
    }

    void populateRemoteError(RunSummary &summary,
                             openscp::RemoteErrorKind fallbackKind =
                                 openscp::RemoteErrorKind::Unknown) const {
        if (summary.outcome == Outcome::Succeeded)
            return;
        if (summary.remoteError) {
            if (summary.error.isEmpty())
                summary.error =
                    QString::fromStdString(summary.remoteError.message);
            return;
        }
        if (client_) {
            const openscp::RemoteError backendError =
                client_->lastOperationError();
            if (backendError) {
                summary.remoteError = backendError;
                if (summary.error.isEmpty())
                    summary.error =
                        QString::fromStdString(backendError.message);
                return;
            }
        }
        summary.remoteError.kind = summary.outcome == Outcome::Canceled
                                       ? openscp::RemoteErrorKind::Canceled
                                       : fallbackKind;
        summary.remoteError.message = summary.error.toStdString();
    }

    // Why the call to the server that has just failed did.
    QString failureText(const std::string &raw, const QString &fallback,
                        const QString &hint = {}) const {
        if (raw.empty())
            return fallback;
        return remoteProblem(client_ ? client_->lastOperationError()
                                     : openscp::RemoteError{},
                             raw, hint);
    }

    bool canceled(const Job &job, std::stop_token stopToken) const {
        return stopToken.stop_requested() ||
               job.canceled->load(std::memory_order_relaxed);
    }

    bool waitWhilePaused(const Job &job, std::stop_token stopToken) {
        if (!job.paused->load(std::memory_order_relaxed))
            return !canceled(job, stopToken);
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [this, &job, stopToken] {
            return stopToken.stop_requested() ||
                   job.canceled->load(std::memory_order_relaxed) ||
                   !job.paused->load(std::memory_order_relaxed) || stopping_;
        });
        return !canceled(job, stopToken) && !stopping_;
    }

    void postStarted(const JobKey &job) {
        postToUi([job](RemoteOperationController *controller) {
            emit controller->jobStarted(job);
        });
    }

    void postProgress(const Progress &progress) {
        postToUi([progress](RemoteOperationController *controller) {
            emit controller->jobProgress(progress);
        });
    }

    void postCompletion(const JobKey &job, const RunSummary &summary) {
        const Completion completion{
            makeHeader(job, summary), summary.visitedEntries,
            summary.affectedEntries,  summary.failedEntries,
            summary.skippedSymlinks,  summary.depthLimits,
            summary.invalidNames,     summary.unknownSizes,
            summary.unscannedPaths,
        };
        postToUi([completion](RemoteOperationController *controller) {
            emit controller->jobFinished(completion);
        });
    }

    void publishEmptyTypedResult(const Job &job, const RunSummary &summary) {
        const ResultHeader header = makeHeader(job.key, summary);
        std::visit(
            [this, &header, &summary](const auto &request) {
                using T = std::decay_t<decltype(request)>;
                if constexpr (std::is_same_v<T, ListRequest>) {
                    const ListResult result{
                        header, normalizeRemotePath(request.path), {}};
                    postToUi([result](RemoteOperationController *controller) {
                        emit controller->listCompleted(result);
                    });
                } else if constexpr (std::is_same_v<T, StatRequest>) {
                    const StatResult result{
                        header, normalizeRemotePath(request.path), false, {}};
                    postToUi([result](RemoteOperationController *controller) {
                        emit controller->statCompleted(result);
                    });
                } else if constexpr (std::is_same_v<T, HealthCheckRequest>) {
                    const HealthResult result{header};
                    postToUi([result](RemoteOperationController *controller) {
                        emit controller->healthCheckCompleted(result);
                    });
                } else if constexpr (std::is_same_v<T, ChecksumRequest>) {
                    const ChecksumResult result{
                        header,
                        normalizeRemotePath(request.path),
                        request.algorithm,
                        {},
                        0,
                        0};
                    postToUi([result](RemoteOperationController *controller) {
                        emit controller->checksumCompleted(result);
                    });
                } else if constexpr (!std::is_same_v<T, TraverseRequest>) {
                    QString source;
                    if constexpr (std::is_same_v<T, RenameRequest>) {
                        source = normalizeRemotePath(request.from);
                    } else {
                        source = normalizeRemotePath(request.path);
                    }
                    const MutationResult result{header, source,
                                                summary.affectedEntries,
                                                summary.failedEntries};
                    postToUi([result](RemoteOperationController *controller) {
                        emit controller->mutationCompleted(result);
                    });
                }
            },
            job.request);
    }

    void run(std::stop_token stopToken) {
        while (!stopToken.stop_requested()) {
            Command command;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [this, stopToken] {
                    return stopToken.stop_requested() || !commands_.empty();
                });
                if (stopToken.stop_requested())
                    break;
                command = std::move(commands_.front());
                commands_.pop_front();
            }

            if (auto *install = std::get_if<InstallSessionCommand>(&command)) {
                processInstall(std::move(*install));
                continue;
            }
            Job job = std::move(std::get<Job>(command));
            const JobId completedJobId = job.key.id;
            processJob(std::move(job), stopToken);
            {
                std::lock_guard lock(mutex_);
                activeJobId_ = 0;
                jobs_.erase(completedJobId);
            }
        }

        // Pending session commands are moved to this thread before destruction
        // so ownership never bounces back to the Qt/UI thread during shutdown.
        std::deque<Command> abandoned;
        {
            std::lock_guard lock(mutex_);
            abandoned.swap(commands_);
            interruptTarget_ = nullptr;
            jobs_.clear();
        }
        for (Command &command : abandoned) {
            if (auto *install = std::get_if<InstallSessionCommand>(&command)) {
                if (install->client)
                    install->client->disconnect();
                install->client.reset();
            }
        }
        disconnectClient();
    }

    void disconnectClient() {
        {
            std::lock_guard lock(mutex_);
            interruptTarget_ = nullptr;
        }
        if (client_)
            client_->disconnect();
        client_.reset();
        openConnection_ = {};
        installedGeneration_ = 0;
    }

    // A backend may drop its connection to honor interrupt(), as SFTP does,
    // or because the server went away. The job then runs on a new connection
    // instead of failing until the session is replaced. If it cannot be
    // opened, the session is lost: later jobs fail without each one making
    // the server see another login.
    void reopenControlConnection() {
        std::stop_token stop;
        {
            std::lock_guard lock(mutex_);
            interruptTarget_ = nullptr;
            stop = reopening_.get_token();
        }
        if (client_)
            client_->disconnect();
        std::unique_ptr<openscp::RemoteClient> reopened;
        std::string error;
        if (openConnection_)
            reopened = openConnection_(stop, error);
        if (reopened && reopened->isConnected()) {
            client_ = std::move(reopened);
            return;
        }
        {
            std::lock_guard lock(mutex_);
            // A canceled attempt says nothing about the server.
            if (stop.stop_requested())
                return;
            requestedSession_.store(false, std::memory_order_relaxed);
        }
        client_.reset();
        postToUi([generation = installedGeneration_,
                  reason = QString::fromStdString(error)](
                     RemoteOperationController *controller) {
            if (controller->currentGeneration() == generation)
                emit controller->sessionLost(reason);
        });
    }

    // For a job that changes nothing and can run again when it finds that its
    // connection is gone, as after the computer slept.
    bool reopenedAfterLoss(const Job &job, std::stop_token stopToken) {
        if (canceled(job, stopToken) || client_->isConnected())
            return false;
        reopenControlConnection();
        if (!client_ || !client_->isConnected())
            return false;
        std::lock_guard lock(mutex_);
        interruptTarget_ = client_.get();
        return !canceled(job, stopToken);
    }

    void processInstall(InstallSessionCommand install) {
        bool initiallyDesired = false;
        {
            std::lock_guard lock(mutex_);
            initiallyDesired =
                install.generation ==
                desiredGeneration_.load(std::memory_order_relaxed);
        }
        if (!initiallyDesired) {
            if (install.client)
                install.client->disconnect();
            return;
        }

        disconnectClient();
        client_ = std::move(install.client);
        openConnection_ = std::move(install.openConnection);
        extraConnectionsFailed_ = std::make_shared<std::atomic_bool>(false);
        const bool available = client_ && client_->isConnected();

        bool stillDesired = false;
        {
            // installSession() advances the desired generation under this same
            // mutex, so an accepted state cannot be published as current after
            // a newer replacement has already been requested.
            std::lock_guard lock(mutex_);
            stillDesired = install.generation ==
                           desiredGeneration_.load(std::memory_order_relaxed);
            if (stillDesired) {
                installedGeneration_ = install.generation;
                requestedSession_.store(available, std::memory_order_relaxed);
            }
        }
        if (!stillDesired)
            disconnectClient();
    }

    void processJob(Job job, std::stop_token stopToken) {
        const SessionGeneration desiredGeneration =
            desiredGeneration_.load(std::memory_order_relaxed);
        if (job.key.generation != desiredGeneration) {
            RunSummary summary;
            summary.outcome = Outcome::Superseded;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController",
                "The connection to the server has changed.");
            populateRemoteError(summary, openscp::RemoteErrorKind::Canceled);
            publishEmptyTypedResult(job, summary);
            postCompletion(job.key, summary);
            return;
        }
        if (job.key.generation != installedGeneration_) {
            RunSummary summary;
            summary.outcome = Outcome::Failed;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController",
                "There is no connection to a server.");
            populateRemoteError(summary, openscp::RemoteErrorKind::Connection);
            publishEmptyTypedResult(job, summary);
            postCompletion(job.key, summary);
            return;
        }
        {
            std::lock_guard lock(mutex_);
            activeJobId_ = job.key.id;
            reopening_ = {};
        }
        // A lost session has no client left, and is opened again only once the
        // user keeps it.
        const bool reopen =
            client_ ? !client_->isConnected() : hasRequestedSession();
        // The cancellation check below also covers a cancel or session
        // replacement requested while the connection was being reopened.
        if (reopen && !canceled(job, stopToken))
            reopenControlConnection();
        if (canceled(job, stopToken)) {
            RunSummary summary;
            summary.outcome = Outcome::Canceled;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController", "Operation canceled");
            populateRemoteError(summary, openscp::RemoteErrorKind::Canceled);
            publishEmptyTypedResult(job, summary);
            postCompletion(job.key, summary);
            return;
        }
        if (!client_ || !client_->isConnected()) {
            RunSummary summary;
            summary.outcome = Outcome::Failed;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController",
                "There is no connection to a server.");
            populateRemoteError(summary, openscp::RemoteErrorKind::Connection);
            publishEmptyTypedResult(job, summary);
            postCompletion(job.key, summary);
            return;
        }

        {
            std::lock_guard lock(mutex_);
            // An interrupt for an earlier job must not stop this one; one for
            // this job reaches it once it is the interrupt target.
            client_->clearInterrupt();
            interruptTarget_ = client_.get();
        }
        postStarted(job.key);

        RunSummary summary;
        try {
            summary = std::visit(
                [this, &job, stopToken](const auto &request) {
                    return execute(job, request, stopToken);
                },
                job.request);
        } catch (const std::exception &ex) {
            summary.outcome = Outcome::Failed;
            summary.error =
                QCoreApplication::translate("RemoteOperationController",
                                            "Something went wrong: %1")
                    .arg(QString::fromUtf8(ex.what()));
            populateRemoteError(summary);
            publishEmptyTypedResult(job, summary);
        } catch (...) {
            summary.outcome = Outcome::Failed;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController", "An unexpected error occurred.");
            populateRemoteError(summary);
            publishEmptyTypedResult(job, summary);
        }

        {
            std::lock_guard lock(mutex_);
            interruptTarget_ = nullptr;
        }
        populateRemoteError(summary);
        postCompletion(job.key, summary);
    }

    RunSummary execute(const Job &job, const ListRequest &request,
                       std::stop_token stopToken) {
        RunSummary summary;
        const QString path = normalizeRemotePath(request.path);
        std::vector<openscp::FileInfo> rawEntries;
        std::string rawError;
        bool ok = client_->list(path.toStdString(), rawEntries, rawError);
        // A folder that ran out of time would only make the user wait twice.
        if (!ok &&
            client_->lastOperationError().kind !=
                openscp::RemoteErrorKind::Timeout &&
            reopenedAfterLoss(job, stopToken))
            ok = client_->list(path.toStdString(), rawEntries, rawError);
        if (!ok) {
            summary.outcome =
                canceled(job, stopToken) ? Outcome::Canceled : Outcome::Failed;
            summary.error = failureText(
                rawError,
                summary.outcome == Outcome::Canceled
                    ? QCoreApplication::translate("RemoteOperationController",
                                                  "Operation canceled")
                    : QCoreApplication::translate(
                          "RemoteOperationController",
                          "Could not read the folder of the server."));
        } else if (canceled(job, stopToken)) {
            summary.outcome = Outcome::Canceled;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController", "Operation canceled");
        } else {
            summary.outcome = Outcome::Succeeded;
        }
        populateRemoteError(summary,
                            client_ ? openscp::RemoteErrorKind::RemoteIo
                                    : openscp::RemoteErrorKind::Connection);

        std::vector<openscp::FileInfo> entries;
        if (summary.outcome == Outcome::Succeeded) {
            entries.reserve(rawEntries.size());
            for (openscp::FileInfo &info : rawEntries) {
                if (!decodeRemoteEntryName(info.name)) {
                    ++summary.invalidNames;
                    continue;
                }
                if (!request.includeHidden && info.name.starts_with('.'))
                    continue;
                entries.push_back(std::move(info));
            }
            summary.visitedEntries = static_cast<quint64>(entries.size());
        }

        const ListResult result{makeHeader(job.key, summary), path,
                                std::move(entries)};
        postToUi([result](RemoteOperationController *controller) {
            emit controller->listCompleted(result);
        });
        return summary;
    }

    RunSummary execute(const Job &job, const StatRequest &request,
                       std::stop_token stopToken) {
        RunSummary summary;
        const QString path = normalizeRemotePath(request.path);
        openscp::FileInfo info;
        std::string rawError;
        const bool found = client_->stat(path.toStdString(), info, rawError);
        bool resultFound = found;
        if (found) {
            summary.outcome = Outcome::Succeeded;
            summary.visitedEntries = 1;
        } else if (canceled(job, stopToken)) {
            summary.outcome = Outcome::Canceled;
            summary.error = failureText(
                rawError,
                QCoreApplication::translate("RemoteOperationController",
                                            "Operation canceled"));
        } else if (rawError.empty()) {
            // RemoteClient::stat() uses false + empty error for not found.
            summary.outcome = Outcome::Succeeded;
            resultFound = false;
        } else {
            summary.outcome = Outcome::Failed;
            summary.error = failureText(rawError, {});
        }
        populateRemoteError(summary, openscp::RemoteErrorKind::RemoteIo);

        const StatResult result{makeHeader(job.key, summary), path, resultFound,
                                info};
        postToUi([result](RemoteOperationController *controller) {
            emit controller->statCompleted(result);
        });
        return summary;
    }

    RunSummary execute(const Job &job, const MkdirRequest &request,
                       std::stop_token stopToken) {
        const QString path = normalizeRemotePath(request.path);
        std::string rawError;
        const bool ok =
            client_->mkdir(path.toStdString(), rawError, request.mode);
        RunSummary summary =
            mutationSummary(job, stopToken, ok, rawError,
                            QCoreApplication::translate(
                                "RemoteOperationController",
                                "Could not create the folder on the server."),
                            nameMayBeTaken());
        if (ok)
            summary.affectedEntries = 1;
        postMutation(job, summary, path);
        return summary;
    }

    RunSummary execute(const Job &job, const CreateFileRequest &request,
                       std::stop_token stopToken) {
        const QString path = normalizeRemotePath(request.path);
        std::string rawError;
        bool ok = true;
        if (!request.overwrite) {
            openscp::FileInfo ignored;
            if (client_->stat(path.toStdString(), ignored, rawError)) {
                rawError = QCoreApplication::translate(
                               "RemoteOperationController",
                               "It already exists on the server.")
                               .toStdString();
                ok = false;
            } else if (!rawError.empty()) {
                ok = false;
            }
        }

        QTemporaryFile emptyFile;
        if (ok && !emptyFile.open()) {
            rawError =
                QCoreApplication::translate(
                    "RemoteOperationController",
                    "Could not create a temporary file on this computer.")
                    .toStdString();
            ok = false;
        }
        if (ok && canceled(job, stopToken))
            ok = false;
        if (ok) {
            // The upload keeps these, and a temporary file is private.
            emptyFile.setPermissions(
                QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                QFileDevice::ReadGroup | QFileDevice::ReadOther);
            emptyFile.close();
            ok = client_->put(emptyFile.fileName().toStdString(),
                              path.toStdString(), rawError);
        }

        RunSummary summary =
            mutationSummary(job, stopToken, ok, rawError,
                            QCoreApplication::translate(
                                "RemoteOperationController",
                                "Could not create the file on the server."));
        if (ok)
            summary.affectedEntries = 1;
        postMutation(job, summary, path);
        return summary;
    }

    RunSummary execute(const Job &job, const RenameRequest &request,
                       std::stop_token stopToken) {
        const QString from = normalizeRemotePath(request.from);
        const QString to = normalizeRemotePath(request.to);
        std::string rawError;
        const bool ok = client_->rename(from.toStdString(), to.toStdString(),
                                        rawError, request.overwrite);
        RunSummary summary = mutationSummary(
            job, stopToken, ok, rawError,
            QCoreApplication::translate("RemoteOperationController",
                                        "Could not rename it on the server."),
            nameMayBeTaken());
        if (ok)
            summary.affectedEntries = 1;
        postMutation(job, summary, from);
        return summary;
    }

    RunSummary execute(const Job &job, const DeleteRequest &request,
                       std::stop_token stopToken) {
        const QString path = normalizeRemotePath(request.path);
        // Never everything on the server, whatever the caller asked for.
        const bool refused = path == QLatin1String("/");
        if (refused || request.kind == DeleteKind::File || !request.recursive) {
            std::string rawError;
            const bool ok =
                !refused &&
                (request.kind == DeleteKind::File
                     ? client_->removeFile(path.toStdString(), rawError)
                     : client_->removeDir(path.toStdString(), rawError));
            RunSummary summary =
                mutationSummary(job, stopToken, ok, rawError,
                                QCoreApplication::translate(
                                    "RemoteOperationController",
                                    "Could not delete it from the server."));
            if (ok)
                summary.affectedEntries = 1;
            postMutation(job, summary, path);
            return summary;
        }
        return executeRecursiveDelete(job, request, path, stopToken);
    }

    RunSummary execute(const Job &job, const ChmodRequest &request,
                       std::stop_token stopToken) {
        const QString path = normalizeRemotePath(request.path);
        // As for a deletion: never everything on the server.
        const bool refused = request.recursive && path == QLatin1String("/");
        if (refused || !request.recursive) {
            std::string rawError;
            const bool ok = !refused && client_->chmod(path.toStdString(),
                                                       request.mode, rawError);
            RunSummary summary = mutationSummary(
                job, stopToken, ok, rawError,
                QCoreApplication::translate(
                    "RemoteOperationController",
                    "Could not change the permissions on the server."));
            if (ok)
                summary.affectedEntries = 1;
            postMutation(job, summary, path);
            return summary;
        }
        return executeRecursiveChmod(job, request, path, stopToken);
    }

    RunSummary execute(const Job &job, const HealthCheckRequest &request,
                       std::stop_token stopToken) {
        RunSummary summary;
        if (!client_->isConnected()) {
            summary.outcome = Outcome::Failed;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController",
                "There is no connection to a server.");
        } else if (canceled(job, stopToken)) {
            summary.outcome = Outcome::Canceled;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController", "Operation canceled");
        } else {
            const std::string path =
                normalizeRemotePath(request.path).toStdString();
            std::string rawError;
            const auto roundTrip = [this, &path, &rawError] {
                const openscp::ProtocolCapabilities capabilities =
                    client_->capabilities();
                if (capabilities.can_stat) {
                    openscp::FileInfo ignored;
                    return client_->stat(path, ignored, rawError);
                }
                if (capabilities.can_list) {
                    std::vector<openscp::FileInfo> ignored;
                    return client_->list(path, ignored, rawError);
                }
                // Some transfer-only protocols expose no harmless round trip.
                return client_->isConnected();
            };
            if (roundTrip() ||
                (reopenedAfterLoss(job, stopToken) && roundTrip())) {
                summary.outcome = Outcome::Succeeded;
            } else if (canceled(job, stopToken)) {
                summary.outcome = Outcome::Canceled;
                summary.error = failureText(
                    rawError,
                    QCoreApplication::translate("RemoteOperationController",
                                                "Operation canceled"));
            } else {
                summary.outcome = Outcome::Failed;
                summary.error = failureText(
                    rawError,
                    QCoreApplication::translate("RemoteOperationController",
                                                "The server does not answer."));
            }
        }
        populateRemoteError(summary, openscp::RemoteErrorKind::Connection);

        const HealthResult result{makeHeader(job.key, summary)};
        postToUi([result](RemoteOperationController *controller) {
            emit controller->healthCheckCompleted(result);
        });
        return summary;
    }

    RunSummary execute(const Job &job, const ChecksumRequest &request,
                       std::stop_token stopToken) {
        RunSummary summary;
        const QString path = normalizeRemotePath(request.path);
        const QString algorithm = request.algorithm.trimmed().isEmpty()
                                      ? QStringLiteral("SHA-256")
                                      : request.algorithm.trimmed();
        std::vector<std::uint8_t> rawDigest;
        std::string rawError;
        quint64 processedBytes = 0;
        quint64 totalBytes = 0;
        auto lastProgress =
            std::chrono::steady_clock::now() - std::chrono::seconds(1);

        bool ok = false;
        const bool supported = client_->capabilities().can_checksum;
        if (!supported) {
            rawError = QCoreApplication::translate(
                           "RemoteOperationController",
                           "This protocol cannot check the contents of a file.")
                           .toStdString();
            summary.remoteError.kind = openscp::RemoteErrorKind::Unsupported;
            summary.remoteError.message = rawError;
        } else {
            ok = client_->checksum(
                path.toStdString(), algorithm.toStdString(), rawDigest,
                rawError,
                [this, &job, &path, &processedBytes, &totalBytes,
                 &lastProgress](std::size_t done, std::size_t total) {
                    processedBytes = static_cast<quint64>(done);
                    totalBytes = static_cast<quint64>(total);
                    const auto now = std::chrono::steady_clock::now();
                    if (done != total &&
                        now - lastProgress < std::chrono::milliseconds(100)) {
                        return;
                    }
                    lastProgress = now;
                    Progress progress;
                    progress.job = job.key;
                    progress.currentPath = path;
                    progress.processedBytes = processedBytes;
                    progress.totalBytes = totalBytes;
                    postProgress(progress);
                },
                [this, &job, stopToken] { return canceled(job, stopToken); });
        }

        if (ok && !canceled(job, stopToken)) {
            summary.outcome = Outcome::Succeeded;
            summary.visitedEntries = 1;
            summary.affectedEntries = 1;
        } else if (canceled(job, stopToken) ||
                   (supported && client_->lastOperationError().kind ==
                                     openscp::RemoteErrorKind::Canceled)) {
            summary.outcome = Outcome::Canceled;
            summary.error = failureText(
                rawError,
                QCoreApplication::translate("RemoteOperationController",
                                            "Checksum calculation canceled"));
        } else {
            summary.outcome = Outcome::Failed;
            summary.error = failureText(
                rawError,
                QCoreApplication::translate(
                    "RemoteOperationController",
                    "The server could not check the contents of the file."));
            summary.failedEntries = 1;
        }
        populateRemoteError(summary, openscp::RemoteErrorKind::RemoteIo);

        if (summary.outcome == Outcome::Succeeded) {
            if (totalBytes == 0)
                totalBytes = processedBytes;
            Progress progress;
            progress.job = job.key;
            progress.currentPath = path;
            progress.processedBytes = processedBytes;
            progress.totalBytes = totalBytes;
            postProgress(progress);
        }

        const QByteArray digest(
            reinterpret_cast<const char *>(rawDigest.data()),
            static_cast<qsizetype>(rawDigest.size()));
        const ChecksumResult result{
            makeHeader(job.key, summary),
            path,
            algorithm,
            summary.outcome == Outcome::Succeeded ? digest : QByteArray(),
            processedBytes,
            totalBytes};
        postToUi([result](RemoteOperationController *controller) {
            emit controller->checksumCompleted(result);
        });
        return summary;
    }

    RunSummary mutationSummary(const Job &job, std::stop_token stopToken,
                               bool ok, const std::string &rawError,
                               const QString &fallback,
                               const QString &hint = {}) const {
        RunSummary summary;
        if (ok) {
            // A successful mutating call wins a race with a late cancel
            // request: the remote side has already committed the operation.
            summary.outcome = Outcome::Succeeded;
            return summary;
        }
        if (canceled(job, stopToken)) {
            summary.outcome = Outcome::Canceled;
            summary.error = failureText(
                rawError,
                QCoreApplication::translate("RemoteOperationController",
                                            "Operation canceled"));
            populateRemoteError(summary, openscp::RemoteErrorKind::Canceled);
            return summary;
        }
        summary.outcome = Outcome::Failed;
        summary.error = failureText(rawError, fallback, hint);
        summary.failedEntries = 1;
        populateRemoteError(summary, openscp::RemoteErrorKind::RemoteIo);
        return summary;
    }

    void postMutation(const Job &job, const RunSummary &summary,
                      const QString &source) {
        const MutationResult result{makeHeader(job.key, summary), source,
                                    summary.affectedEntries,
                                    summary.failedEntries};
        postToUi([result](RemoteOperationController *controller) {
            emit controller->mutationCompleted(result);
        });
    }

    // At most every 100 ms, as the other walks report: a recursive deletion
    // or chmod finishes an entry per call, faster than the UI can show them.
    // The job's result carries the final counts.
    void
    postMutationProgress(const Job &job, const RunSummary &summary,
                         const QString &path,
                         std::chrono::steady_clock::time_point &lastProgress) {
        const auto now = std::chrono::steady_clock::now();
        if (now - lastProgress < std::chrono::milliseconds(100))
            return;
        lastProgress = now;
        postProgress(Progress{job.key, path, summary.visitedEntries,
                              summary.affectedEntries, summary.failedEntries});
    }

    RunSummary executeRecursiveDelete(const Job &job,
                                      const DeleteRequest &request,
                                      const QString &root,
                                      std::stop_token stopToken) {
        RunSummary summary;
        std::chrono::steady_clock::time_point lastProgress;
        RemoteTreeWalker walker(*client_);
        RemoteTreeWalker::Options options = walkerOptionsFrom(
            request.traversal, RemoteTreeWalker::DepthPolicy::IncludeLimit);
        // Any other deletion tries each folder as a link before entering it.
        options.skipLinksShownAsFolders = request.emptyDirectoriesOnly;

        RemoteTreeWalker::Callbacks callbacks;
        callbacks.waitUntilReady = [this, &job, stopToken] {
            return !canceled(job, stopToken);
        };
        const auto fail = [this, &summary](const std::string &removeError) {
            summary.outcome = Outcome::Failed;
            summary.error = failureText(
                removeError, QCoreApplication::translate(
                                 "RemoteOperationController",
                                 "Could not delete it from the server."));
            ++summary.failedEntries;
            summary.partial = summary.affectedEntries > 0;
            return RemoteTreeWalker::Control::Abort;
        };
        // A link listed as the folder behind it would be entered and that
        // folder emptied, so each one is first deleted as a link.
        callbacks.onEnterDirectory = [this, &job, &request, &summary,
                                      &lastProgress, &fail](
                                         const RemoteTreeWalker::Entry &entry) {
            if (request.emptyDirectoriesOnly)
                return RemoteTreeWalker::Control::Continue;
            std::string removeError;
            if (!client_->removeLink(entry.path.toStdString(), removeError)) {
                return removeError.empty() ? RemoteTreeWalker::Control::Continue
                                           : fail(removeError);
            }
            ++summary.affectedEntries;
            postMutationProgress(job, summary, entry.path, lastProgress);
            return RemoteTreeWalker::Control::SkipDirectory;
        };
        callbacks.onDirectoryListed =
            [&summary](const RemoteTreeWalker::Entry &) {
                ++summary.visitedEntries;
                return RemoteTreeWalker::Control::Continue;
            };
        callbacks.onEntry = [this, &job, &request, &summary, &lastProgress,
                             &fail](const RemoteTreeWalker::Entry &entry) {
            ++summary.visitedEntries;
            if (entry.info.is_dir && !entry.isSymlink)
                return RemoteTreeWalker::Control::Continue;
            if (request.emptyDirectoriesOnly)
                return RemoteTreeWalker::Control::Continue;

            std::string removeError;
            if (!client_->removeFile(entry.path.toStdString(), removeError))
                return fail(removeError);
            ++summary.affectedEntries;
            postMutationProgress(job, summary, entry.path, lastProgress);
            return RemoteTreeWalker::Control::Continue;
        };
        callbacks.onSkippedSymlink =
            [&summary](const RemoteTreeWalker::Entry &) {
                ++summary.visitedEntries;
                ++summary.skippedSymlinks;
                return RemoteTreeWalker::Control::Continue;
            };
        callbacks.onInvalidName = [&summary](const RemoteTreeWalker::Entry &,
                                             const openscp::FileInfo &) {
            ++summary.invalidNames;
            ++summary.failedEntries;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController",
                "Something inside has a name that is not safe, so it was not "
                "deleted.");
            summary.partial = summary.affectedEntries > 0;
            return RemoteTreeWalker::Control::Continue;
        };
        callbacks.onDepthLimit =
            [&summary](const RemoteTreeWalker::Entry &entry) {
                ++summary.depthLimits;
                ++summary.failedEntries;
                summary.outcome = Outcome::Failed;
                summary.error =
                    QCoreApplication::translate(
                        "RemoteOperationController",
                        "There are too many folders one inside another: %1")
                        .arg(entry.path);
                summary.partial = summary.affectedEntries > 0;
                return RemoteTreeWalker::Control::Abort;
            };
        callbacks.onListError = [this, &job, stopToken,
                                 &summary](const RemoteTreeWalker::Entry &,
                                           const std::string &listError) {
            summary.outcome =
                canceled(job, stopToken) ? Outcome::Canceled : Outcome::Failed;
            summary.error = failureText(
                listError,
                QCoreApplication::translate(
                    "RemoteOperationController",
                    "Could not read the folder before deleting it."));
            ++summary.failedEntries;
            summary.partial = summary.affectedEntries > 0;
            return RemoteTreeWalker::Control::Abort;
        };
        callbacks.onLeaveDirectory = [this, &job, &request, &summary,
                                      &lastProgress](
                                         const RemoteTreeWalker::Entry &entry) {
            std::string removeError;
            if (!client_->removeDir(entry.path.toStdString(), removeError)) {
                ++summary.failedEntries;
                summary.partial = summary.affectedEntries > 0;
                if (request.emptyDirectoriesOnly)
                    return RemoteTreeWalker::Control::Continue;
                summary.outcome = Outcome::Failed;
                summary.error = failureText(
                    removeError, QCoreApplication::translate(
                                     "RemoteOperationController",
                                     "Could not delete it from the server."));
                return RemoteTreeWalker::Control::Abort;
            }
            ++summary.affectedEntries;
            postMutationProgress(job, summary, entry.path, lastProgress);
            return RemoteTreeWalker::Control::Continue;
        };

        const RemoteTreeWalker::Result walkResult =
            walker.walk(root, options, callbacks);
        if (walkResult.canceled) {
            summary.outcome = Outcome::Canceled;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController", "Operation canceled");
            summary.partial = summary.affectedEntries > 0;
        } else if (!walkResult.aborted) {
            summary.outcome = summary.failedEntries == 0 ? Outcome::Succeeded
                                                         : Outcome::Failed;
        }
        if (summary.failedEntries > 0 && summary.affectedEntries > 0)
            summary.partial = true;
        populateRemoteError(summary, openscp::RemoteErrorKind::RemoteIo);
        postMutation(job, summary, root);
        return summary;
    }

    RunSummary executeRecursiveChmod(const Job &job,
                                     const ChmodRequest &request,
                                     const QString &root,
                                     std::stop_token stopToken) {
        RunSummary summary;
        std::chrono::steady_clock::time_point lastProgress;
        RemoteTreeWalker walker(*client_);
        RemoteTreeWalker::Options options = walkerOptionsFrom(
            request.traversal, RemoteTreeWalker::DepthPolicy::IncludeLimit);
        options.skipLinksShownAsFolders = true;

        const auto applyMode = [this, &job, &request, &summary, &lastProgress](
                                   const RemoteTreeWalker::Entry &entry) {
            // The request has the special bits of the root; everything inside
            // keeps its own.
            const std::uint32_t mode =
                entry.isRoot
                    ? request.mode
                    : (entry.info.mode & ~0777u) | (request.mode & 0777u);
            std::string chmodError;
            if (!client_->chmod(entry.path.toStdString(), mode, chmodError)) {
                ++summary.failedEntries;
                summary.error = failureText(
                    chmodError,
                    QCoreApplication::translate(
                        "RemoteOperationController",
                        "Could not change the permissions on the server."));
            } else {
                ++summary.affectedEntries;
            }
            ++summary.visitedEntries;
            postMutationProgress(job, summary, entry.path, lastProgress);
            return RemoteTreeWalker::Control::Continue;
        };

        RemoteTreeWalker::Callbacks callbacks;
        callbacks.waitUntilReady = [this, &job, stopToken] {
            return !canceled(job, stopToken);
        };
        callbacks.onEnterDirectory = applyMode;
        callbacks.onEntry = [applyMode](const RemoteTreeWalker::Entry &entry) {
            if (entry.info.is_dir && !entry.isSymlink)
                return RemoteTreeWalker::Control::Continue;
            return applyMode(entry);
        };
        callbacks.onSkippedSymlink =
            [&summary](const RemoteTreeWalker::Entry &entry) {
                ++summary.visitedEntries;
                ++summary.skippedSymlinks;
                if (entry.isRoot) {
                    ++summary.failedEntries;
                    summary.error = chosenLinkError(entry.path);
                }
                return RemoteTreeWalker::Control::Continue;
            };
        callbacks.onInvalidName = [&summary](const RemoteTreeWalker::Entry &,
                                             const openscp::FileInfo &) {
            ++summary.invalidNames;
            ++summary.failedEntries;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController",
                "Something inside has a name that is not safe, so its "
                "permissions were not changed.");
            return RemoteTreeWalker::Control::Continue;
        };
        callbacks.onDepthLimit =
            [&summary](const RemoteTreeWalker::Entry &entry) {
                ++summary.depthLimits;
                ++summary.failedEntries;
                summary.error =
                    QCoreApplication::translate(
                        "RemoteOperationController",
                        "There are too many folders one inside another: %1")
                        .arg(entry.path);
                return RemoteTreeWalker::Control::Continue;
            };
        callbacks.onListError = [this,
                                 &summary](const RemoteTreeWalker::Entry &,
                                           const std::string &listError) {
            ++summary.failedEntries;
            summary.error = failureText(
                listError, QCoreApplication::translate(
                               "RemoteOperationController",
                               "Could not read the folder of the server."));
            return RemoteTreeWalker::Control::Continue;
        };

        const RemoteTreeWalker::Result walkResult =
            walker.walk(root, options, callbacks);
        if (walkResult.canceled) {
            summary.outcome = Outcome::Canceled;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController", "Operation canceled");
            summary.partial = summary.affectedEntries > 0;
        }

        if (summary.outcome != Outcome::Canceled) {
            summary.outcome = summary.failedEntries == 0 ? Outcome::Succeeded
                                                         : Outcome::Failed;
            summary.partial =
                summary.failedEntries > 0 && summary.affectedEntries > 0;
        }
        populateRemoteError(summary, openscp::RemoteErrorKind::RemoteIo);
        postMutation(job, summary, root);
        return summary;
    }

    // Extra listing connections for a discovery walk. Once one fails to open
    // (connection limits, interactive authentication), the session keeps
    // scanning on its control connection only.
    RemoteTreeWalker::ConnectionFactory listingConnectionFactory() const {
        if (!openConnection_ || extraConnectionsFailed_->load())
            return {};
        return
            [open = openConnection_, failed = extraConnectionsFailed_](
                std::stop_token stop,
                std::string &error) -> std::unique_ptr<openscp::RemoteClient> {
                if (failed->load())
                    return nullptr;
                std::unique_ptr<openscp::RemoteClient> client =
                    open(stop, error);
                if (!client || !client->isConnected()) {
                    if (!stop.stop_requested())
                        failed->store(true);
                    return nullptr;
                }
                return client;
            };
    }

    RunSummary execute(const Job &job, const TraverseRequest &request,
                       std::stop_token stopToken) {
        RunSummary summary;
        summary.outcome = Outcome::Succeeded;
        const QString root = normalizeRemotePath(request.rootPath);
        const int batchSize = safeBatchSize(request.traversal.batchSize);
        QVector<RemoteEntry> batch;
        batch.reserve(batchSize);
        bool rootListed = false;
        auto lastProgress = std::chrono::steady_clock::now();

        auto flushBatch = [this, &job, &batch] {
            if (batch.isEmpty())
                return;
            QVector<RemoteEntry> entries;
            entries.swap(batch);
            EntryBatch payload{job.key, std::move(entries)};
            postToUi([payload](RemoteOperationController *controller) {
                emit controller->entriesBatchReady(payload);
            });
        };
        auto maybePostProgress = [this, &job, &summary, &lastProgress](
                                     const QString &path, bool force) {
            const auto now = std::chrono::steady_clock::now();
            if (!force && now - lastProgress < std::chrono::milliseconds(100)) {
                return;
            }
            lastProgress = now;
            postProgress(Progress{job.key, path, summary.visitedEntries,
                                  summary.affectedEntries,
                                  summary.failedEntries});
        };

        RemoteTreeWalker walker(*client_);
        RemoteTreeWalker::Options walkerOptions =
            walkerOptionsFrom(request.traversal);
        // A fixed pool size; make it a setting if servers that limit
        // connections per user need fewer.
        walkerOptions.openListingConnection = listingConnectionFactory();
        walkerOptions.maxListingConnections = kExtraListingConnections;

        RemoteTreeWalker::Callbacks callbacks;
        callbacks.waitUntilReady = [this, &job, stopToken] {
            return waitWhilePaused(job, stopToken);
        };
        callbacks.onDirectoryListed =
            [&rootListed,
             &maybePostProgress](const RemoteTreeWalker::Entry &directory) {
                rootListed = true;
                maybePostProgress(directory.path, false);
                return RemoteTreeWalker::Control::Continue;
            };
        callbacks.onListError = [this, &job, stopToken, &summary, &rootListed](
                                    const RemoteTreeWalker::Entry &entry,
                                    const std::string &listError) {
            ++summary.failedEntries;
            summary.unscannedPaths.push_back(entry.relativePath);
            summary.error = failureText(
                listError, QCoreApplication::translate(
                               "RemoteOperationController",
                               "Could not read the folder of the server."));
            // Without the connection, every other folder would fail too.
            if (!rootListed || !client_->isConnected()) {
                summary.outcome = canceled(job, stopToken) ? Outcome::Canceled
                                                           : Outcome::Failed;
                return RemoteTreeWalker::Control::Abort;
            }
            return RemoteTreeWalker::Control::Continue;
        };
        callbacks.onInvalidName =
            [&summary](const RemoteTreeWalker::Entry &directory,
                       const openscp::FileInfo &) {
                ++summary.invalidNames;
                summary.unscannedPaths.push_back(directory.relativePath);
                return RemoteTreeWalker::Control::Continue;
            };
        callbacks.onSkippedSymlink =
            [&summary](const RemoteTreeWalker::Entry &entry) {
                ++summary.visitedEntries;
                ++summary.skippedSymlinks;
                if (entry.isRoot)
                    summary.error = chosenLinkError(entry.path);
                summary.unscannedPaths.push_back(entry.relativePath);
                return RemoteTreeWalker::Control::Continue;
            };
        callbacks.onDepthLimit =
            [&summary](const RemoteTreeWalker::Entry &entry) {
                ++summary.depthLimits;
                summary.unscannedPaths.push_back(entry.relativePath);
                return RemoteTreeWalker::Control::Continue;
            };
        callbacks.onEntry = [&summary, &batch, &flushBatch,
                             batchSize](const RemoteTreeWalker::Entry &entry) {
            ++summary.visitedEntries;
            if (!entry.info.is_dir && !entry.info.has_size)
                ++summary.unknownSizes;
            batch.push_back(RemoteEntry{entry.path, entry.relativePath,
                                        entry.info, entry.depth,
                                        entry.isSymlink});
            if (batch.size() >= batchSize)
                flushBatch();
            return RemoteTreeWalker::Control::Continue;
        };

        const RemoteTreeWalker::Result walkResult =
            walker.walk(root, walkerOptions, callbacks);
        if (walkResult.canceled) {
            summary.outcome = Outcome::Canceled;
            summary.error = QCoreApplication::translate(
                "RemoteOperationController", "Operation canceled");
            summary.partial = summary.visitedEntries > 0;
        }

        if (summary.outcome != Outcome::Canceled &&
            summary.outcome != Outcome::Failed) {
            summary.outcome = rootListed ? Outcome::Succeeded : Outcome::Failed;
            if (!rootListed && summary.error.isEmpty())
                summary.error = QCoreApplication::translate(
                    "RemoteOperationController",
                    "Could not read the folder of the server.");
        }
        if (summary.failedEntries > 0 && summary.outcome == Outcome::Succeeded)
            summary.partial = true;
        flushBatch();
        maybePostProgress(root, true);
        return summary;
    }
};

RemoteOperationController::RemoteOperationController(QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>(this)) {
}

RemoteOperationController::~RemoteOperationController() {
    shutdown();
}

RemoteOperationController::SessionGeneration
RemoteOperationController::installSession(
    std::unique_ptr<openscp::RemoteClient> connectedClient,
    ConnectionFactory openConnection) {
    return impl_->installSession(std::move(connectedClient),
                                 std::move(openConnection));
}

RemoteOperationController::SessionGeneration
RemoteOperationController::clearSession() {
    return impl_->installSession(nullptr, {});
}

RemoteOperationController::SessionGeneration
RemoteOperationController::currentGeneration() const {
    return impl_->currentGeneration();
}

void RemoteOperationController::keepSession() {
    impl_->keepSession();
}

bool RemoteOperationController::hasRequestedSession() const {
    return impl_->hasRequestedSession();
}

RemoteOperationController::JobId
RemoteOperationController::submit(const ListRequest &request) {
    return impl_->enqueue(request, JobKind::List);
}

RemoteOperationController::JobId
RemoteOperationController::submit(const StatRequest &request) {
    return impl_->enqueue(request, JobKind::Stat);
}

RemoteOperationController::JobId
RemoteOperationController::submit(const MkdirRequest &request) {
    return impl_->enqueue(request, JobKind::Mkdir);
}

RemoteOperationController::JobId
RemoteOperationController::submit(const CreateFileRequest &request) {
    return impl_->enqueue(request, JobKind::CreateFile);
}

RemoteOperationController::JobId
RemoteOperationController::submit(const RenameRequest &request) {
    return impl_->enqueue(request, JobKind::Rename);
}

RemoteOperationController::JobId
RemoteOperationController::submit(const DeleteRequest &request) {
    return impl_->enqueue(request, JobKind::Delete);
}

RemoteOperationController::JobId
RemoteOperationController::submit(const ChmodRequest &request) {
    return impl_->enqueue(request, JobKind::Chmod);
}

RemoteOperationController::JobId
RemoteOperationController::submit(const HealthCheckRequest &request) {
    return impl_->enqueue(request, JobKind::HealthCheck);
}

RemoteOperationController::JobId
RemoteOperationController::submit(const TraverseRequest &request) {
    return impl_->enqueue(request, JobKind::Traverse);
}

RemoteOperationController::JobId
RemoteOperationController::submit(const ChecksumRequest &request) {
    return impl_->enqueue(request, JobKind::Checksum);
}

bool RemoteOperationController::cancel(JobId jobId, Interrupt interrupt) {
    return impl_->cancel(jobId, interrupt == Interrupt::Yes);
}

bool RemoteOperationController::setPaused(JobId jobId, bool paused) {
    return impl_->setPaused(jobId, paused);
}

void RemoteOperationController::shutdown() {
    if (impl_)
        impl_->shutdown();
}
