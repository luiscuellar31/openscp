// Unit tests for the serialized remote-operation execution lane.
#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/remote/RemoteOperationController.hpp"
#include "openscp/RemoteClient.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace {

using openscp::testsupport::waitUntil;

struct FakeState {
    std::mutex mutex;
    std::condition_variable wake;
    std::vector<std::string> calls;
    std::map<std::string, std::uint32_t> chmodModes;
    std::filesystem::perms uploadedPermissions = std::filesystem::perms::none;
    std::thread::id workerThread;
    std::thread::id disconnectThread;
    std::thread::id destructorThread;
    std::atomic_int activeCalls{0};
    std::atomic_int maximumActiveCalls{0};
    std::atomic_bool interrupted{false};
    std::atomic_int interruptCalls{0};
    // Makes interrupt() drop the connection, as the SFTP backend does.
    std::atomic_bool interruptDropsConnection{false};
    // Lets a /slow listing finish without an interrupt.
    std::atomic_bool releaseSlow{false};
    // The next listing or stat of this path loses the connection.
    std::string connectionLostAt;
    // The server refuses to delete this link, or to tell that it is one.
    std::string lockedLink;
    openscp::RemoteErrorKind connectionLossKind =
        openscp::RemoteErrorKind::Connection;
};

class ActiveCall {
    public:
    ActiveCall(const std::shared_ptr<FakeState> &state, std::string name)
        : state_(state) {
        const int active = state_->activeCalls.fetch_add(1) + 1;
        int maximum = state_->maximumActiveCalls.load();
        while (active > maximum &&
               !state_->maximumActiveCalls.compare_exchange_weak(maximum,
                                                                 active)) {
        }
        std::lock_guard lock(state_->mutex);
        state_->workerThread = std::this_thread::get_id();
        state_->calls.push_back(std::move(name));
    }

    ~ActiveCall() { state_->activeCalls.fetch_sub(1); }

    private:
    std::shared_ptr<FakeState> state_;
};

class ControllerFakeClient final : public openscp::RemoteClient {
    public:
    explicit ControllerFakeClient(std::shared_ptr<FakeState> state)
        : state_(std::move(state)) {}

    openscp::ProtocolCapabilities capabilities() const override {
        return openscp::capabilitiesForProtocol(openscp::Protocol::Sftp);
    }

    ~ControllerFakeClient() override {
        std::lock_guard lock(state_->mutex);
        state_->destructorThread = std::this_thread::get_id();
    }

    bool connect(const openscp::SessionOptions &, std::string &err) override {
        connected_.store(true);
        state_->interrupted.store(false);
        err.clear();
        return true;
    }

    void disconnect() override {
        connected_.store(false);
        std::lock_guard lock(state_->mutex);
        state_->disconnectThread = std::this_thread::get_id();
    }

    void interrupt() override {
        state_->interruptCalls.fetch_add(1);
        state_->interrupted.store(true);
        if (state_->interruptDropsConnection.load())
            connected_.store(false);
        state_->wake.notify_all();
    }

    // Like the curl backends, an interrupt lasts until it is cleared.
    void clearInterrupt() override { state_->interrupted.store(false); }

    bool isConnected() const override { return connected_.load(); }

    bool list(const std::string &remotePath,
              std::vector<openscp::FileInfo> &out, std::string &err) override {
        ActiveCall call(state_, "list:" + remotePath);
        if (losesConnection(remotePath, err))
            return false;
        if (remotePath == "/slow") {
            std::unique_lock lock(state_->mutex);
            state_->wake.wait_for(lock, std::chrono::seconds(2), [this] {
                return state_->interrupted.load() || state_->releaseSlow.load();
            });
            if (state_->interrupted.load()) {
                err = "Canceled";
                return false;
            }
        }

        if (remotePath.rfind("/wide", 0) == 0) {
            // Slow enough that a scan of /wide outlasts the delay before
            // extra listing connections are opened.
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            out.clear();
            if (remotePath == "/wide") {
                for (int index = 0; index < 40; ++index) {
                    out.push_back({"d" + std::to_string(index), true, 0, false,
                                   0, 0040755u, 1, 1});
                }
            }
            err.clear();
            return true;
        }

        if (remotePath == "/") {
            out = {
                {"docs", true, 0, false, 10, 0040755u, 1, 1},
                {"alpha.txt", false, 10, true, 20, 0100644u, 1, 1},
            };
        } else if (remotePath == "/docs") {
            out = {
                {"beta.txt", false, 20, true, 30, 0100644u, 1, 1},
            };
        } else if (remotePath == "/summary") {
            out = {
                {"linked-file", false, 0, false, 0, 0120777u, 1, 1},
                {"deep", true, 0, false, 0, 0040755u, 1, 1},
                {"unknown.bin", false, 0, false, 0, 0100644u, 1, 1},
                {"../escape.txt", false, 1, true, 0, 0100644u, 1, 1},
                {"nested/escape.txt", false, 1, true, 0, 0100644u, 1, 1},
            };
        } else if (remotePath == "/shared") {
            out = {
                {"notes.txt", false, 1, true, 0, 0100644u, 1, 1},
                {"tool", false, 1, true, 0, 0104755u, 1, 1},
                {"sub", true, 0, false, 0, 0040755u, 1, 1},
            };
        } else if (remotePath == "/summary/deep") {
            out = {
                {"must-not-be-listed.txt", false, 1, true, 0, 0100644u, 1, 1},
            };
        } else if (remotePath == "/links") {
            out = {
                {"current", true, 0, false, 0, 0120777u, 1, 1},
                {"file-link", false, 0, false, 0, 0120777u, 1, 1},
                {"data.txt", false, 4, true, 0, 0100644u, 1, 1},
            };
        } else if (remotePath == "/home") {
            // As a server that shows a link as the folder it leads to.
            out = {
                {"www", true, 0, false, 0, 0040755u, 1, 1},
                {"logs", true, 0, false, 0, 0040755u, 1, 1},
            };
        } else if (remotePath == "/links/current") {
            out = {
                {"link-target.txt", false, 1, true, 0, 0100644u, 1, 1},
            };
        } else if (remotePath == "/many") {
            out.clear();
            for (int index = 0; index < 500; ++index) {
                out.push_back({"f" + std::to_string(index), false, 1, true, 0,
                               0100644u, 1, 1});
            }
        } else if (remotePath == "/unsafe") {
            out = {
                {"safe.txt", false, 4, true, 0, 0100644u, 1, 1},
                {".", true, 0, false, 0, 0040755u, 1, 1},
                {"..", true, 0, false, 0, 0040755u, 1, 1},
                {"nested/escape.txt", false, 1, true, 0, 0100644u, 1, 1},
                {std::string("bad-\xff"), false, 1, true, 0, 0100644u, 1, 1},
            };
        } else {
            out.clear();
        }
        err.clear();
        return true;
    }

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)>,
             std::function<bool()>, bool) override {
        err = "Not used";
        return false;
    }

    bool put(const std::string &localPath, const std::string &remotePath,
             std::string &err, std::function<void(std::size_t, std::size_t)>,
             std::function<bool()>, bool) override {
        ActiveCall call(state_, "put:" + remotePath);
        {
            std::lock_guard lock(state_->mutex);
            state_->uploadedPermissions =
                std::filesystem::status(localPath).permissions();
        }
        err.clear();
        return true;
    }

    bool exists(const std::string &path, bool &isDirectory,
                std::string &err) override {
        ActiveCall call(state_, "exists:" + path);
        isDirectory = path == "/existing";
        err.clear();
        return isDirectory;
    }

    bool stat(const std::string &path, openscp::FileInfo &info,
              std::string &err) override {
        ActiveCall call(state_, "stat:" + path);
        if (losesConnection(path, err))
            return false;
        info = {"stat.txt", false, 5, true, 40, 0100644u, 1, 1};
        err.clear();
        return true;
    }

    bool chmod(const std::string &path, std::uint32_t mode,
               std::string &err) override {
        ActiveCall call(state_, "chmod:" + path);
        {
            std::lock_guard lock(state_->mutex);
            state_->chmodModes[path] = mode & 07777u;
        }
        err.clear();
        return true;
    }

    bool mkdir(const std::string &path, std::string &err,
               unsigned int) override {
        ActiveCall call(state_, "mkdir:" + path);
        err.clear();
        return true;
    }

    bool removeFile(const std::string &path, std::string &err) override {
        ActiveCall call(state_, "removeFile:" + path);
        err.clear();
        return true;
    }

    bool removeDir(const std::string &path, std::string &err) override {
        ActiveCall call(state_, "removeDir:" + path);
        err.clear();
        return true;
    }

    bool isLink(const std::string &path, std::string &err) override {
        ActiveCall call(state_, "isLink:" + path);
        return isUnlockedLink(path, err);
    }

    bool removeLink(const std::string &path, std::string &err) override {
        ActiveCall call(state_, "removeLink:" + path);
        return isUnlockedLink(path, err);
    }

    bool rename(const std::string &from, const std::string &to,
                std::string &err, bool) override {
        ActiveCall call(state_, "rename:" + from + ":" + to);
        err.clear();
        return true;
    }

    bool checksum(const std::string &remotePath, const std::string &algorithm,
                  std::vector<std::uint8_t> &digest, std::string &err,
                  std::function<void(std::size_t, std::size_t)> progress,
                  std::function<bool()> shouldCancel) override {
        ActiveCall call(state_, "checksum:" + remotePath);
        if (algorithm != "SHA-256") {
            err = "Unsupported checksum algorithm";
            setLastOperationError(openscp::RemoteErrorKind::Unsupported, err);
            return false;
        }
        const std::size_t total = remotePath == "/checksum-slow.bin" ? 200 : 4;
        for (std::size_t done = 0; done < total; ++done) {
            if ((shouldCancel && shouldCancel()) ||
                state_->interrupted.load()) {
                err = "Checksum calculation canceled";
                setLastOperationError(openscp::RemoteErrorKind::Canceled, err);
                return false;
            }
            if (progress)
                progress(done + 1, total);
            if (remotePath == "/checksum-slow.bin")
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        digest = remotePath == "/different.bin"
                     ? std::vector<std::uint8_t>{9, 8, 7, 6}
                     : std::vector<std::uint8_t>{1, 2, 3, 4};
        err.clear();
        return true;
    }

    private:
    bool isUnlockedLink(const std::string &path, std::string &err) const {
        err = path == state_->lockedLink ? "Permission denied" : "";
        return err.empty() && path.ends_with("/www");
    }

    bool losesConnection(const std::string &path, std::string &err) {
        std::lock_guard lock(state_->mutex);
        if (path != state_->connectionLostAt)
            return false;
        state_->connectionLostAt.clear();
        connected_.store(false);
        err = "Connection lost";
        setLastOperationError(state_->connectionLossKind, err);
        return true;
    }

    std::shared_ptr<FakeState> state_;
    std::atomic_bool connected_{false};
};

std::unique_ptr<ControllerFakeClient>
makeConnectedClient(const std::shared_ptr<FakeState> &state) {
    auto client = std::make_unique<ControllerFakeClient>(state);
    openscp::SessionOptions options;
    options.host = "controller.test";
    std::string error;
    if (!client->connect(options, error))
        return nullptr;
    return client;
}

template <typename Request>
std::optional<RemoteOperationController::Completion>
completionOf(RemoteOperationController &controller, const Request &request) {
    std::optional<RemoteOperationController::Completion> completion;
    RemoteOperationController::JobId job = 0;
    const QMetaObject::Connection connection = QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &finished) {
            if (finished.result.job.id == job)
                completion = finished;
        });
    job = controller.submit(request);
    waitUntil([&] { return completion.has_value(); });
    QObject::disconnect(connection);
    return completion;
}

OPENSCP_TEST(testTypedOperationsAreSerialized, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    int finishedSignals = 0;
    int successfulSignals = 0;
    qsizetype traversedEntries = 0;
    bool checksumDelivered = false;
    bool checksumProgressDelivered = false;
    bool callbacksOnUiThread = true;
    const QThread *uiThread = QThread::currentThread();

    QObject::connect(
        &controller, &RemoteOperationController::entriesBatchReady, &controller,
        [&](const RemoteOperationController::EntryBatch &batch) {
            callbacksOnUiThread &= QThread::currentThread() == uiThread;
            traversedEntries += batch.entries.size();
        });
    QObject::connect(
        &controller, &RemoteOperationController::checksumCompleted, &controller,
        [&](const RemoteOperationController::ChecksumResult &result) {
            callbacksOnUiThread &= QThread::currentThread() == uiThread;
            if (result.result.outcome ==
                    RemoteOperationController::Outcome::Succeeded &&
                result.path == QStringLiteral("/checksum.bin") &&
                result.digest ==
                    QByteArray::fromRawData("\x01\x02\x03\x04", 4)) {
                checksumDelivered = true;
            }
        });
    QObject::connect(
        &controller, &RemoteOperationController::jobProgress, &controller,
        [&](const RemoteOperationController::Progress &progress) {
            callbacksOnUiThread &= QThread::currentThread() == uiThread;
            if (progress.job.kind ==
                    RemoteOperationController::JobKind::Checksum &&
                progress.processedBytes > 0) {
                checksumProgressDelivered = true;
            }
        });
    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &completion) {
            callbacksOnUiThread &= QThread::currentThread() == uiThread;
            ++finishedSignals;
            if (completion.result.outcome ==
                RemoteOperationController::Outcome::Succeeded) {
                ++successfulSignals;
            }
        });

    controller.installSession(makeConnectedClient(state));
    controller.submit(RemoteOperationController::ListRequest{"/", true});
    controller.submit(RemoteOperationController::StatRequest{"/alpha.txt"});
    controller.submit(
        RemoteOperationController::MkdirRequest{"/created", 0755});
    controller.submit(
        RemoteOperationController::CreateFileRequest{"/empty.txt", true});
    controller.submit(RemoteOperationController::RenameRequest{
        "/created", "/renamed", false});
    controller.submit(RemoteOperationController::DeleteRequest{
        "/old.txt", RemoteOperationController::DeleteKind::File, false, {}});
    RemoteOperationController::DeleteRequest emptyDirectoryCleanup{
        "/docs", RemoteOperationController::DeleteKind::Directory, true, {}};
    emptyDirectoryCleanup.emptyDirectoriesOnly = true;
    controller.submit(emptyDirectoryCleanup);
    controller.submit(
        RemoteOperationController::ChmodRequest{"/alpha.txt", 0600, false, {}});
    controller.submit(
        RemoteOperationController::HealthCheckRequest{"/alpha.txt"});
    RemoteOperationController::TraverseRequest traversal;
    traversal.rootPath = "/";
    traversal.traversal.batchSize = 2;
    controller.submit(traversal);
    controller.submit(
        RemoteOperationController::ChecksumRequest{"/checksum.bin", "SHA-256"});

    test.check(waitUntil([&] { return finishedSignals == 11; }),
               "every typed request should deliver a completion");
    test.check(successfulSignals == 11,
               "all successful fake operations should report success");
    test.check(traversedEntries == 3,
               "a traversal should stream every entry, the last ones too");
    test.check(state->maximumActiveCalls.load() == 1,
               "remote calls should execute on one serialized lane");
    test.check(callbacksOnUiThread,
               "all controller results should be delivered on the Qt thread");
    test.check(checksumDelivered && checksumProgressDelivered,
               "typed checksum jobs should return digest and progress");
    {
        std::lock_guard lock(state->mutex);
        const bool cleanupDeletedFile =
            std::find(state->calls.cbegin(), state->calls.cend(),
                      "removeFile:/docs/beta.txt") != state->calls.cend();
        test.check(!cleanupDeletedFile,
                   "empty-directory cleanup must never delete remote files");
    }
}

OPENSCP_TEST(testChecksumCancellationKeepsEventLoopResponsive, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    RemoteOperationController::JobId checksumJob = 0;
    bool started = false;
    bool canceled = false;
    bool typedCanceled = false;
    bool eventLoopAdvanced = false;

    QObject::connect(&controller, &RemoteOperationController::jobStarted,
                     &controller,
                     [&](const RemoteOperationController::JobKey &job) {
                         if (job.id == checksumJob)
                             started = true;
                     });
    QObject::connect(
        &controller, &RemoteOperationController::checksumCompleted, &controller,
        [&](const RemoteOperationController::ChecksumResult &result) {
            if (result.result.job.id == checksumJob) {
                typedCanceled = result.result.outcome ==
                                RemoteOperationController::Outcome::Canceled;
            }
        });
    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &completion) {
            if (completion.result.job.id == checksumJob) {
                canceled = completion.result.outcome ==
                           RemoteOperationController::Outcome::Canceled;
            }
        });

    controller.installSession(makeConnectedClient(state));
    test.check(waitUntil([&] { return controller.hasRequestedSession(); }),
               "checksum cancellation session should be requested");
    checksumJob = controller.submit(RemoteOperationController::ChecksumRequest{
        QStringLiteral("/checksum-slow.bin"), QStringLiteral("SHA-256")});
    QTimer::singleShot(0, &controller, [&] { eventLoopAdvanced = true; });
    test.check(waitUntil([&] { return started && eventLoopAdvanced; }),
               "remote checksum must leave the Qt event loop responsive");
    test.check(controller.cancel(checksumJob),
               "an active checksum should accept cancellation");
    test.check(waitUntil([&] { return canceled && typedCanceled; }),
               "checksum cancellation should reach typed and generic results");
    test.check(state->interrupted.load(),
               "checksum cancellation should interrupt blocking remote I/O");
}

OPENSCP_TEST(testListRejectsUnsafeNames, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    RemoteOperationController::JobId listJob = 0;
    std::optional<RemoteOperationController::ListResult> listResult;
    std::optional<RemoteOperationController::Completion> completion;

    QObject::connect(&controller, &RemoteOperationController::listCompleted,
                     &controller,
                     [&](const RemoteOperationController::ListResult &result) {
                         if (result.result.job.id == listJob)
                             listResult = result;
                     });
    QObject::connect(&controller, &RemoteOperationController::jobFinished,
                     &controller,
                     [&](const RemoteOperationController::Completion &result) {
                         if (result.result.job.id == listJob)
                             completion = result;
                     });

    controller.installSession(makeConnectedClient(state));
    listJob = controller.submit(
        RemoteOperationController::ListRequest{"/unsafe", true});
    test.check(waitUntil([&] { return listResult && completion; }),
               "unsafe-name list fixture should complete");
    test.check(listResult && listResult->entries.size() == 1 &&
                   listResult->entries.front().name == "safe.txt",
               "normal listings must filter unsafe and invalid UTF-8 names");
    test.check(completion && completion->invalidNames == 4,
               "normal listings should report every rejected name");
}

OPENSCP_TEST(testRecursiveDeleteRemovesLinksWithoutFollowingThem, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    RemoteOperationController::JobId deleteJob = 0;
    std::optional<RemoteOperationController::Completion> completion;
    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &finished) {
            if (finished.result.job.id == deleteJob)
                completion = finished;
        });

    controller.installSession(makeConnectedClient(state));
    RemoteOperationController::DeleteRequest deletion;
    deletion.path = QStringLiteral("/links");
    deletion.kind = RemoteOperationController::DeleteKind::Directory;
    deletion.recursive = true;
    deletion.traversal.skipSymlinks = false;
    deleteJob = controller.submit(deletion);

    test.check(waitUntil([&] { return completion.has_value(); }),
               "recursive delete with links should complete");
    test.check(completion &&
                   completion->result.outcome ==
                       RemoteOperationController::Outcome::Succeeded &&
                   completion->skippedSymlinks == 0,
               "a folder with links should be deleted completely");

    std::lock_guard lock(state->mutex);
    const auto called = [&](const std::string &name) {
        return std::find(state->calls.cbegin(), state->calls.cend(), name) !=
               state->calls.cend();
    };
    test.check(called("removeFile:/links/current") &&
                   called("removeFile:/links/file-link") &&
                   called("removeFile:/links/data.txt") &&
                   called("removeDir:/links"),
               "links should be removed as entries before their folder");
    test.check(!called("list:/links/current") &&
                   !called("removeFile:/links/current/link-target.txt"),
               "a recursive delete must never follow a link");
}

// Entering a link that the server lists as a folder would delete the files of
// a folder that nobody chose, such as a site behind its "www".
OPENSCP_TEST(testRecursiveDeleteLeavesAloneWhatALinkListedAsAFolderHides,
             test) {
    using Outcome = RemoteOperationController::Outcome;
    const auto deleteFolder = [&test](const std::string &path,
                                      const std::string &lockedLink) {
        RemoteOperationController controller;
        const auto state = std::make_shared<FakeState>();
        state->lockedLink = lockedLink;
        std::optional<Outcome> outcome;
        QObject::connect(
            &controller, &RemoteOperationController::jobFinished, &controller,
            [&](const RemoteOperationController::Completion &finished) {
                outcome = finished.result.outcome;
            });
        controller.installSession(makeConnectedClient(state));
        RemoteOperationController::DeleteRequest deletion;
        deletion.path = QString::fromStdString(path);
        deletion.kind = RemoteOperationController::DeleteKind::Directory;
        deletion.recursive = true;
        deletion.traversal.skipSymlinks = false;
        controller.submit(deletion);
        test.check(waitUntil([&] { return outcome.has_value(); }),
                   "deleting " + path + " should complete");
        std::lock_guard lock(state->mutex);
        return std::make_pair(outcome.value_or(Outcome::Failed), state->calls);
    };
    using Calls = std::vector<std::string>;

    const auto [folder, folderCalls] = deleteFolder("/home", {});
    test.check(folder == Outcome::Succeeded &&
                   folderCalls ==
                       Calls({"removeLink:/home", "list:/home",
                              "removeLink:/home/logs", "list:/home/logs",
                              "removeDir:/home/logs", "removeLink:/home/www",
                              "removeDir:/home"}),
               "a link inside the folder should go without being entered");

    const auto [link, linkCalls] = deleteFolder("/home/www", {});
    test.check(link == Outcome::Succeeded &&
                   linkCalls == Calls({"removeLink:/home/www"}),
               "a chosen link should go without being entered");

    const auto [locked, lockedCalls] = deleteFolder("/home/www", "/home/www");
    test.check(locked == Outcome::Failed &&
                   lockedCalls == Calls({"removeLink:/home/www"}),
               "a link that cannot go should not be entered either");
}

// A move to this computer deletes each file that it has copied, the cleanup
// after it deletes empty folders, and a recursive change of permissions reaches
// every entry. None may go through such a link either.
OPENSCP_TEST(testWalksThatChangeFilesSkipALinkListedAsAFolder, test) {
    using Calls = std::vector<std::string>;
    using Outcome = RemoteOperationController::Outcome;
    enum class Walk { Move, Cleanup, Permissions };
    struct Finished {
        RemoteOperationController::Completion completion;
        Calls calls;
        QStringList found;
    };
    const auto run = [&test](Walk walk, const QString &path,
                             const std::string &lockedLink = {}) {
        RemoteOperationController controller;
        const auto state = std::make_shared<FakeState>();
        state->lockedLink = lockedLink;
        Finished finished;
        bool ended = false;
        QObject::connect(
            &controller, &RemoteOperationController::entriesBatchReady,
            &controller,
            [&](const RemoteOperationController::EntryBatch &batch) {
                for (const auto &entry : batch.entries)
                    finished.found.append(entry.path);
            });
        QObject::connect(
            &controller, &RemoteOperationController::jobFinished, &controller,
            [&](const RemoteOperationController::Completion &completion) {
                finished.completion = completion;
                ended = true;
            });
        controller.installSession(makeConnectedClient(state));
        if (walk == Walk::Move) {
            RemoteOperationController::TraverseRequest request;
            request.rootPath = path;
            request.traversal.skipLinksShownAsFolders = true;
            controller.submit(request);
        } else if (walk == Walk::Cleanup) {
            RemoteOperationController::DeleteRequest request;
            request.path = path;
            request.kind = RemoteOperationController::DeleteKind::Directory;
            request.recursive = true;
            request.emptyDirectoriesOnly = true;
            controller.submit(request);
        } else {
            RemoteOperationController::ChmodRequest request;
            request.path = path;
            request.recursive = true;
            controller.submit(request);
        }
        test.check(waitUntil([&] { return ended; }), "the walk should end");
        std::lock_guard lock(state->mutex);
        finished.calls = state->calls;
        return finished;
    };
    const auto joined = [](const Calls &calls) {
        std::string text;
        for (const std::string &call : calls)
            text += " " + call;
        return text;
    };

    const QString home = QStringLiteral("/home");
    const QString link = QStringLiteral("/home/www");
    const Finished move = run(Walk::Move, home);
    test.check(move.calls ==
                       Calls({"isLink:/home", "list:/home", "isLink:/home/www",
                              "isLink:/home/logs", "list:/home/logs"}) &&
                   move.found == QStringList({QStringLiteral("/home/logs")}) &&
                   move.completion.skippedSymlinks == 1,
               "a move should leave the link out:" + joined(move.calls));
    const Finished cleanup = run(Walk::Cleanup, home);
    test.check(cleanup.calls ==
                   Calls({"isLink:/home", "list:/home", "isLink:/home/www",
                          "isLink:/home/logs", "list:/home/logs",
                          "removeDir:/home/logs", "removeDir:/home"}),
               "the cleanup should not enter the link:" +
                   joined(cleanup.calls));
    const Finished permissions = run(Walk::Permissions, home);
    test.check(permissions.calls ==
                   Calls({"isLink:/home", "chmod:/home", "list:/home",
                          "isLink:/home/www", "isLink:/home/logs",
                          "chmod:/home/logs", "list:/home/logs"}),
               "a change of permissions should not enter the link:" +
                   joined(permissions.calls));

    for (const Walk walk : {Walk::Move, Walk::Cleanup, Walk::Permissions}) {
        const Finished chosen = run(walk, link);
        test.check(chosen.calls == Calls({"isLink:/home/www"}) &&
                       chosen.found.isEmpty(),
                   "a chosen link should not be entered:" +
                       joined(chosen.calls));
        const auto &result = chosen.completion.result;
        test.check(walk == Walk::Cleanup ||
                       (result.outcome == Outcome::Failed &&
                        result.error.startsWith(link)),
                   "the user should learn that it is a link: " +
                       result.error.toStdString());
    }

    const Finished unanswered = run(Walk::Move, home, "/home/www");
    test.check(unanswered.found ==
                       QStringList({QStringLiteral("/home/logs")}) &&
                   unanswered.completion.failedEntries == 1,
               "a folder that could be a link should not be entered:" +
                   joined(unanswered.calls));
}

OPENSCP_TEST(testNoRequestReachesTheWholeServer, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    int refused = 0;
    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &finished) {
            refused += finished.result.outcome ==
                       RemoteOperationController::Outcome::Failed;
        });
    controller.installSession(makeConnectedClient(state));
    int submitted = 0;
    for (const char *path : {"/", "", "/links/.."}) {
        RemoteOperationController::DeleteRequest deletion;
        deletion.path = QString::fromLatin1(path);
        deletion.kind = RemoteOperationController::DeleteKind::Directory;
        for (const bool recursive : {true, false}) {
            deletion.recursive = recursive;
            controller.submit(deletion);
            ++submitted;
        }
        RemoteOperationController::ChmodRequest permissions;
        permissions.path = deletion.path;
        permissions.recursive = true;
        controller.submit(permissions);
        ++submitted;
    }
    test.check(waitUntil([&] { return refused == submitted; }),
               "deleting or changing the whole server should be refused");
    std::lock_guard lock(state->mutex);
    test.check(state->calls.empty(), "nothing should reach the server");
}

OPENSCP_TEST(testRecursiveMutationsThrottleTheirProgress, test) {
    // A recursive deletion or chmod posted one progress event per entry, so a
    // fast server filled the UI's event queue to show nothing useful.
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    std::map<RemoteOperationController::JobId, int> progressEvents;
    std::set<RemoteOperationController::JobId> finished;
    QObject::connect(&controller, &RemoteOperationController::jobProgress,
                     &controller,
                     [&](const RemoteOperationController::Progress &progress) {
                         ++progressEvents[progress.job.id];
                     });
    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &completion) {
            finished.insert(completion.result.job.id);
        });
    controller.installSession(makeConnectedClient(state));
    RemoteOperationController::DeleteRequest deletion;
    deletion.path = QStringLiteral("/many");
    deletion.kind = RemoteOperationController::DeleteKind::Directory;
    deletion.recursive = true;
    RemoteOperationController::ChmodRequest permissions;
    permissions.path = QStringLiteral("/many");
    permissions.mode = 0755;
    permissions.recursive = true;
    const auto deleteJob = controller.submit(deletion);
    const auto chmodJob = controller.submit(permissions);
    test.check(waitUntil([&] {
                   return finished.contains(deleteJob) &&
                          finished.contains(chmodJob);
               }),
               "both recursive operations should finish");
    test.check(progressEvents[deleteJob] < 50 && progressEvents[chmodJob] < 50,
               "500 entries should not post one progress event each: " +
                   std::to_string(progressEvents[deleteJob]) + " and " +
                   std::to_string(progressEvents[chmodJob]));
}

OPENSCP_TEST(testRecursiveChmodKeepsSpecialBitsWhereTheyWere, test) {
    // A folder with the set-group-ID bit gave it to every file inside, which
    // then ran with the group of the file.
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    bool finished = false;
    QObject::connect(&controller, &RemoteOperationController::jobFinished,
                     &controller,
                     [&](const RemoteOperationController::Completion &) {
                         finished = true;
                     });
    controller.installSession(makeConnectedClient(state));
    RemoteOperationController::ChmodRequest request;
    request.path = QStringLiteral("/shared");
    request.mode = 0042775;
    request.recursive = true;
    (void)controller.submit(request);
    test.check(waitUntil([&] { return finished; }),
               "the recursive change should finish");
    std::lock_guard lock(state->mutex);
    const std::map<std::string, std::uint32_t> expected{
        {"/shared", 02775u},
        {"/shared/notes.txt", 0775u},
        {"/shared/tool", 04775u},
        {"/shared/sub", 0775u}};
    test.check(state->chmodModes == expected,
               "every entry should keep only its own special bits");
}

#ifndef Q_OS_WIN
OPENSCP_TEST(testNewRemoteFilesAreReadableByOthers, test) {
    // Uploads keep the permissions of the local file, and the one behind "New
    // file" was a private temporary file.
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    bool finished = false;
    QObject::connect(&controller, &RemoteOperationController::jobFinished,
                     &controller,
                     [&](const RemoteOperationController::Completion &) {
                         finished = true;
                     });
    controller.installSession(makeConnectedClient(state));
    RemoteOperationController::CreateFileRequest request;
    request.path = QStringLiteral("/new.txt");
    request.overwrite = true;
    (void)controller.submit(request);
    test.check(waitUntil([&] { return finished; }), "the file should be made");
    std::lock_guard lock(state->mutex);
    test.check(state->uploadedPermissions ==
                   static_cast<std::filesystem::perms>(0644),
               "a new remote file should have the usual permissions");
}
#endif

OPENSCP_TEST(testRecursiveMutationsRejectUnsafeNames, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    RemoteOperationController::JobId deleteJob = 0;
    RemoteOperationController::JobId chmodJob = 0;
    std::optional<RemoteOperationController::Completion> deleteCompletion;
    std::optional<RemoteOperationController::Completion> chmodCompletion;

    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &completion) {
            if (completion.result.job.id == deleteJob)
                deleteCompletion = completion;
            if (completion.result.job.id == chmodJob)
                chmodCompletion = completion;
        });

    controller.installSession(makeConnectedClient(state));
    RemoteOperationController::DeleteRequest deletion;
    deletion.path = QStringLiteral("/summary");
    deletion.kind = RemoteOperationController::DeleteKind::Directory;
    deletion.recursive = true;
    deletion.traversal.skipSymlinks = true;
    deleteJob = controller.submit(deletion);

    RemoteOperationController::ChmodRequest chmod;
    chmod.path = QStringLiteral("/summary");
    chmod.mode = 0600;
    chmod.recursive = true;
    chmod.traversal.skipSymlinks = true;
    chmodJob = controller.submit(chmod);

    test.check(waitUntil([&] { return deleteCompletion && chmodCompletion; }),
               "recursive mutation safety fixtures should complete");
    const auto checkCounters =
        [&](const std::optional<RemoteOperationController::Completion>
                &completion,
            const char *context) {
            test.check(completion.has_value(), context);
            if (!completion)
                return;
            test.check(completion->invalidNames == 2,
                       "recursive mutations should count unsafe names");
            test.check(completion->skippedSymlinks == 1,
                       "recursive mutations should count skipped symlinks");
            test.check(completion->result.outcome ==
                               RemoteOperationController::Outcome::Failed &&
                           completion->result.partial,
                       "skipping unsafe mutation targets should report a "
                       "partial failure");
        };
    checkCounters(deleteCompletion,
                  "recursive delete completion should be available");
    checkCounters(chmodCompletion,
                  "recursive chmod completion should be available");

    std::lock_guard lock(state->mutex);
    test.check(
        std::none_of(state->calls.cbegin(), state->calls.cend(),
                     [](const std::string &call) {
                         return call.find("../") != std::string::npos ||
                                call.find("nested/escape") !=
                                    std::string::npos ||
                                call.find("linked-file") != std::string::npos;
                     }),
        "recursive mutations must never target unsafe names or skipped links");
}

OPENSCP_TEST(testCancellationAndGenerationReplacement, test) {
    RemoteOperationController controller;
    const auto firstState = std::make_shared<FakeState>();
    const auto secondState = std::make_shared<FakeState>();
    RemoteOperationController::JobId slowJob = 0;
    RemoteOperationController::JobId queuedJob = 0;
    bool slowStarted = false;
    bool slowCanceled = false;
    bool queuedSuperseded = false;
    RemoteOperationController::JobId nextJob = 0;
    bool nextSucceeded = false;

    QObject::connect(&controller, &RemoteOperationController::jobStarted,
                     &controller,
                     [&](const RemoteOperationController::JobKey &job) {
                         if (job.id == slowJob)
                             slowStarted = true;
                     });
    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &completion) {
            if (completion.result.job.id == slowJob) {
                slowCanceled = completion.result.outcome ==
                               RemoteOperationController::Outcome::Canceled;
            }
            if (completion.result.job.id == queuedJob) {
                queuedSuperseded =
                    completion.result.outcome ==
                    RemoteOperationController::Outcome::Superseded;
            }
            if (completion.result.job.id == nextJob) {
                nextSucceeded = completion.result.outcome ==
                                RemoteOperationController::Outcome::Succeeded;
            }
        });

    controller.installSession(makeConnectedClient(firstState));
    slowJob = controller.submit(
        RemoteOperationController::ListRequest{"/slow", true});
    queuedJob =
        controller.submit(RemoteOperationController::StatRequest{"/queued"});
    test.check(waitUntil([&] { return slowStarted; }),
               "slow request should start on the worker");

    controller.installSession(makeConnectedClient(secondState));
    nextJob =
        controller.submit(RemoteOperationController::StatRequest{"/next"});
    waitUntil(
        [&] { return slowCanceled && queuedSuperseded && nextSucceeded; });
    test.check(slowCanceled, "session replacement should cancel active work");
    test.check(queuedSuperseded,
               "session replacement should supersede queued work");
    test.check(nextSucceeded, "replacement session should run new work");
    test.check(firstState->interrupted.load(),
               "replacing a session should interrupt active network I/O");
    test.check(firstState->destructorThread == firstState->workerThread,
               "the serialized lane should destroy the replaced client");
    test.check(firstState->destructorThread != std::this_thread::get_id(),
               "a replaced client should not be destroyed on the UI thread");
}

OPENSCP_TEST(testExplicitCancellationAndShutdown, test) {
    const auto state = std::make_shared<FakeState>();
    RemoteOperationController::JobId slowJob = 0;
    bool started = false;
    bool canceled = false;
    {
        RemoteOperationController controller;
        QObject::connect(&controller, &RemoteOperationController::jobStarted,
                         &controller,
                         [&](const RemoteOperationController::JobKey &job) {
                             if (job.id == slowJob)
                                 started = true;
                         });
        QObject::connect(
            &controller, &RemoteOperationController::jobFinished, &controller,
            [&](const RemoteOperationController::Completion &completion) {
                if (completion.result.job.id == slowJob) {
                    canceled = completion.result.outcome ==
                               RemoteOperationController::Outcome::Canceled;
                }
            });

        controller.installSession(makeConnectedClient(state));
        test.check(waitUntil([&] { return controller.hasRequestedSession(); }),
                   "controller should expose the requested session state");
        slowJob = controller.submit(
            RemoteOperationController::ListRequest{"/slow", true});
        test.check(waitUntil([&] { return started; }),
                   "cancel test operation should start");
        test.check(controller.cancel(slowJob),
                   "cancel should find an active job");
        test.check(waitUntil([&] { return canceled; }),
                   "an interrupted list should report cancellation");
        controller.shutdown();
        controller.shutdown();
    }
    test.check(state->disconnectThread == state->workerThread,
               "shutdown should disconnect on the serialized lane");
    test.check(state->destructorThread == state->workerThread,
               "shutdown should destroy the client on the serialized lane");
}

OPENSCP_TEST(testTraversalPauseProvidesBackpressure, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    RemoteOperationController::JobId slowJob = 0;
    RemoteOperationController::JobId traversalJob = 0;
    bool slowStarted = false;
    bool slowFinished = false;
    bool traversalStarted = false;
    bool traversalFinished = false;

    QObject::connect(&controller, &RemoteOperationController::jobStarted,
                     &controller,
                     [&](const RemoteOperationController::JobKey &job) {
                         if (job.id == slowJob)
                             slowStarted = true;
                         if (job.id == traversalJob)
                             traversalStarted = true;
                     });
    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &completion) {
            if (completion.result.job.id == slowJob)
                slowFinished = true;
            if (completion.result.job.id == traversalJob)
                traversalFinished = true;
        });

    controller.installSession(makeConnectedClient(state));
    test.check(waitUntil([&] { return controller.hasRequestedSession(); }),
               "pause test session should be requested");
    slowJob = controller.submit(
        RemoteOperationController::ListRequest{"/slow", true});
    test.check(waitUntil([&] { return slowStarted; }),
               "pause test blocker should start");

    RemoteOperationController::TraverseRequest traversal;
    traversal.rootPath = "/";
    traversal.traversal.batchSize = 1;
    traversalJob = controller.submit(traversal);
    test.check(controller.setPaused(traversalJob, true),
               "queued traversal should accept backpressure pause");
    controller.cancel(slowJob);
    test.check(waitUntil([&] { return slowFinished; }),
               "blocker should finish after cancellation");
    // The window counts only once the traversal runs, so a late start
    // cannot pass the check without it.
    test.check(waitUntil([&] { return traversalStarted; }),
               "the paused traversal should start");

    QElapsedTimer pauseWindow;
    pauseWindow.start();
    while (pauseWindow.elapsed() < 75)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    {
        std::lock_guard lock(state->mutex);
        const bool listedRoot =
            std::find(state->calls.cbegin(), state->calls.cend(), "list:/") !=
            state->calls.cend();
        test.check(!listedRoot,
                   "paused traversal must not issue another network listing");
    }

    test.check(controller.setPaused(traversalJob, false),
               "paused traversal should resume");
    test.check(waitUntil([&] { return traversalFinished; }),
               "resumed traversal should finish");
}

OPENSCP_TEST(testHealthChecksYieldToUserWork, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    RemoteOperationController::JobId blocker = 0;
    RemoteOperationController::JobId health = 0;
    RemoteOperationController::JobId userStat = 0;
    bool blockerStarted = false;
    bool healthFinished = false;
    bool statFinished = false;

    QObject::connect(&controller, &RemoteOperationController::jobStarted,
                     &controller,
                     [&](const RemoteOperationController::JobKey &job) {
                         if (job.id == blocker)
                             blockerStarted = true;
                     });
    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &completion) {
            if (completion.result.job.id == health)
                healthFinished = true;
            if (completion.result.job.id == userStat)
                statFinished = true;
        });

    controller.installSession(makeConnectedClient(state));
    test.check(waitUntil([&] { return controller.hasRequestedSession(); }),
               "priority test session should be requested");
    blocker = controller.submit(
        RemoteOperationController::ListRequest{"/slow", true});
    test.check(waitUntil([&] { return blockerStarted; }),
               "priority test blocker should start");

    health = controller.submit(
        RemoteOperationController::HealthCheckRequest{"/probe"});
    userStat =
        controller.submit(RemoteOperationController::StatRequest{"/priority"});
    controller.cancel(blocker);
    test.check(waitUntil([&] { return healthFinished && statFinished; }),
               "queued health and user jobs should both finish");

    std::lock_guard lock(state->mutex);
    const auto statPosition =
        std::find(state->calls.cbegin(), state->calls.cend(), "stat:/priority");
    const auto healthPosition =
        std::find(state->calls.cbegin(), state->calls.cend(), "stat:/probe");
    test.check(statPosition != state->calls.cend() &&
                   healthPosition != state->calls.cend() &&
                   statPosition < healthPosition,
               "queued health checks must yield to later user operations");
}

OPENSCP_TEST(testDiscoverySummaryCountersAndConfinement, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    std::optional<RemoteOperationController::Completion> traversalCompletion;
    QVector<QString> emittedPaths;
    RemoteOperationController::JobId traversalJob = 0;

    QObject::connect(&controller, &RemoteOperationController::entriesBatchReady,
                     &controller,
                     [&](const RemoteOperationController::EntryBatch &batch) {
                         if (batch.job.id != traversalJob)
                             return;
                         for (const auto &entry : batch.entries)
                             emittedPaths.push_back(entry.relativePath);
                     });
    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &completion) {
            if (completion.result.job.id == traversalJob)
                traversalCompletion = completion;
        });

    controller.installSession(makeConnectedClient(state));

    RemoteOperationController::TraverseRequest traversal;
    traversal.rootPath = QStringLiteral("/summary");
    traversal.traversal.maxDepth = 1;
    traversal.traversal.skipSymlinks = true;
    traversalJob = controller.submit(traversal);

    waitUntil([&] { return traversalCompletion.has_value(); });
    test.check(traversalCompletion.has_value(),
               "a traversal should report its summary");
    if (!traversalCompletion)
        return;
    test.check(traversalCompletion->result.outcome ==
                   RemoteOperationController::Outcome::Succeeded,
               "counter fixture discovery should succeed");
    test.check(traversalCompletion->visitedEntries == 3,
               "discovery should count valid visible entries");
    test.check(emittedPaths.size() == 2,
               "discovery should stream the entries it does not skip");
    test.check(traversalCompletion->skippedSymlinks == 1,
               "discovery should count skipped symbolic links");
    test.check(traversalCompletion->depthLimits == 1,
               "discovery should count directories capped by depth");
    test.check(traversalCompletion->invalidNames == 2,
               "discovery should count unsafe remote names");
    test.check(traversalCompletion->unknownSizes == 1,
               "discovery should count files with unknown sizes");

    test.check(
        std::none_of(emittedPaths.cbegin(), emittedPaths.cend(),
                     [](const QString &path) {
                         return path.contains(QStringLiteral("..")) ||
                                path.contains(QStringLiteral("nested/escape"));
                     }),
        "unsafe remote names must never escape into streamed relative paths");
    {
        std::lock_guard lock(state->mutex);
        test.check(std::find(state->calls.cbegin(), state->calls.cend(),
                             "list:/summary/deep") == state->calls.cend(),
                   "depth-limited directories must not issue a child listing");
    }
}

OPENSCP_TEST(testLongScansListOnExtraConnections, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    std::atomic_int opened{0};
    std::atomic_bool refuseConnections{false};
    std::optional<RemoteOperationController::Completion> completion;
    RemoteOperationController::JobId job = 0;

    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &finished) {
            if (finished.result.job.id == job)
                completion = finished;
        });

    controller.installSession(makeConnectedClient(state),
                              [&](std::stop_token, std::string &error)
                                  -> std::unique_ptr<openscp::RemoteClient> {
                                  ++opened;
                                  if (refuseConnections.load()) {
                                      error = "Too many connections";
                                      return nullptr;
                                  }
                                  return makeConnectedClient(state);
                              });
    const auto scanWide = [&] {
        completion.reset();
        RemoteOperationController::TraverseRequest traversal;
        traversal.rootPath = QStringLiteral("/wide");
        job = controller.submit(traversal);
        return waitUntil([&] { return completion.has_value(); },
                         std::chrono::seconds(10)) &&
               completion->result.outcome ==
                   RemoteOperationController::Outcome::Succeeded &&
               completion->visitedEntries == 40;
    };

    test.check(scanWide(), "a long scan should report the whole tree");
    test.check(opened.load() == 3 && state->maximumActiveCalls.load() > 1,
               "a long scan should list on extra connections concurrently");

    refuseConnections.store(true);
    opened.store(0);
    test.check(scanWide(),
               "a scan should finish on the control connection when extra "
               "connections are refused");
    const int attemptsAfterRefusal = opened.load();
    test.check(attemptsAfterRefusal >= 1,
               "the refused scan should have tried an extra connection");
    test.check(scanWide(), "a later scan should still finish");
    test.check(opened.load() == attemptsAfterRefusal,
               "a session must not retry extra connections after a refusal");
}

OPENSCP_TEST(testCanceledJobDroppingConnectionIsReopened, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    state->interruptDropsConnection.store(true);
    std::atomic_int opened{0};
    RemoteOperationController::JobId slowJob = 0;
    bool slowStarted = false;
    std::optional<RemoteOperationController::ListResult> slowResult;

    QObject::connect(&controller, &RemoteOperationController::jobStarted,
                     &controller,
                     [&](const RemoteOperationController::JobKey &job) {
                         if (job.id == slowJob)
                             slowStarted = true;
                     });
    QObject::connect(&controller, &RemoteOperationController::listCompleted,
                     &controller,
                     [&](const RemoteOperationController::ListResult &result) {
                         if (result.result.job.id == slowJob)
                             slowResult = result;
                     });

    controller.installSession(makeConnectedClient(state),
                              [&](std::stop_token, std::string &)
                                  -> std::unique_ptr<openscp::RemoteClient> {
                                  ++opened;
                                  return makeConnectedClient(state);
                              });
    const auto listRoot = [&] {
        std::optional<RemoteOperationController::ListResult> root;
        const RemoteOperationController::JobId job = controller.submit(
            RemoteOperationController::ListRequest{"/", true});
        QMetaObject::Connection connection = QObject::connect(
            &controller, &RemoteOperationController::listCompleted, &controller,
            [&](const RemoteOperationController::ListResult &result) {
                if (result.result.job.id == job)
                    root = result;
            });
        const bool finished = waitUntil([&] { return root.has_value(); });
        QObject::disconnect(connection);
        return finished &&
               root->result.outcome ==
                   RemoteOperationController::Outcome::Succeeded &&
               root->entries.size() == 2;
    };

    slowJob = controller.submit(
        RemoteOperationController::ListRequest{"/slow", true});
    test.check(waitUntil([&] { return slowStarted; }),
               "the listing to cancel should start");
    test.check(controller.cancel(slowJob), "cancel should find the listing");
    test.check(waitUntil([&] { return slowResult.has_value(); }) &&
                   slowResult->result.outcome ==
                       RemoteOperationController::Outcome::Canceled,
               "the interrupted listing should report cancellation");

    test.check(listRoot(),
               "the job after a dropped connection should run on a new one");
    test.check(opened.load() == 1,
               "a dropped control connection should be reopened once");
    test.check(state->disconnectThread == state->workerThread,
               "the dropped client should be disconnected on the lane");
    test.check(listRoot() && opened.load() == 1,
               "a healthy control connection must not be reopened");
}

OPENSCP_TEST(testReplacedListingKeepsTheConnection, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    state->interruptDropsConnection.store(true);
    std::atomic_int opened{0};
    RemoteOperationController::JobId slowJob = 0;
    RemoteOperationController::JobId nextJob = 0;
    bool slowStarted = false;
    std::optional<RemoteOperationController::ListResult> slowResult;
    std::optional<RemoteOperationController::ListResult> nextResult;

    QObject::connect(&controller, &RemoteOperationController::jobStarted,
                     &controller,
                     [&](const RemoteOperationController::JobKey &job) {
                         if (job.id == slowJob)
                             slowStarted = true;
                     });
    QObject::connect(&controller, &RemoteOperationController::listCompleted,
                     &controller,
                     [&](const RemoteOperationController::ListResult &result) {
                         if (result.result.job.id == slowJob)
                             slowResult = result;
                         if (result.result.job.id == nextJob)
                             nextResult = result;
                     });
    controller.installSession(makeConnectedClient(state),
                              [&](std::stop_token, std::string &)
                                  -> std::unique_ptr<openscp::RemoteClient> {
                                  ++opened;
                                  return makeConnectedClient(state);
                              });

    slowJob = controller.submit(
        RemoteOperationController::ListRequest{"/slow", true});
    test.check(waitUntil([&] { return slowStarted; }),
               "the listing to replace should start");
    test.check(
        controller.cancel(slowJob, RemoteOperationController::Interrupt::No),
        "a cooperative cancel should find the listing");
    nextJob =
        controller.submit(RemoteOperationController::ListRequest{"/", true});
    test.check(state->interruptCalls.load() == 0,
               "replacing a listing must not interrupt the call in progress");
    {
        std::lock_guard lock(state->mutex);
        state->releaseSlow.store(true);
    }
    state->wake.notify_all();

    test.check(waitUntil([&] { return nextResult.has_value(); }) &&
                   nextResult->result.outcome ==
                       RemoteOperationController::Outcome::Succeeded,
               "the replacing listing should run after the replaced one");
    test.check(slowResult.has_value() &&
                   slowResult->result.outcome ==
                       RemoteOperationController::Outcome::Canceled,
               "the replaced listing should report cancellation");
    test.check(opened.load() == 0 && state->interruptCalls.load() == 0,
               "a replaced listing should keep the control connection");
}

OPENSCP_TEST(testLeftoverInterruptDoesNotStopTheNextJob, test) {
    // A cancel that reaches a job just as it ends leaves its interrupt behind;
    // the next job must not inherit it.
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    std::optional<RemoteOperationController::ListResult> result;
    QObject::connect(&controller, &RemoteOperationController::listCompleted,
                     &controller,
                     [&](const RemoteOperationController::ListResult &done) {
                         result = done;
                     });
    controller.installSession(makeConnectedClient(state));
    state->interrupted.store(true);
    state->releaseSlow.store(true);
    controller.submit(RemoteOperationController::ListRequest{"/slow", true});
    test.check(waitUntil([&] { return result.has_value(); }) &&
                   result->result.outcome ==
                       RemoteOperationController::Outcome::Succeeded,
               "a listing after a leftover interrupt should succeed");
}

OPENSCP_TEST(testRefusedReopenIsNotRetried, test) {
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    state->interruptDropsConnection.store(true);
    std::atomic_int opened{0};
    RemoteOperationController::JobId slowJob = 0;
    bool slowStarted = false;
    bool slowFinished = false;
    QStringList lostReasons;

    QObject::connect(
        &controller, &RemoteOperationController::sessionLost, &controller,
        [&](const QString &reason) { lostReasons.push_back(reason); });
    QObject::connect(&controller, &RemoteOperationController::jobStarted,
                     &controller,
                     [&](const RemoteOperationController::JobKey &job) {
                         if (job.id == slowJob)
                             slowStarted = true;
                     });
    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &completion) {
            if (completion.result.job.id == slowJob)
                slowFinished = true;
        });

    controller.installSession(
        makeConnectedClient(state),
        [&](std::stop_token,
            std::string &error) -> std::unique_ptr<openscp::RemoteClient> {
            ++opened;
            error = "Authentication requires user interaction";
            return nullptr;
        });
    const auto statFailsAsDisconnected = [&] {
        std::optional<RemoteOperationController::StatResult> stat;
        const RemoteOperationController::JobId job =
            controller.submit(RemoteOperationController::StatRequest{"/"});
        QMetaObject::Connection connection = QObject::connect(
            &controller, &RemoteOperationController::statCompleted, &controller,
            [&](const RemoteOperationController::StatResult &result) {
                if (result.result.job.id == job)
                    stat = result;
            });
        const bool finished = waitUntil([&] { return stat.has_value(); });
        QObject::disconnect(connection);
        return finished &&
               stat->result.outcome ==
                   RemoteOperationController::Outcome::Failed &&
               stat->result.remoteError.kind ==
                   openscp::RemoteErrorKind::Connection;
    };

    slowJob = controller.submit(
        RemoteOperationController::ListRequest{"/slow", true});
    test.check(waitUntil([&] { return slowStarted; }),
               "the listing to cancel should start");
    test.check(controller.cancel(slowJob), "cancel should find the listing");
    test.check(waitUntil([&] { return slowFinished; }),
               "the interrupted listing should finish");

    test.check(statFailsAsDisconnected(),
               "a job should fail as disconnected when reopening is refused");
    test.check(statFailsAsDisconnected(),
               "later jobs should keep failing as disconnected");
    test.check(opened.load() == 1,
               "a refused reopen must not be retried for every job");
    test.check(lostReasons ==
                       QStringList{QStringLiteral(
                           "Authentication requires user interaction")} &&
                   !controller.hasRequestedSession(),
               "a session that cannot be reopened should be reported once");
}

OPENSCP_TEST(testAKeptSessionIsOpenedAgain, test) {
    // The user can stay connected after a loss, for the transfers, which have
    // connections of their own.
    using Outcome = RemoteOperationController::Outcome;
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    std::atomic_bool answers{false};
    std::atomic_int opened{0};
    int lostSessions = 0;
    QObject::connect(&controller, &RemoteOperationController::sessionLost,
                     &controller, [&](const QString &) { ++lostSessions; });
    controller.installSession(makeConnectedClient(state),
                              [&](std::stop_token, std::string &error)
                                  -> std::unique_ptr<openscp::RemoteClient> {
                                  ++opened;
                                  if (answers.load())
                                      return makeConnectedClient(state);
                                  error = "Network is unreachable";
                                  return nullptr;
                              });
    const RemoteOperationController::ListRequest listing{"/", true};
    const auto listingEndsWith = [&](Outcome outcome) {
        const auto completion = completionOf(controller, listing);
        return completion && completion->result.outcome == outcome;
    };

    {
        std::lock_guard lock(state->mutex);
        state->connectionLostAt = "/";
    }
    test.check(listingEndsWith(Outcome::Failed) && lostSessions == 1,
               "a connection that cannot be opened again should end the "
               "session");
    controller.keepSession();
    test.check(listingEndsWith(Outcome::Failed) && opened.load() == 2 &&
                   lostSessions == 2,
               "a kept session should try once more, and say so if it fails");
    test.check(listingEndsWith(Outcome::Failed) && opened.load() == 2,
               "it should not try again for every job");
    answers.store(true);
    controller.keepSession();
    test.check(listingEndsWith(Outcome::Succeeded) && opened.load() == 3 &&
                   lostSessions == 2 && controller.hasRequestedSession(),
               "a kept session should work once its server answers");
}

OPENSCP_TEST(testLostConnectionIsOpenedAgain, test) {
    using Outcome = RemoteOperationController::Outcome;
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    std::atomic_int opened{0};
    int lostSessions = 0;
    QObject::connect(&controller, &RemoteOperationController::sessionLost,
                     &controller, [&](const QString &) { ++lostSessions; });
    controller.installSession(makeConnectedClient(state),
                              [&](std::stop_token, std::string &)
                                  -> std::unique_ptr<openscp::RemoteClient> {
                                  ++opened;
                                  return makeConnectedClient(state);
                              });
    const auto loseConnectionAt = [&](const std::string &path,
                                      openscp::RemoteErrorKind kind) {
        std::lock_guard lock(state->mutex);
        state->connectionLostAt = path;
        state->connectionLossKind = kind;
    };
    const RemoteOperationController::ListRequest listing{"/", true};

    loseConnectionAt("/", openscp::RemoteErrorKind::Connection);
    auto completion = completionOf(controller, listing);
    test.check(completion && completion->result.outcome == Outcome::Succeeded &&
                   opened.load() == 1,
               "a listing on a dropped connection should run again on a new "
               "one");

    loseConnectionAt("/", openscp::RemoteErrorKind::Timeout);
    completion = completionOf(controller, listing);
    test.check(completion && completion->result.outcome == Outcome::Failed &&
                   completion->result.remoteError.kind ==
                       openscp::RemoteErrorKind::Timeout &&
                   opened.load() == 1,
               "a listing that ran out of time should fail without waiting "
               "again");
    completion = completionOf(controller, listing);
    test.check(completion && completion->result.outcome == Outcome::Succeeded &&
                   opened.load() == 2,
               "the job after a timeout should run on a new connection");

    loseConnectionAt("/alpha.txt", openscp::RemoteErrorKind::Timeout);
    completion = completionOf(
        controller,
        RemoteOperationController::HealthCheckRequest{"/alpha.txt"});
    test.check(completion && completion->result.outcome == Outcome::Succeeded &&
                   opened.load() == 3,
               "a health probe should open a dead connection again");
    test.check(lostSessions == 0 && controller.hasRequestedSession(),
               "a reopened session is not lost");
}

OPENSCP_TEST(testScanFailsWithoutItsConnection, test) {
    // The folders it did not read must not look like empty ones.
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    controller.installSession(makeConnectedClient(state));
    state->connectionLostAt = "/docs";
    RemoteOperationController::TraverseRequest traversal;
    traversal.rootPath = QStringLiteral("/");
    const auto completion = completionOf(controller, traversal);
    test.check(completion &&
                   completion->result.outcome ==
                       RemoteOperationController::Outcome::Failed &&
                   !completion->result.partial,
               "a scan that loses its connection should fail as a whole");
}

OPENSCP_TEST(testReopeningCanBeStopped, test) {
    using Outcome = RemoteOperationController::Outcome;
    RemoteOperationController controller;
    const auto state = std::make_shared<FakeState>();
    std::atomic_bool connecting{false};
    std::atomic_bool answers{false};
    int lostSessions = 0;
    QObject::connect(&controller, &RemoteOperationController::sessionLost,
                     &controller, [&](const QString &) { ++lostSessions; });
    controller.installSession(
        makeConnectedClient(state),
        [&](std::stop_token stop,
            std::string &error) -> std::unique_ptr<openscp::RemoteClient> {
            if (answers.load())
                return makeConnectedClient(state);
            connecting.store(true);
            std::condition_variable_any wake;
            std::unique_lock lock(state->mutex);
            wake.wait_for(lock, stop, std::chrono::seconds(10),
                          [] { return false; });
            error = "Canceled";
            return nullptr;
        });
    const RemoteOperationController::StatRequest stat{"/alpha.txt"};
    // Leaves the connection closed for the next job.
    const auto loseConnection = [&] {
        {
            std::lock_guard lock(state->mutex);
            state->connectionLostAt = "/alpha.txt";
        }
        (void)completionOf(controller, stat);
    };

    std::optional<Outcome> canceledOutcome;
    RemoteOperationController::JobId job = 0;
    QObject::connect(
        &controller, &RemoteOperationController::jobFinished, &controller,
        [&](const RemoteOperationController::Completion &completion) {
            if (completion.result.job.id == job)
                canceledOutcome = completion.result.outcome;
        });
    loseConnection();
    job = controller.submit(stat);
    test.check(waitUntil([&] { return connecting.load(); }),
               "the job should open the connection again");
    QElapsedTimer elapsed;
    elapsed.start();
    test.check(controller.cancel(job), "cancel should find the waiting job");
    test.check(waitUntil([&] { return canceledOutcome.has_value(); }) &&
                   canceledOutcome == Outcome::Canceled &&
                   elapsed.elapsed() < 3000,
               "canceling a job should stop opening its connection");

    answers.store(true);
    const auto completion = completionOf(controller, stat);
    test.check(completion && completion->result.outcome == Outcome::Succeeded &&
                   lostSessions == 0,
               "a canceled attempt should not end the session");

    answers.store(false);
    connecting.store(false);
    loseConnection();
    controller.submit(stat);
    test.check(waitUntil([&] { return connecting.load(); }),
               "the last job should open the connection again");
    elapsed.start();
    controller.shutdown();
    test.check(elapsed.elapsed() < 3000,
               "shutting down should not wait for a server that is gone");
}

} // namespace

int main(int argc, char **argv) {
    openscp::test::TestHarness harness("remote operation controller");
    return harness.runWithApplication<QCoreApplication>(argc, argv);
}
