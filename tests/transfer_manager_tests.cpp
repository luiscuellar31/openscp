// Transfer queue tests without an external test framework.
#include "PlatformTestSupport.hpp"
#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "common/UniqueFile.hpp"
#include "logic/transfers/BandwidthLimiter.hpp"
#include "logic/transfers/ConflictCoordinator.hpp"
#include "logic/transfers/MarkOfTheWeb.hpp"
#include "logic/transfers/SpeedMeter.hpp"
#include "logic/transfers/TransferManager.hpp"
#include "logic/transfers/TransferQueuePersistence.hpp"
#include "logic/transfers/TransferQueueWriter.hpp"
#include "logic/transfers/TransferTaskControls.hpp"
#include "mock/MockSftpClient.hpp"
#include "openscp/SafeLocalFile.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
// clang-format off
#include <windows.h>
#include <urlmon.h>
// clang-format on
#endif

struct TransferManagerTestAccess {
    // A task whose worker is still finishing it after a failed connection
    // suspended the queue.
    static void markActiveAndWaiting(TransferManager &manager, quint64 taskId) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        TransferTask *task = manager.taskForIdLocked(taskId);
        manager.markTaskRunningLocked(*task,
                                      QDateTime::currentMSecsSinceEpoch());
        manager.setTaskStatusLocked(*task,
                                    TransferTask::Status::WaitingForConnection);
        manager.connectionSuspended_ = true;
    }

    static void finishWorkerTask(TransferManager &manager, quint64 taskId) {
        manager.finishWorkerTask(taskId, 0, 0);
    }

    static void setIdleConnectionTimeout(TransferManager &manager,
                                         std::chrono::milliseconds timeout) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        manager.idleConnectionTimeout_ = timeout;
    }

    static bool reserve(TransferManager &manager, const TransferTask &task) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        return manager.reserveTaskPathsLocked(task);
    }

    static void release(TransferManager &manager, quint64 taskId) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        manager.releaseTaskPathsLocked(taskId);
    }

    static bool rename(TransferManager &manager, TransferTask &task,
                       std::string &error,
                       std::shared_ptr<openscp::RemoteClient> client = {}) {
        return manager.chooseRenamedDestination(task, client, error);
    }

    static const TransferTask *taskAddress(TransferManager &manager,
                                           quint64 taskId) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        return manager.taskForIdLocked(taskId);
    }

    static std::size_t taskVectorCapacity(TransferManager &manager) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        return manager.queueStore_.capacity();
    }

    static void appendTasks(TransferManager &manager,
                            QVector<TransferTask> tasks) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        for (auto &task : tasks)
            manager.appendTaskLocked(std::move(task));
    }

    // Appends tasks the way a restored queue does, counting terminal ones.
    static void restoreTasks(TransferManager &manager,
                             QVector<TransferTask> tasks) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        for (auto &task : tasks)
            manager.appendTaskLocked(std::move(task));
        manager.rebuildTaskLookupLocked();
    }

    // Prunes the history now, as if another batch of tasks had finished.
    static void pruneHistory(TransferManager &manager) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        manager.terminalHistoryPruneAt_ = 0;
        (void)manager.pruneTerminalHistoryLocked();
    }

    static QVector<quint64> failAndPropagate(TransferManager &manager,
                                             quint64 taskId) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        manager.transitionToCanceled(*manager.taskForIdLocked(taskId), 1);
        return manager.skipDependentsOfFailedLocked({taskId}, 1);
    }

    static void markActive(TransferManager &manager, quint64 taskId) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        manager.markTaskRunningLocked(*manager.taskForIdLocked(taskId),
                                      QDateTime::currentMSecsSinceEpoch());
    }

    static void markDone(TransferManager &manager, quint64 taskId) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        manager.transitionToDone(*manager.taskForIdLocked(taskId), 1);
    }

    static void finishActive(TransferManager &manager, quint64 taskId) {
        manager.finishWorkerTask(taskId, 0, 0);
    }

    static std::size_t dependencyIndexBucketCount(TransferManager &manager) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        return manager.dependentsByTaskId_.size() +
               manager.batchWaitersById_.size();
    }

    static bool hasLocalSourceUser(TransferManager &manager,
                                   const TransferTask &move) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        return manager.hasOtherLocalSourceUserLocked(move);
    }

    static void setPhase(TransferManager &manager, quint64 taskId,
                         TransferPhase phase) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        manager.setTaskPhaseLocked(*manager.taskForIdLocked(taskId), phase);
    }

    static std::size_t localPathUserBucketCount(TransferManager &manager) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        return manager.localPathUsers_.size();
    }

    static std::chrono::microseconds blockedBatchScan(TransferManager &manager,
                                                      int repetitions) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        manager.openConnection_ = [](std::stop_token, std::string &) {
            return std::unique_ptr<openscp::RemoteClient>{};
        };
        const auto start = std::chrono::steady_clock::now();
        for (int index = 0; index < repetitions; ++index)
            (void)manager.pickRunnableTaskLocked(0);
        const auto duration =
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - start);
        manager.openConnection_ = {};
        return duration;
    }

    static std::chrono::microseconds
    runnableTailSelection(TransferManager &manager, int repetitions) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        for (std::size_t index = 0;
             index + 1 < manager.queueStore_.nodes().size(); ++index) {
            manager.setTaskStatusLocked(*manager.queueStore_.nodes()[index],
                                        TransferTask::Status::Paused);
        }
        manager.openConnection_ = [](std::stop_token, std::string &) {
            return std::unique_ptr<openscp::RemoteClient>{};
        };
        const auto start = std::chrono::steady_clock::now();
        for (int index = 0; index < repetitions; ++index) {
            const auto selected = manager.pickRunnableTaskLocked(0);
            if (!selected)
                break;
            manager.releaseRunningTaskLocked(selected->taskId);
            auto *stored = manager.taskForIdLocked(selected->taskId);
            manager.setTaskStatusLocked(*stored, TransferTask::Status::Queued);
        }
        const auto duration =
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - start);
        manager.openConnection_ = {};
        return duration;
    }

    struct SchedulerMeasurement {
        std::vector<qint64> samplesNs;
        int selected = 0;
    };

    static SchedulerMeasurement measureScheduler(TransferManager &manager,
                                                 int repetitions) {
        std::lock_guard<std::mutex> lock(manager.mtx_);
        manager.openConnection_ = [](std::stop_token, std::string &) {
            return std::unique_ptr<openscp::RemoteClient>{};
        };
        SchedulerMeasurement result;
        result.samplesNs.reserve(static_cast<std::size_t>(repetitions));
        for (int repetition = -3; repetition < repetitions; ++repetition) {
            const auto start = std::chrono::steady_clock::now();
            const auto selected = manager.pickRunnableTaskLocked(0);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            if (repetition >= 0) {
                result.samplesNs.push_back(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        elapsed)
                        .count());
                result.selected += selected.has_value();
            }
            // Requeue outside the timed region so availability remains stable.
            if (selected) {
                manager.releaseRunningTaskLocked(selected->taskId);
                manager.setTaskStatusLocked(
                    *manager.taskForIdLocked(selected->taskId),
                    TransferTask::Status::Queued);
            }
        }
        manager.openConnection_ = {};
        return result;
    }

    struct WakeMeasurement {
        qint64 serviceNs = 0;
        qint64 wallNs = 0;
        qint64 maximumWakeNs = 0;
        int unexpectedSelections = 0;
    };

    static WakeMeasurement measureBlockedWakeCadence(TransferManager &manager,
                                                     int workers, int hz) {
        WakeMeasurement result;
        const auto start = std::chrono::steady_clock::now();
        const auto period = std::chrono::nanoseconds(1'000'000'000 / hz);
        for (int wake = 0; wake < hz; ++wake) {
            std::this_thread::sleep_until(start + wake * period);
            // Replay the serialized checks that notify_all can cause. This
            // measures scheduler service, not OS condition-variable latency.
            std::lock_guard<std::mutex> lock(manager.mtx_);
            manager.maxConcurrent_.store(workers);
            manager.openConnection_ = [](std::stop_token, std::string &) {
                return std::unique_ptr<openscp::RemoteClient>{};
            };
            const auto serviceStart = std::chrono::steady_clock::now();
            for (int slot = 0; slot < workers; ++slot)
                result.unexpectedSelections +=
                    manager
                        .pickRunnableTaskLocked(static_cast<std::size_t>(slot))
                        .has_value();
            const qint64 elapsed =
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - serviceStart)
                    .count();
            result.serviceNs += elapsed;
            result.maximumWakeNs = std::max(result.maximumWakeNs, elapsed);
            manager.openConnection_ = {};
        }
        std::this_thread::sleep_until(start + std::chrono::seconds(1));
        result.wallNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - start)
                            .count();
        return result;
    }
};

namespace {

using namespace std::chrono_literals;
using openscp::testsupport::TemporaryDir;
using openscp::testsupport::waitUntil;

openscp::SessionOptions testOptions() {
    openscp::SessionOptions options;
    options.host = "parallel.test";
    options.username = "tester";
    return options;
}

TransferBatchOptions testBatchOptions() {
    TransferBatchOptions options;
    options.sessionKey = QStringLiteral("test-session");
    options.conflictPolicy = TransferConflictPolicy::Overwrite;
    return options;
}

bool waitForStatus(
    const TransferManager &manager, quint64 taskId, TransferTask::Status status,
    std::chrono::milliseconds timeout = std::chrono::milliseconds(5000)) {
    return waitUntil(
        [&] {
            const auto task = manager.taskSnapshot(taskId);
            return task && task->status == status;
        },
        timeout);
}

template <typename Client, typename... Args>
std::unique_ptr<openscp::RemoteClient>
makeConnectedWorker(const openscp::SessionOptions &options, std::string &error,
                    Args &&...args) {
    auto worker = std::make_unique<Client>(std::forward<Args>(args)...);
    if (!worker->connect(options, error))
        return nullptr;
    return worker;
}

OPENSCP_TEST(testConflictPoliciesAndUnsupportedFallback, test) {
    ConflictCoordinator coordinator;
    std::atomic<int> prompts{0};

    auto resolvePreset = [&](std::uint64_t batchId,
                             TransferConflictPolicy policy,
                             ConflictRequest request) {
        request.batchId = batchId;
        coordinator.setBatchPolicy(batchId, policy);
        return coordinator.resolve(
            request, TransferConflictPolicy::Ask, [&](const ConflictRequest &) {
                prompts.fetch_add(1);
                return ConflictResolution{TransferConflictPolicy::Skip};
            });
    };

    ConflictRequest supported;
    supported.allowResume = true;
    supported.sourceMtime = 105;
    supported.destinationMtime = 100;
    test.check(
        resolvePreset(1, TransferConflictPolicy::Overwrite, supported).policy ==
            TransferConflictPolicy::Overwrite,
        "overwrite policy should remain explicit");
    test.check(
        resolvePreset(2, TransferConflictPolicy::Skip, supported).policy ==
            TransferConflictPolicy::Skip,
        "skip policy should remain explicit");
    test.check(
        resolvePreset(3, TransferConflictPolicy::Rename, supported).policy ==
            TransferConflictPolicy::Rename,
        "rename policy should remain explicit");
    test.check(
        resolvePreset(4, TransferConflictPolicy::Resume, supported).policy ==
            TransferConflictPolicy::Resume,
        "resume policy should be used when the backend supports it");
    test.check(
        resolvePreset(5, TransferConflictPolicy::NewerOnly, supported).policy ==
            TransferConflictPolicy::Overwrite,
        "newer-only should copy a source newer by more than two seconds");
    supported.sourceMtime = 102;
    test.check(
        resolvePreset(6, TransferConflictPolicy::NewerOnly, supported).policy ==
            TransferConflictPolicy::Skip,
        "newer-only should respect the two-second timestamp tolerance");
    test.check(prompts.load() == 0,
               "supported preset policies should not invoke a resolver");

    ConflictRequest noResume;
    noResume.batchId = 7;
    coordinator.setBatchPolicy(noResume.batchId,
                               TransferConflictPolicy::Resume);
    const auto resumeFallback = coordinator.resolve(
        noResume, TransferConflictPolicy::Ask, [&](const ConflictRequest &) {
            prompts.fetch_add(1);
            return ConflictResolution{TransferConflictPolicy::Rename};
        });
    test.check(resumeFallback.policy == TransferConflictPolicy::Rename &&
                   prompts.load() == 1,
               "unsupported resume must fall back to Ask, never overwrite");
    test.check(coordinator.batchPolicy(noResume.batchId) ==
                   TransferConflictPolicy::Ask,
               "an unsupported resume batch policy should be reset to Ask");

    ConflictRequest unknownMetadata;
    unknownMetadata.batchId = 8;
    coordinator.setBatchPolicy(unknownMetadata.batchId,
                               TransferConflictPolicy::NewerOnly);
    const auto newerFallback = coordinator.resolve(
        unknownMetadata, TransferConflictPolicy::Ask,
        [&](const ConflictRequest &) {
            prompts.fetch_add(1);
            return ConflictResolution{TransferConflictPolicy::Skip};
        });
    test.check(newerFallback.policy == TransferConflictPolicy::Skip &&
                   prompts.load() == 2,
               "newer-only without metadata must ask instead of overwriting");
    test.check(coordinator.batchPolicy(unknownMetadata.batchId) ==
                   TransferConflictPolicy::NewerOnly,
               "a file without a date should not end newer-only for the rest");
}

OPENSCP_TEST(testConcurrentConflictsUseOneBatchResolution, test) {
    ConflictCoordinator coordinator;
    constexpr std::uint64_t batchId = 44;
    coordinator.setBatchPolicy(batchId, TransferConflictPolicy::Ask);
    std::atomic<int> resolverCalls{0};
    std::atomic<bool> start{false};
    std::array<ConflictResolution, 4> results;
    std::vector<std::thread> workers;
    workers.reserve(results.size());
    for (std::size_t index = 0; index < results.size(); ++index) {
        workers.emplace_back([&, index] {
            while (!start.load())
                std::this_thread::yield();
            ConflictRequest request;
            request.batchId = batchId;
            request.allowResume = true;
            request.sourceMtime = 200;
            request.destinationMtime = 100;
            results[index] = coordinator.resolve(
                request, TransferConflictPolicy::Ask,
                [&](const ConflictRequest &) {
                    resolverCalls.fetch_add(1);
                    std::this_thread::sleep_for(40ms);
                    return ConflictResolution{TransferConflictPolicy::Skip,
                                              true, false};
                });
        });
    }
    start.store(true);
    for (auto &worker : workers)
        worker.join();

    test.check(resolverCalls.load() == 1,
               "concurrent conflicts in one batch should prompt once");
    test.check(
        std::all_of(results.cbegin(), results.cend(),
                    [](const ConflictResolution &result) {
                        return !result.canceled &&
                               result.policy == TransferConflictPolicy::Skip;
                    }),
        "the one batch decision should resolve every concurrent conflict");
    test.check(coordinator.batchPolicy(batchId) == TransferConflictPolicy::Skip,
               "apply-to-remaining should persist the selected batch policy");
}

OPENSCP_TEST(testBatchPolicyDoesNotWaitForAPrompt, test) {
    // A prompt keeps its batch while the user decides. Reading or setting the
    // batch's policy waited for it, and the queue does that under its own
    // lock, which the prompt's cancel check takes: the queue could freeze.
    ConflictCoordinator coordinator;
    constexpr std::uint64_t batchId = 45;
    std::promise<void> asked;
    std::promise<void> answer;
    const std::shared_future<void> answered = answer.get_future().share();
    std::thread worker([&] {
        ConflictRequest request;
        request.batchId = batchId;
        (void)coordinator.resolve(
            request, TransferConflictPolicy::Ask, [&](const ConflictRequest &) {
                asked.set_value();
                answered.wait();
                return ConflictResolution{TransferConflictPolicy::Skip};
            });
    });
    const bool prompted =
        asked.get_future().wait_for(2s) == std::future_status::ready;
    auto policy = std::async(std::launch::async, [&] {
        coordinator.ensureBatchPolicy(batchId,
                                      TransferConflictPolicy::Overwrite);
        return coordinator.batchPolicy(batchId);
    });
    const bool returned = policy.wait_for(2s) == std::future_status::ready;
    answer.set_value();
    worker.join();

    test.check(prompted, "the conflict should reach its prompt");
    test.check(returned,
               "the batch policy should be reachable while a prompt is open");
    test.check(policy.get() == TransferConflictPolicy::Ask,
               "a batch that is asking keeps Ask until the user decides");
}

OPENSCP_TEST(testMixedTaskBatchEnqueue, test) {
    TransferManager manager;
    int addedNotifications = 0;
    QObject::connect(&manager, &TransferManager::tasksAdded, &manager,
                     [&](const QVector<quint64> &) { ++addedNotifications; });

    TransferBatchOptions options = testBatchOptions();
    options.operation = TransferOperation::Move;
    TransferBatchOptions deleteOptions = options;
    deleteOptions.waitForBatch = true;
    const QVector<TransferRequest> requests = {
        {TransferTask::Type::CreateRemoteDirectory,
         {},
         QStringLiteral("/remote/folder"),
         options,
         -1},
        {TransferTask::Type::Upload, QStringLiteral("/local/folder/a.txt"),
         QStringLiteral("/remote/folder/a.txt"), options, 0},
        {TransferTask::Type::DeleteRemoteFile,
         {},
         QStringLiteral("/remote/old.txt"),
         deleteOptions,
         1},
    };
    const QVector<quint64> ids = manager.enqueueTasks(requests);
    test.check(ids.size() == 3 && addedNotifications == 1,
               "a mixed batch should be published as one addition");
    const QVector<TransferTask> tasks = manager.tasksSnapshot(ids);
    if (tasks.size() != 3)
        return;

    test.check(tasks[0].dst == QStringLiteral("/remote/folder") &&
                   tasks[0].conflictPolicy == TransferConflictPolicy::Skip &&
                   tasks[0].postAction == TransferPostAction::None,
               "a directory request should create its destination");
    test.check(tasks[1].src == QStringLiteral("/local/folder/a.txt") &&
                   tasks[1].dst == QStringLiteral("/remote/folder/a.txt") &&
                   tasks[1].postAction == TransferPostAction::DeleteSource &&
                   tasks[1].conflictPolicy == TransferConflictPolicy::Overwrite,
               "an upload request should keep its paths, move and policy");
    test.check(tasks[2].src == QStringLiteral("/remote/old.txt") &&
                   tasks[2].dst == QStringLiteral("/remote/old.txt") &&
                   tasks[2].waitsForBatch,
               "a delete request should act on its destination");
    test.check(tasks[1].dependsOnTaskId == ids[0] &&
                   tasks[2].dependsOnTaskId == ids[1] &&
                   tasks[0].dependsOnTaskId == 0,
               "requests should depend on the tasks of earlier requests");
    test.check(tasks[0].batchId != 0 && tasks[0].batchId == tasks[1].batchId &&
                   tasks[1].batchId == tasks[2].batchId,
               "requests without a batch should share one new batch");
    test.check(manager.enqueueUpload(QStringLiteral("/local/b.txt"),
                                     QStringLiteral("/remote/b.txt"),
                                     options) != 0 &&
                   addedNotifications == 2,
               "single enqueues should still publish their task");
}

OPENSCP_TEST(testBatchDownloadEnqueueAndGranularSignals, test) {
    TransferManager manager;
    int addedNotifications = 0;
    qsizetype addedIds = 0;
    QObject::connect(&manager, &TransferManager::tasksAdded, &manager,
                     [&](const QVector<quint64> &ids) {
                         ++addedNotifications;
                         addedIds += ids.size();
                     });

    QVector<QPair<QString, QString>> downloads;
    downloads.reserve(10'000);
    for (int index = 0; index < 10'000; ++index) {
        downloads.push_back({QStringLiteral("/remote/file-%1.dat").arg(index),
                             QStringLiteral("/local/file-%1.dat").arg(index)});
    }

    const int added = manager.enqueueDownloads(downloads);
    test.check(added == downloads.size(),
               "batch enqueue should report every added download");
    test.check(addedNotifications == 1 && addedIds == downloads.size(),
               "batch enqueue should publish one granular range");

    const QVector<TransferTask> snapshot = manager.tasksSnapshot();
    test.check(snapshot.size() == downloads.size(),
               "batch enqueue should preserve every download");
    test.check(snapshot.front().taskId == 1 && snapshot.back().taskId == 10'000,
               "batch tasks should receive stable sequential IDs");

    const auto selected = manager.tasksSnapshot({1, 5000, 10'000, 100'000});
    test.check(selected.size() == 3,
               "indexed snapshots should return only existing task IDs");
    test.check(selected[1].src == QStringLiteral("/remote/file-4999.dat"),
               "indexed snapshots should preserve requested ID order");

    const quint64 batchId = snapshot.front().batchId;
    const auto exactTaskId = manager.activeTaskIdForPaths(
        TransferTask::Type::Download, QStringLiteral("/remote/file-4999.dat"),
        QStringLiteral("/local/file-4999.dat"));
    test.check(
        exactTaskId == std::optional<quint64>{5000} &&
            !manager
                 .activeTaskIdForPaths(TransferTask::Type::Upload,
                                       QStringLiteral("/remote/file-4999.dat"),
                                       QStringLiteral("/local/file-4999.dat"))
                 .has_value() &&
            !manager
                 .activeTaskIdForPaths(TransferTask::Type::Download,
                                       QStringLiteral("/remote/file-4999.dat"),
                                       QStringLiteral("/local/other.dat"))
                 .has_value(),
        "exact path queries should match both paths and task type");
    const QVector<quint64> activeIds =
        manager.activeTaskIdsForSession(QStringLiteral("site-a"));
    test.check(activeIds.size() == downloads.size() && activeIds.front() == 1 &&
                   activeIds.back() == 10'000,
               "session queries should return only IDs without copying a "
               "large queue");

    manager.cancelBatch(batchId);
    const auto canceledTaskId = manager.activeTaskIdForPaths(
        TransferTask::Type::Download, QStringLiteral("/remote/file-4999.dat"),
        QStringLiteral("/local/file-4999.dat"));
    test.check(manager.activeTaskIdsForSession({}).isEmpty() &&
                   !canceledTaskId.has_value(),
               "batch cancellation should remove active work from queries");

    TransferManager sessionManager;
    sessionManager.setSessionIdentity(QStringLiteral("site-a"));
    sessionManager.enqueueDownload(QStringLiteral("/remote/session.dat"),
                                   QStringLiteral("/local/session.dat"));
    test.check(
        sessionManager.activeTaskIdsForSession(QStringLiteral("site-a")) ==
                QVector<quint64>{1} &&
            sessionManager.activeTaskIdsForSession(QStringLiteral("site-b"))
                .isEmpty(),
        "session queries should exclude work owned by another connection");
}

OPENSCP_TEST(testTaskNodesStayStableAcrossQueueGrowth, test) {
    TransferManager manager;
    manager.pauseAll();
    const quint64 first = manager.enqueueDownload(
        QStringLiteral("/remote/first"), QStringLiteral("/local/first"),
        TransferBatchOptions{});
    const TransferTask *firstAddress =
        TransferManagerTestAccess::taskAddress(manager, first);
    const std::size_t initialCapacity =
        TransferManagerTestAccess::taskVectorCapacity(manager);

    QVector<QPair<QString, QString>> bulk;
    bulk.reserve(10000);
    for (int index = 0; index < 10000; ++index) {
        bulk.push_back({QStringLiteral("/remote/item-%1").arg(index),
                        QStringLiteral("/local/item-%1").arg(index)});
    }
    manager.enqueueDownloads(bulk);

    test.check(TransferManagerTestAccess::taskVectorCapacity(manager) >
                   initialCapacity,
               "the stable task test should force queue vector reallocation");
    test.check(firstAddress != nullptr &&
                   TransferManagerTestAccess::taskAddress(manager, first) ==
                       firstAddress,
               "task node addresses must survive queue vector reallocation");
    const auto firstSnapshot = manager.taskSnapshot(first);
    test.check(firstSnapshot.has_value() &&
                   firstSnapshot->src == QStringLiteral("/remote/first"),
               "O(1) task lookup should remain valid after 10,000 inserts");
}

OPENSCP_TEST(testBlockedBatchSchedulerBenchmark, test) {
    if (!qEnvironmentVariableIsSet("OPENSCP_BENCH_TRANSFERS"))
        return;

    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    auto batch = testBatchOptions();
    batch.batchId = manager.createBatch(batch);
    const quint64 prerequisite = manager.enqueueRemoteDirectory(
        QStringLiteral("/remote/prerequisite"), batch);
    manager.pauseTask(prerequisite);
    batch.waitForBatch = true;
    QVector<QPair<QString, QString>> downloads;
    downloads.reserve(5000);
    for (int index = 0; index < 5000; ++index) {
        downloads.push_back({QStringLiteral("/remote/file-%1").arg(index),
                             QStringLiteral("/local/file-%1").arg(index)});
    }
    manager.enqueueDownloads(downloads, batch);
    const auto elapsed =
        TransferManagerTestAccess::blockedBatchScan(manager, 3);
    std::cout << "BENCH blocked_batch_5000_scan_3_us=" << elapsed.count()
              << '\n';
    test.check(elapsed.count() > 0,
               "blocked-batch benchmark should execute scheduler checks");
}

OPENSCP_TEST(testRunnableTailSchedulerBenchmark, test) {
    if (!qEnvironmentVariableIsSet("OPENSCP_BENCH_TRANSFERS"))
        return;

    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    QVector<QPair<QString, QString>> downloads;
    downloads.reserve(5000);
    for (int index = 0; index < 5000; ++index) {
        downloads.push_back({QStringLiteral("/remote/file-%1").arg(index),
                             QStringLiteral("/local/file-%1").arg(index)});
    }
    manager.enqueueDownloads(downloads, testBatchOptions());
    const auto elapsed =
        TransferManagerTestAccess::runnableTailSelection(manager, 3);
    std::cout << "BENCH runnable_tail_5000_select_3_us=" << elapsed.count()
              << '\n';
    test.check(elapsed.count() > 0,
               "runnable-tail benchmark should select queued work");
}

OPENSCP_TEST(benchmarkSchedulerScalingAndWakeCadence, test) {
    if (!qEnvironmentVariableIsSet("OPENSCP_BENCH_SCHEDULER"))
        return;

    for (int size : {2000, 5000, 20000, 100000}) {
        for (const QString &scenario :
             {QStringLiteral("paused"), QStringLiteral("batch_blocked"),
              QStringLiteral("dependency_blocked"), QStringLiteral("tail"),
              QStringLiteral("sparse_1pct"), QStringLiteral("ready")}) {
            TransferManager manager;
            QVector<TransferTask> tasks;
            tasks.reserve(size);
            const bool batchBlocked =
                scenario == QStringLiteral("batch_blocked");
            const bool dependencyBlocked =
                scenario == QStringLiteral("dependency_blocked");
            for (int index = 0; index < size; ++index) {
                TransferTask task;
                task.taskId = quint64(index) + 1;
                task.batchId = 1;
                task.src = QStringLiteral("/remote/scheduler-%1").arg(index);
                task.dst = QStringLiteral("/local/scheduler-%1").arg(index);
                if (scenario == QStringLiteral("paused") ||
                    (scenario == QStringLiteral("tail") && index + 1 != size) ||
                    (scenario == QStringLiteral("sparse_1pct") &&
                     index % 100 != 0) ||
                    ((batchBlocked || dependencyBlocked) && index == 0)) {
                    task.status = TransferTask::Status::Paused;
                }
                task.waitsForBatch = batchBlocked && index != 0;
                task.dependsOnTaskId = dependencyBlocked && index != 0 ? 1 : 0;
                tasks.push_back(std::move(task));
            }
            TransferManagerTestAccess::appendTasks(manager, std::move(tasks));
            auto result =
                TransferManagerTestAccess::measureScheduler(manager, 61);
            const bool runnable = scenario == QStringLiteral("tail") ||
                                  scenario == QStringLiteral("sparse_1pct") ||
                                  scenario == QStringLiteral("ready");
            test.check(
                result.selected == (runnable ? 61 : 0),
                "scheduler benchmark must preserve fixture availability");
            std::sort(result.samplesNs.begin(), result.samplesNs.end());
            std::cout << "BENCH scheduler size=" << size
                      << " scenario=" << scenario.toStdString()
                      << " samples=" << result.samplesNs.size() << " median_us="
                      << static_cast<double>(result.samplesNs[30]) / 1000.0
                      << " p95_us="
                      << static_cast<double>(result.samplesNs[57]) / 1000.0
                      << " selected=" << result.selected << '\n';

            if (batchBlocked && (size == 5000 || size == 100000)) {
                for (int workers : {2, 8}) {
                    for (int hz : {1, 10, 100}) {
                        const auto wake = TransferManagerTestAccess::
                            measureBlockedWakeCadence(manager, workers, hz);
                        test.check(
                            wake.unexpectedSelections == 0,
                            "blocked wake replay must never dispatch work");
                        std::cout
                            << "BENCH wakes size=" << size
                            << " workers=" << workers << " hz=" << hz
                            << " checks=" << workers * hz << " service_ms="
                            << static_cast<double>(wake.serviceNs) / 1'000'000.0
                            << " wall_ms="
                            << static_cast<double>(wake.wallNs) / 1'000'000.0
                            << " max_wake_us="
                            << static_cast<double>(wake.maximumWakeNs) / 1000.0
                            << '\n';
                    }
                }
            }
        }
    }
}

OPENSCP_TEST(testConcurrencyUpdates, test) {
    TransferManager manager;
    int queueSettingsNotifications = 0;
    QObject::connect(
        &manager, &TransferManager::queueSettingsChanged, &manager,
        [&queueSettingsNotifications] { ++queueSettingsNotifications; });

    manager.setMaxConcurrent(4);
    test.check(manager.maxConcurrent() == 4,
               "concurrency should update to the requested value");
    test.check(queueSettingsNotifications == 1,
               "changing concurrency should emit settings notification");

    manager.setMaxConcurrent(4);
    test.check(queueSettingsNotifications == 1,
               "setting the same concurrency should not notify again");

    manager.setMaxConcurrent(0);
    test.check(manager.maxConcurrent() == 1,
               "concurrency should be clamped to at least one");
    manager.setMaxConcurrent(100);
    test.check(manager.maxConcurrent() == 8,
               "concurrency should be clamped to the fixed worker pool");
}

OPENSCP_TEST(testRunningTaskSignalsMirrorQueueRequests, test) {
    TransferTaskControls controls;
    controls.pause(7);
    controls.startRunning(7, 64);
    const auto running = controls.runningSignals(7);
    test.check(running && running->stopRequested.load() &&
                   running->speedLimitKBps.load() == 64,
               "a task should start with its pending requests and limit");

    controls.resume(7);
    test.check(!running->stopRequested.load(),
               "resuming should clear the running task's stop request");
    controls.cancel(7);
    controls.resume(7);
    test.check(running->stopRequested.load() && controls.isCanceled(7),
               "resuming must not clear a cancellation");
    controls.forget(7);
    test.check(!running->stopRequested.load() && !controls.isCanceled(7),
               "forgetting should clear every request");

    controls.pause(7);
    test.check(running->stopRequested.load(),
               "pausing a running task should signal its worker");
    controls.resume(7);

    controls.setSpeedLimit(7, 128);
    controls.setSpeedLimit(8, 256);
    test.check(running->speedLimitKBps.load() == 128 &&
                   !controls.runningSignals(8),
               "speed limits should only reach running tasks");
    controls.finishRunning(7);
    test.check(!controls.runningSignals(7),
               "a finished task should no longer have signals");
}

struct ConcurrencyProbe {
    std::atomic<int> active{0};
    std::atomic<int> maximum{0};
    std::atomic<int> connections{0};
    std::atomic<int> transfers{0};
};

class DownloadMockClient : public openscp::MockSftpClient {
    public:
    openscp::ProtocolCapabilities capabilities() const override {
        openscp::ProtocolCapabilities result =
            openscp::MockSftpClient::capabilities();
        result.can_download = true;
        return result;
    }
};

class ConcurrentMockClient : public DownloadMockClient {
    public:
    explicit ConcurrentMockClient(std::shared_ptr<ConcurrencyProbe> probe)
        : probe_(std::move(probe)) {}

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()> shouldCancel, bool) override {
        probe_->transfers.fetch_add(1);
        const int activeNow = probe_->active.fetch_add(1) + 1;
        int observedMaximum = probe_->maximum.load();
        while (activeNow > observedMaximum &&
               !probe_->maximum.compare_exchange_weak(observedMaximum,
                                                      activeNow)) {
        }
        if (progress)
            progress(1, 2);
        for (int tick = 0; tick < 20; ++tick) {
            if (shouldCancel && shouldCancel()) {
                probe_->active.fetch_sub(1);
                err = "Canceled";
                return false;
            }
            std::this_thread::sleep_for(5ms);
        }
        if (progress)
            progress(2, 2);
        probe_->active.fetch_sub(1);
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        probe_->connections.fetch_add(1);
        return makeConnectedWorker<ConcurrentMockClient>(options, err, probe_);
    }

    private:
    std::shared_ptr<ConcurrencyProbe> probe_;
};

// Each fixture client opens the session's worker connections: new clients of
// its own type that share its probe or scripted state.
template <typename Client>
void configureManager(TransferManager &manager, Client &baseClient,
                      const openscp::SessionOptions &options) {
    std::string connectError;
    (void)baseClient.connect(options, connectError);
    manager.setSessionIdentity(QStringLiteral("test-session"));
    manager.setConnectionFactory(
        [&baseClient, options](std::stop_token, std::string &error) {
            return baseClient.openConnection(options, error);
        });
}

OPENSCP_TEST(testPersistentWorkersRunConcurrently, test) {
    auto probe = std::make_shared<ConcurrencyProbe>();
    ConcurrentMockClient baseClient(probe);
    const auto options = testOptions();

    TransferManager manager;
    manager.setMaxConcurrent(4);
    configureManager(manager, baseClient, options);

    TemporaryDir destination;
    QVector<QPair<QString, QString>> downloads;
    for (int index = 0; index < 12; ++index) {
        downloads.push_back(
            {QStringLiteral("/remote/parallel-%1.dat").arg(index),
             destination.filePath(QStringLiteral("file-%1.dat").arg(index))});
    }
    auto batch = testBatchOptions();
    manager.enqueueDownloads(downloads, batch);

    const bool completed = waitUntil([&] {
        const auto tasks = manager.tasksSnapshot();
        return tasks.size() == downloads.size() &&
               std::all_of(tasks.cbegin(), tasks.cend(),
                           [](const TransferTask &task) {
                               return task.status == TransferTask::Status::Done;
                           });
    });
    test.check(completed, "all concurrent mock transfers should finish");
    test.check(probe->maximum.load() == 4,
               "four configured workers should transfer concurrently");
    test.check(probe->connections.load() <= 4,
               "worker slots should reuse their protocol connections");
    test.check(probe->transfers.load() == downloads.size(),
               "every queued task should run exactly once");
}

OPENSCP_TEST(testSuccessfulWorkerConnectionReuse, test) {
    auto probe = std::make_shared<ConcurrencyProbe>();
    ConcurrentMockClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    auto batch = testBatchOptions();
    manager.enqueueDownloads(
        {{QStringLiteral("/remote/reuse-a"), destination.filePath("reuse-a")},
         {QStringLiteral("/remote/reuse-b"), destination.filePath("reuse-b")},
         {QStringLiteral("/remote/reuse-c"), destination.filePath("reuse-c")}},
        batch);
    test.check(waitUntil([&] {
                   const auto tasks = manager.tasksSnapshot();
                   return tasks.size() == 3 &&
                          std::all_of(tasks.cbegin(), tasks.cend(),
                                      [](const TransferTask &task) {
                                          return task.status ==
                                                 TransferTask::Status::Done;
                                      });
               }),
               "successful sequential transfers should complete");
    test.check(probe->connections.load() == 1,
               "a successful worker should reuse its protocol connection");
}

// Accepts as many worker connections as `allowed` still permits.
struct ConnectionLimitProbe {
    std::atomic<int> allowed{0};
    std::atomic<int> opened{0};
    std::atomic<int> refused{0};
};

class ConnectionLimitClient final : public DownloadMockClient {
    public:
    explicit ConnectionLimitClient(std::shared_ptr<ConnectionLimitProbe> probe)
        : probe_(std::move(probe)) {}

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()>, bool) override {
        clearLastOperationError();
        if (progress)
            progress(1, 1);
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        if (probe_->allowed.fetch_sub(1) <= 0) {
            probe_->allowed.fetch_add(1);
            probe_->refused.fetch_add(1);
            err = "Connection refused";
            return nullptr;
        }
        probe_->opened.fetch_add(1);
        return makeConnectedWorker<ConnectionLimitClient>(options, err, probe_);
    }

    private:
    std::shared_ptr<ConnectionLimitProbe> probe_;
};

struct IdleConnectionProbe {
    std::atomic<int> opened{0};
    std::atomic<int> closed{0};
};

class IdleConnectionClient final : public DownloadMockClient {
    public:
    explicit IdleConnectionClient(std::shared_ptr<IdleConnectionProbe> probe)
        : probe_(std::move(probe)) {}

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()>, bool) override {
        clearLastOperationError();
        if (progress)
            progress(1, 1);
        err.clear();
        return true;
    }

    void disconnect() override {
        if (isConnected())
            probe_->closed.fetch_add(1);
        DownloadMockClient::disconnect();
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        probe_->opened.fetch_add(1);
        return makeConnectedWorker<IdleConnectionClient>(options, err, probe_);
    }

    private:
    std::shared_ptr<IdleConnectionProbe> probe_;
};

// Downloads a file and reports its time as a backend that learns it during
// the download does, counting any stat that follows.
class TimedDownloadClient final : public DownloadMockClient {
    public:
    explicit TimedDownloadClient(std::shared_ptr<std::atomic<int>> stats)
        : stats_(std::move(stats)) {}

    bool get(const std::string &, const std::string &local, std::string &err,
             std::function<void(std::size_t, std::size_t)>,
             std::function<bool()>, bool) override {
        clearLastOperationError();
        std::ofstream(local, std::ios::binary) << "data";
        setLastDownloadModifiedTime(1600000000);
        err.clear();
        return true;
    }

    bool stat(const std::string &path, openscp::FileInfo &info,
              std::string &err) override {
        stats_->fetch_add(1);
        return DownloadMockClient::stat(path, info, err);
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<TimedDownloadClient>(options, err, stats_);
    }

    private:
    std::shared_ptr<std::atomic<int>> stats_;
};

OPENSCP_TEST(testDownloadTimeComesFromTheTransfer, test) {
    auto stats = std::make_shared<std::atomic<int>>(0);
    TimedDownloadClient baseClient(stats);
    TransferManager manager;
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    const QString local = destination.filePath(QStringLiteral("timed.txt"));
    const quint64 id =
        manager.enqueueDownload(QStringLiteral("/remote/timed.txt"), local);
    test.check(waitForStatus(manager, id, TransferTask::Status::Done),
               "the download should complete");
    test.check(QFileInfo(local).lastModified().toSecsSinceEpoch() ==
                       1600000000 &&
                   stats->load() == 0,
               "the download's own time should be kept without a stat");
    manager.shutdown();
}

OPENSCP_TEST(testDownloadOriginsNameTheServerOnly, test) {
    openscp::SessionOptions options;
    options.protocol = openscp::Protocol::Sftp;
    options.host = "files.example";
    options.port = 2222;
    options.username = "alice";
    options.password = "never-in-an-origin";
    test.check(openscpui::downloadOriginUrl(options) ==
                   QStringLiteral("sftp://files.example:2222/"),
               "an origin should hold the scheme, host and port, and no "
               "credentials");

    options.protocol = openscp::Protocol::WebDav;
    options.webdav_scheme = openscp::WebDavScheme::Http;
    options.host = "m\xc3\xbcnchen.example";
    options.port = 8080;
    test.check(openscpui::downloadOriginUrl(options) ==
                   QStringLiteral("http://xn--mnchen-3ya.example:8080/"),
               "an internationalized host should take its ASCII form");

    options.protocol = openscp::Protocol::Ftps;
    options.host = "2001:db8::1";
    options.port = 990;
    test.check(openscpui::downloadOriginUrl(options) ==
                   QStringLiteral("ftps://[2001:db8::1]:990/"),
               "an IPv6 address should be bracketed");
}

#ifdef Q_OS_WIN
// Reads the mark through the \\?\ form, which also reaches paths past
// MAX_PATH; path is absolute, as QTemporaryDir gives it.
std::string zoneIdentifierOf(const QString &path) {
    std::ifstream stream(
        std::filesystem::path(L"\\\\?\\" +
                              QDir::toNativeSeparators(path).toStdWString() +
                              L":Zone.Identifier"),
        std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream),
                       std::istreambuf_iterator<char>());
}

// Why this machine shows no Mark of the Web with zone 3 for files from
// originUrl saved in folder, or an empty string. markDownloadedFile() rightly
// writes none under a policy that keeps Windows from saving zone information,
// on a volume without alternate streams, or for a server that Internet
// Options map below the Internet zone, and another zone changes the ZoneId.
std::string markOfTheWebUnavailable(const QString &folder,
                                    const QString &originUrl) {
    for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
        DWORD value = 0;
        DWORD size = sizeof(value);
        if (::RegGetValueW(root,
                           L"Software\\Microsoft\\Windows\\CurrentVersion\\"
                           L"Policies\\Attachments",
                           L"SaveZoneInformation", RRF_RT_REG_DWORD, nullptr,
                           &value, &size) == ERROR_SUCCESS &&
            value == 1)
            return "a policy keeps Windows from saving zone information";
    }
    const std::wstring volume =
        std::filesystem::path(QDir::toNativeSeparators(folder).toStdWString())
            .root_path()
            .wstring();
    DWORD volumeFlags = 0;
    if (!::GetVolumeInformationW(volume.c_str(), nullptr, 0, nullptr, nullptr,
                                 &volumeFlags, nullptr, 0) ||
        (volumeFlags & FILE_NAMED_STREAMS) == 0)
        return "the temporary folder's volume keeps no alternate streams";
    const HRESULT com = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    DWORD zone = URLZONE_INTERNET;
    IInternetSecurityManager *manager = nullptr;
    if (SUCCEEDED(::CoInternetCreateSecurityManager(nullptr, &manager, 0))) {
        (void)manager->MapUrlToZone(
            reinterpret_cast<const wchar_t *>(originUrl.utf16()), &zone, 0);
        manager->Release();
    }
    if (SUCCEEDED(com))
        ::CoUninitialize();
    if (zone != URLZONE_INTERNET)
        return "Internet Options map the test server to zone " +
               std::to_string(zone);
    return {};
}

OPENSCP_TEST(testWindowsDownloadsCarryTheMarkOfTheWeb, test) {
    auto stats = std::make_shared<std::atomic<int>>(0);
    TimedDownloadClient baseClient(stats);
    TransferManager manager;
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;

    const QString unmarked = destination.filePath(QStringLiteral("plain.txt"));
    const quint64 first =
        manager.enqueueDownload(QStringLiteral("/remote/plain.txt"), unmarked);
    test.check(waitForStatus(manager, first, TransferTask::Status::Done),
               "the first download should complete");
    test.check(zoneIdentifierOf(unmarked).empty(),
               "a download without an origin should stay unmarked");

    const QString origin = QStringLiteral("sftp://files.example:2222/");
    const std::string unavailable =
        markOfTheWebUnavailable(destination.path(), origin);
    if (!unavailable.empty()) {
        test.skip("Mark of the Web: " + unavailable);
        manager.shutdown();
        return;
    }
    manager.setDownloadOrigin(origin);
    const QString marked = destination.filePath(QStringLiteral("marked.txt"));
    const quint64 second =
        manager.enqueueDownload(QStringLiteral("/remote/marked.txt"), marked);
    test.check(waitForStatus(manager, second, TransferTask::Status::Done),
               "the second download should complete");
    const std::string mark = zoneIdentifierOf(marked);
    test.check(mark.find("ZoneId=3") != std::string::npos &&
                   mark.find("HostUrl=sftp://files.example:2222/") !=
                       std::string::npos,
               "a download from an internet server should carry its zone "
               "and origin: " +
                   mark);
    test.check(QFileInfo(marked).lastModified().toSecsSinceEpoch() ==
                   1600000000,
               "a marked download should keep the date of its source");
    manager.shutdown();
}

OPENSCP_TEST(testWindowsMarkOfTheWebReachesPathsPastMaxPath, test) {
    TemporaryDir destination;
    const QString origin = QStringLiteral("sftp://files.example:2222/");
    const std::string unavailable =
        markOfTheWebUnavailable(destination.path(), origin);
    if (!unavailable.empty()) {
        test.skip("Mark of the Web: " + unavailable);
        return;
    }
    // Qt reaches paths past MAX_PATH by itself; the mark's stream, named
    // after the file, must reach them too.
    QString folder = destination.path();
    while (folder.size() <= MAX_PATH)
        folder += QLatin1Char('/') + QString(40, QLatin1Char('d'));
    const QString file = folder + QStringLiteral("/marked.txt");
    QFile written(file);
    test.check(QDir().mkpath(folder) && written.open(QIODevice::WriteOnly) &&
                   written.write("data") == 4,
               "the long file should be written");
    written.close();
    openscpui::markDownloadedFile(file, origin);
    const std::string mark = zoneIdentifierOf(file);
    test.check(mark.find("ZoneId=3") != std::string::npos,
               "a file past MAX_PATH should carry the mark: " + mark);
}
#endif

OPENSCP_TEST(testIdleWorkersCloseTheirConnections, test) {
    auto probe = std::make_shared<IdleConnectionProbe>();
    IdleConnectionClient baseClient(probe);
    TransferManager manager;
    TransferManagerTestAccess::setIdleConnectionTimeout(manager, 100ms);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    const auto download = [&](const char *name) {
        const quint64 id = manager.enqueueDownload(
            QStringLiteral("/remote/") + QLatin1String(name),
            destination.filePath(QLatin1String(name)));
        return waitForStatus(manager, id, TransferTask::Status::Done);
    };

    test.check(download("first") && probe->opened.load() >= 1,
               "the first download should open a worker connection");
    test.check(
        waitUntil([&] { return probe->closed.load() == probe->opened.load(); }),
        "an idle worker should close its connection");
    const int openedBefore = probe->opened.load();
    test.check(download("second") && probe->opened.load() > openedBefore,
               "the next task should connect again");
    manager.shutdown();
}

bool allTasksHaveStatus(const TransferManager &manager, int count,
                        TransferTask::Status status) {
    const auto tasks = manager.tasksSnapshot();
    return tasks.size() == count &&
           std::all_of(tasks.cbegin(), tasks.cend(),
                       [status](const TransferTask &task) {
                           return task.status == status;
                       });
}

OPENSCP_TEST(testUnreachableServerStopsTheQueue, test) {
    auto probe = std::make_shared<ConnectionLimitProbe>();
    ConnectionLimitClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(2);
    std::atomic<int> notices{0};
    QObject::connect(&manager, &TransferManager::transfersWaitingForConnection,
                     [&notices](const QString &) { ++notices; });
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    QVector<QPair<QString, QString>> downloads;
    for (int index = 0; index < 20; ++index) {
        downloads.push_back(
            {QStringLiteral("/remote/outage-%1").arg(index),
             destination.filePath(QStringLiteral("outage-%1").arg(index))});
    }
    manager.enqueueDownloads(downloads, testBatchOptions());

    test.check(waitUntil([&] {
                   return allTasksHaveStatus(
                       manager, 20, TransferTask::Status::WaitingForConnection);
               }),
               "an unreachable server should leave the queue waiting, with no "
               "task failed");
    test.check(probe->refused.load() <= 4 && notices.load() == 1,
               "the queue should stop connecting and report it once");

    const quint64 late = manager.enqueueDownload(
        QStringLiteral("/remote/outage-late"),
        destination.filePath("outage-late"), testBatchOptions());
    const auto added = manager.taskSnapshot(late);
    test.check(added &&
                   added->status == TransferTask::Status::WaitingForConnection,
               "work added during the outage should wait with the rest");
    probe->allowed.store(1000);
    manager.cancelTask(late);
    manager.retryTask(late);
    test.check(waitForStatus(manager, late, TransferTask::Status::Done),
               "a retry should connect again");
    manager.resumeAll();
    // Twenty transfers through two workers can take longer than the usual
    // wait on a loaded machine.
    test.check(waitUntil(
                   [&] {
                       return allTasksHaveStatus(manager, 21,
                                                 TransferTask::Status::Done);
                   },
                   std::chrono::seconds(30)),
               "resuming once the server is back should transfer every task");
}

// A server that never answers: the connection only gives up when it is told
// to stop, or after ten seconds.
TransferManager::ConnectionFactory
hangingConnection(std::shared_ptr<std::atomic<bool>> connecting) {
    return [connecting](
               std::stop_token stop,
               std::string &error) -> std::unique_ptr<openscp::RemoteClient> {
        connecting->store(true);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!stop.stop_requested() &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        error = "Connection canceled";
        return nullptr;
    };
}

OPENSCP_TEST(testLeavingASessionStopsWorkersStillConnecting, test) {
    for (const bool shutDown : {false, true}) {
        auto connecting = std::make_shared<std::atomic<bool>>(false);
        TransferManager manager;
        manager.setSessionIdentity(QStringLiteral("test-session"));
        manager.setConnectionFactory(hangingConnection(connecting));
        TemporaryDir destination;
        manager.enqueueDownload(QStringLiteral("/remote/hanging"),
                                destination.filePath("hanging"));
        test.check(waitUntil([&] { return connecting->load(); }),
                   "a worker should start connecting");
        const auto started = std::chrono::steady_clock::now();
        if (shutDown)
            manager.shutdown();
        else
            manager.clearSession();
        test.check(std::chrono::steady_clock::now() - started <
                       std::chrono::seconds(2),
                   std::string(shutDown ? "shutting down"
                                        : "clearing the "
                                          "session") +
                       " should not wait for a hanging connection");
    }
}

OPENSCP_TEST(testFailedQueueSaveIsRetriedWithoutAChange, test) {
    // The snapshot counted as saved once handed to the writer, so after a
    // failed save, as when an antivirus holds the file on Windows, the queue
    // was not written again until it changed.
    TemporaryDir directory;
    const QString blocker = directory.filePath(QStringLiteral("blocker"));
    {
        QFile file(blocker);
        test.check(file.open(QIODevice::WriteOnly),
                   "a file should take the folder's place");
    }
    const QString path = QDir(blocker).filePath(QStringLiteral("queue.json"));
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    test.check(manager.enablePersistence(path),
               "persistence should be enabled");
    int warnings = 0;
    QObject::connect(&manager, &TransferManager::persistenceWarning, &manager,
                     [&warnings] { ++warnings; });
    manager.enqueueDownload(QStringLiteral("/remote/file"),
                            directory.filePath(QStringLiteral("file")));
    test.check(waitUntil([&] { return warnings > 0; }),
               "the save should fail while a file takes the folder's place");

    test.check(QFile::remove(blocker) && QDir().mkpath(blocker),
               "the folder should become writable");
    test.check(
        waitUntil(
            [&] {
                return TransferQueuePersistence::load(path).tasks.size() == 1;
            },
            std::chrono::milliseconds(10000)),
        "the queue should be saved again without changing");
}

OPENSCP_TEST(testStatusChangesAloneDoNotRewriteTheQueue, test) {
    TemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("queue.json"));
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    test.check(manager.enablePersistence(path),
               "persistence should be enabled");
    QVector<quint64> ids;
    for (int index = 0; index < 3; ++index) {
        ids.push_back(manager.enqueueDownload(
            QStringLiteral("/remote/file-%1").arg(index),
            directory.filePath(QStringLiteral("file-%1").arg(index))));
    }
    const auto savedTasks = [&path] {
        return TransferQueuePersistence::load(path).tasks.size();
    };
    test.check(waitUntil([&] { return savedTasks() == 3; }),
               "the queue should be saved");
    const auto writtenAt = [&path] {
        std::error_code error;
        return std::filesystem::last_write_time(
            QFile::encodeName(path).toStdString(), error);
    };
    const auto firstWrite = writtenAt();

    // Pausing changes only the task's status, which the file does not keep.
    manager.pauseTask(ids[0]);
    test.check(!waitUntil([&] { return writtenAt() != firstWrite; },
                          std::chrono::milliseconds(3000)),
               "a status change alone should not rewrite the queue");

    manager.removeTasks({ids[1]});
    // On Windows, reading the queue while the manager replaces it makes the
    // replacement fail and retry, so the file is read only now and then.
    test.check(waitUntil([&] {
                   std::this_thread::sleep_for(std::chrono::milliseconds(100));
                   return savedTasks() == 2;
               }),
               "removing a task should still be saved");
}

OPENSCP_TEST(testALargeQueueThatKeepsChangingIsSavedLessOften, test) {
    // Each save rewrites the whole queue, so saving a queue of tens of
    // thousands of tasks every two seconds wrote megabytes every second.
    TemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("queue.json"));
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    test.check(manager.enablePersistence(path),
               "persistence should be enabled");
    // Six seconds between saves.
    constexpr int kTasks = 6000;
    QVector<QPair<QString, QString>> downloads;
    downloads.reserve(kTasks);
    for (int index = 0; index < kTasks; ++index) {
        downloads.push_back(
            {QStringLiteral("/remote/file-%1").arg(index),
             directory.filePath(QStringLiteral("file-%1").arg(index))});
    }
    manager.enqueueDownloads(downloads, testBatchOptions());
    test.check(
        waitUntil(
            [&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                return TransferQueuePersistence::load(path).tasks.size() ==
                       kTasks;
            },
            std::chrono::milliseconds(15000)),
        "the queue should be saved");
    const auto writtenAt = [&path] {
        std::error_code error;
        return std::filesystem::last_write_time(
            QFile::encodeName(path).toStdString(), error);
    };
    const auto firstWrite = writtenAt();

    // A speed limit is saved, so each one is a change that needs a save.
    // They come every 25 ms, well within the 250 ms pause that would save the
    // queue even with the larger deadline.
    const quint64 changing = manager.tasksSnapshot().front().taskId;
    const auto until =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    bool rewritten = false;
    for (int limit = 1; !rewritten && std::chrono::steady_clock::now() < until;
         ++limit) {
        manager.setTaskSpeedLimit(changing, limit);
        rewritten = waitUntil([&] { return writtenAt() != firstWrite; },
                              std::chrono::milliseconds(25));
    }
    test.check(!rewritten,
               "a large queue that keeps changing should not be rewritten "
               "every two seconds");
}

OPENSCP_TEST(testTasksTheTestsStartLookStartedByAWorker, test) {
    // The test access starts tasks through the scheduler's own transition,
    // so the tests never see a running task that production cannot make.
    TransferManager manager;
    const quint64 id = manager.enqueueRemoteDelete(QStringLiteral("/started"),
                                                   false, testBatchOptions());
    TransferManagerTestAccess::markActive(manager, id);
    const auto task = manager.taskSnapshot(id);
    test.check(task && task->status == TransferTask::Status::Running &&
                   task->startedAtMs > 0,
               "a task the tests start should have its start time, as one a "
               "worker starts does");
    TransferManagerTestAccess::finishActive(manager, id);
}

OPENSCP_TEST(testResumeDuringAFailedConnectionRequeuesTheTask, test) {
    // resumeAll() can run while the worker that failed to connect is still
    // finishing its task; the task must not stay waiting afterwards.
    TransferManager manager;
    TemporaryDir destination;
    const quint64 id = manager.enqueueDownload(
        QStringLiteral("/remote/waiting"), destination.filePath("waiting"));
    TransferManagerTestAccess::markActiveAndWaiting(manager, id);
    manager.resumeAll();
    TransferManagerTestAccess::finishWorkerTask(manager, id);
    const auto task = manager.taskSnapshot(id);
    test.check(task && task->status == TransferTask::Status::Queued,
               "a resumed task should be queued once its worker finishes");
}

OPENSCP_TEST(testWorkerOverTheConnectionLimitStaysIdle, test) {
    auto probe = std::make_shared<ConnectionLimitProbe>();
    probe->allowed.store(1);
    ConnectionLimitClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    std::atomic<int> notices{0};
    QObject::connect(&manager, &TransferManager::transfersWaitingForConnection,
                     [&notices](const QString &) { ++notices; });
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    manager.enqueueDownload(QStringLiteral("/remote/limit-first"),
                            destination.filePath("limit-first"),
                            testBatchOptions());
    test.check(waitUntil([&] {
                   return allTasksHaveStatus(manager, 1,
                                             TransferTask::Status::Done);
               }),
               "the first worker should connect and transfer");

    manager.setMaxConcurrent(2);
    QVector<QPair<QString, QString>> downloads;
    for (int index = 0; index < 6; ++index) {
        downloads.push_back(
            {QStringLiteral("/remote/limit-%1").arg(index),
             destination.filePath(QStringLiteral("limit-%1").arg(index))});
    }
    manager.enqueueDownloads(downloads, testBatchOptions());
    test.check(waitUntil([&] {
                   return allTasksHaveStatus(manager, 7,
                                             TransferTask::Status::Done);
               }),
               "a worker over the server's connection limit should leave its "
               "tasks to the connected one");
    // The connected worker may finish every task before the other one wakes,
    // so the second worker is refused once at most.
    test.check(probe->opened.load() == 1 && probe->refused.load() <= 1 &&
                   notices.load() == 0,
               "the refused worker should stop connecting for the session");
}

struct PauseOnCheckProbe {
    std::atomic_bool release{false};
    std::function<void()> onCheck;
};

// Transfers until the probe releases it, and tells the test when a worker
// checks its connection.
class PauseOnCheckClient final : public DownloadMockClient {
    public:
    explicit PauseOnCheckClient(PauseOnCheckProbe &probe) : probe_(probe) {}

    bool isConnected() const override {
        probe_.onCheck();
        return DownloadMockClient::isConnected();
    }

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)>,
             std::function<bool()>, bool) override {
        while (!probe_.release.load())
            std::this_thread::sleep_for(2ms);
        clearLastOperationError();
        err.clear();
        return true;
    }

    private:
    PauseOnCheckProbe &probe_;
};

OPENSCP_TEST(testAPauseOutlastsAFailedConnection, test) {
    // The pause comes once the refused worker no longer looks for one, while
    // it checks whether another worker can take its task.
    TemporaryDir destination;
    PauseOnCheckProbe probe;
    std::atomic_int connections{0};
    std::atomic_bool refused{false};
    std::once_flag pausedOnce;
    TransferManager manager;
    manager.setMaxConcurrent(2);
    probe.onCheck = [&] {
        if (refused.load()) {
            std::call_once(pausedOnce, [&] {
                manager.pauseTask(manager.tasksSnapshot().back().taskId);
            });
        }
    };
    manager.setSessionIdentity(QStringLiteral("test-session"));
    manager.setConnectionFactory(
        [&](std::stop_token,
            std::string &error) -> std::unique_ptr<openscp::RemoteClient> {
            if (++connections == 1)
                return makeConnectedWorker<PauseOnCheckClient>(testOptions(),
                                                               error, probe);
            refused.store(true);
            error = "Connection refused";
            return nullptr;
        });
    const auto download = [&](const QString &name) {
        return manager.enqueueDownload(QStringLiteral("/remote/") + name,
                                       destination.filePath(name),
                                       testBatchOptions());
    };
    const quint64 first = download(QStringLiteral("first"));
    test.check(waitUntil([&] { return connections.load() == 1; }),
               "the first worker should connect");
    const quint64 paused = download(QStringLiteral("paused"));
    test.check(waitForStatus(manager, paused, TransferTask::Status::Paused),
               "the task of the refused worker should be paused");

    probe.release.store(true);
    const quint64 last = download(QStringLiteral("last"));
    test.check(waitForStatus(manager, first, TransferTask::Status::Done) &&
                   waitForStatus(manager, last, TransferTask::Status::Done),
               "the connected worker should go on with the queue");
    const auto task = manager.taskSnapshot(paused);
    test.check(task && task->status == TransferTask::Status::Paused,
               "a failed connection should leave the task paused");
}

OPENSCP_TEST(testLoweringTheLimitKeepsTheWorkerTheServerAccepted, test) {
    // The server takes one connection, and it is not the first worker's: the
    // only one that the lower limit used to let work.
    auto probe = std::make_shared<ConcurrencyProbe>();
    ConcurrentMockClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    std::thread::id firstWorker;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    manager.setConnectionFactory([&](std::stop_token, std::string &error) {
        firstWorker = std::this_thread::get_id();
        return baseClient.openConnection(testOptions(), error);
    });
    TemporaryDir destination;
    const auto download = [&](const QString &name) {
        return manager.enqueueDownload(QStringLiteral("/remote/") + name,
                                       destination.filePath(name),
                                       testBatchOptions());
    };
    test.check(waitForStatus(manager, download(QStringLiteral("first")),
                             TransferTask::Status::Done),
               "the first worker should run the only task");

    manager.setMaxConcurrent(2);
    manager.setConnectionFactory(
        [&](std::stop_token,
            std::string &error) -> std::unique_ptr<openscp::RemoteClient> {
            if (std::this_thread::get_id() != firstWorker)
                return baseClient.openConnection(testOptions(), error);
            // Refused once the other worker is transferring.
            while (probe->transfers.load() < 2)
                std::this_thread::sleep_for(2ms);
            error = "Connection refused";
            return nullptr;
        });
    download(QStringLiteral("second"));
    download(QStringLiteral("third"));
    test.check(waitUntil([&] {
                   return allTasksHaveStatus(manager, 3,
                                             TransferTask::Status::Done);
               }),
               "the accepted worker should run both tasks");

    manager.setMaxConcurrent(1);
    test.check(waitForStatus(manager, download(QStringLiteral("fourth")),
                             TransferTask::Status::Done),
               "the accepted worker should go on under the lower limit");
}

struct LifecycleProbe {
    std::atomic<int> connections{0};
    std::atomic<int> disconnects{0};
    std::atomic<int> interrupts{0};
    std::atomic<int> gets{0};
};

class CancelLifecycleClient final : public DownloadMockClient {
    public:
    explicit CancelLifecycleClient(std::shared_ptr<LifecycleProbe> probe)
        : probe_(std::move(probe)) {}

    void disconnect() override {
        probe_->disconnects.fetch_add(1);
        MockSftpClient::disconnect();
    }

    void interrupt() override { probe_->interrupts.fetch_add(1); }

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()> shouldCancel, bool) override {
        const int call = probe_->gets.fetch_add(1) + 1;
        if (call == 1) {
            while (!shouldCancel())
                std::this_thread::sleep_for(2ms);
            err = "Canceled";
            setLastOperationError(openscp::RemoteErrorKind::Canceled, err);
            return false;
        }
        clearLastOperationError();
        if (progress)
            progress(1, 1);
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        probe_->connections.fetch_add(1);
        return makeConnectedWorker<CancelLifecycleClient>(options, err, probe_);
    }

    private:
    std::shared_ptr<LifecycleProbe> probe_;
};

OPENSCP_TEST(testCanceledWorkerInvalidatesItsConnection, test) {
    auto probe = std::make_shared<LifecycleProbe>();
    CancelLifecycleClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    auto batch = testBatchOptions();

    const quint64 canceledId =
        manager.enqueueDownload(QStringLiteral("/remote/cancel"),
                                destination.filePath("cancel"), batch);
    test.check(waitUntil([&] { return probe->gets.load() == 1; }),
               "cancel fixture should start its first transfer");
    manager.cancelTask(canceledId);
    test.check(waitUntil([&] {
                   return probe->disconnects.load() >= 1 &&
                          manager.taskSnapshot(canceledId)->status ==
                              TransferTask::Status::Canceled;
               }),
               "canceling should interrupt and invalidate the worker client");
    test.check(probe->interrupts.load() >= 1,
               "canceling an active task should invoke client interruption");

    const quint64 nextId =
        manager.enqueueDownload(QStringLiteral("/remote/after-cancel"),
                                destination.filePath("after-cancel"), batch);
    test.check(waitForStatus(manager, nextId, TransferTask::Status::Done),
               "the worker should recover after a canceled transfer");
    test.check(probe->connections.load() == 2,
               "the task after cancellation must use a fresh connection");
}

struct LeftoverInterruptProbe {
    std::atomic<bool> interrupted{false};
    std::atomic<int> connections{0};
};

class LeftoverInterruptClient final : public DownloadMockClient {
    public:
    explicit LeftoverInterruptClient(
        std::shared_ptr<LeftoverInterruptProbe> probe)
        : probe_(std::move(probe)) {}

    // Like the curl backends, an interrupt lasts until it is cleared.
    void interrupt() override { probe_->interrupted.store(true); }
    void clearInterrupt() override { probe_->interrupted.store(false); }

    bool get(const std::string &remote, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()>, bool) override {
        if (probe_->interrupted.load()) {
            err = "Interrupted";
            setLastOperationError(openscp::RemoteErrorKind::Canceled, err);
            return false;
        }
        if (progress)
            progress(1, 1);
        // A cancel that reaches the first download just as it ends.
        if (remote == "/remote/first")
            interrupt();
        clearLastOperationError();
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        probe_->connections.fetch_add(1);
        return makeConnectedWorker<LeftoverInterruptClient>(options, err,
                                                            probe_);
    }

    private:
    std::shared_ptr<LeftoverInterruptProbe> probe_;
};

OPENSCP_TEST(testLeftoverInterruptDoesNotStopTheNextTask, test) {
    auto probe = std::make_shared<LeftoverInterruptProbe>();
    LeftoverInterruptClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    auto batch = testBatchOptions();

    const quint64 firstId = manager.enqueueDownload(
        QStringLiteral("/remote/first"), destination.filePath("first"), batch);
    const quint64 secondId =
        manager.enqueueDownload(QStringLiteral("/remote/second"),
                                destination.filePath("second"), batch);
    test.check(waitForStatus(manager, firstId, TransferTask::Status::Done),
               "the first download should finish");
    test.check(waitForStatus(manager, secondId, TransferTask::Status::Done) &&
                   probe->connections.load() == 1,
               "the next task on that connection should not inherit an "
               "interrupt left by the first");
}

class StaleErrorClient final : public DownloadMockClient {
    public:
    bool connect(const openscp::SessionOptions &options,
                 std::string &err) override {
        if (!DownloadMockClient::connect(options, err))
            return false;
        // The last error of an earlier task: transient, from a server that
        // asked to wait before the next try.
        setLastOperationError(openscp::RemoteErrorKind::RemoteIo, "busy", 0,
                              true, false, 1);
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<StaleErrorClient>(options, err);
    }
};

OPENSCP_TEST(testLocalFailuresIgnoreTheConnectionsLastError, test) {
    // A local failure took the worker connection's last remote error, so one
    // that an earlier task left transient retried it, waiting as long as
    // that server's Retry-After asked.
    StaleErrorClient baseClient;
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir root;
    // A file where a folder should be, so nothing can be made under it.
    QFile blocker(root.filePath("blocker"));
    test.check(blocker.open(QIODevice::WriteOnly),
               "the blocking file should be created");
    blocker.close();
    auto batch = testBatchOptions();
    const quint64 folderId =
        manager.enqueueLocalDirectory(root.filePath("blocker/folder"), batch);
    const quint64 downloadId = manager.enqueueDownload(
        QStringLiteral("/remote/file"), root.filePath("blocker/file"), batch);
    test.check(
        waitForStatus(manager, folderId, TransferTask::Status::Error) &&
            waitForStatus(manager, downloadId, TransferTask::Status::Error),
        "both local failures should end in an error");
    const auto folder = manager.taskSnapshot(folderId);
    const auto download = manager.taskSnapshot(downloadId);
    test.check(folder && folder->attempts == 1 && download &&
                   download->attempts == 1,
               "a local failure should not be retried");
}

OPENSCP_TEST(testClearSessionInvalidatesWorkerConnections, test) {
    auto probe = std::make_shared<LifecycleProbe>();
    CancelLifecycleClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    auto batch = testBatchOptions();
    const quint64 taskId =
        manager.enqueueDownload(QStringLiteral("/remote/disconnect"),
                                destination.filePath("disconnect"), batch);
    test.check(waitUntil([&] { return probe->gets.load() == 1; }),
               "disconnect fixture should start a worker transfer");

    manager.clearSession();
    const auto task = manager.taskSnapshot(taskId);
    test.check(task &&
                   task->status == TransferTask::Status::WaitingForConnection,
               "clearing the session should leave active work waiting");
    test.check(probe->interrupts.load() >= 1 && probe->disconnects.load() >= 1,
               "clearSession should interrupt and invalidate worker clients");
}

OPENSCP_TEST(testPausingRunningTaskStopsItsTransfer, test) {
    auto probe = std::make_shared<LifecycleProbe>();
    CancelLifecycleClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;

    const quint64 taskId = manager.enqueueDownload(
        QStringLiteral("/remote/pause"), destination.filePath("pause"),
        testBatchOptions());
    test.check(waitUntil([&] { return probe->gets.load() == 1; }),
               "the transfer to pause should start");
    manager.pauseTask(taskId);
    test.check(waitForStatus(manager, taskId, TransferTask::Status::Paused),
               "pausing a running task should stop its transfer");
    manager.resumeTask(taskId);
    test.check(waitForStatus(manager, taskId, TransferTask::Status::Done),
               "a resumed task should finish");
}

// Stops the first runs until they are paused, then lets the next one finish.
class PauseCycleClient final : public DownloadMockClient {
    public:
    PauseCycleClient(std::shared_ptr<LifecycleProbe> probe, int stoppedRuns)
        : probe_(std::move(probe)), stoppedRuns_(stoppedRuns) {}

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()> shouldCancel, bool) override {
        if (probe_->gets.fetch_add(1) + 1 <= stoppedRuns_) {
            while (!shouldCancel())
                std::this_thread::sleep_for(2ms);
            err = "Canceled";
            setLastOperationError(openscp::RemoteErrorKind::Canceled, err);
            return false;
        }
        clearLastOperationError();
        if (progress)
            progress(1, 1);
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<PauseCycleClient>(options, err, probe_,
                                                     stoppedRuns_);
    }

    private:
    std::shared_ptr<LifecycleProbe> probe_;
    int stoppedRuns_ = 0;
};

OPENSCP_TEST(testReconnectingResumesWorkThatWaitedForTheConnection, test) {
    auto probe = std::make_shared<LifecycleProbe>();
    // The first download runs until it is stopped; later ones complete.
    PauseCycleClient baseClient(probe, 1);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    const quint64 running = manager.enqueueDownload(
        QStringLiteral("/remote/running"), destination.filePath("running"),
        testBatchOptions());
    test.check(waitUntil([&] { return probe->gets.load() == 1; }),
               "the first download should start");
    const quint64 queued = manager.enqueueDownload(
        QStringLiteral("/remote/queued"), destination.filePath("queued"),
        testBatchOptions());

    manager.clearSession();
    test.check(waitForStatus(manager, running,
                             TransferTask::Status::WaitingForConnection) &&
                   waitForStatus(manager, queued,
                                 TransferTask::Status::WaitingForConnection),
               "disconnecting should leave the session's work waiting");

    // Reconnecting to the same site keeps its session key.
    configureManager(manager, baseClient, testOptions());
    test.check(waitForStatus(manager, running, TransferTask::Status::Done) &&
                   waitForStatus(manager, queued, TransferTask::Status::Done),
               "reconnecting should finish the work that waited, including "
               "the download the disconnect stopped");
}

struct ResumeProbe {
    // How the first run ends after writing part of the file: None waits
    // until it is stopped.
    openscp::RemoteErrorKind failure = openscp::RemoteErrorKind::None;
    bool transient = false;
    // Runs after the first that fail with laterFailure before they report
    // any progress.
    std::atomic<int> runsThatMoveNothing{0};
    openscp::RemoteErrorKind laterFailure = openscp::RemoteErrorKind::LocalIo;
    std::atomic<int> gets{0};
    std::atomic<bool> firstRunEnded{false};
    std::atomic<int> resumedRuns{0};
    std::atomic<int> freshRuns{0};
};

// Writes part of a download on its first run, which then stops or fails, and
// counts whether the later runs resume it or start over.
class ResumeProbeClient final : public DownloadMockClient {
    public:
    explicit ResumeProbeClient(std::shared_ptr<ResumeProbe> probe)
        : probe_(std::move(probe)) {}

    openscp::ProtocolCapabilities capabilities() const override {
        openscp::ProtocolCapabilities result =
            DownloadMockClient::capabilities();
        result.can_resume_download = true;
        return result;
    }

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()> shouldCancel, bool resume) override {
        if (probe_->gets.fetch_add(1) == 0) {
            progress(4096, 65536);
            if (probe_->failure == openscp::RemoteErrorKind::None) {
                while (!shouldCancel())
                    std::this_thread::sleep_for(2ms);
                err = "Canceled";
                setLastOperationError(openscp::RemoteErrorKind::Canceled, err);
            } else {
                err = "The transfer failed";
                setLastOperationError(probe_->failure, err, 0,
                                      probe_->transient);
            }
            probe_->firstRunEnded = true;
            return false;
        }
        if (probe_->runsThatMoveNothing.fetch_sub(1) > 0) {
            err = "The transfer failed";
            setLastOperationError(probe_->laterFailure, err);
            return false;
        }
        ++(resume ? probe_->resumedRuns : probe_->freshRuns);
        clearLastOperationError();
        progress(65536, 65536);
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<ResumeProbeClient>(options, err, probe_);
    }

    private:
    std::shared_ptr<ResumeProbe> probe_;
};

// A task shows its final status a moment before its worker lets go of it,
// and a retry in between is refused: retries until the next run starts. A
// retry while that run is queued or running is refused too, and changes
// nothing.
bool retryUntilTheNextRunStarts(TransferManager &manager, quint64 taskId,
                                const ResumeProbe &probe) {
    const int runsBefore = probe.gets.load();
    return waitUntil([&] {
        if (probe.gets.load() == runsBefore)
            manager.retryTask(taskId);
        return probe.gets.load() > runsBefore;
    });
}

OPENSCP_TEST(testReconnectingResumesTheDownloadTheDisconnectStopped, test) {
    auto probe = std::make_shared<ResumeProbe>();
    ResumeProbeClient baseClient(probe);
    TransferManager manager;
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    const quint64 taskId = manager.enqueueDownload(
        QStringLiteral("/remote/file"), destination.filePath("file"),
        testBatchOptions());
    test.check(waitUntil([&] {
                   const auto task = manager.taskSnapshot(taskId);
                   return task && task->bytesDone > 0;
               }),
               "the download should write part of the file");

    manager.clearSession();
    test.check(waitUntil([&] { return probe->firstRunEnded.load(); }) &&
                   waitForStatus(manager, taskId,
                                 TransferTask::Status::WaitingForConnection),
               "disconnecting should stop the download and keep it waiting");
    configureManager(manager, baseClient, testOptions());
    test.check(waitForStatus(manager, taskId, TransferTask::Status::Done),
               "reconnecting should finish the download");
    test.check(probe->resumedRuns.load() == 1 && probe->freshRuns.load() == 0,
               "the download should continue its partial file, as the "
               "disconnect dialog promises, instead of starting over");
}

OPENSCP_TEST(testRetryResumesAPartialDownloadUnlessItFailedItsCheck, test) {
    for (const auto failure : {openscp::RemoteErrorKind::LocalIo,
                               openscp::RemoteErrorKind::Integrity}) {
        auto probe = std::make_shared<ResumeProbe>();
        probe->failure = failure;
        ResumeProbeClient baseClient(probe);
        TransferManager manager;
        configureManager(manager, baseClient, testOptions());
        TemporaryDir destination;
        // An older copy is there, which the batch overwrites: overwriting
        // still continues the task's own partial file.
        QFile existing(destination.filePath("file"));
        test.check(existing.open(QIODevice::WriteOnly) &&
                       existing.write("older copy") == 10,
                   "the older copy should be written");
        existing.close();
        const quint64 taskId = manager.enqueueDownload(
            QStringLiteral("/remote/file"), destination.filePath("file"),
            testBatchOptions());
        test.check(waitForStatus(manager, taskId, TransferTask::Status::Error),
                   "the partial download should fail");

        test.check(
            retryUntilTheNextRunStarts(manager, taskId, *probe) &&
                waitForStatus(manager, taskId, TransferTask::Status::Done),
            "the retried download should finish");
        const bool integrity = failure == openscp::RemoteErrorKind::Integrity;
        test.check(probe->resumedRuns.load() == (integrity ? 0 : 1) &&
                       probe->freshRuns.load() == (integrity ? 1 : 0),
                   integrity ? "a download that failed its integrity check "
                               "should start over when retried"
                             : "a retried download should continue its "
                               "partial file");
    }
}

OPENSCP_TEST(testRetryAfterARunThatMovedNothing, test) {
    // The second run fails before it reports any progress. Lost on the
    // connection, it says nothing about the partial file, which the third run
    // must continue instead of truncating it. Refused otherwise, as when the
    // .part is larger than the file it continues, resuming may be what
    // failed, and the third run must start over instead of failing again.
    for (const auto laterFailure : {openscp::RemoteErrorKind::Connection,
                                    openscp::RemoteErrorKind::InvalidRequest}) {
        const bool connection =
            laterFailure == openscp::RemoteErrorKind::Connection;
        auto probe = std::make_shared<ResumeProbe>();
        probe->failure = openscp::RemoteErrorKind::LocalIo;
        probe->runsThatMoveNothing = 1;
        probe->laterFailure = laterFailure;
        ResumeProbeClient baseClient(probe);
        TransferManager manager;
        configureManager(manager, baseClient, testOptions());
        TemporaryDir destination;
        const quint64 taskId = manager.enqueueDownload(
            QStringLiteral("/remote/file"), destination.filePath("file"),
            testBatchOptions());
        test.check(waitForStatus(manager, taskId, TransferTask::Status::Error),
                   "the partial download should fail");
        test.check(
            retryUntilTheNextRunStarts(manager, taskId, *probe) &&
                waitForStatus(manager, taskId, TransferTask::Status::Error),
            "the retried download should fail at once");

        test.check(
            retryUntilTheNextRunStarts(manager, taskId, *probe) &&
                waitForStatus(manager, taskId, TransferTask::Status::Done),
            "the second retry should finish the download");
        test.check(probe->resumedRuns.load() == (connection ? 1 : 0) &&
                       probe->freshRuns.load() == (connection ? 0 : 1),
                   connection ? "a retry should continue the partial file "
                                "after a run the connection stopped"
                              : "a retry should start over after a run that "
                                "failed for another reason");
    }
}

OPENSCP_TEST(testWorkerConnectionFailureKeepsThePartialDownload, test) {
    auto probe = std::make_shared<ResumeProbe>();
    probe->failure = openscp::RemoteErrorKind::Connection;
    probe->transient = true;
    ResumeProbeClient baseClient(probe);
    const auto options = testOptions();
    std::string connectError;
    (void)baseClient.connect(options, connectError);
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    std::atomic<int> connections{0};
    // The worker reconnects for the automatic retry, and that connection
    // fails; the next one works.
    manager.setConnectionFactory(
        [&](std::stop_token,
            std::string &error) -> std::unique_ptr<openscp::RemoteClient> {
            if (connections.fetch_add(1) == 1) {
                error = "Connection refused";
                return nullptr;
            }
            return baseClient.openConnection(options, error);
        });
    TemporaryDir destination;
    const quint64 taskId = manager.enqueueDownload(
        QStringLiteral("/remote/file"), destination.filePath("file"),
        testBatchOptions());
    test.check(waitForStatus(manager, taskId, TransferTask::Status::Done),
               "the download should finish once the worker reconnects");
    test.check(connections.load() >= 3 && probe->resumedRuns.load() == 1 &&
                   probe->freshRuns.load() == 0,
               "a failed reconnection should keep the partial download for "
               "the next run");
}

OPENSCP_TEST(testSessionChangesKeepPausesAndShowWaiting, test) {
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("first-session"));
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("first-session");
    const quint64 paused =
        manager.enqueueRemoteDelete(QStringLiteral("/paused"), false, batch);
    manager.pauseTask(paused);
    manager.setSessionIdentity(QStringLiteral("second-session"));
    manager.setSessionIdentity(QStringLiteral("first-session"));
    const auto status = [&](quint64 taskId) {
        const auto task = manager.taskSnapshot(taskId);
        return task ? task->status : TransferTask::Status::Error;
    };
    test.check(status(paused) == TransferTask::Status::Paused,
               "a paused task should stay paused across a session switch");

    manager.setSessionIdentity(QStringLiteral("second-session"));
    QVector<quint64> updated;
    QObject::connect(&manager, &TransferManager::tasksUpdated, &manager,
                     [&](const QVector<quint64> &ids) { updated += ids; });
    manager.resumeTask(paused);
    test.check(status(paused) == TransferTask::Status::WaitingForConnection &&
                   updated.contains(paused),
               "resuming another session's task should show it waiting for "
               "its connection");
    manager.pauseTask(paused);
    updated.clear();
    manager.resumeAll();
    test.check(status(paused) == TransferTask::Status::WaitingForConnection &&
                   updated.contains(paused),
               "resuming the queue should publish the same change");
    manager.cancelTask(paused);
    manager.retryTask(paused);
    test.check(status(paused) == TransferTask::Status::WaitingForConnection,
               "retrying it should show it waiting too");
}

OPENSCP_TEST(testResumingATaskOfAPausedQueueRunsOnlyThatOne, test) {
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    TemporaryDir destination;
    const auto download = [&](const QString &name) {
        return manager.enqueueDownload(QStringLiteral("/remote/") + name,
                                       destination.filePath(name),
                                       testBatchOptions());
    };
    const quint64 chosen = download(QStringLiteral("chosen"));
    const quint64 other = download(QStringLiteral("other"));
    manager.pauseAll();
    const quint64 added = download(QStringLiteral("added"));
    ConcurrentMockClient baseClient(std::make_shared<ConcurrencyProbe>());
    configureManager(manager, baseClient, testOptions());

    manager.resumeTask(chosen);
    test.check(waitForStatus(manager, chosen, TransferTask::Status::Done),
               "the resumed task should run");
    const auto paused = [&](quint64 taskId) {
        const auto task = manager.taskSnapshot(taskId);
        return task && task->status == TransferTask::Status::Paused;
    };
    test.check(paused(other) && paused(added),
               "the rest of the paused queue should stay paused");
}

OPENSCP_TEST(testPausingDoesNotSpendRetryAttempts, test) {
    constexpr int kPauses = 3;
    auto probe = std::make_shared<LifecycleProbe>();
    PauseCycleClient baseClient(probe, kPauses);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;

    const quint64 taskId = manager.enqueueDownload(
        QStringLiteral("/remote/pause-cycle"), destination.filePath("cycle"),
        testBatchOptions());
    for (int pause = 1; pause <= kPauses; ++pause) {
        test.check(waitUntil([&] { return probe->gets.load() == pause; }),
                   "each resumed run should start its transfer");
        manager.pauseTask(taskId);
        test.check(waitForStatus(manager, taskId, TransferTask::Status::Paused),
                   "pausing should stop the running transfer");
        manager.resumeTask(taskId);
    }
    test.check(waitForStatus(manager, taskId, TransferTask::Status::Done),
               "a task paused three times should still transfer when resumed");
    const auto task = manager.taskSnapshot(taskId);
    test.check(probe->gets.load() == kPauses + 1 && task && task->attempts == 1,
               "a resumed run should start counting its attempts again");
}

struct SpeedLimitProbe {
    std::atomic_bool firstChunkReported{false};
    std::atomic_bool limitSet{false};
    std::atomic<qint64> limitedChunkMs{-1};
};

class SpeedLimitProbeClient final : public DownloadMockClient {
    public:
    explicit SpeedLimitProbeClient(std::shared_ptr<SpeedLimitProbe> probe)
        : probe_(std::move(probe)) {}

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()>, bool) override {
        constexpr std::size_t kChunk = 256 * 1024;
        progress(kChunk, 2 * kChunk);
        probe_->firstChunkReported.store(true);
        (void)waitUntil([this] { return probe_->limitSet.load(); });
        const auto started = std::chrono::steady_clock::now();
        progress(2 * kChunk, 2 * kChunk);
        probe_->limitedChunkMs.store(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started)
                .count());
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<SpeedLimitProbeClient>(options, err, probe_);
    }

    private:
    std::shared_ptr<SpeedLimitProbe> probe_;
};

OPENSCP_TEST(testSpeedLimitReachesRunningTask, test) {
    auto probe = std::make_shared<SpeedLimitProbe>();
    SpeedLimitProbeClient baseClient(probe);
    TransferManager manager;
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;

    const quint64 taskId = manager.enqueueDownload(
        QStringLiteral("/remote/limited"), destination.filePath("limited"),
        testBatchOptions());
    test.check(waitUntil([&] { return probe->firstChunkReported.load(); }),
               "the limited transfer should report its first chunk");
    // 256 KiB at 512 KiB/s should hold the next chunk for about half a second.
    manager.setTaskSpeedLimit(taskId, 512);
    probe->limitSet.store(true);
    test.check(waitForStatus(manager, taskId, TransferTask::Status::Done),
               "the limited transfer should finish");
    test.check(probe->limitedChunkMs.load() >= 250,
               "a new speed limit should slow the running transfer");
}

// Writes each download, with its remote path as the content.
class WritingDownloadClient final : public DownloadMockClient {
    public:
    bool get(const std::string &remote, const std::string &local,
             std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()>, bool) override {
        QFile file(QString::fromStdString(local));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            file.write(remote.data(), static_cast<qint64>(remote.size())) !=
                static_cast<qint64>(remote.size())) {
            err = "Could not write the download";
            return false;
        }
        file.close();
        progress(remote.size(), remote.size());
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<WritingDownloadClient>(options, err);
    }
};

OPENSCP_TEST(testDownloadsWhoseNamesDifferOnlyInCaseKeepBothFiles, test) {
    // On Windows and macOS, "Makefile" and "makefile" are one local file, so
    // the second download replaced the first; with Move, the first remote file
    // was already gone.
    WritingDownloadClient baseClient;
    TransferManager manager;
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    const QString upper = QStringLiteral("/remote/Makefile");
    const QString lower = QStringLiteral("/remote/makefile");
    manager.enqueueDownloads({{upper, destination.filePath("Makefile")},
                              {lower, destination.filePath("makefile")}},
                             testBatchOptions());
    test.check(waitUntil([&] {
                   const auto tasks = manager.tasksSnapshot();
                   return tasks.size() == 2 &&
                          std::all_of(tasks.cbegin(), tasks.cend(),
                                      [](const TransferTask &task) {
                                          return task.status ==
                                                 TransferTask::Status::Done;
                                      });
               }),
               "both downloads should finish");
    QStringList contents;
    for (const QFileInfo &entry :
         QDir(destination.path())
             .entryInfoList(QDir::Files | QDir::Hidden |
                            QDir::NoDotAndDotDot)) {
        QFile file(entry.filePath());
        if (file.open(QIODevice::ReadOnly))
            contents.push_back(QString::fromUtf8(file.readAll()));
    }
    contents.sort();
    test.check(contents == QStringList{upper, lower},
               "each download should keep its own file: " +
                   contents.join(QStringLiteral(", ")).toStdString());
}

OPENSCP_TEST(testDownloadsIntoFoldersThatDifferOnlyInCaseStayApart, test) {
    // On Windows and macOS, "Docs" and "docs" are one local folder, so the
    // second "a.txt" replaced the first; with Move, the first remote file was
    // already gone.
    WritingDownloadClient baseClient;
    TransferManager manager;
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    QDir(destination.path()).mkdir(QStringLiteral("Chosen"));
    const bool ignoresCase =
        QFileInfo::exists(destination.filePath(QStringLiteral("chosen")));
    const QString upper = QStringLiteral("/remote/Docs/a.txt");
    const QString lower = QStringLiteral("/remote/docs/a.txt");
    // The folder chosen to download into may be spelled in any case.
    const QString intoChosen = QStringLiteral("/remote/c.txt");
    manager.enqueueDownloads(
        {{upper, destination.filePath(QStringLiteral("Docs/a.txt"))},
         {lower, destination.filePath(QStringLiteral("docs/a.txt"))},
         {intoChosen, destination.filePath(QStringLiteral("chosen/c.txt"))}},
        testBatchOptions());
    test.check(waitUntil([&] {
                   const auto tasks = manager.tasksSnapshot();
                   return tasks.size() == 3 &&
                          std::all_of(tasks.cbegin(), tasks.cend(),
                                      [](const TransferTask &task) {
                                          return isTerminalTransferStatus(
                                              task.status);
                                      });
               }),
               "the downloads should finish");
    QStringList done;
    QStringList failed;
    for (const TransferTask &task : manager.tasksSnapshot()) {
        if (task.status == TransferTask::Status::Done)
            done.push_back(task.src);
        else
            failed.push_back(task.src);
    }
    if (!ignoresCase) {
        test.check(failed.isEmpty(),
                   "folders that differ in case are distinct on this volume");
        return;
    }
    QFile kept(destination.filePath(QStringLiteral("Docs/a.txt")));
    const QString keptContent = kept.open(QIODevice::ReadOnly)
                                    ? QString::fromUtf8(kept.readAll())
                                    : QString();
    test.check(failed.size() == 1 && failed.front() != intoChosen &&
                   done.contains(intoChosen) && done.contains(keptContent),
               "only the download into the merged folder should fail, done: " +
                   done.join(QStringLiteral(", ")).toStdString() +
                   "; kept: " + keptContent.toStdString());
}

// Reports a download in equal chunks, counted as the SFTP backend counts
// them: from the size of the partial file when it resumes.
class ChunkedDownloadClient final : public DownloadMockClient {
    public:
    ChunkedDownloadClient(std::size_t partialBytes, std::size_t chunkBytes,
                          std::size_t chunks)
        : partialBytes_(partialBytes), chunkBytes_(chunkBytes),
          chunks_(chunks) {}

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()>, bool resume) override {
        const std::size_t offset = resume ? partialBytes_ : 0;
        for (std::size_t chunk = 1; chunk <= chunks_; ++chunk)
            progress(offset + chunk * chunkBytes_,
                     offset + chunks_ * chunkBytes_);
        err.clear();
        return true;
    }

    private:
    std::size_t partialBytes_;
    std::size_t chunkBytes_;
    std::size_t chunks_;
};

TransferTask chunkedDownloadTask(const TemporaryDir &destination) {
    TransferTask task;
    task.type = TransferTask::Type::Download;
    task.src = QStringLiteral("/remote/chunked");
    task.dst = destination.filePath("chunked");
    return task;
}

OPENSCP_TEST(testResumedTransferChargesOnlyNewBytesToSpeedLimits, test) {
    // The speed limits hold a task until they allow every byte charged to
    // them: at 1024 KiB/s, the 64 MiB of the partial file would stop it for
    // about a minute.
    constexpr std::size_t kChunkBytes = 64 * 1024;
    constexpr std::size_t kChunks = 4;
    const auto client = std::make_shared<ChunkedDownloadClient>(
        64 * 1024 * 1024, kChunkBytes, kChunks);
    TemporaryDir destination;
    TransferTask task = chunkedDownloadTask(destination);
    quint64 charged = 0;
    TransferExecutor::Callbacks callbacks;
    callbacks.acquireGlobalBandwidth = [&charged](quint64 bytes) {
        charged += bytes;
        return true;
    };
    std::string error;
    const bool succeeded =
        TransferExecutor::run(task, client, true, error, callbacks);
    // The first report only marks where the attempt starts.
    test.check(succeeded && charged == (kChunks - 1) * kChunkBytes,
               "a resumed transfer should charge only the bytes it moves, not "
               "its partial file: " +
                   std::to_string(charged));
}

OPENSCP_TEST(testRemovingTheSpeedLimitEndsTheWaitUnderWay, test) {
    // One chunk of 512 KiB holds the task 8 seconds at 64 KiB/s.
    const auto client =
        std::make_shared<ChunkedDownloadClient>(0, 512 * 1024, 1);
    TemporaryDir destination;
    TransferTask task = chunkedDownloadTask(destination);
    // The limit is removed while the task waits: from its fifth reading on,
    // which comes after a few slices of the wait.
    constexpr int kLimitedReads = 4;
    std::atomic<int> reads{0};
    TransferExecutor::Callbacks callbacks;
    callbacks.taskSpeedLimitKBps = [&reads] {
        return reads.fetch_add(1) < kLimitedReads ? 64 : 0;
    };
    const auto started = std::chrono::steady_clock::now();
    std::string error;
    const bool succeeded =
        TransferExecutor::run(task, client, false, error, callbacks);
    const auto elapsed = std::chrono::steady_clock::now() - started;
    test.check(succeeded && reads.load() > kLimitedReads && elapsed < 3s,
               "removing the limit should let the waiting task go on");
}

OPENSCP_TEST(testTheSpeedShownIsTheOneOfTheConnection, test) {
    // Chunks of 64 KiB that arrive in bursts 50 ms apart, as from a connection
    // that waits for the server between them: large bursts first, then smaller
    // ones.
    constexpr std::size_t kChunkBytes = 64 * 1024;
    constexpr auto kBurstInterval = 50ms;
    constexpr int kFastChunks = 8;
    constexpr int kSlowChunks = 2;
    constexpr double kSlowKBps = 64.0 * kSlowChunks / 0.05;
    constexpr double kFastKBps = 64.0 * kFastChunks / 0.05;
    std::chrono::steady_clock::time_point now{};
    SpeedMeter meter(now);
    std::size_t completed = 0;
    double highest = 0;
    double last = 0;
    for (const int chunks : {kFastChunks, kSlowChunks}) {
        for (int burst = 0; burst < 24; ++burst) {
            now += kBurstInterval;
            for (int chunk = 0; chunk < chunks; ++chunk) {
                now += 1us;
                last = meter.update(completed += kChunkBytes, now);
                highest = std::max(highest, last);
            }
        }
    }
    test.check(
        highest > kFastKBps / 2 && highest < kFastKBps * 1.1,
        "no speed should come from a burst alone: " + std::to_string(highest) +
            " KB/s of " + std::to_string(kFastKBps));
    test.check(last > kSlowKBps / 2 && last < kFastKBps / 2,
               "the speed should follow a connection that slows down: " +
                   std::to_string(last) + " KB/s of " +
                   std::to_string(kSlowKBps));

    // What a resumed transfer already had is not part of its speed.
    SpeedMeter resumed(now);
    resumed.restart(completed, now);
    test.check(resumed.update(completed + kChunkBytes, now + 1s) == 64.0,
               "a resumed transfer should count only its new bytes");
}

class PartialProgressFailureClient final : public DownloadMockClient {
    public:
    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()>, bool) override {
        // The second report comes too soon after the first to be published.
        progress(4096, 65536);
        progress(8192, 65536);
        err = "Authentication failed";
        setLastOperationError(openscp::RemoteErrorKind::Authentication, err);
        return false;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<PartialProgressFailureClient>(options, err);
    }
};

OPENSCP_TEST(testUnpublishedProgressIsStoredWhenAttemptEnds, test) {
    PartialProgressFailureClient baseClient;
    TransferManager manager;
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;

    const quint64 taskId = manager.enqueueDownload(
        QStringLiteral("/remote/partial"), destination.filePath("partial"),
        testBatchOptions());
    test.check(waitForStatus(manager, taskId, TransferTask::Status::Error),
               "the partial transfer should fail");
    const auto task = manager.taskSnapshot(taskId);
    test.check(task && task->bytesDone == 8192,
               "the last progress report should be stored with the task");
}

OPENSCP_TEST(testWorkersConnectInParallel, test) {
    auto probe = std::make_shared<ConcurrencyProbe>();
    ConcurrentMockClient baseClient(probe);
    const auto options = testOptions();
    std::mutex handshakeMutex;
    std::condition_variable handshakeChanged;
    int handshaking = 0;
    int maximumHandshaking = 0;

    TransferManager manager;
    manager.setMaxConcurrent(2);
    manager.setSessionIdentity(QStringLiteral("test-session"));
    manager.setConnectionFactory([&](std::stop_token, std::string &error) {
        {
            // Each handshake waits for a second one to overlap it, which can
            // only happen when workers do not connect one at a time.
            std::unique_lock lock(handshakeMutex);
            ++handshaking;
            maximumHandshaking = std::max(maximumHandshaking, handshaking);
            handshakeChanged.notify_all();
            handshakeChanged.wait_for(lock, 2s,
                                      [&] { return maximumHandshaking >= 2; });
            --handshaking;
        }
        return baseClient.openConnection(options, error);
    });

    TemporaryDir destination;
    manager.enqueueDownloads(
        {{QStringLiteral("/remote/parallel-a"), destination.filePath("a")},
         {QStringLiteral("/remote/parallel-b"), destination.filePath("b")}},
        testBatchOptions());
    test.check(waitUntil([&] {
                   const auto tasks = manager.tasksSnapshot();
                   return tasks.size() == 2 &&
                          std::all_of(tasks.cbegin(), tasks.cend(),
                                      [](const TransferTask &task) {
                                          return task.status ==
                                                 TransferTask::Status::Done;
                                      });
               }),
               "transfers should finish after their workers connect");
    std::lock_guard lock(handshakeMutex);
    test.check(maximumHandshaking == 2,
               "workers should run their connection handshakes in parallel");
}

OPENSCP_TEST(testConnectionOpenedAfterClearSessionIsDiscarded, test) {
    auto probe = std::make_shared<LifecycleProbe>();
    CancelLifecycleClient baseClient(probe);
    const auto options = testOptions();
    std::mutex gateMutex;
    std::condition_variable gateChanged;
    bool handshakeStarted = false;
    bool handshakeReleased = false;

    TransferManager manager;
    manager.setMaxConcurrent(1);
    manager.setSessionIdentity(QStringLiteral("test-session"));
    manager.setConnectionFactory([&](std::stop_token, std::string &error) {
        {
            std::unique_lock lock(gateMutex);
            handshakeStarted = true;
            gateChanged.notify_all();
            gateChanged.wait_for(lock, 5s, [&] { return handshakeReleased; });
        }
        return baseClient.openConnection(options, error);
    });
    TemporaryDir destination;
    const quint64 taskId = manager.enqueueDownload(
        QStringLiteral("/remote/late"), destination.filePath("late"),
        testBatchOptions());
    {
        std::unique_lock lock(gateMutex);
        test.check(
            gateChanged.wait_for(lock, 5s, [&] { return handshakeStarted; }),
            "the worker should start connecting");
    }

    // clearSession() waits for the connecting worker, so it runs aside.
    std::thread clearing([&manager] { manager.clearSession(); });
    test.check(waitForStatus(manager, taskId,
                             TransferTask::Status::WaitingForConnection),
               "clearing should not wait for a handshake to update tasks");
    {
        std::lock_guard lock(gateMutex);
        handshakeReleased = true;
    }
    gateChanged.notify_all();
    clearing.join();

    test.check(probe->connections.load() == 1 && probe->disconnects.load() >= 1,
               "a connection opened for a cleared session should be closed");
    test.check(probe->gets.load() == 0,
               "a cleared session must not transfer on a late connection");
    const auto task = manager.taskSnapshot(taskId);
    test.check(task &&
                   task->status == TransferTask::Status::WaitingForConnection,
               "the task should keep waiting for a new session");
}

class FinalTransportFailureClient final : public DownloadMockClient {
    public:
    explicit FinalTransportFailureClient(std::shared_ptr<LifecycleProbe> probe)
        : probe_(std::move(probe)) {}

    void disconnect() override {
        probe_->disconnects.fetch_add(1);
        MockSftpClient::disconnect();
    }

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()>, bool) override {
        const int call = probe_->gets.fetch_add(1) + 1;
        if (call == 1) {
            err = "Connection closed";
            setLastOperationError(openscp::RemoteErrorKind::Connection, err, 0,
                                  false);
            return false;
        }
        clearLastOperationError();
        if (progress)
            progress(1, 1);
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        probe_->connections.fetch_add(1);
        return makeConnectedWorker<FinalTransportFailureClient>(options, err,
                                                                probe_);
    }

    private:
    std::shared_ptr<LifecycleProbe> probe_;
};

OPENSCP_TEST(testFinalTransportErrorInvalidatesConnection, test) {
    auto probe = std::make_shared<LifecycleProbe>();
    FinalTransportFailureClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    auto batch = testBatchOptions();

    const quint64 failedId = manager.enqueueDownload(
        QStringLiteral("/remote/transport-failure"),
        destination.filePath("transport-failure"), batch);
    test.check(waitUntil([&] {
                   const auto task = manager.taskSnapshot(failedId);
                   return task && task->status == TransferTask::Status::Error &&
                          probe->disconnects.load() >= 1;
               }),
               "a final transport failure should invalidate its connection");
    const quint64 nextId = manager.enqueueDownload(
        QStringLiteral("/remote/transport-recovery"),
        destination.filePath("transport-recovery"), batch);
    test.check(waitForStatus(manager, nextId, TransferTask::Status::Done),
               "a later task should recover from a final transport failure");
    test.check(probe->connections.load() == 2,
               "recovery after a transport failure should reconnect");
}

OPENSCP_TEST(testPersistentTaskDependencies, test) {
    auto probe = std::make_shared<ConcurrencyProbe>();
    ConcurrentMockClient baseClient(probe);
    const auto options = testOptions();

    TransferManager manager;
    manager.setMaxConcurrent(4);
    configureManager(manager, baseClient, options);
    TemporaryDir destination;

    auto batch = testBatchOptions();
    const quint64 first = manager.enqueueDownload(
        QStringLiteral("/remote/ordered-a"),
        destination.filePath(QStringLiteral("ordered-a")), batch);
    batch.dependsOnTaskId = first;
    manager.enqueueDownload(QStringLiteral("/remote/ordered-b"),
                            destination.filePath(QStringLiteral("ordered-b")),
                            batch);

    test.check(waitUntil([&] {
                   const auto tasks = manager.tasksSnapshot();
                   return tasks.size() == 2 &&
                          tasks[0].status == TransferTask::Status::Done &&
                          tasks[1].status == TransferTask::Status::Done;
               }),
               "dependent tasks should run after their prerequisite");
    test.check(probe->maximum.load() == 1,
               "a persisted dependency should prevent concurrent execution");
}

OPENSCP_TEST(testDestinationReservation, test) {
    auto probe = std::make_shared<ConcurrencyProbe>();
    ConcurrentMockClient baseClient(probe);
    const auto options = testOptions();
    TransferManager manager;
    manager.setMaxConcurrent(4);
    configureManager(manager, baseClient, options);

    TemporaryDir destination;
    const QString sameDestination = destination.filePath("same.dat");
    auto batch = testBatchOptions();
    QVector<QPair<QString, QString>> downloads{
        {QStringLiteral("/remote/a.dat"), sameDestination},
        {QStringLiteral("/remote/b.dat"), sameDestination},
    };
    manager.enqueueDownloads(downloads, batch);
    test.check(waitUntil([&] {
                   return probe->transfers.load() == 2 &&
                          manager.tasksSnapshot()[1].status ==
                              TransferTask::Status::Done;
               }),
               "tasks sharing a destination should both finish");
    test.check(probe->maximum.load() == 1,
               "one destination must never belong to concurrent tasks");
}

OPENSCP_TEST(testWorkersSerializeOverlappingDownloadPaths, test) {
    auto probe = std::make_shared<ConcurrencyProbe>();
    ConcurrentMockClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(4);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir root;
    manager.enqueueDownloads(
        {{QStringLiteral("/remote/a"), root.filePath("file")},
         {QStringLiteral("/remote/b"), root.filePath("file.part")}},
        testBatchOptions());
    test.check(waitUntil([&] {
                   const auto tasks = manager.tasksSnapshot();
                   return tasks.size() == 2 &&
                          std::all_of(tasks.cbegin(), tasks.cend(),
                                      [](const auto &task) {
                                          return task.status ==
                                                 TransferTask::Status::Done;
                                      });
               }),
               "downloads with overlapping publication paths should complete");
    test.check(probe->maximum.load() == 1,
               "workers must serialize final-to-partial collisions");
}

OPENSCP_TEST(testDownloadReservesPublicationPaths, test) {
    TemporaryDir root;
    TransferManager manager;
    TransferTask first;
    first.taskId = 1;
    first.type = TransferTask::Type::Download;
    first.dst = root.filePath("file");
    TransferTask second = first;
    second.taskId = 2;
    second.dst += QStringLiteral(".part");
    test.check(TransferManagerTestAccess::reserve(manager, first),
               "the first download should reserve its publication paths");
    test.check(!TransferManagerTestAccess::reserve(manager, second),
               "a destination must not overlap an active download's partial");

    TransferTask independent = first;
    independent.taskId = 3;
    independent.dst = root.filePath("independent");
    test.check(TransferManagerTestAccess::reserve(manager, independent),
               "unrelated downloads should still reserve concurrently");
    TransferManagerTestAccess::release(manager, independent.taskId);

    auto publish = [&](const TransferTask &task, const std::string &contents) {
        const std::string destination = task.dst.toStdString();
        const std::string partial = destination + ".part";
        std::string error;
        openscp::UniqueFile file(openscp::localfiles::openRegularFileForWrite(
            partial, openscp::localfiles::WriteMode::Truncate, error));
        if (!file)
            return false;
        if (std::fwrite(contents.data(), 1, contents.size(), file.get()) !=
                contents.size() ||
            !openscp::localfiles::flushAndSync(file.get(), error))
            return false;
        file.reset();
        return openscp::localfiles::atomicReplace(partial, destination, error);
    };
    test.check(publish(first, "first download"),
               "the first download should publish through the real helpers");
    TransferManagerTestAccess::release(manager, first.taskId);
    test.check(TransferManagerTestAccess::reserve(manager, second),
               "the conflicting download should become runnable after release");
    test.check(!TransferManagerTestAccess::reserve(manager, first),
               "partial overlap must also be excluded in the opposite order");
    test.check(publish(second, "second download"),
               "the second download should publish its own contents");
    TransferManagerTestAccess::release(manager, second.taskId);
    QFile firstFile(first.dst);
    QFile secondFile(second.dst);
    test.check(firstFile.open(QIODevice::ReadOnly) &&
                   firstFile.readAll() == "first download" &&
                   secondFile.open(QIODevice::ReadOnly) &&
                   secondFile.readAll() == "second download",
               "successful publications must retain their respective contents");
    test.check(TransferManagerTestAccess::reserve(manager, first),
               "all publication reservations should be released together");
    TransferManagerTestAccess::release(manager, first.taskId);
}

OPENSCP_TEST(testLocalReservationsExcludeCaseAndUnicodeAliases, test) {
    TemporaryDir root;
    TransferManager manager;
    TransferTask first;
    first.taskId = 1;
    first.type = TransferTask::Type::Download;
    first.dst = root.filePath(QString::fromUtf8("caf\xc3\xa9"));
    test.check(TransferManagerTestAccess::reserve(manager, first),
               "the local destination should be reserved");
    TransferTask alias = first;
    alias.taskId = 2;
    alias.dst = root.filePath(QString::fromUtf8("CAFE\xcc\x81"));
    test.check(!TransferManagerTestAccess::reserve(manager, alias),
               "case and normalization aliases must share a local reservation");
    alias.dst += QStringLiteral(".PART");
    test.check(!TransferManagerTestAccess::reserve(manager, alias),
               "partial paths must use the same local alias normalization");
    alias.type = TransferTask::Type::Upload;
    alias.src = alias.dst;
    alias.dst = QStringLiteral("/remote/other");
    test.check(!TransferManagerTestAccess::reserve(manager, alias),
               "uploads must not read an active download's temporary file");
    alias.type = TransferTask::Type::DeleteLocalFile;
    alias.dst = alias.src;
    test.check(!TransferManagerTestAccess::reserve(manager, alias),
               "local deletion must not remove an active download's temporary");
    TransferManagerTestAccess::release(manager, first.taskId);
}

OPENSCP_TEST(testUploadReservationsIncludePartialAndKeepRemoteCase, test) {
    TemporaryDir root;
    TransferManager manager;
    TransferTask first;
    first.taskId = 1;
    first.type = TransferTask::Type::Upload;
    first.src = root.filePath("source");
    first.dst = QStringLiteral("/remote/file");
    first.partialSuffix = QStringLiteral(".part");
    TransferTask second = first;
    second.taskId = 2;
    second.dst += QStringLiteral(".part");
    test.check(TransferManagerTestAccess::reserve(manager, first) &&
                   !TransferManagerTestAccess::reserve(manager, second),
               "remote uploads must also reserve their partial destination");
    second.dst = QStringLiteral("/remote/FILE");
    test.check(TransferManagerTestAccess::reserve(manager, second),
               "remote reservations must preserve case-sensitive semantics");
    TransferManagerTestAccess::release(manager, first.taskId);
    TransferManagerTestAccess::release(manager, second.taskId);
}

OPENSCP_TEST(testRenameSkipsReservedPartialDestination, test) {
    TemporaryDir root;
    TransferManager manager;
    TransferTask task;
    task.taskId = 1;
    task.type = TransferTask::Type::Download;
    task.dst = root.filePath("file.dat");
    TransferTask blocker = task;
    blocker.taskId = 2;
    blocker.dst = root.filePath("file (1).dat.part");
    test.check(
        TransferManagerTestAccess::reserve(manager, task) &&
            TransferManagerTestAccess::reserve(manager, blocker),
        "original destination and conflicting rename should be reserved");
    std::string error;
    test.check(TransferManagerTestAccess::rename(manager, task, error) &&
                   task.dst == root.filePath("file (2).dat"),
               "rename must skip candidates whose temporary path is reserved");
    TransferTask probe = task;
    probe.taskId = 3;
    probe.dst += QStringLiteral(".part");
    test.check(!TransferManagerTestAccess::reserve(manager, probe),
               "rename must reserve the new temporary path");
    TransferManagerTestAccess::release(manager, task.taskId);
    TransferManagerTestAccess::release(manager, blocker.taskId);
}

struct RetryProbe {
    std::atomic<int> attempts{0};
};

class RetryMockClient final : public DownloadMockClient {
    public:
    explicit RetryMockClient(std::shared_ptr<RetryProbe> probe)
        : probe_(std::move(probe)) {}

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()>, bool) override {
        const int attempt = probe_->attempts.fetch_add(1) + 1;
        if (attempt < 3) {
            err = "Connection reset; Retry-After: 0";
            setLastOperationError(openscp::RemoteErrorKind::Connection, err, 0,
                                  true, false, 0);
            return false;
        }
        clearLastOperationError();
        if (progress)
            progress(8, 8);
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<RetryMockClient>(options, err, probe_);
    }

    private:
    std::shared_ptr<RetryProbe> probe_;
};

OPENSCP_TEST(testTransientRetries, test) {
    auto probe = std::make_shared<RetryProbe>();
    RetryMockClient baseClient(probe);
    const auto options = testOptions();
    TransferManager manager;
    configureManager(manager, baseClient, options);
    TemporaryDir destination;

    auto batch = testBatchOptions();
    manager.enqueueDownload(QStringLiteral("/remote/retry.dat"),
                            destination.filePath("retry.dat"), batch);

    test.check(waitForStatus(manager, 1, TransferTask::Status::Done),
               "transient failures should retry to completion");
    const auto task = manager.taskSnapshot(1);
    test.check(probe->attempts.load() == 3 && task && task->attempts == 3,
               "retry attempts should include the initial transfer");
}

struct FailureScenario {
    std::string name;
    std::string remotePath;
    openscp::RemoteErrorKind errorKind = openscp::RemoteErrorKind::Unknown;
    std::string message;
    bool hasStructuredError = true;
    bool transient = false;
    bool commitUncertain = false;
    TransferTask::Status expectedStatus = TransferTask::Status::Error;
    int expectedAutomaticAttempts = 1;
    bool rejectManualRetry = false;
};

class FailureDownloadState final {
    public:
    explicit FailureDownloadState(std::vector<FailureScenario> scenarios)
        : scenarios_(std::move(scenarios)) {}

    const FailureScenario *scenarioFor(const std::string &remotePath) const {
        const auto found =
            std::find_if(scenarios_.cbegin(), scenarios_.cend(),
                         [&](const FailureScenario &scenario) {
                             return scenario.remotePath == remotePath;
                         });
        return found == scenarios_.cend() ? nullptr : &*found;
    }

    void recordAttempt(const std::string &remotePath) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++attempts_[remotePath];
    }

    int attemptsFor(const std::string &remotePath) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = attempts_.find(remotePath);
        return found == attempts_.end() ? 0 : found->second;
    }

    const std::vector<FailureScenario> &scenarios() const { return scenarios_; }

    private:
    const std::vector<FailureScenario> scenarios_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, int> attempts_;
};

class FailureDownloadClient final : public DownloadMockClient {
    public:
    explicit FailureDownloadClient(std::shared_ptr<FailureDownloadState> state)
        : state_(std::move(state)) {}

    bool get(const std::string &remote, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)>,
             std::function<bool()>, bool) override {
        const FailureScenario *scenario = state_->scenarioFor(remote);
        if (!scenario) {
            err = "Unexpected failure scenario: " + remote;
            setLastOperationError(openscp::RemoteErrorKind::InvalidRequest,
                                  err);
            return false;
        }
        state_->recordAttempt(remote);
        err = scenario->message;
        if (scenario->hasStructuredError) {
            setLastOperationError(scenario->errorKind, err, 0,
                                  scenario->transient,
                                  scenario->commitUncertain);
        } else {
            clearLastOperationError();
        }
        return false;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<FailureDownloadClient>(options, err, state_);
    }

    private:
    std::shared_ptr<FailureDownloadState> state_;
};

std::shared_ptr<FailureDownloadState>
authenticationFailureState(std::string remotePath) {
    return std::make_shared<FailureDownloadState>(std::vector<FailureScenario>{
        {.name = "authentication",
         .remotePath = std::move(remotePath),
         .errorKind = openscp::RemoteErrorKind::Authentication,
         .message = "Authentication failed",
         .transient = true}});
}

struct MovePhaseProbe {
    std::atomic_bool sourceGone{false};
    std::atomic<int> downloads{0};
    std::atomic<int> sourceDeletes{0};
    std::atomic<int> sourceChecks{0};
    std::atomic<std::uint64_t> sourceSize{8};
    std::atomic<std::uint64_t> sourceTime{1'700'000'000};
};

class MovePhaseMockClient final : public DownloadMockClient {
    public:
    explicit MovePhaseMockClient(std::shared_ptr<MovePhaseProbe> probe)
        : probe_(std::move(probe)) {}

    bool stat(const std::string &, openscp::FileInfo &info,
              std::string &err) override {
        probe_->sourceChecks.fetch_add(1);
        clearLastOperationError();
        err.clear();
        if (probe_->sourceGone.load())
            return false; // As SFTP answers, without an error.
        info.size = probe_->sourceSize;
        info.has_size = true;
        info.mtime = probe_->sourceTime;
        return true;
    }

    bool get(const std::string &, const std::string &local, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()>, bool) override {
        probe_->downloads.fetch_add(1);
        std::ofstream(local) << "8 bytes.";
        clearLastOperationError();
        if (progress)
            progress(8, 8);
        err.clear();
        return true;
    }

    bool removeFile(const std::string &, std::string &err) override {
        const int attempt = probe_->sourceDeletes.fetch_add(1) + 1;
        if (probe_->sourceGone.load()) {
            err = "The remote path does not exist.";
            setLastOperationError(openscp::RemoteErrorKind::NotFound, err);
            return false;
        }
        if (attempt == 1) {
            err = "Temporary source cleanup failure";
            setLastOperationError(openscp::RemoteErrorKind::RemoteIo, err, 0,
                                  true, false);
            return false;
        }
        clearLastOperationError();
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<MovePhaseMockClient>(options, err, probe_);
    }

    private:
    std::shared_ptr<MovePhaseProbe> probe_;
};

OPENSCP_TEST(testMoveDeleteSourcePhasePersistsWithoutRetransfer, test) {
    TemporaryDir root;
    const QString queuePath = root.filePath("transfer-queue-v1.json");
    auto probe = std::make_shared<MovePhaseProbe>();
    {
        MovePhaseMockClient baseClient(probe);
        TransferManager manager;
        test.check(manager.enablePersistence(queuePath),
                   "move-phase persistence fixture should initialize");
        manager.setMaxConcurrent(1);
        configureManager(manager, baseClient, testOptions());
        auto batch = testBatchOptions();
        batch.operation = TransferOperation::Move;
        manager.enqueueDownload(QStringLiteral("/remote/move-source"),
                                root.filePath("move-destination"), batch);
        test.check(waitUntil([&] {
                       const auto task = manager.taskSnapshot(1);
                       return task &&
                              task->status == TransferTask::Status::Warning;
                   }),
                   "a failed move cleanup should become a warning");
        const auto pending = manager.taskSnapshot(1);
        test.check(pending && pending->phase == TransferPhase::DeleteSource &&
                       probe->downloads.load() == 1 &&
                       probe->sourceDeletes.load() == 1,
                   "move cleanup failure should persist after the copy phase");
        test.check(pending &&
                       pending->error ==
                           QStringLiteral(
                               "The download is done, but the original could "
                               "not be deleted from the server.\nTemporary "
                               "source cleanup failure"),
                   "the warning should say what was done and what was not");
        manager.persistNow();
    }

    MovePhaseMockClient baseClient(probe);
    TransferManager restored;
    test.check(restored.enablePersistence(queuePath),
               "pending move cleanup should restore");
    const auto pending = restored.taskSnapshot(1);
    test.check(pending && pending->status == TransferTask::Status::Paused &&
                   pending->phase == TransferPhase::DeleteSource,
               "restored move should remain paused in DeleteSource");
    restored.setMaxConcurrent(1);
    configureManager(restored, baseClient, testOptions());
    const auto cleanUpEndsWith = [&](TransferTask::Status status) {
        const int checks = probe->sourceChecks.load();
        return waitUntil([&] {
            // Refused until the worker of the last run lets go of the task.
            if (probe->sourceChecks.load() == checks) {
                restored.resumeTask(1);
                restored.retryTask(1);
                return false;
            }
            const auto task = restored.taskSnapshot(1);
            return task && task->status == status;
        });
    };
    // Someone may have put another file in its place since the download.
    probe->sourceSize = 9;
    test.check(cleanUpEndsWith(TransferTask::Status::Warning) &&
                   probe->sourceDeletes.load() == 1,
               "a source of another size should not be deleted");
    probe->sourceSize = 8;
    probe->sourceTime += 60;
    test.check(cleanUpEndsWith(TransferTask::Status::Warning) &&
                   probe->sourceDeletes.load() == 1,
               "a source changed since the download should not be deleted");
    probe->sourceTime -= 60;
    test.check(cleanUpEndsWith(TransferTask::Status::Done),
               "retrying a restored move should complete source cleanup");
    test.check(probe->downloads.load() == 1 && probe->sourceDeletes.load() == 2,
               "DeleteSource retry must not repeat the completed transfer");
}

OPENSCP_TEST(testRetriedMoveEndsWhenItsSourceIsGone, test) {
    TemporaryDir root;
    auto probe = std::make_shared<MovePhaseProbe>();
    MovePhaseMockClient baseClient(probe);
    TransferManager manager;
    configureManager(manager, baseClient, testOptions());
    auto batch = testBatchOptions();
    batch.operation = TransferOperation::Move;
    const quint64 id =
        manager.enqueueDownload(QStringLiteral("/remote/move-source"),
                                root.filePath("move-destination"), batch);
    test.check(waitForStatus(manager, id, TransferTask::Status::Warning),
               "a failed move cleanup should become a warning");
    probe->sourceGone.store(true);
    test.check(waitUntil([&] {
                   // Refused until its worker lets go of the task.
                   manager.retryTask(id);
                   const auto task = manager.taskSnapshot(id);
                   return task && task->status == TransferTask::Status::Done;
               }),
               "a move whose source someone else deleted should end");
}

QVector<TransferTask> localMoveCleanupTasks(int size, const QString &root,
                                            bool sharedSource) {
    QVector<TransferTask> tasks;
    tasks.reserve(size);
    for (int index = 0; index < size; ++index) {
        TransferTask task;
        task.taskId = quint64(index) + 1;
        task.batchId = 1;
        task.type = TransferTask::Type::Upload;
        task.operation = TransferOperation::Move;
        task.postAction = TransferPostAction::DeleteSource;
        task.phase = sharedSource && index > 0 ? TransferPhase::Transfer
                                               : TransferPhase::DeleteSource;
        task.dependsOnTaskId = sharedSource ? quint64(index) : 0;
        task.src =
            root + (sharedSource ? QStringLiteral("/shared")
                                 : QStringLiteral("/source-%1").arg(index));
        task.dst = QStringLiteral("/remote/move-%1").arg(index);
        task.status = TransferTask::Status::Paused;
        task.queuedAtMs = 1;
        tasks.push_back(std::move(task));
    }
    return tasks;
}

OPENSCP_TEST(testLocalMoveCleanupScalingBenchmark, test) {
    if (!qEnvironmentVariableIsSet("OPENSCP_BENCH_TRANSFERS"))
        return;
    TemporaryDir directory;
    for (bool sharedSource : {false, true}) {
        for (int size : {2000, 4000, 8000}) {
            const auto tasks =
                localMoveCleanupTasks(size, directory.path(), sharedSource);
            TransferManager manager;
            TransferManagerTestAccess::appendTasks(manager, tasks);
            int blocked = 0;
            const int checks = sharedSource ? 1 : size;
            const auto start = std::chrono::steady_clock::now();
            for (int index = 0; index < checks; ++index) {
                blocked += TransferManagerTestAccess::hasLocalSourceUser(
                    manager, tasks[index]);
            }
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - start);
            std::cout << "BENCH move_cleanup_"
                      << (sharedSource ? "dependent_chain_"
                                       : "distinct_sources_")
                      << size << "_checks=" << checks
                      << "_us=" << elapsed.count() << '\n';
            test.check(
                blocked == 0,
                "independent cleanups and move dependents must not block");
        }
    }
}

OPENSCP_TEST(testLocalMoveCleanupRecognizesPathsAndTaskStates, test) {
    TemporaryDir directory;
    const QString source = directory.filePath(QString::fromUtf8("caf\xc3\xa9"));
    const auto move = localMoveCleanupTasks(1, directory.path(), false).front();
    for (const auto type :
         {TransferTask::Type::Upload, TransferTask::Type::Download,
          TransferTask::Type::CreateLocalDirectory,
          TransferTask::Type::DeleteLocalFile,
          TransferTask::Type::DeleteLocalDirectory}) {
        TransferManager manager;
        TransferTask cleanup = move;
        cleanup.src = type == TransferTask::Type::Download
                          ? source + QStringLiteral(".part")
                          : source;
        TransferTask user = cleanup;
        user.taskId = 2;
        user.type = type;
        user.phase = TransferPhase::Transfer;
        user.src = directory.filePath(QString::fromUtf8("CAFE\xcc\x81"));
        user.dst = user.src;
        TransferManagerTestAccess::appendTasks(manager, {cleanup, user});
        const auto blocked = [&] {
            return TransferManagerTestAccess::hasLocalSourceUser(manager,
                                                                 cleanup);
        };
        test.check(blocked(),
                   "local aliases and download partials must block cleanup");
        TransferManagerTestAccess::setPhase(manager, 2,
                                            TransferPhase::DeleteSource);
        test.check(!blocked() &&
                       TransferManagerTestAccess::localPathUserBucketCount(
                           manager) == 0,
                   "cleanup phases must not retain source user memberships");
        TransferManagerTestAccess::setPhase(manager, 2,
                                            TransferPhase::Transfer);
        manager.cancelTask(2);
        test.check(!blocked(),
                   "inactive terminal users must not block cleanup");
        manager.retryTask(2);
        test.check(blocked(),
                   "retry must restore the source user's protection");
        TransferManagerTestAccess::markActive(manager, 2);
        manager.cancelTask(2);
        test.check(blocked(),
                   "a canceled user still active must protect the source");
        TransferManagerTestAccess::finishActive(manager, 2);
        manager.removeTask(2);
        test.check(!blocked(), "removing the final user must unblock cleanup");
    }
}

OPENSCP_TEST(testLocalMoveCleanupPreservesDependencyExceptions, test) {
    TemporaryDir directory;
    auto tasks = localMoveCleanupTasks(6, directory.path(), true);
    // The last candidate shares ancestors with the preceding candidates.
    tasks[5].dependsOnTaskId = 3;
    TransferManager manager;
    TransferManagerTestAccess::appendTasks(manager, tasks);
    test.check(
        !TransferManagerTestAccess::hasLocalSourceUser(manager, tasks[0]),
        "direct and transitive move dependents must not deadlock cleanup");

    auto waiter = tasks[1];
    waiter.taskId = 7;
    waiter.dependsOnTaskId = 0;
    waiter.waitsForBatch = true;
    TransferManagerTestAccess::appendTasks(manager, {waiter});
    test.check(
        !TransferManagerTestAccess::hasLocalSourceUser(manager, tasks[0]),
        "a waiter in the move's own batch must not block its cleanup");
    waiter.taskId = 8;
    waiter.batchId = 2;
    TransferManagerTestAccess::appendTasks(manager, {waiter});
    test.check(TransferManagerTestAccess::hasLocalSourceUser(manager, tasks[0]),
               "a waiter in another batch still needs protection");
    manager.removeTask(8);
    auto cycleA = tasks[1];
    auto cycleB = tasks[2];
    cycleA.taskId = 9;
    cycleB.taskId = 10;
    cycleA.dependsOnTaskId = 10;
    cycleB.dependsOnTaskId = 9;
    TransferManagerTestAccess::appendTasks(manager, {cycleA, cycleB});
    test.check(
        TransferManagerTestAccess::hasLocalSourceUser(manager, tasks[0]),
        "an unrelated dependency cycle must terminate and block cleanup");
}

OPENSCP_TEST(testRenamedNamesKeepTheirExtensionAndText, test) {
    struct Case {
        const char *name;
        const char *renamed;
    };
    const Case cases[] = {
        {"a.tar.gz", "a.tar (1).gz"},
        {".bashrc", ".bashrc (1)"},
        {"a%1b.txt", "a%1b (1).txt"},
    };
    TemporaryDir directory;
    TransferManager manager;
    auto remote = std::make_shared<openscp::MockSftpClient>();
    std::string connectError;
    test.check(remote->connect(testOptions(), connectError),
               "the rename test should connect its mock client");
    for (const Case &entry : cases) {
        const QString name = QString::fromUtf8(entry.name);
        const QString renamed = QString::fromUtf8(entry.renamed);
        const quint64 downloadId = manager.enqueueDownload(
            QStringLiteral("/remote/") + name, directory.filePath(name));
        auto download = *manager.taskSnapshot(downloadId);
        std::string error;
        test.check(
            TransferManagerTestAccess::reserve(manager, download) &&
                TransferManagerTestAccess::rename(manager, download, error) &&
                download.dst == directory.filePath(renamed),
            "a renamed download should be " + renamed.toStdString() + ", not " +
                download.dst.toStdString());
        TransferManagerTestAccess::release(manager, downloadId);
        manager.removeTask(downloadId);

        const quint64 uploadId = manager.enqueueUpload(
            directory.filePath(name), QStringLiteral("/remote/") + name);
        auto upload = *manager.taskSnapshot(uploadId);
        test.check(TransferManagerTestAccess::reserve(manager, upload) &&
                       TransferManagerTestAccess::rename(manager, upload, error,
                                                         remote) &&
                       upload.dst == QStringLiteral("/remote/") + renamed,
                   "a renamed upload should be " + renamed.toStdString() +
                       ", not " + upload.dst.toStdString());
        TransferManagerTestAccess::release(manager, uploadId);
        manager.removeTask(uploadId);
    }
}

OPENSCP_TEST(testLocalMoveCleanupIndexTracksRenamedDestinations, test) {
    TemporaryDir directory;
    TransferManager manager;
    const QString original = directory.filePath("file.dat");
    const quint64 id =
        manager.enqueueDownload(QStringLiteral("/remote/file"), original);
    auto download = *manager.taskSnapshot(id);
    TransferTask move =
        localMoveCleanupTasks(1, directory.path(), false).front();
    move.taskId = 100;
    const auto blocked = [&](const QString &source) {
        move.src = source;
        return TransferManagerTestAccess::hasLocalSourceUser(manager, move);
    };
    test.check(blocked(original) && blocked(original + QStringLiteral(".part")),
               "a download must index both original publication paths");
    std::string error;
    test.check(TransferManagerTestAccess::reserve(manager, download) &&
                   TransferManagerTestAccess::rename(manager, download, error),
               "tracked download should reserve a renamed destination");
    test.check(download.dst == directory.filePath("file (1).dat") &&
                   !blocked(original) &&
                   !blocked(original + QStringLiteral(".part")) &&
                   blocked(download.dst) &&
                   blocked(download.dst + QStringLiteral(".part")),
               "renaming must move both memberships without leaving old users");
    TransferManagerTestAccess::release(manager, id);
    manager.removeTask(id);
    test.check(
        !blocked(download.dst) &&
            TransferManagerTestAccess::localPathUserBucketCount(manager) == 0,
        "removing a renamed download must release its index entries");
}

OPENSCP_TEST(testLocalMoveCleanupIndexRestoresAndPrunes, test) {
    TemporaryDir directory;
    const QString path = directory.filePath("move-users.json");
    auto tasks = localMoveCleanupTasks(2, directory.path(), true);
    tasks[1].dependsOnTaskId = 0;
    test.check(TransferQueuePersistence::save(path, tasks).succeeded,
               "pending cleanup and source reader should save");
    TransferManager manager;
    test.check(
        manager.enablePersistence(path) &&
            TransferManagerTestAccess::hasLocalSourceUser(manager, tasks[0]),
        "restoring must rebuild the source user index");
    manager.removeTask(2);
    test.check(
        !TransferManagerTestAccess::hasLocalSourceUser(manager, tasks[0]),
        "removing the restored reader must unblock cleanup");
    manager.removeTask(1);
    test.check(TransferManagerTestAccess::localPathUserBucketCount(manager) ==
                   0,
               "removing restored tasks must release all path buckets");

    // Every canceled transfer owns a different indexed source path.
    auto history = localMoveCleanupTasks(5502, directory.path(), false);
    for (auto &task : history)
        task.phase = TransferPhase::Transfer;
    TransferManagerTestAccess::appendTasks(manager, std::move(history));
    manager.cancelAll();
    // A cancel keeps what it just canceled until the next prune.
    TransferManagerTestAccess::pruneHistory(manager);
    test.check(manager.tasksSnapshot().size() == 5000 &&
                   TransferManagerTestAccess::localPathUserBucketCount(
                       manager) == 5000,
               "history pruning must remove the pruned tasks' memberships");
    manager.clearFailedCanceled();
    test.check(
        manager.tasksSnapshot().isEmpty() &&
            TransferManagerTestAccess::localPathUserBucketCount(manager) == 0,
        "clearing terminal history must release all local path buckets");
}

OPENSCP_TEST(testLocalMoveCleanupExcludesRemotePathsAndFollowsAncestors, test) {
    TemporaryDir directory;
    auto tasks = localMoveCleanupTasks(1, directory.path(), false);
    TransferTask remote = tasks[0];
    remote.taskId = 2;
    remote.type = TransferTask::Type::CreateRemoteDirectory;
    remote.phase = TransferPhase::Transfer;
    remote.dst = tasks[0].src;
    remote.dependsOnTaskId = 1;
    tasks.push_back(remote);
    TransferManager manager;
    TransferManagerTestAccess::appendTasks(manager, tasks);
    test.check(
        !TransferManagerTestAccess::hasLocalSourceUser(manager, tasks[0]),
        "remote destinations with identical text must not count locally");
    TransferManagerTestAccess::markDone(manager, 2);
    TransferTask reader = tasks[0];
    reader.taskId = 3;
    reader.phase = TransferPhase::Transfer;
    reader.dependsOnTaskId = 2;
    TransferManagerTestAccess::appendTasks(manager, {reader});
    test.check(
        !TransferManagerTestAccess::hasLocalSourceUser(manager, tasks[0]),
        "dependency exceptions must follow terminal and remote ancestors");
    reader.taskId = 4;
    reader.dependsOnTaskId = 99;
    TransferManagerTestAccess::appendTasks(manager, {reader});
    test.check(TransferManagerTestAccess::hasLocalSourceUser(manager, tasks[0]),
               "a missing prerequisite must not exempt an independent reader");
}

// Windows removes a move's source once it is unchanged and nothing else reads
// it. POSIX cannot remove a file only while it is unchanged, so a move there
// leaves its source to the user, with a warning.
#ifdef _WIN32
constexpr TransferTask::Status kCleanedMoveStatus = TransferTask::Status::Done;
constexpr bool kMovedSourceRemains = false;
#else
constexpr TransferTask::Status kCleanedMoveStatus =
    TransferTask::Status::Warning;
constexpr bool kMovedSourceRemains = true;
#endif

struct SourceUploadProbe {
    std::atomic_int uploads{0};
    std::mutex mutex;
    std::condition_variable changed;
    bool holdMove = false;
    bool moveEntered = false;
    bool releaseMove = false;
    bool holdCopy = false;
    bool copyEntered = false;
    bool releaseCopy = false;
    bool replaceMove = false;
    std::unordered_map<std::string, std::string> uploaded;
};

class SourceUploadClient final : public openscp::MockSftpClient {
    public:
    explicit SourceUploadClient(std::shared_ptr<SourceUploadProbe> probe)
        : probe_(std::move(probe)) {}

    bool put(const std::string &local, const std::string &remote,
             std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()>, bool) override {
        ++probe_->uploads;
        QFile input(QString::fromStdString(local));
        if (!input.open(QIODevice::ReadOnly)) {
            err = "Could not read local source";
            return false;
        }
        const QByteArray contents = input.readAll();
        input.close();
        {
            std::unique_lock<std::mutex> lock(probe_->mutex);
            probe_->uploaded[remote] = contents.toStdString();
            if (remote == "/home/demo/move") {
                probe_->moveEntered = true;
                probe_->changed.notify_all();
                if (probe_->holdMove &&
                    !probe_->changed.wait_for(
                        lock, 5s, [&] { return probe_->releaseMove; })) {
                    err = "Timed out waiting for the move fixture";
                    return false;
                }
            } else if (remote == "/home/demo/copy") {
                probe_->copyEntered = true;
                probe_->changed.notify_all();
                if (probe_->holdCopy &&
                    !probe_->changed.wait_for(
                        lock, 5s, [&] { return probe_->releaseCopy; })) {
                    err = "Timed out waiting for the copy fixture";
                    return false;
                }
            }
        }
        if (remote == "/home/demo/move" && probe_->replaceMove) {
            const QString source = QString::fromStdString(local);
            if (!QFile::rename(source, source + QStringLiteral(".original"))) {
                err = "Could not move original fixture file";
                return false;
            }
            QFile replacement(source);
            if (!replacement.open(QIODevice::WriteOnly) ||
                replacement.write("replacement") != 11) {
                err = "Could not write replacement fixture file";
                return false;
            }
        }
        if (progress)
            progress(static_cast<std::size_t>(contents.size()),
                     static_cast<std::size_t>(contents.size()));
        clearLastOperationError();
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<SourceUploadClient>(options, err, probe_);
    }

    private:
    std::shared_ptr<SourceUploadProbe> probe_;
};

OPENSCP_TEST(testMoveUploadPreservesReplacedLocalSource, test) {
    TemporaryDir root;
    const QString source = root.filePath("source.txt");
    QFile initial(source);
    test.check(initial.open(QIODevice::WriteOnly) &&
                   initial.write("original") == 8,
               "move fixture should create the original source");
    initial.close();

    auto probe = std::make_shared<SourceUploadProbe>();
    probe->replaceMove = true;
    SourceUploadClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    auto batch = testBatchOptions();
    batch.operation = TransferOperation::Move;
    const quint64 id =
        manager.enqueueUpload(source, QStringLiteral("/home/demo/move"), batch);
    test.check(waitForStatus(manager, id, TransferTask::Status::Warning),
               "a replaced source should produce a cleanup warning");
    QFile replacement(source);
    test.check(replacement.open(QIODevice::ReadOnly) &&
                   replacement.readAll() == "replacement",
               "move cleanup must preserve the replacement file");
}

OPENSCP_TEST(testMoveCleanupWithoutIdentityPreservesSource, test) {
    TemporaryDir root;
    const QString source = root.filePath("source.txt");
    QFile initial(source);
    test.check(initial.open(QIODevice::WriteOnly) &&
                   initial.write("source") == 6,
               "restored cleanup fixture should create the source");
    initial.close();

    TransferTask restored;
    restored.type = TransferTask::Type::Upload;
    restored.src = source;
    restored.phase = TransferPhase::DeleteSource;
    restored.postAction = TransferPostAction::DeleteSource;
    std::string error;
    test.check(
        !TransferExecutor::runPostAction(restored, nullptr, true, error) &&
            error.find("OpenSCP was closed") != std::string::npos &&
            QFileInfo::exists(source),
        "cleanup without a process-local identity must fail closed");
    test.check(
        QFile::remove(source) &&
            TransferExecutor::runPostAction(restored, nullptr, true, error) &&
            error.empty(),
        "restored cleanup should finish only after manual removal");
}

OPENSCP_TEST(testMoveCleanupWaitsForQueuedSourceReader, test) {
    TemporaryDir root;
    const QString source = root.filePath("source.txt");
    QFile initial(source);
    test.check(initial.open(QIODevice::WriteOnly) &&
                   initial.write("original") == 8,
               "shared-source fixture should create the source");
    initial.close();

    auto probe = std::make_shared<SourceUploadProbe>();
    probe->holdMove = true;
    SourceUploadClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    auto moveBatch = testBatchOptions();
    moveBatch.operation = TransferOperation::Move;
    const quint64 move = manager.enqueueUpload(
        source, QStringLiteral("/home/demo/move"), moveBatch);
    {
        std::unique_lock<std::mutex> lock(probe->mutex);
        test.check(probe->changed.wait_for(lock, 5s,
                                           [&] { return probe->moveEntered; }),
                   "move fixture should enter its upload");
    }
    const quint64 copy = manager.enqueueUpload(
        source, QStringLiteral("/home/demo/copy"), testBatchOptions());
    {
        std::lock_guard<std::mutex> lock(probe->mutex);
        probe->releaseMove = true;
    }
    probe->changed.notify_all();
    test.check(waitForStatus(manager, copy, TransferTask::Status::Done) &&
                   waitForStatus(manager, move, kCleanedMoveStatus),
               "copy should read the shared source before move cleanup");
    {
        std::lock_guard<std::mutex> lock(probe->mutex);
        test.check(probe->uploaded["/home/demo/copy"] == "original",
                   "queued copy should upload the original source bytes");
    }
    test.check(QFileInfo::exists(source) == kMovedSourceRemains,
               "move should finish its cleanup after the queued copy");
}

OPENSCP_TEST(testMoveCleanupWaitsForRunningSourceReader, test) {
    TemporaryDir root;
    const QString source = root.filePath("source.txt");
    QFile initial(source);
    test.check(initial.open(QIODevice::WriteOnly) &&
                   initial.write("original") == 8,
               "concurrent fixture should create the source");
    initial.close();

    auto probe = std::make_shared<SourceUploadProbe>();
    probe->holdCopy = true;
    SourceUploadClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(2);
    auto moveBatch = testBatchOptions();
    moveBatch.operation = TransferOperation::Move;
    const quint64 move = manager.enqueueUpload(
        source, QStringLiteral("/home/demo/move"), moveBatch);
    const quint64 copy = manager.enqueueUpload(
        source, QStringLiteral("/home/demo/copy"), testBatchOptions());
    configureManager(manager, baseClient, testOptions());
    {
        std::unique_lock<std::mutex> lock(probe->mutex);
        test.check(probe->changed.wait_for(lock, 5s,
                                           [&] { return probe->copyEntered; }),
                   "copy should be reading when move cleanup is considered");
    }
    test.check(waitUntil([&] {
                   const auto task = manager.taskSnapshot(move);
                   return task && task->phase == TransferPhase::DeleteSource;
               }) &&
                   QFileInfo::exists(source),
               "move must keep the source while another worker reads it");
    {
        std::lock_guard<std::mutex> lock(probe->mutex);
        probe->releaseCopy = true;
    }
    probe->changed.notify_all();
    test.check(waitForStatus(manager, copy, TransferTask::Status::Done) &&
                   waitForStatus(manager, move, kCleanedMoveStatus) &&
                   QFileInfo::exists(source) == kMovedSourceRemains,
               "move should finish its cleanup after the active copy");
}

OPENSCP_TEST(testMoveCleanupDoesNotWaitForItsDependentTask, test) {
    TemporaryDir root;
    const QString source = root.filePath("source.txt");
    QFile initial(source);
    test.check(initial.open(QIODevice::WriteOnly) &&
                   initial.write("original") == 8,
               "dependency fixture should create the source");
    initial.close();

    auto probe = std::make_shared<SourceUploadProbe>();
    SourceUploadClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    auto moveBatch = testBatchOptions();
    moveBatch.operation = TransferOperation::Move;
    const quint64 move = manager.enqueueUpload(
        source, QStringLiteral("/home/demo/move"), moveBatch);
    auto dependent = testBatchOptions();
    dependent.dependsOnTaskId = move;
    const quint64 copy = manager.enqueueUpload(
        source, QStringLiteral("/home/demo/copy"), dependent);
    configureManager(manager, baseClient, testOptions());

    test.check(waitForStatus(manager, move, kCleanedMoveStatus),
               "move cleanup must not wait for a task depending on that move");
#ifdef _WIN32
    // The dependent copy runs once the move has removed the source.
    test.check(waitForStatus(manager, copy, TransferTask::Status::Error) &&
                   !QFileInfo::exists(source),
               "dependent work should run after the move's cleanup");
#else
    test.check(waitForStatus(manager, copy, TransferTask::Status::Skipped) &&
                   QFileInfo::exists(source),
               "dependent work must wait for successful cleanup without "
               "deleting the source");
#endif
}

#ifdef _WIN32
OPENSCP_TEST(testMoveUploadManualCleanupDoesNotRetransfer, test) {
    TemporaryDir root;
    const QString source = root.filePath("source.txt");
    QFile initial(source);
    test.check(initial.open(QIODevice::WriteOnly) &&
                   initial.write("original") == 8,
               "manual cleanup fixture should create the local source");
    initial.close();
    // Another program holds the source open without sharing deletion, so
    // the move cannot remove it.
    const std::wstring nativeSource =
        QDir::toNativeSeparators(source).toStdWString();
    const HANDLE holder =
        ::CreateFileW(nativeSource.c_str(), GENERIC_READ, FILE_SHARE_READ,
                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    test.check(holder != INVALID_HANDLE_VALUE,
               "the fixture should hold the source open");
    auto probe = std::make_shared<SourceUploadProbe>();
    SourceUploadClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    auto batch = testBatchOptions();
    batch.operation = TransferOperation::Move;
    const quint64 move =
        manager.enqueueUpload(source, QStringLiteral("/home/demo/move"), batch);
    test.check(waitForStatus(manager, move, TransferTask::Status::Warning) &&
                   QFileInfo::exists(source),
               "a move should keep a source it cannot remove, with a warning");
    const auto pending = manager.taskSnapshot(move);
    test.check(pending && pending->phase == TransferPhase::DeleteSource &&
                   pending->error.contains(QStringLiteral("could not be "
                                                          "deleted")),
               "the warning should keep the copy result and explain itself");
    if (holder != INVALID_HANDLE_VALUE)
        ::CloseHandle(holder);
    manager.retryTask(move);
    test.check(waitForStatus(manager, move, TransferTask::Status::Done) &&
                   !QFileInfo::exists(source),
               "retry should finish the cleanup once the source is free");
    std::lock_guard lock(probe->mutex);
    test.check(
        probe->uploaded["/home/demo/move"] == "original" &&
            probe->uploads.load() == 1,
        "cleanup retry must preserve the upload without transferring again");
}
#else
OPENSCP_TEST(testMoveUploadManualCleanupDoesNotRetransfer, test) {
    TemporaryDir root;
    const QString source = root.filePath("source.txt");
    QFile initial(source);
    test.check(initial.open(QIODevice::WriteOnly) &&
                   initial.write("original") == 8,
               "manual cleanup fixture should create the local source");
    initial.close();
    auto probe = std::make_shared<SourceUploadProbe>();
    SourceUploadClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    auto batch = testBatchOptions();
    batch.operation = TransferOperation::Move;
    const quint64 move =
        manager.enqueueUpload(source, QStringLiteral("/home/demo/move"), batch);
    test.check(
        waitForStatus(manager, move, TransferTask::Status::Warning) &&
            QFileInfo::exists(source),
        "completed move uploads must retain existing local sources for review");
    const auto pending = manager.taskSnapshot(move);
    test.check(
        pending && pending->phase == TransferPhase::DeleteSource &&
            pending->error.contains(QStringLiteral("yourself")),
        "manual cleanup must retain the copy result and explain the warning");
    test.check(QFile::remove(source),
               "manual cleanup fixture should remove the reviewed source");
    manager.retryTask(move);
    test.check(waitForStatus(manager, move, TransferTask::Status::Done),
               "retry after manual removal should complete the existing "
               "cleanup phase");
    std::lock_guard lock(probe->mutex);
    test.check(
        probe->uploaded["/home/demo/move"] == "original" &&
            probe->uploads.load() == 1,
        "cleanup retry must preserve the upload without transferring again");
}
#endif

OPENSCP_TEST(testFailureScenariosDoNotRetry, test) {
    auto state =
        std::make_shared<FailureDownloadState>(std::vector<FailureScenario>{
            {.name = "unclassified",
             .remotePath = "/remote/unclassified.dat",
             .message = {},
             .hasStructuredError = false},
            {.name = "authentication",
             .remotePath = "/remote/auth.dat",
             .errorKind = openscp::RemoteErrorKind::Authentication,
             .message = "Authentication failed",
             .transient = true},
            {.name = "insufficient space",
             .remotePath = "/remote/full.dat",
             .errorKind = openscp::RemoteErrorKind::InsufficientSpace,
             .message = "Remote filesystem has insufficient space",
             .transient = true},
            {.name = "certificate",
             .remotePath = "/remote/certificate",
             .errorKind = openscp::RemoteErrorKind::Certificate,
             .message = "Certificate verification failed",
             .transient = true},
            {.name = "permission denied",
             .remotePath = "/remote/permission",
             .errorKind = openscp::RemoteErrorKind::PermissionDenied,
             .message = "Permission denied",
             .transient = true},
            {.name = "integrity",
             .remotePath = "/remote/integrity",
             .errorKind = openscp::RemoteErrorKind::Integrity,
             .message = "Checksum mismatch",
             .transient = true},
            {.name = "commit uncertain",
             .remotePath = "/remote/uncertain.dat",
             .errorKind = openscp::RemoteErrorKind::Connection,
             .message = "Connection lost after final server response",
             .transient = true,
             .commitUncertain = true,
             .expectedStatus = TransferTask::Status::Warning,
             .rejectManualRetry = true},
        });
    FailureDownloadClient baseClient(state);
    TransferManager manager;
    manager.setMaxConcurrent(static_cast<int>(state->scenarios().size()));
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    auto batch = testBatchOptions();
    QVector<QPair<QString, QString>> downloads;
    for (const FailureScenario &scenario : state->scenarios()) {
        downloads.push_back(
            {QString::fromStdString(scenario.remotePath),
             destination.filePath(QString::fromStdString(scenario.name))});
    }
    manager.enqueueDownloads(downloads, batch);

    test.check(
        waitUntil([&] {
            const auto tasks = manager.tasksSnapshot();
            if (tasks.size() != downloads.size())
                return false;
            for (qsizetype index = 0; index < tasks.size(); ++index) {
                if (tasks[index].status !=
                    state->scenarios()[static_cast<std::size_t>(index)]
                        .expectedStatus) {
                    return false;
                }
            }
            return true;
        }),
        "all failure scenarios should reach their expected final status");

    const auto tasks = manager.tasksSnapshot();
    for (std::size_t index = 0; index < state->scenarios().size() &&
                                index < static_cast<std::size_t>(tasks.size());
         ++index) {
        const FailureScenario &scenario = state->scenarios()[index];
        const TransferTask &task = tasks[static_cast<qsizetype>(index)];
        const std::string label = scenario.name + ": ";
        test.check(task.status == scenario.expectedStatus,
                   label + "final status should match");
        test.check(state->attemptsFor(scenario.remotePath) ==
                           scenario.expectedAutomaticAttempts &&
                       task.attempts == scenario.expectedAutomaticAttempts,
                   label + "automatic attempt count should match");
        test.check(task.commitUncertain == scenario.commitUncertain,
                   label + "commit-uncertain state should match");
        if (scenario.rejectManualRetry) {
            manager.retryTask(task.taskId);
            const auto afterRetry = manager.taskSnapshot(task.taskId);
            test.check(afterRetry &&
                           afterRetry->status == scenario.expectedStatus &&
                           afterRetry->attempts ==
                               scenario.expectedAutomaticAttempts &&
                           state->attemptsFor(scenario.remotePath) ==
                               scenario.expectedAutomaticAttempts,
                       label + "manual retry should be rejected");
        }
    }
}

OPENSCP_TEST(testFailedDependencySkipsFollowingWork, test) {
    auto state = authenticationFailureState("/remote/fails");
    FailureDownloadClient baseClient(state);
    const auto options = testOptions();
    TransferManager manager;
    configureManager(manager, baseClient, options);
    TemporaryDir destination;

    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    const quint64 first = manager.enqueueDownload(
        QStringLiteral("/remote/fails"), destination.filePath("fails"), batch);
    test.check(waitForStatus(manager, first, TransferTask::Status::Error),
               "the prerequisite should fail before late dependents arrive");
    batch.dependsOnTaskId = first;
    const quint64 second = manager.enqueueRemoteDelete(
        QStringLiteral("/must-not-delete"), false, batch);
    batch.dependsOnTaskId = second;
    manager.enqueueRemoteDelete(QStringLiteral("/must-not-delete-either"),
                                false, batch);

    test.check(
        waitUntil(
            [&] {
                const auto tasks = manager.tasksSnapshot();
                return tasks.size() == 3 &&
                       tasks[0].status == TransferTask::Status::Error &&
                       tasks[1].status == TransferTask::Status::Skipped &&
                       tasks[1].skippedByFailedDependency &&
                       tasks[2].status == TransferTask::Status::Skipped &&
                       tasks[2].skippedByFailedDependency;
            },
            10'000ms),
        "failed prerequisites should skip late dependency chains");
}

OPENSCP_TEST(testCancelingQueuedPrerequisiteSkipsDependents, test) {
    // Without a connection factory nothing runs, so every task stays queued.
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    const quint64 first =
        manager.enqueueRemoteDelete(QStringLiteral("/first"), false, batch);
    batch.dependsOnTaskId = first;
    const quint64 second =
        manager.enqueueRemoteDelete(QStringLiteral("/second"), false, batch);
    batch.dependsOnTaskId = second;
    const quint64 third =
        manager.enqueueRemoteDelete(QStringLiteral("/third"), false, batch);
    batch.dependsOnTaskId = 0;
    const quint64 unrelated =
        manager.enqueueRemoteDelete(QStringLiteral("/unrelated"), false, batch);

    manager.cancelTask(first);
    const auto skipped = [&](quint64 taskId) {
        const auto task = manager.taskSnapshot(taskId);
        return task && task->status == TransferTask::Status::Skipped &&
               task->skippedByFailedDependency;
    };
    test.check(skipped(second) && skipped(third),
               "canceling a queued prerequisite should skip its dependents");
    const auto other = manager.taskSnapshot(unrelated);
    test.check(other && other->status == TransferTask::Status::Queued,
               "canceling a task should leave independent work queued");
}

OPENSCP_TEST(testRetryingPrerequisiteBringsBackSkippedDependents, test) {
    // Without a connection factory nothing runs, so every task stays queued.
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    batch.batchId = manager.createBatch(batch);
    const quint64 first =
        manager.enqueueRemoteDelete(QStringLiteral("/first"), false, batch);
    const quint64 sibling =
        manager.enqueueRemoteDelete(QStringLiteral("/sibling"), false, batch);
    batch.dependsOnTaskId = first;
    const quint64 second =
        manager.enqueueRemoteDelete(QStringLiteral("/second"), false, batch);
    batch.dependsOnTaskId = second;
    const quint64 third =
        manager.enqueueRemoteDelete(QStringLiteral("/third"), false, batch);
    batch.dependsOnTaskId = 0;
    batch.waitForBatch = true;
    const quint64 waiter =
        manager.enqueueRemoteDelete(QStringLiteral("/waiter"), false, batch);
    manager.cancelTask(first);
    manager.cancelTask(sibling);

    const auto skipped = [&](quint64 taskId) {
        const auto task = manager.taskSnapshot(taskId);
        return task && skippedAfterFailure(*task);
    };
    const auto queued = [&](quint64 taskId) {
        const auto task = manager.taskSnapshot(taskId);
        return task && task->status == TransferTask::Status::Queued &&
               !task->skippedByFailedDependency &&
               task->phase == TransferPhase::Transfer;
    };
    test.check(skipped(second) && skipped(third) && skipped(waiter),
               "the dependents of failed tasks should be skipped");

    manager.clearCompleted();
    test.check(manager.taskSnapshot(second) && manager.taskSnapshot(waiter),
               "clearing completed tasks should keep skipped failures");

    manager.retryTask(third);
    test.check(skipped(third),
               "a skipped task should wait for its prerequisite's retry");
    manager.retryTask(first);
    test.check(queued(first) && queued(second) && queued(third),
               "retrying a prerequisite should bring back its dependents");
    test.check(skipped(waiter),
               "a batch waiter should stay skipped while its batch fails");

    manager.cancelTask(first);
    manager.retryFailed();
    test.check(queued(first) && queued(sibling) && queued(second) &&
                   queued(third) && queued(waiter),
               "retrying every failure should bring back all skipped work");
}

OPENSCP_TEST(testRetryingAFileBringsBackItsCanceledFolders, test) {
    // Without a connection factory nothing runs, so every task stays queued.
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    TemporaryDir root;
    using Type = TransferTask::Type;
    const auto batch = testBatchOptions();
    const QVector<quint64> ids = manager.enqueueTasks(
        {{Type::CreateLocalDirectory, {}, root.filePath("a"), batch, -1},
         {Type::CreateLocalDirectory, {}, root.filePath("a/b"), batch, 0},
         {Type::Download, QStringLiteral("/remote/a/b/retried"),
          root.filePath("a/b/retried"), batch, 1},
         {Type::Download, QStringLiteral("/remote/a/b/other"),
          root.filePath("a/b/other"), batch, 1},
         {Type::DeleteRemoteFile, {}, QStringLiteral("/first"), batch, -1},
         {Type::DeleteRemoteFile, {}, QStringLiteral("/second"), batch, 4}});
    const auto has = [&](int index, TransferTask::Status status) {
        const auto task = manager.taskSnapshot(ids[index]);
        return task && task->status == status;
    };
    manager.cancelAll();
    manager.retryTask(ids[2]);
    test.check(has(0, TransferTask::Status::Queued) &&
                   has(1, TransferTask::Status::Queued) &&
                   has(2, TransferTask::Status::Queued),
               "a retried file should bring back the folders it goes into");
    test.check(has(3, TransferTask::Status::Canceled),
               "the other files of the folder should stay canceled");
    manager.retryTask(ids[5]);
    test.check(has(4, TransferTask::Status::Canceled),
               "a retried deletion should not bring back another one");

    // Canceling the outer folder skips what depends on it.
    manager.cancelTask(ids[0]);
    test.check(has(1, TransferTask::Status::Skipped) &&
                   has(2, TransferTask::Status::Skipped),
               "what goes into a canceled folder should be skipped");
    manager.retryTask(ids[3]);
    test.check(has(0, TransferTask::Status::Queued) &&
                   has(1, TransferTask::Status::Queued) &&
                   has(3, TransferTask::Status::Queued),
               "a retried file should bring back a folder that was skipped");
}

// A server that lists the link "/old/www" as the folder it leads to.
struct ListedLinkServer {
    std::mutex mutex;
    std::vector<std::string> calls;
    bool linkStays = false;
    bool linkGone = false;
};

class ListedLinkClient final : public openscp::MockSftpClient {
    public:
    explicit ListedLinkClient(std::shared_ptr<ListedLinkServer> server)
        : server_(std::move(server)) {}

    bool removeLink(const std::string &path, std::string &err) override {
        std::lock_guard lock(server_->mutex);
        if (isBehindDeletedLink(path, err))
            return false;
        server_->calls.push_back("link:" + path);
        if (path != "/old/www")
            return false;
        if (server_->linkStays) {
            err = "Permission denied";
            setLastOperationError(openscp::RemoteErrorKind::PermissionDenied,
                                  err);
            return false;
        }
        server_->linkGone = true;
        return true;
    }

    bool removeFile(const std::string &path, std::string &err) override {
        return remove("file:", path, err);
    }

    bool removeDir(const std::string &path, std::string &err) override {
        return remove("folder:", path, err);
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<ListedLinkClient>(options, err, server_);
    }

    private:
    bool isBehindDeletedLink(const std::string &path, std::string &err) {
        err.clear();
        clearLastOperationError();
        if (!server_->linkGone || !path.starts_with("/old/www"))
            return false;
        err = "No such file";
        setLastOperationError(openscp::RemoteErrorKind::NotFound, err);
        return true;
    }

    bool remove(const std::string &kind, const std::string &path,
                std::string &err) {
        std::lock_guard lock(server_->mutex);
        if (isBehindDeletedLink(path, err))
            return false;
        server_->calls.push_back(kind + path);
        return true;
    }

    std::shared_ptr<ListedLinkServer> server_;
};

// A mirror would delete the files of a folder that is not in its plan, such as
// a site behind its "www".
OPENSCP_TEST(testAMirrorLeavesAloneWhatALinkListedAsAFolderHides, test) {
    using Type = TransferTask::Type;
    using Calls = std::vector<std::string>;
    const QString old = QStringLiteral("/old");
    for (const bool linkStays : {false, true}) {
        const auto server = std::make_shared<ListedLinkServer>();
        server->linkStays = linkStays;
        ListedLinkClient baseClient(server);
        TransferManager manager;
        configureManager(manager, baseClient, testOptions());
        const auto batch = testBatchOptions();
        const QVector<quint64> ids = manager.enqueueTasks(
            {{Type::DeleteRemoteFile, old,
              QStringLiteral("/old/www/index.html"), batch, -1},
             {Type::DeleteRemoteFile, old, QStringLiteral("/old/notes.txt"),
              batch, 0},
             {Type::DeleteRemoteDirectory, old, QStringLiteral("/old/www"),
              batch, 1},
             {Type::DeleteRemoteDirectory, old, old, batch, 2}});
        const auto status = linkStays ? TransferTask::Status::Skipped
                                      : TransferTask::Status::Done;
        test.check(waitForStatus(manager, ids.last(), status),
                   linkStays ? "nothing should go if the link has to stay"
                             : "the whole folder should go");
        std::lock_guard lock(server->mutex);
        Calls expected{"link:/old", "link:/old/www"};
        if (!linkStays)
            expected.insert(expected.end(),
                            {"file:/old/notes.txt", "folder:/old"});
        test.check(server->calls == expected,
                   "a link should go, or stay, without the files behind it");
    }
}

OPENSCP_TEST(testRetryingAFileInACycleOfFoldersEnds, test) {
    // Only a damaged queue file has folders that hold each other.
    TemporaryDir root;
    TransferManager manager;
    QVector<TransferTask> tasks;
    for (quint64 id = 1; id <= 3; ++id) {
        TransferTask task;
        task.taskId = id;
        task.batchId = 1;
        task.dependsOnTaskId = id == 1 ? 2 : id - 1;
        task.type = id == 3 ? TransferTask::Type::Download
                            : TransferTask::Type::CreateLocalDirectory;
        task.dst = root.filePath(QString::number(id));
        task.status = TransferTask::Status::Canceled;
        tasks.push_back(std::move(task));
    }
    TransferManagerTestAccess::restoreTasks(manager, std::move(tasks));
    manager.retryTask(3);
    const auto file = manager.taskSnapshot(3);
    test.check(file && file->status == TransferTask::Status::Queued,
               "retrying the file should end");
}

QVector<TransferTask> reverseDependencyChain(int size) {
    QVector<TransferTask> tasks;
    tasks.reserve(size);
    for (int id = size; id > 0; --id) {
        TransferTask task;
        task.taskId = quint64(id);
        task.batchId = 1;
        task.dependsOnTaskId = quint64(id - 1);
        task.type = TransferTask::Type::DeleteRemoteFile;
        task.dst = QStringLiteral("/reverse-chain/%1").arg(id);
        task.status = TransferTask::Status::Paused;
        task.queuedAtMs = 1;
        tasks.push_back(std::move(task));
    }
    return tasks;
}

OPENSCP_TEST(testAutoClearRunsWithoutTheQueueWindow, test) {
    TransferManager manager;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto finished = [now](quint64 id, TransferTask::Status status,
                                int minutesAgo, bool afterFailure = false) {
        TransferTask task;
        task.taskId = id;
        task.type = TransferTask::Type::DeleteRemoteFile;
        task.dst = QStringLiteral("/auto-clear/%1").arg(id);
        task.status = status;
        task.skippedByFailedDependency = afterFailure;
        task.queuedAtMs = 1;
        task.finishedAtMs = now - qint64(minutesAgo) * 60 * 1000;
        return task;
    };
    using Status = TransferTask::Status;
    TransferManagerTestAccess::appendTasks(
        manager,
        {finished(1, Status::Done, 30), finished(2, Status::Skipped, 30),
         finished(3, Status::Error, 30), finished(4, Status::Skipped, 30, true),
         finished(5, Status::Done, 1)});
    const auto remaining = [&manager] {
        QVector<quint64> ids;
        for (const TransferTask &task : manager.tasksSnapshot())
            ids.push_back(task.taskId);
        std::sort(ids.begin(), ids.end());
        return ids;
    };

    manager.setAutoClear({TransferAutoClearMode::Completed, 15});
    test.check(remaining() == QVector<quint64>{3, 4, 5},
               "the completed cleanup should apply as soon as it is set, "
               "including skipped tasks that did not fail");
    manager.setAutoClear({TransferAutoClearMode::FailedCanceled, 15});
    test.check(remaining() == QVector<quint64>{5},
               "the failed cleanup should take errors and tasks skipped "
               "after a failure");
    manager.setAutoClear({TransferAutoClearMode::Off, 15});
    manager.setAutoClear({TransferAutoClearMode::Finished, 15});
    test.check(remaining() == QVector<quint64>{5},
               "tasks finished more recently than the delay should stay");
}

OPENSCP_TEST(testRestoredReverseDependencyChainSkipsOnce, test) {
    TemporaryDir root;
    const QString path = root.filePath("reverse-chain.json");
    constexpr int chainSize = 3000;
    test.check(
        TransferQueuePersistence::save(path, reverseDependencyChain(chainSize))
            .succeeded,
        "reverse chain fixture should save in dependency-reverse order");
    TransferManager manager;
    test.check(
        manager.enablePersistence(path),
        "reverse chain should restore with its dependency relationships");

    QVector<quint64> updated;
    QObject::connect(&manager, &TransferManager::tasksUpdated, &manager,
                     [&](const QVector<quint64> &ids) { updated += ids; });
    manager.cancelTask(1);
    const auto tasks = manager.tasksSnapshot();
    test.check(tasks.size() == chainSize && updated.size() == chainSize,
               "canceling the restored root should report every task once");
    std::sort(updated.begin(), updated.end());
    test.check(std::adjacent_find(updated.cbegin(), updated.cend()) ==
                   updated.cend(),
               "transitive skips must not duplicate update notifications");
    for (const auto &task : tasks) {
        test.check(task.taskId == 1
                       ? task.status == TransferTask::Status::Canceled
                       : task.status == TransferTask::Status::Skipped &&
                             task.skippedByFailedDependency &&
                             task.phase == TransferPhase::Finished &&
                             task.finishedAtMs > 0,
                   "failure should reach the entire reversed chain");
    }
}

OPENSCP_TEST(testFailurePropagationPreservesActiveAndTerminalTasks, test) {
    TransferManager manager;
    const quint64 root =
        manager.enqueueRemoteDelete(QStringLiteral("/root"), false);
    TransferBatchOptions options;
    options.dependsOnTaskId = root;
    const quint64 active =
        manager.enqueueRemoteDelete(QStringLiteral("/active"), false, options);
    const quint64 completed = manager.enqueueRemoteDelete(
        QStringLiteral("/completed"), false, options);
    const quint64 pending =
        manager.enqueueRemoteDelete(QStringLiteral("/pending"), false, options);
    options.dependsOnTaskId = active;
    const quint64 activeChild = manager.enqueueRemoteDelete(
        QStringLiteral("/active-child"), false, options);
    options.dependsOnTaskId = completed;
    const quint64 completedChild = manager.enqueueRemoteDelete(
        QStringLiteral("/completed-child"), false, options);
    TransferManagerTestAccess::markActive(manager, active);
    manager.pauseTask(active);
    TransferManagerTestAccess::markDone(manager, completed);

    manager.cancelTask(root);
    test.check(manager.taskSnapshot(active)->status ==
                       TransferTask::Status::Paused &&
                   manager.taskSnapshot(completed)->status ==
                       TransferTask::Status::Done &&
                   manager.taskSnapshot(pending)->skippedByFailedDependency &&
                   manager.taskSnapshot(activeChild)->status ==
                       TransferTask::Status::Queued &&
                   manager.taskSnapshot(completedChild)->status ==
                       TransferTask::Status::Queued,
               "active membership and terminal status should stop propagation");
    manager.cancelTask(active);
    test.check(manager.taskSnapshot(activeChild)->status ==
                   TransferTask::Status::Queued,
               "canceling active work should defer propagation until it stops");
    TransferManagerTestAccess::finishActive(manager, active);
    test.check(manager.taskSnapshot(activeChild)->skippedByFailedDependency,
               "worker completion should propagate the active task's failure");
}

OPENSCP_TEST(testFailurePropagationAcrossBranchesBatchesAndCycles, test) {
    struct Relationship {
        quint64 parent;
        quint64 batch;
        bool waitsForBatch;
        bool skipped;
    };
    const std::array<Relationship, 11> relationships{{
        {8, 1, false, false}, // Root closes a cycle through three batches.
        {1, 2, false, true},
        {1, 2, false, true}, // Both branches fail the same batch.
        {1, 1, true, true},  // Reachable through both indexes.
        {0, 2, true, true},
        {5, 3, false, true},
        {0, 3, true, true},
        {7, 4, false, true},
        {0, 1, false, false}, // Independent work in the root's batch.
        {0, 4, true, true},
        {0, 5, true, false}, // Waiter in an unaffected batch.
    }};
    auto tasks = reverseDependencyChain(int(relationships.size()));
    for (auto &task : tasks) {
        const auto &relationship = relationships[task.taskId - 1];
        task.dependsOnTaskId = relationship.parent;
        task.batchId = relationship.batch;
        task.waitsForBatch = relationship.waitsForBatch;
    }
    TemporaryDir directory;
    const QString path = directory.filePath("branched-dependencies.json");
    test.check(TransferQueuePersistence::save(path, tasks).succeeded,
               "mixed task and batch dependencies should save");
    TransferManager manager;
    test.check(manager.enablePersistence(path),
               "restore should rebuild both dependency indexes");
    QVector<quint64> updated;
    QObject::connect(&manager, &TransferManager::tasksUpdated, &manager,
                     [&](const QVector<quint64> &ids) { updated += ids; });
    manager.cancelTask(1);
    for (const auto &task : manager.tasksSnapshot()) {
        const auto &relationship = relationships[task.taskId - 1];
        test.check(task.taskId == 1
                       ? task.status == TransferTask::Status::Canceled
                       : task.status == (relationship.skipped
                                             ? TransferTask::Status::Skipped
                                             : TransferTask::Status::Paused) &&
                             task.skippedByFailedDependency ==
                                 relationship.skipped,
                   "branch and batch propagation must respect reachability");
    }
    std::sort(updated.begin(), updated.end());
    test.check(updated == QVector<quint64>{1, 2, 3, 4, 5, 6, 7, 8, 10},
               "cycles and overlapping edges should notify each task once");
}

OPENSCP_TEST(testDependencyIndexesSurviveRetryRemovalAndPruning, test) {
    TransferManager manager;
    auto batch = testBatchOptions();
    batch.batchId = manager.createBatch(batch);
    const quint64 root =
        manager.enqueueRemoteDelete(QStringLiteral("/root"), false, batch);
    manager.cancelTask(root);
    manager.retryTask(root);
    batch.dependsOnTaskId = root;
    const quint64 removed =
        manager.enqueueRemoteDelete(QStringLiteral("/removed"), false, batch);
    const quint64 kept =
        manager.enqueueRemoteDelete(QStringLiteral("/kept"), false, batch);
    batch.waitForBatch = true;
    const quint64 waiter =
        manager.enqueueRemoteDelete(QStringLiteral("/waiter"), false, batch);
    manager.removeTasks({removed, waiter});
    manager.cancelTask(kept);
    manager.retryTask(kept);
    manager.cancelTask(root);
    test.check(!manager.taskSnapshot(removed) &&
                   !manager.taskSnapshot(waiter) &&
                   manager.taskSnapshot(kept)->skippedByFailedDependency,
               "removal must preserve the remaining dependency after retry");
    manager.clearCompleted();
    manager.clearFailedCanceled();
    test.check(
        manager.tasksSnapshot().isEmpty() &&
            TransferManagerTestAccess::dependencyIndexBucketCount(manager) == 0,
        "removing all tasks must release dependency and waiter buckets");

    // Exceed the history bound so propagation also exercises pruning.
    auto history = reverseDependencyChain(5502);
    for (auto &task : history)
        task.waitsForBatch = task.taskId % 2 == 0;
    TransferManagerTestAccess::appendTasks(manager, std::move(history));
    manager.cancelTask(1);
    // The skipped dependents are pruned to their bound; the canceled root is
    // kept in its own history.
    test.check(manager.tasksSnapshot().size() == 5001 &&
                   manager.taskSnapshot(1),
               "propagation should still prune terminal history to its bound");
    manager.clearCompleted();
    manager.clearFailedCanceled();
    test.check(
        manager.tasksSnapshot().isEmpty() &&
            TransferManagerTestAccess::dependencyIndexBucketCount(manager) == 0,
        "pruning and final cleanup must not retain index entries");
}

OPENSCP_TEST(testReverseDependencyPropagationBenchmark, test) {
    if (!qEnvironmentVariableIsSet("OPENSCP_BENCH_TRANSFERS"))
        return;
    for (int size : {3000, 6000, 12000}) {
        TransferManager manager;
        TransferManagerTestAccess::appendTasks(manager,
                                               reverseDependencyChain(size));
        const auto start = std::chrono::steady_clock::now();
        const auto skipped =
            TransferManagerTestAccess::failAndPropagate(manager, 1);
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - start);
        std::cout << "BENCH reverse_dependency_" << size
                  << "_us=" << elapsed.count() << '\n';
        test.check(skipped.size() == size - 1,
                   "reverse chain benchmark should reach each dependent once");
    }
}

OPENSCP_TEST(testTasksWaitingForBatchRunAfterItSucceeds, test) {
    auto probe = std::make_shared<ConcurrencyProbe>();
    ConcurrentMockClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(3);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;

    TransferBatchOptions batch = testBatchOptions();
    batch.batchId = manager.createBatch(batch);
    const quint64 first = manager.enqueueDownload(
        QStringLiteral("/remote/batch-a"), destination.filePath("a"), batch);
    const quint64 second = manager.enqueueDownload(
        QStringLiteral("/remote/batch-b"), destination.filePath("b"), batch);
    TransferBatchOptions waiting = batch;
    waiting.waitForBatch = true;
    const quint64 last =
        manager.enqueueDownload(QStringLiteral("/remote/batch-last"),
                                destination.filePath("last"), waiting);

    test.check(waitForStatus(manager, last, TransferTask::Status::Done),
               "a task waiting for its batch should run once it succeeds");
    const auto a = manager.taskSnapshot(first);
    const auto b = manager.taskSnapshot(second);
    const auto l = manager.taskSnapshot(last);
    test.check(a && b && l && a->status == TransferTask::Status::Done &&
                   b->status == TransferTask::Status::Done &&
                   l->startedAtMs >= a->finishedAtMs &&
                   l->startedAtMs >= b->finishedAtMs,
               "a task waiting for its batch should start after the rest");
    test.check(probe->maximum.load() == 2,
               "the rest of the batch should still run in parallel");
}

OPENSCP_TEST(testFailedBatchWorkSkipsTasksWaitingForBatch, test) {
    auto state = authenticationFailureState("/remote/fails");
    FailureDownloadClient baseClient(state);
    TransferManager manager;
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;

    TransferBatchOptions batch = testBatchOptions();
    batch.batchId = manager.createBatch(batch);
    const quint64 failing = manager.enqueueDownload(
        QStringLiteral("/remote/fails"), destination.filePath("fails"), batch);
    TransferBatchOptions waiting = batch;
    waiting.waitForBatch = true;
    const quint64 firstDelete = manager.enqueueRemoteDelete(
        QStringLiteral("/must-not-delete"), false, waiting);
    waiting.dependsOnTaskId = firstDelete;
    const quint64 secondDelete = manager.enqueueRemoteDelete(
        QStringLiteral("/must-not-delete-either"), false, waiting);

    const auto skipped = [&](quint64 taskId) {
        const auto task = manager.taskSnapshot(taskId);
        return task && task->status == TransferTask::Status::Skipped &&
               task->skippedByFailedDependency;
    };
    test.check(waitForStatus(manager, failing, TransferTask::Status::Error),
               "the batch work should fail");
    test.check(waitUntil([&] {
                   return skipped(firstDelete) && skipped(secondDelete);
               }),
               "a failure in the batch should skip the tasks waiting for it");

    waiting.dependsOnTaskId = 0;
    const quint64 late =
        manager.enqueueRemoteDelete(QStringLiteral("/late"), false, waiting);
    test.check(skipped(late),
               "a task queued to wait for a failed batch should be skipped");
}

OPENSCP_TEST(testCancelingBatchWorkSkipsTasksWaitingForBatch, test) {
    // Without a connection factory nothing runs, so every task stays queued.
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    const auto skipped = [&](quint64 taskId) {
        const auto task = manager.taskSnapshot(taskId);
        return task && task->status == TransferTask::Status::Skipped &&
               task->skippedByFailedDependency;
    };
    const auto queued = [&](quint64 taskId) {
        const auto task = manager.taskSnapshot(taskId);
        return task && task->status == TransferTask::Status::Queued;
    };

    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    batch.batchId = manager.createBatch(batch);
    const quint64 work =
        manager.enqueueRemoteDelete(QStringLiteral("/work"), false, batch);
    batch.waitForBatch = true;
    const quint64 waiter =
        manager.enqueueRemoteDelete(QStringLiteral("/waiter"), false, batch);
    const quint64 otherWaiter = manager.enqueueRemoteDelete(
        QStringLiteral("/other-waiter"), false, batch);

    TransferBatchOptions otherBatch;
    otherBatch.sessionKey = QStringLiteral("test-session");
    otherBatch.batchId = manager.createBatch(otherBatch);
    otherBatch.waitForBatch = true;
    const quint64 canceledWaiter = manager.enqueueRemoteDelete(
        QStringLiteral("/canceled-waiter"), false, otherBatch);
    const quint64 keptWaiter = manager.enqueueRemoteDelete(
        QStringLiteral("/kept-waiter"), false, otherBatch);

    manager.cancelTask(work);
    test.check(skipped(waiter) && skipped(otherWaiter),
               "canceling batch work should skip every task waiting for it");
    manager.cancelTask(canceledWaiter);
    test.check(queued(keptWaiter),
               "tasks waiting for their batch should not wait for each other");
}

OPENSCP_TEST(testRemovingPendingBatchWorkSkipsTasksWaitingForBatch, test) {
    // A mirror's deletions used to run once its copies left the queue.
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    TemporaryDir destination;
    auto batch = testBatchOptions();
    batch.batchId = manager.createBatch(batch);
    const quint64 first = manager.enqueueDownload(
        QStringLiteral("/remote/first"), destination.filePath("first"), batch);
    const quint64 second =
        manager.enqueueDownload(QStringLiteral("/remote/second"),
                                destination.filePath("second"), batch);
    batch.waitForBatch = true;
    const quint64 firstDelete = manager.enqueueRemoteDelete(
        QStringLiteral("/first-extra"), false, batch);
    batch.dependsOnTaskId = firstDelete;
    const quint64 secondDelete = manager.enqueueRemoteDelete(
        QStringLiteral("/second-extra"), false, batch);
    const auto has = [&](quint64 taskId, TransferTask::Status status) {
        const auto task = manager.taskSnapshot(taskId);
        return task && task->status == status;
    };

    manager.pauseTask(second);
    QVector<quint64> updated;
    QObject::connect(&manager, &TransferManager::tasksUpdated, &manager,
                     [&](const QVector<quint64> &ids) { updated += ids; });
    manager.removeTasks({first, second});
    test.check(has(firstDelete, TransferTask::Status::Skipped) &&
                   has(secondDelete, TransferTask::Status::Skipped) &&
                   updated.contains(firstDelete) &&
                   updated.contains(secondDelete),
               "removing copies that did not run should skip the deletions "
               "that wait for them");

    manager.retryTask(firstDelete);
    manager.removeTask(firstDelete);
    manager.retryTask(secondDelete);
    test.check(has(secondDelete, TransferTask::Status::Queued),
               "removing one deletion should leave the next one to run");
}

OPENSCP_TEST(testRetryingCopiesKeepsDeletionsWithoutTheRemovedOnes, test) {
    // A mirror deletes only once all it copies has arrived. A copy that left
    // the queue undone used to be forgotten once another was retried.
    const auto has = [](const TransferManager &manager, quint64 taskId,
                        TransferTask::Status status) {
        const auto task = manager.taskSnapshot(taskId);
        return task && task->status == status;
    };
    TemporaryDir destination;
    for (const bool removedAfterFailing : {false, true}) {
        // Without a connection factory nothing runs, so every task waits.
        TransferManager manager;
        manager.setSessionIdentity(QStringLiteral("test-session"));
        auto batch = testBatchOptions();
        batch.batchId = manager.createBatch(batch);
        const quint64 removed =
            manager.enqueueDownload(QStringLiteral("/remote/removed"),
                                    destination.filePath("removed"), batch);
        const quint64 retried =
            manager.enqueueDownload(QStringLiteral("/remote/retried"),
                                    destination.filePath("retried"), batch);
        batch.waitForBatch = true;
        const quint64 firstDelete = manager.enqueueRemoteDelete(
            QStringLiteral("/first-extra"), false, batch);
        batch.dependsOnTaskId = firstDelete;
        const quint64 secondDelete = manager.enqueueRemoteDelete(
            QStringLiteral("/second-extra"), false, batch);

        manager.cancelTask(retried);
        if (removedAfterFailing)
            manager.cancelTask(removed);
        manager.removeTask(removed);
        manager.retryTask(retried);
        manager.cancelTask(retried);
        manager.retryFailed();
        test.check(
            has(manager, retried, TransferTask::Status::Queued) &&
                has(manager, firstDelete, TransferTask::Status::Skipped) &&
                has(manager, secondDelete, TransferTask::Status::Skipped),
            "retrying a copy should not bring back the deletions while "
            "another one is missing");

        TransferManagerTestAccess::markDone(manager, retried);
        manager.retryTask(firstDelete);
        test.check(has(manager, firstDelete, TransferTask::Status::Queued) &&
                       has(manager, secondDelete, TransferTask::Status::Queued),
                   "a deletion retried by hand should run, with the ones that "
                   "follow it");
    }
}

OPENSCP_TEST(testBatchWaitersTrackRetryAndRemovedFailure, test) {
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    auto batch = testBatchOptions();
    batch.batchId = manager.createBatch(batch);
    const quint64 work = manager.enqueueRemoteDelete(
        QStringLiteral("/remote/work"), false, batch);

    manager.cancelTask(work);
    manager.retryTask(work);
    batch.waitForBatch = true;
    const quint64 waiting = manager.enqueueRemoteDelete(
        QStringLiteral("/remote/waiting"), false, batch);
    const auto pending = manager.taskSnapshot(waiting);
    test.check(pending && pending->status == TransferTask::Status::Queued,
               "a retried prerequisite should leave batch waiters pending");

    manager.cancelTask(work);
    const auto skipped = manager.taskSnapshot(waiting);
    test.check(skipped && skipped->status == TransferTask::Status::Skipped,
               "a second prerequisite failure should skip its waiter");
    manager.removeTask(work);

    const quint64 late = manager.enqueueRemoteDelete(
        QStringLiteral("/remote/late"), false, batch);
    const auto ready = manager.taskSnapshot(late);
    test.check(ready && ready->status == TransferTask::Status::Queued,
               "removing failed batch work should clear its failure state");

    ConcurrentMockClient baseClient(std::make_shared<ConcurrencyProbe>());
    configureManager(manager, baseClient, testOptions());
    test.check(waitForStatus(manager, late, TransferTask::Status::Done),
               "a waiter should run once no batch work remains");
}

OPENSCP_TEST(testDependencySkipsKeepTerminalCounterAndHistoryBounded, test) {
    auto state = authenticationFailureState("/remote/root-failure");
    FailureDownloadClient baseClient(state);
    TransferManager manager;
    manager.pauseAll();
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;

    auto batch = testBatchOptions();
    const quint64 prerequisite =
        manager.enqueueDownload(QStringLiteral("/remote/root-failure"),
                                destination.filePath("root-failure"), batch);
    batch.dependsOnTaskId = prerequisite;
    QVector<QPair<QString, QString>> dependent;
    dependent.reserve(5501);
    for (int index = 0; index < 5501; ++index) {
        dependent.push_back(
            {QStringLiteral("/remote/dependent-%1").arg(index),
             destination.filePath(QStringLiteral("dependent-%1").arg(index))});
    }
    manager.enqueueDownloads(dependent, batch);
    manager.resumeAll();

    test.check(
        waitUntil(
            [&] {
                const auto tasks = manager.tasksSnapshot();
                return tasks.size() == 5000 &&
                       std::all_of(
                           tasks.cbegin(), tasks.cend(),
                           [](const TransferTask &task) {
                               return task.status ==
                                          TransferTask::Status::Skipped ||
                                      task.status ==
                                          TransferTask::Status::Error;
                           });
            },
            8000ms),
        "dependency skips should count once and prune to 5000 terminals");
    test.check(state->attemptsFor("/remote/root-failure") == 1,
               "skipped dependents must not execute after their prerequisite");
}

class RateMockClient final : public DownloadMockClient {
    public:
    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()>, bool) override {
        if (progress)
            progress(32 * 1024, 32 * 1024);
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<RateMockClient>(options, err);
    }
};

OPENSCP_TEST(testAggregateRateLimit, test) {
    RateMockClient baseClient;
    const auto options = testOptions();
    TransferManager manager;
    manager.setMaxConcurrent(2);
    manager.setGlobalSpeedLimitKBps(64);
    configureManager(manager, baseClient, options);
    TemporaryDir destination;
    auto batch = testBatchOptions();

    const auto started = std::chrono::steady_clock::now();
    manager.enqueueDownloads(
        {{QStringLiteral("/remote/rate-a"), destination.filePath("rate-a")},
         {QStringLiteral("/remote/rate-b"), destination.filePath("rate-b")}},
        batch);
    const bool completed = waitUntil(
        [&] {
            const auto tasks = manager.tasksSnapshot();
            return tasks.size() == 2 &&
                   tasks[0].status == TransferTask::Status::Done &&
                   tasks[1].status == TransferTask::Status::Done;
        },
        4000ms);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    test.check(completed, "rate-limited transfers should complete");
    test.check(elapsed >= 600ms,
               "global limit should cap aggregate, not each worker");
    test.check(elapsed < 3000ms,
               "token bucket should retain a bounded initial burst");
}

OPENSCP_TEST(testBatchCancellationAndDirectoryTasks, test) {
    TransferManager manager;
    TransferBatchOptions batch;
    batch.batchId = manager.createBatch(batch);
    manager.enqueueDownloads(
        {{QStringLiteral("/remote/a"), QStringLiteral("/local/a")},
         {QStringLiteral("/remote/b"), QStringLiteral("/local/b")}},
        batch);
    manager.cancelBatch(batch.batchId);
    const auto canceled = manager.tasksSnapshot();
    test.check(std::all_of(canceled.cbegin(), canceled.cend(),
                           [](const TransferTask &task) {
                               return task.status ==
                                      TransferTask::Status::Canceled;
                           }),
               "cancelBatch should cancel every non-terminal task");

    auto probe = std::make_shared<ConcurrencyProbe>();
    ConcurrentMockClient baseClient(probe);
    const auto options = testOptions();
    TransferManager directoryManager;
    configureManager(directoryManager, baseClient, options);
    TemporaryDir root;
    const QString emptyDirectory = root.filePath("empty/child");
    TransferBatchOptions directoryBatch;
    directoryBatch.sessionKey = QStringLiteral("test-session");
    directoryManager.enqueueLocalDirectory(emptyDirectory, directoryBatch);
    test.check(waitForStatus(directoryManager, 1, TransferTask::Status::Done) &&
                   QFileInfo(emptyDirectory).isDir(),
               "empty local folders should be explicit queue tasks");
}

OPENSCP_TEST(testLocalDirectoryTaskRejectsSymlinkParent, test) {
    auto probe = std::make_shared<ConcurrencyProbe>();
    ConcurrentMockClient baseClient(probe);
    TransferManager manager;
    configureManager(manager, baseClient, testOptions());
    TemporaryDir selected;
    TemporaryDir outside;
    const QString linked = selected.filePath("linked");
    test.check(openscp::testsupport::createLocalLink(outside.path(), linked),
               "a parent directory symlink should be created");

    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    manager.enqueueLocalDirectory(QDir(linked).filePath("created"), batch);
    test.check(waitForStatus(manager, 1, TransferTask::Status::Error) &&
                   !QFileInfo(outside.filePath("created")).exists(),
               "a local directory task must not create outside its chosen "
               "folder through a symlink");
}

OPENSCP_TEST(testPersistentDeletionTasks, test) {
    auto probe = std::make_shared<ConcurrencyProbe>();
    ConcurrentMockClient baseClient(probe);
    const auto options = testOptions();
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, options);

    TemporaryDir root;
    const QString directory = root.filePath("obsolete");
    const QString filePath = QDir(directory).filePath("old.txt");
    test.check(QDir().mkpath(directory),
               "delete fixture directory should exist");
    QFile file(filePath);
    test.check(file.open(QIODevice::WriteOnly),
               "delete fixture file should be writable");
    file.write("obsolete");
    file.close();

    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    batch.batchId = manager.createBatch(batch);
    manager.enqueueLocalDelete(filePath, false, batch);
    manager.enqueueLocalDelete(directory, true, batch);

    test.check(waitUntil([&] {
                   const auto tasks = manager.tasksSnapshot();
                   return tasks.size() == 2 &&
                          std::all_of(tasks.cbegin(), tasks.cend(),
                                      [](const TransferTask &task) {
                                          return task.status ==
                                                 TransferTask::Status::Done;
                                      });
               }),
               "postordered local deletion tasks should complete");
    test.check(!QFileInfo::exists(filePath) && !QFileInfo::exists(directory),
               "persistent deletion tasks should remove their targets");
}

OPENSCP_TEST(testTerminalHistoryIsBounded, test) {
    TransferManager manager;
    const auto enqueueFinished = [&manager](int first, int count) {
        QVector<QPair<QString, QString>> downloads;
        downloads.reserve(count);
        for (int index = first; index < first + count; ++index) {
            downloads.push_back(
                {QStringLiteral("/remote/history-%1").arg(index),
                 QStringLiteral("/local/history-%1").arg(index)});
        }
        manager.enqueueDownloads(downloads);
        manager.cancelAll();
    };

    enqueueFinished(0, 5500);
    test.check(manager.tasksSnapshot().size() == 5500,
               "history should wait for a whole prune batch past its bound");
    enqueueFinished(5500, 1);
    const auto tasks = manager.tasksSnapshot();
    test.check(tasks.size() == 5000,
               "terminal queue history should be pruned to 5000 tasks");
    test.check(tasks.front().taskId == 502 && tasks.back().taskId == 5501,
               "history pruning should retain the newest terminal tasks");
    test.check(!manager.taskSnapshot(501) && manager.taskSnapshot(502) &&
                   manager.taskSnapshot(5501),
               "pruning should keep the task index in step with the queue");
    enqueueFinished(5501, 1);
    test.check(manager.tasksSnapshot().size() == 5001,
               "a pruned history should grow again before the next prune");
}

TransferTask finishedHistoryTask(quint64 taskId, TransferTask::Status status,
                                 qint64 finishedAtMs) {
    TransferTask task;
    task.taskId = taskId;
    task.batchId = 1;
    task.type = TransferTask::Type::Download;
    task.src = QStringLiteral("/remote/finished-%1").arg(taskId);
    task.dst = QStringLiteral("/local/finished-%1").arg(taskId);
    task.status = status;
    task.phase = TransferPhase::Finished;
    task.finishedAtMs = finishedAtMs;
    return task;
}

int countStatus(const QVector<TransferTask> &tasks,
                TransferTask::Status status) {
    return static_cast<int>(std::count_if(
        tasks.cbegin(), tasks.cend(),
        [status](const TransferTask &task) { return task.status == status; }));
}

OPENSCP_TEST(testHistoryPruningKeepsErrorsAndPendingCleanups, test) {
    using Status = TransferTask::Status;
    TransferManager manager;
    QVector<TransferTask> tasks;
    TransferTask cleanup = finishedHistoryTask(1'000'000, Status::Warning, 1);
    cleanup.operation = TransferOperation::Move;
    cleanup.postAction = TransferPostAction::DeleteSource;
    cleanup.phase = TransferPhase::DeleteSource;
    TransferTask uncertain = finishedHistoryTask(1'000'001, Status::Warning, 2);
    uncertain.commitUncertain = true;
    tasks << cleanup << uncertain;
    for (int index = 0; index < 10; ++index)
        tasks << finishedHistoryTask(1'000'100 + quint64(index), Status::Error,
                                     10 + index);
    for (int index = 0; index < 5600; ++index)
        tasks << finishedHistoryTask(1'010'000 + quint64(index), Status::Done,
                                     100 + index);
    TransferManagerTestAccess::restoreTasks(manager, std::move(tasks));

    manager.cancelAll(); // Nothing to cancel; it still prunes the history.
    const auto remaining = manager.tasksSnapshot();
    test.check(countStatus(remaining, Status::Done) == 5000 &&
                   !manager.taskSnapshot(1'010'599) &&
                   manager.taskSnapshot(1'010'600),
               "pruning should drop only the oldest completed tasks");
    test.check(countStatus(remaining, Status::Error) == 10,
               "completed tasks should not evict older errors");
    test.check(manager.taskSnapshot(1'000'000) &&
                   manager.taskSnapshot(1'000'001),
               "pending cleanups and uncertain commits should never be "
               "pruned");
}

OPENSCP_TEST(testCancelingKeepsWhatItCanceledAndOlderErrors, test) {
    using Status = TransferTask::Status;
    TransferManager manager;
    QVector<TransferTask> errors;
    for (int index = 0; index < 10; ++index)
        errors << finishedHistoryTask(1'000'000 + quint64(index), Status::Error,
                                      1 + index);
    TransferManagerTestAccess::restoreTasks(manager, std::move(errors));
    const auto enqueueAndCancel = [&manager](int first, int count) {
        QVector<QPair<QString, QString>> downloads;
        for (int index = first; index < first + count; ++index) {
            downloads.push_back(
                {QStringLiteral("/remote/cancel-%1").arg(index),
                 QStringLiteral("/local/cancel-%1").arg(index)});
        }
        manager.enqueueDownloads(downloads);
        manager.cancelAll();
    };

    enqueueAndCancel(0, 5600);
    test.check(manager.tasksSnapshot().size() == 5610,
               "a cancel should not prune the tasks it just canceled");
    enqueueAndCancel(5600, 600);
    const auto remaining = manager.tasksSnapshot();
    test.check(countStatus(remaining, Status::Canceled) == 5000 &&
                   !manager.taskSnapshot(1) && manager.taskSnapshot(6200),
               "later pruning should keep the newest canceled tasks");
    test.check(countStatus(remaining, Status::Error) == 10,
               "canceled tasks should not evict older errors");
}

OPENSCP_TEST(testRemovingSelectedTasksReportsThemOnce, test) {
    // Without a connection factory nothing runs, so every task stays queued.
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    QVector<quint64> ids;
    for (int index = 0; index < 6; ++index) {
        ids.push_back(manager.enqueueRemoteDelete(
            QStringLiteral("/remove-%1").arg(index), false, batch));
    }
    QVector<QVector<quint64>> removedSignals;
    QObject::connect(&manager, &TransferManager::tasksRemoved, &manager,
                     [&](const QVector<quint64> &removedIds) {
                         removedSignals.push_back(removedIds);
                     });

    manager.removeTasks({ids[1], ids[3], ids[4], ids[3], 999'999});
    test.check(removedSignals.size() == 1 &&
                   removedSignals.front() ==
                       QVector<quint64>{ids[1], ids[3], ids[4]},
               "removing a selection should report each task once");
    const auto remaining = manager.tasksSnapshot();
    test.check(remaining.size() == 3 && remaining[0].taskId == ids[0] &&
                   remaining[1].taskId == ids[2] &&
                   remaining[2].taskId == ids[5],
               "removing a selection should keep the rest in order");
    manager.cancelTask(ids[5]);
    const auto canceled = manager.taskSnapshot(ids[5]);
    test.check(!manager.taskSnapshot(ids[3]) && canceled &&
                   canceled->status == TransferTask::Status::Canceled,
               "the task index should follow the removal");
}

OPENSCP_TEST(testRemovingSelectedTasksKeepsRunningWork, test) {
    auto probe = std::make_shared<LifecycleProbe>();
    CancelLifecycleClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir destination;
    const auto batch = testBatchOptions();

    const quint64 running =
        manager.enqueueDownload(QStringLiteral("/remote/running"),
                                destination.filePath("running"), batch);
    const quint64 queued =
        manager.enqueueDownload(QStringLiteral("/remote/queued"),
                                destination.filePath("queued"), batch);
    test.check(waitUntil([&] { return probe->gets.load() == 1; }),
               "the task to keep should start running");
    manager.removeTasks({running, queued});
    test.check(manager.taskSnapshot(running) && !manager.taskSnapshot(queued),
               "removing a selection must leave running tasks in place");
    manager.cancelTask(running);
    test.check(waitForStatus(manager, running, TransferTask::Status::Canceled),
               "the kept task should still be controllable");
}

OPENSCP_TEST(testRemovingTaskCanDeletePartialData, test) {
    TemporaryDir root;
    const QString destination = root.filePath("partial.dat");
    QFile partial(destination + QStringLiteral(".part"));
    test.check(partial.open(QIODevice::WriteOnly),
               "partial-data fixture should be writable");
    partial.write("partial");
    partial.close();

    TransferManager manager;
    qsizetype removedSignals = 0;
    QObject::connect(
        &manager, &TransferManager::tasksRemoved, &manager,
        [&](const QVector<quint64> &ids) { removedSignals += ids.size(); });
    manager.enqueueDownload(QStringLiteral("/remote/partial.dat"), destination);
    manager.removeTask(1, true);
    test.check(manager.tasksSnapshot().isEmpty() &&
                   !QFile::exists(destination + QStringLiteral(".part")),
               "removing a task with partial data should delete both");
    test.check(removedSignals == 1,
               "removing a task should emit its granular removal");
}

OPENSCP_TEST(testRemovingTaskPreservesActivePartialData, test) {
    auto probe = std::make_shared<LifecycleProbe>();
    CancelLifecycleClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(2);
    configureManager(manager, baseClient, testOptions());
    TemporaryDir root;
    const QString destination = root.filePath("file");
    const auto batch = testBatchOptions();
    const quint64 active = manager.enqueueDownload(
        QStringLiteral("/remote/active"), destination, batch);
    test.check(waitUntil([&] { return probe->gets.load() == 1; }),
               "the active download should own its partial path");
    QFile partial(destination + QStringLiteral(".part"));
    test.check(partial.open(QIODevice::WriteOnly),
               "the active partial fixture should be writable");
    partial.write("active download");
    partial.close();
    const quint64 queued = manager.enqueueDownload(
        QStringLiteral("/remote/queued"), destination, batch);
    manager.removeTask(queued, true);
    test.check(
        partial.open(QIODevice::ReadOnly) &&
            partial.readAll() == "active download",
        "removing an inactive task must not unlink another task's partial");
    partial.close();
    manager.cancelTask(active);
    test.check(waitForStatus(manager, active, TransferTask::Status::Canceled),
               "the active download should remain cancellable");
    // Canceled is observable before the worker releases its reservations.
    manager.shutdown();
    manager.removeTask(active, true);
    test.check(!QFile::exists(partial.fileName()),
               "partial cleanup should work after the active reservation ends");
}

struct RemotePartialProbe {
    std::mutex mutex;
    std::vector<std::string> removedPaths;
};

class RemotePartialCleanupClient final : public openscp::MockSftpClient {
    public:
    explicit RemotePartialCleanupClient(
        std::shared_ptr<RemotePartialProbe> probe)
        : probe_(std::move(probe)) {}

    bool removeFile(const std::string &remote, std::string &err) override {
        {
            std::lock_guard<std::mutex> lock(probe_->mutex);
            probe_->removedPaths.push_back(remote);
        }
        clearLastOperationError();
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<RemotePartialCleanupClient>(options, err,
                                                               probe_);
    }

    private:
    std::shared_ptr<RemotePartialProbe> probe_;
};

OPENSCP_TEST(testRemovingUploadCanQueueRemotePartialCleanup, test) {
    auto probe = std::make_shared<RemotePartialProbe>();
    TransferManager manager;
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    const quint64 uploadId =
        manager.enqueueUpload(QStringLiteral("/local/upload"),
                              QStringLiteral("/remote/upload"), batch);
    manager.removeTask(uploadId, true);
    const auto queued = manager.tasksSnapshot();
    test.check(
        queued.size() == 1 &&
            queued.front().type == TransferTask::Type::DeleteRemoteFile &&
            queued.front().dst == QStringLiteral("/remote/upload.part"),
        "removing an upload with partial data should queue remote cleanup");

    RemotePartialCleanupClient baseClient(probe);
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());
    test.check(waitUntil([&] {
                   const auto task = manager.tasksSnapshot();
                   return task.size() == 1 &&
                          task.front().status == TransferTask::Status::Done;
               }),
               "remote partial cleanup should execute through a worker");
    std::lock_guard<std::mutex> lock(probe->mutex);
    test.check(probe->removedPaths.size() == 1 &&
                   probe->removedPaths.front() == "/remote/upload.part",
               "remote cleanup should target the deterministic .part path");
}

OPENSCP_TEST(testRemovingUploadsQueuesTheirCleanupsAtOnce, test) {
    TransferManager manager;
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    QVector<quint64> uploads;
    for (int index = 0; index < 3; ++index) {
        uploads.push_back(manager.enqueueUpload(
            QStringLiteral("/local/upload-%1").arg(index),
            QStringLiteral("/remote/upload-%1").arg(index), batch));
    }
    int addedNotifications = 0;
    QObject::connect(&manager, &TransferManager::tasksAdded, &manager,
                     [&](const QVector<quint64> &) { ++addedNotifications; });
    manager.removeTasks(uploads, true);
    test.check(manager.tasksSnapshot().size() == 3 && addedNotifications == 1,
               "the cleanups of removed uploads should be queued as one "
               "addition, not one per upload");
}

OPENSCP_TEST(testRemovingDownloadKeepsAnotherDownloadsPartial, test) {
    TemporaryDir root;
    const QString destination = root.filePath("shared.dat");
    QFile partial(destination + QStringLiteral(".part"));
    test.check(partial.open(QIODevice::WriteOnly),
               "partial-data fixture should be writable");
    partial.write("queued download");
    partial.close();

    TransferManager manager;
    const quint64 kept =
        manager.enqueueDownload(QStringLiteral("/remote/kept"), destination);
    const quint64 removed =
        manager.enqueueDownload(QStringLiteral("/remote/removed"), destination);
    manager.removeTask(removed, true);
    test.check(QFile::exists(partial.fileName()),
               "removing a download must keep the partial file that another "
               "queued download resumes from");
    manager.removeTask(kept, true);
    test.check(!QFile::exists(partial.fileName()),
               "the last download to a destination should delete its partial");
}

OPENSCP_TEST(testRemovingADownloadWithALongNameDeletesItsPartial, test) {
    // A name with no room for ".part" gets a shorter partial file from the
    // core, which the queue must name the same way to delete it.
    TemporaryDir root;
    const QString destination = root.filePath(QString(252, QLatin1Char('n')));
    QFile partial(partialPathFor(destination));
    test.check(partial.fileName() != destination + QStringLiteral(".part") &&
                   partial.open(QIODevice::WriteOnly),
               "the partial file of a long name should be created");
    partial.close();

    TransferManager manager;
    const quint64 download =
        manager.enqueueDownload(QStringLiteral("/remote/long"), destination);
    manager.removeTask(download, true);
    test.check(!QFile::exists(partial.fileName()),
               "removing a download should delete its partial file, under "
               "the name the core gave it");
}

OPENSCP_TEST(testRemovingFinishedTasksLeavesPartialFilesAlone, test) {
    TemporaryDir root;
    const QString destination = root.filePath("done.dat");
    QFile partial(destination + QStringLiteral(".part"));
    test.check(partial.open(QIODevice::WriteOnly),
               "partial-data fixture should be writable");
    partial.close();

    TransferManager manager;
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    const quint64 download = manager.enqueueDownload(
        QStringLiteral("/remote/done"), destination, batch);
    const quint64 upload = manager.enqueueUpload(
        QStringLiteral("/local/done"), QStringLiteral("/remote/done"), batch);
    TransferManagerTestAccess::markDone(manager, download);
    TransferManagerTestAccess::markDone(manager, upload);
    manager.removeTasks({download, upload}, true);
    test.check(manager.tasksSnapshot().isEmpty(),
               "finished tasks should not queue a remote partial cleanup");
    test.check(QFile::exists(partial.fileName()),
               "a finished download has no partial file of its own to delete");
}

OPENSCP_TEST(testRemovingUploadKeepsPartialFilesItDoesNotOwn, test) {
    TransferManager manager;
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    const quint64 kept = manager.enqueueUpload(
        QStringLiteral("/local/a"), QStringLiteral("/remote/shared"), batch);
    const quint64 removed = manager.enqueueUpload(
        QStringLiteral("/local/b"), QStringLiteral("/remote/shared"), batch);
    manager.removeTask(removed, true);
    const auto remaining = manager.tasksSnapshot();
    test.check(remaining.size() == 1 && remaining.front().taskId == kept,
               "another queued upload to the destination may resume from "
               "its partial file");

    // Classic SCP writes the destination itself.
    manager.setSessionIdentity(QStringLiteral("scp-session"));
    manager.setConnectionFactory({}, "");
    batch.sessionKey = QStringLiteral("scp-session");
    const quint64 scpUpload = manager.enqueueUpload(
        QStringLiteral("/local/scp"), QStringLiteral("/remote/scp"), batch);
    manager.removeTask(scpUpload, true);
    test.check(manager.tasksSnapshot().size() == 1,
               "an upload that never writes a partial file should not queue "
               "its cleanup");

    // WebDAV has its own suffix, so a file called "report.part" is not one of
    // its partial files.
    manager.setSessionIdentity(QStringLiteral("webdav-session"));
    manager.setConnectionFactory(
        {}, openscp::uploadPartialSuffix(openscp::Protocol::WebDav, {}));
    batch.sessionKey = QStringLiteral("webdav-session");
    const quint64 webDavUpload = manager.enqueueUpload(
        QStringLiteral("/local/report"), QStringLiteral("/report"), batch);
    manager.removeTask(webDavUpload, true);
    const auto withCleanup = manager.tasksSnapshot();
    test.check(
        withCleanup.size() == 2 &&
            withCleanup.back().type == TransferTask::Type::DeleteRemoteFile &&
            withCleanup.back().dst == QStringLiteral("/report.openscp-part"),
        "the cleanup of a WebDAV upload should name its own partial "
        "file");
}

OPENSCP_TEST(testRestoredUploadsKnowTheirPartialFiles, test) {
    // They can be removed before their site connects, when the queue does not
    // know its protocol: "/report.part" would be someone's file.
    TemporaryDir root;
    const QString queuePath = root.filePath("transfer-queue-v1.json");
    const std::array<std::pair<QString, std::string_view>, 3> sites{{
        {QStringLiteral("webdav"), "webdav-suffix"},
        {QStringLiteral("scp"), ""},
        {QStringLiteral("sftp"), openscp::kPartialSuffix},
    }};
    {
        TransferManager manager;
        test.check(manager.enablePersistence(queuePath),
                   "new persistence file should be accepted");
        for (const auto &[site, suffix] : sites) {
            manager.setSessionIdentity(site);
            auto batch = testBatchOptions();
            batch.sessionKey = site;
            // Queued before the site connects, as the restored ones are.
            manager.enqueueUpload(root.filePath("report"),
                                  QStringLiteral("/report"), batch);
            manager.setConnectionFactory({}, suffix);
        }
        manager.persistNow();
    }

    TransferManager restored;
    test.check(restored.enablePersistence(queuePath),
               "the saved uploads should restore");
    QVector<quint64> uploads;
    for (const auto &task : restored.tasksSnapshot())
        uploads.push_back(task.taskId);
    restored.removeTasks(uploads, true);
    QStringList cleaned;
    for (const auto &task : restored.tasksSnapshot())
        cleaned.push_back(task.sessionKey + task.dst);
    test.check(cleaned ==
                   QStringList{QStringLiteral("webdav/reportwebdav-suffix"),
                               QStringLiteral("sftp/report.part")},
               "each upload should clean up the partial file its site makes: " +
                   cleaned.join(QLatin1Char(' ')).toStdString());
}

struct RemoteLookupProbe {
    std::mutex mutex;
    std::vector<std::string> exists;
    std::vector<std::string> stats;
    // Directories stat() reports; other paths are missing.
    std::vector<std::string> directories;
};

// Records remote lookups. exists() finds every path as a directory, while
// stat() finds only the probe's directories, so no upload destination exists.
class RemoteLookupClient final : public openscp::MockSftpClient {
    public:
    explicit RemoteLookupClient(std::shared_ptr<RemoteLookupProbe> probe)
        : probe_(std::move(probe)) {}

    bool exists(const std::string &remote, bool &isDir,
                std::string &err) override {
        record(probe_->exists, remote);
        isDir = true;
        clearLastOperationError();
        err.clear();
        return true;
    }

    bool stat(const std::string &remote, openscp::FileInfo &info,
              std::string &err) override {
        record(probe_->stats, remote);
        info = openscp::FileInfo{};
        clearLastOperationError();
        err.clear();
        std::lock_guard<std::mutex> lock(probe_->mutex);
        info.is_dir =
            std::find(probe_->directories.begin(), probe_->directories.end(),
                      remote) != probe_->directories.end();
        return info.is_dir;
    }

    bool put(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)>,
             std::function<bool()>, bool) override {
        clearLastOperationError();
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<RemoteLookupClient>(options, err, probe_);
    }

    private:
    void record(std::vector<std::string> &calls, const std::string &remote) {
        std::lock_guard<std::mutex> lock(probe_->mutex);
        calls.push_back(remote);
    }

    std::shared_ptr<RemoteLookupProbe> probe_;
};

OPENSCP_TEST(testUploadPrecheckReusesCompletedParentDirectory, test) {
    auto probe = std::make_shared<RemoteLookupProbe>();
    RemoteLookupClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());

    TransferBatchOptions batch = testBatchOptions();
    const quint64 parent =
        manager.enqueueRemoteDirectory(QStringLiteral("/remote/dir"), batch);
    batch.dependsOnTaskId = parent;
    const quint64 child =
        manager.enqueueUpload(QStringLiteral("/local/child.txt"),
                              QStringLiteral("/remote/dir/child.txt"), batch);
    const quint64 other =
        manager.enqueueRemoteDirectory(QStringLiteral("/remote/other"), batch);
    batch.dependsOnTaskId = other;
    const quint64 unrelated = manager.enqueueUpload(
        QStringLiteral("/local/unrelated.txt"),
        QStringLiteral("/remote/dir/unrelated.txt"), batch);

    test.check(
        waitForStatus(manager, child, TransferTask::Status::Done) &&
            waitForStatus(manager, unrelated, TransferTask::Status::Done),
        "uploads with directory dependencies should complete");

    std::lock_guard<std::mutex> lock(probe->mutex);
    const auto calls = [](const std::vector<std::string> &recorded,
                          const std::string &path) {
        return std::count(recorded.begin(), recorded.end(), path);
    };
    test.check(calls(probe->stats, "/remote/dir/child.txt") == 1 &&
                   calls(probe->exists, "/remote/dir/child.txt") == 0,
               "the upload conflict check should use one stat");
    // Only the upload whose dependency created another directory walks the
    // parent path.
    test.check(calls(probe->exists, "/remote") == 1 &&
                   calls(probe->exists, "/remote/dir") == 2,
               "a completed parent directory task should skip the path walk");
}

OPENSCP_TEST(testUploadPrecheckStatsAnExistingParentOnce, test) {
    auto probe = std::make_shared<RemoteLookupProbe>();
    probe->directories = {"/var/www/html/assets/img"};
    RemoteLookupClient baseClient(probe);
    TransferManager manager;
    manager.setMaxConcurrent(1);
    configureManager(manager, baseClient, testOptions());

    QVector<quint64> uploads;
    for (int index = 0; index < 3; ++index) {
        uploads.push_back(manager.enqueueUpload(
            QStringLiteral("/local/image-%1.png").arg(index),
            QStringLiteral("/var/www/html/assets/img/image-%1.png").arg(index),
            testBatchOptions()));
    }
    bool done = true;
    for (const quint64 id : uploads)
        done = waitForStatus(manager, id, TransferTask::Status::Done) && done;
    test.check(done, "the uploads should complete");

    std::lock_guard<std::mutex> lock(probe->mutex);
    test.check(probe->exists.empty() &&
                   std::count(probe->stats.begin(), probe->stats.end(),
                              "/var/www/html/assets/img") == 3,
               "an existing parent should cost one stat per upload, not a "
               "lookup per path level");
}

TransferTask persistableTask(quint64 taskId, const QString &destination) {
    TransferTask task;
    task.taskId = taskId;
    task.batchId = 1;
    task.type = TransferTask::Type::Download;
    task.sessionKey = QStringLiteral("writer-session");
    task.src = QStringLiteral("/remote/source");
    task.dst = destination;
    task.queuedAtMs = 1;
    task.status = TransferTask::Status::Paused;
    return task;
}

QStringList savedDestinations(const QString &path) {
    QStringList destinations;
    const auto loaded = TransferQueuePersistence::load(path);
    for (const TransferTask &task : loaded.tasks)
        destinations.push_back(task.dst);
    return destinations;
}

class SlowProgressClient final : public DownloadMockClient {
    public:
    explicit SlowProgressClient(std::shared_ptr<std::atomic_bool> reporting)
        : reporting_(std::move(reporting)) {}

    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()> shouldCancel, bool) override {
        for (std::size_t chunk = 1; chunk <= 2000; ++chunk) {
            if (shouldCancel && shouldCancel()) {
                err = "Canceled";
                return false;
            }
            if (progress)
                progress(chunk * 1024, 2000 * 1024);
            reporting_->store(true);
            std::this_thread::sleep_for(5ms);
        }
        err.clear();
        return true;
    }

    std::unique_ptr<openscp::RemoteClient>
    openConnection(const openscp::SessionOptions &options, std::string &err) {
        return makeConnectedWorker<SlowProgressClient>(options, err,
                                                       reporting_);
    }

    private:
    std::shared_ptr<std::atomic_bool> reporting_;
};

OPENSCP_TEST(testReportedProgressDoesNotDelayQueueSaves, test) {
    auto reporting = std::make_shared<std::atomic_bool>(false);
    SlowProgressClient baseClient(reporting);
    TemporaryDir root;
    const QString queuePath = root.filePath("progress-queue.json");
    TransferManager manager;
    manager.setMaxConcurrent(1);
    test.check(manager.enablePersistence(queuePath),
               "new persistence file should be accepted");
    configureManager(manager, baseClient, testOptions());

    auto batch = testBatchOptions();
    manager.enqueueDownload(QStringLiteral("/remote/progress"),
                            root.filePath("progress.bin"), batch);
    test.check(waitUntil([&] { return reporting->load(); }),
               "the transfer should start reporting progress");
    // Reported progress must not push the save past its usual short wait,
    // which is well under the deadline that would let it through anyway.
    test.check(
        waitUntil([&] { return QFileInfo::exists(queuePath); }, 1200ms) &&
            reporting->load(),
        "a queue change should be saved while progress is reported");
}

OPENSCP_TEST(testBusyQueueIsSavedWithinTheDeadline, test) {
    TemporaryDir root;
    const QString queuePath = root.filePath("busy-queue.json");
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    test.check(manager.enablePersistence(queuePath),
               "new persistence file should be accepted");
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");

    // Queue changes every 50 ms keep restarting the save timer; the deadline
    // has to let a save through anyway.
    const auto started = std::chrono::steady_clock::now();
    bool saved = false;
    while (!saved && std::chrono::steady_clock::now() - started < 4000ms) {
        manager.enqueueRemoteDelete(QStringLiteral("/busy"), false, batch);
        saved = waitUntil([&] { return QFileInfo::exists(queuePath); }, 50ms);
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    test.check(saved, "a queue that keeps changing should still be saved");
    test.check(elapsed < 3500ms,
               "the save should not wait much past its deadline");
}

OPENSCP_TEST(testQueueWriterWritesTheNewestSnapshot, test) {
    TemporaryDir root;
    const QString path = root.filePath("writer.json");
    {
        TransferQueueWriter writer;
        writer.setPath(path);
        writer.saveAndWait({persistableTask(1, QStringLiteral("/first"))});
        test.check(savedDestinations(path) ==
                       QStringList{QStringLiteral("/first")},
                   "saveAndWait should leave the snapshot on disk");

        writer.save({persistableTask(2, QStringLiteral("/queued"))});
        writer.saveAndWait({persistableTask(3, QStringLiteral("/newest"))});
        test.check(savedDestinations(path) ==
                       QStringList{QStringLiteral("/newest")},
                   "the newest snapshot should win over a waiting one");
    }
    test.check(savedDestinations(path) ==
                   QStringList{QStringLiteral("/newest")},
               "closing the writer should leave the last snapshot in place");
}

OPENSCP_TEST(testQueueWriterFinishesPendingWorkOnShutdown, test) {
    TemporaryDir root;
    const QString path = root.filePath("shutdown.json");
    TransferQueueWriter writer;
    writer.setPath(path);
    writer.save({persistableTask(1, QStringLiteral("/pending"))});
    writer.shutdown();
    test.check(savedDestinations(path) ==
                   QStringList{QStringLiteral("/pending")},
               "a pending snapshot should still be written while stopping");

    writer.save({persistableTask(2, QStringLiteral("/after-shutdown"))});
    writer.saveAndWait({persistableTask(3, QStringLiteral("/also-after"))});
    test.check(savedDestinations(path) ==
                   QStringList{QStringLiteral("/pending")},
               "snapshots handed over after shutdown should be dropped");
}

OPENSCP_TEST(testQueueWriterReportsFailures, test) {
    TemporaryDir root;
    const QString unwritable = root.filePath("file-as-directory/queue.json");
    QFile blocker(root.filePath("file-as-directory"));
    test.check(blocker.open(QIODevice::WriteOnly),
               "the failure fixture should be writable");
    blocker.close();

    std::mutex warningMutex;
    QString warning;
    TransferQueueWriter writer;
    writer.setWarningHandler([&](const QString &reported) {
        std::lock_guard<std::mutex> lock(warningMutex);
        warning = reported;
    });
    writer.setPath(unwritable);
    writer.saveAndWait({persistableTask(1, QStringLiteral("/nowhere"))});
    test.check(waitUntil([&] {
                   std::lock_guard<std::mutex> lock(warningMutex);
                   return !warning.isEmpty();
               }),
               "a snapshot that cannot be written should report a warning");
}

QVector<TransferTask> queueOverTheTaskLimit() {
    QVector<TransferTask> tasks;
    tasks.reserve(100'001);
    for (quint64 taskId = 1; taskId <= 100'001; ++taskId)
        tasks.push_back(persistableTask(taskId, QStringLiteral("/too-many")));
    return tasks;
}

OPENSCP_TEST(testOversizedQueueRemovesItsStaleFile, test) {
    TemporaryDir root;
    const QString path = root.filePath("oversized.json");
    test.check(TransferQueuePersistence::save(
                   path, {persistableTask(1, QStringLiteral("/older"))})
                   .succeeded,
               "a small queue should be saved");
    // The size estimate assumes a task takes at least 200 bytes besides its
    // strings; one task with empty strings must still be larger.
    TransferTask empty = persistableTask(1, QString());
    empty.src.clear();
    empty.sessionKey.clear();
    const QString emptyPath = root.filePath("empty-task.json");
    test.check(TransferQueuePersistence::save(emptyPath, {empty}).succeeded &&
                   QFileInfo(emptyPath).size() > 200,
               "a saved task should take more than the estimated minimum");

    const auto result =
        TransferQueuePersistence::save(path, queueOverTheTaskLimit());
    test.check(!result.succeeded && !result.warning.isEmpty(),
               "a queue over the limit should not be saved");
    test.check(!QFileInfo::exists(path) &&
                   TransferQueuePersistence::load(path).status ==
                       TransferQueuePersistence::LoadStatus::NotFound,
               "an unsaved queue should not leave its older copy to be "
               "restored");
}

OPENSCP_TEST(testQueueWriterReportsAFailureOnce, test) {
    TemporaryDir root;
    const QString path = root.filePath("failing.json");
    std::atomic<int> warnings{0};
    TransferQueueWriter writer;
    writer.setWarningHandler([&warnings](const QString &) { ++warnings; });
    writer.setPath(path);

    writer.saveAndWait(queueOverTheTaskLimit());
    writer.saveAndWait(queueOverTheTaskLimit());
    test.check(warnings.load() == 1,
               "a failure that repeats should be reported once");
    writer.saveAndWait({persistableTask(1, QStringLiteral("/saved"))});
    test.check(savedDestinations(path) == QStringList{QStringLiteral("/saved")},
               "a queue that fits should be saved again");
    writer.saveAndWait(queueOverTheTaskLimit());
    // The writer may report a failure only after saveAndWait has returned.
    test.check(waitUntil([&warnings] { return warnings.load() == 2; }),
               "a failure after a successful save should be reported again");
}

OPENSCP_TEST(testQueueWriterCountsFailuresInARow, test) {
    // The manager waits longer before each retry of a save that keeps
    // failing, and as before once a save has worked.
    TemporaryDir root;
    const QString path = root.filePath("failing.json");
    std::mutex failuresMutex;
    QVector<int> failures;
    const auto reported = [&] {
        std::lock_guard<std::mutex> lock(failuresMutex);
        return failures;
    };
    TransferQueueWriter writer;
    writer.setFailureHandler([&](int failuresInARow) {
        std::lock_guard<std::mutex> lock(failuresMutex);
        failures.push_back(failuresInARow);
    });
    writer.setPath(path);

    writer.saveAndWait(queueOverTheTaskLimit());
    writer.saveAndWait(queueOverTheTaskLimit());
    test.check(waitUntil([&] { return reported().size() == 2; }) &&
                   reported() == QVector<int>{1, 2},
               "each failure in a row should be counted");
    writer.saveAndWait({persistableTask(1, QStringLiteral("/saved"))});
    writer.saveAndWait(queueOverTheTaskLimit());
    test.check(waitUntil([&] { return reported().size() == 3; }) &&
                   reported() == QVector<int>{1, 2, 1},
               "a save that works should start the count over");
}

OPENSCP_TEST(testPausedQueuePersistence, test) {
    TemporaryDir root;
    const QString queuePath = root.filePath("transfer-queue-v1.json");
    {
        TransferManager manager;
        test.check(manager.enablePersistence(queuePath),
                   "new persistence file should be accepted");
        TransferBatchOptions batch;
        batch.sessionKey = QStringLiteral("saved-site-id");
        batch.operation = TransferOperation::Move;
        manager.enqueueDownload(QStringLiteral("/remote/persist.dat"),
                                root.filePath("persist.dat"), batch);
        manager.persistNow();
    }

    QFile queueFile(queuePath);
    test.check(queueFile.open(QIODevice::ReadOnly),
               "queue persistence should create a readable file");
    const QByteArray stored = queueFile.readAll();
    queueFile.close();
    test.check(stored.contains("\"schemaVersion\":1"),
               "queue persistence should be schema-versioned");
    test.check(!stored.contains("password") && !stored.contains("passphrase"),
               "queue persistence must not contain credentials");
#ifdef Q_OS_UNIX
    // Windows has no permission bits: the profile folder's ACL keeps the
    // queue private there.
    const auto permissions = QFile::permissions(queuePath);
    test.check(permissions.testFlag(QFileDevice::ReadOwner) &&
                   permissions.testFlag(QFileDevice::WriteOwner) &&
                   !permissions.testFlag(QFileDevice::ReadGroup) &&
                   !permissions.testFlag(QFileDevice::ReadOther),
               "queue persistence should use owner-only permissions");
#endif

    TransferManager restored;
    test.check(restored.enablePersistence(queuePath),
               "valid queue persistence should restore");
    const auto tasks = restored.tasksSnapshot();
    test.check(tasks.size() == 1 &&
                   tasks.front().status == TransferTask::Status::Paused,
               "restored work should always start paused");
    test.check(tasks.front().operation == TransferOperation::Move &&
                   tasks.front().phase == TransferPhase::Transfer,
               "persistent tasks should retain move phase metadata");
}

OPENSCP_TEST(testRestoredWorkRunsOnlyOnceResumed, test) {
    TemporaryDir root;
    const QString queuePath = root.filePath("transfer-queue-v1.json");
    {
        TransferManager manager;
        test.check(manager.enablePersistence(queuePath),
                   "new persistence file should be accepted");
        for (const char *name : {"resumed", "untouched"}) {
            manager.enqueueDownload(QStringLiteral("/remote/") + name,
                                    root.filePath(name), testBatchOptions());
        }
        manager.persistNow();
    }

    TransferManager restored;
    test.check(restored.enablePersistence(queuePath),
               "valid queue persistence should restore");
    const auto tasks = restored.tasksSnapshot();
    test.check(tasks.size() == 2, "both downloads should be restored");
    if (tasks.size() != 2)
        return;
    // The user resumes one before connecting; connecting used to pause it
    // again.
    restored.resumeTask(tasks[0].taskId);
    ConcurrentMockClient baseClient(std::make_shared<ConcurrencyProbe>());
    configureManager(restored, baseClient, testOptions());
    test.check(
        waitForStatus(restored, tasks[0].taskId, TransferTask::Status::Done),
        "the resumed download should run once its site connects");
    const auto untouched = restored.taskSnapshot(tasks[1].taskId);
    test.check(untouched && untouched->status == TransferTask::Status::Paused,
               "connecting alone should not start restored work");
}

// The first task restored gave its batch the conflict choice. For a folder to
// create that was "skip", so the files that existed were left out unseen.
OPENSCP_TEST(testRestoredFolderTransfersKeepTheirConflictChoice, test) {
    TemporaryDir root;
    const QString queuePath = root.filePath("transfer-queue-v1.json");
    const QString folder = root.filePath("folder");
    const QString existing = root.filePath("folder/existing.dat");
    {
        TransferManager manager;
        test.check(manager.enablePersistence(queuePath),
                   "new persistence file should be accepted");
        TransferBatchOptions batch = testBatchOptions();
        batch.batchId = manager.createBatch(batch);
        manager.enqueueLocalDirectory(folder, batch);
        manager.enqueueDownload(QStringLiteral("/remote/existing.dat"),
                                existing, batch);
        manager.persistNow();
    }
    QFile file(existing);
    test.check(QDir().mkpath(folder) && file.open(QIODevice::WriteOnly),
               "the destination should have the file already");
    file.close();

    TransferManager restored;
    test.check(restored.enablePersistence(queuePath),
               "valid queue persistence should restore");
    const auto tasks = restored.tasksSnapshot();
    test.check(tasks.size() == 2, "the folder and its file should be restored");
    if (tasks.size() != 2)
        return;
    ConcurrentMockClient baseClient(std::make_shared<ConcurrencyProbe>());
    configureManager(restored, baseClient, testOptions());
    restored.resumeAll();
    test.check(
        waitForStatus(restored, tasks[1].taskId, TransferTask::Status::Done),
        "the file should be replaced, as its transfer was told to");
}

OPENSCP_TEST(testBatchWaitingPersistence, test) {
    TemporaryDir root;
    const QString queuePath = root.filePath("transfer-queue-v1.json");
    {
        TransferManager manager;
        test.check(manager.enablePersistence(queuePath),
                   "new persistence file should be accepted");
        TransferBatchOptions batch;
        batch.sessionKey = QStringLiteral("saved-site-id");
        batch.batchId = manager.createBatch(batch);
        manager.enqueueRemoteDelete(QStringLiteral("/remote/work"), false,
                                    batch);
        batch.waitForBatch = true;
        manager.enqueueRemoteDelete(QStringLiteral("/remote/after"), false,
                                    batch);
        manager.persistNow();
    }

    QFile queueFile(queuePath);
    test.check(queueFile.open(QIODevice::ReadOnly),
               "queue persistence should create a readable file");
    const QByteArray stored = queueFile.readAll();
    queueFile.close();
    test.check(stored.contains("\"schemaVersion\":2") &&
                   stored.contains("\"waitsForBatch\":true"),
               "tasks waiting for their batch should need the newer schema");

    TransferManager restored;
    test.check(restored.enablePersistence(queuePath),
               "a queue with tasks waiting for their batch should restore");
    const auto tasks = restored.tasksSnapshot();
    test.check(tasks.size() == 2 && !tasks[0].waitsForBatch &&
                   tasks[1].waitsForBatch,
               "restored tasks should keep waiting for their batch");
    if (tasks.size() != 2)
        return;

    restored.setSessionIdentity(QStringLiteral("saved-site-id"));
    ConcurrentMockClient baseClient(std::make_shared<ConcurrencyProbe>());
    const auto options = testOptions();
    restored.setConnectionFactory(
        [&baseClient, options](std::stop_token, std::string &error) {
            return baseClient.openConnection(options, error);
        });
    restored.resumeTask(tasks[1].taskId);
    restored.resumeTask(tasks[0].taskId);
    test.check(
        waitForStatus(restored, tasks[1].taskId, TransferTask::Status::Done),
        "restored batch waiter should run after its prerequisite");
    const auto work = restored.taskSnapshot(tasks[0].taskId);
    const auto waiter = restored.taskSnapshot(tasks[1].taskId);
    test.check(work && waiter && work->status == TransferTask::Status::Done &&
                   waiter->startedAtMs >= work->finishedAtMs,
               "restored batch counts should preserve execution order");
}

OPENSCP_TEST(testDirectoryTaskPersistence, test) {
    TemporaryDir root;
    const QString queuePath = root.filePath("transfer-queue-v1.json");
    const QString localDirectory = root.filePath("empty/local");
    {
        TransferManager manager;
        test.check(manager.enablePersistence(queuePath),
                   "directory persistence fixture should initialize");
        TransferBatchOptions batch;
        batch.sessionKey = QStringLiteral("saved-site-id");
        manager.enqueueLocalDirectory(localDirectory, batch);
        manager.enqueueRemoteDirectory(QStringLiteral("/empty/remote"), batch);
        manager.persistNow();
    }

    TransferManager restored;
    test.check(restored.enablePersistence(queuePath),
               "directory queue tasks should restore");
    const auto tasks = restored.tasksSnapshot();
    test.check(tasks.size() == 2,
               "both local and remote directory tasks should be persisted");
    if (tasks.size() == 2) {
        test.check(tasks[0].type == TransferTask::Type::CreateLocalDirectory &&
                       tasks[0].dst == localDirectory,
                   "local directory task should round-trip without a source");
        test.check(tasks[1].type == TransferTask::Type::CreateRemoteDirectory &&
                       tasks[1].dst == QStringLiteral("/empty/remote"),
                   "remote directory task should round-trip without a source");
    }
}

OPENSCP_TEST(testDeleteTaskPersistence, test) {
    TemporaryDir root;
    const QString queuePath = root.filePath("transfer-queue-v1.json");
    {
        TransferManager manager;
        test.check(manager.enablePersistence(queuePath),
                   "delete persistence fixture should initialize");
        TransferBatchOptions batch;
        batch.sessionKey = QStringLiteral("saved-site-id");
        batch.batchId = manager.createBatch(batch);
        const quint64 first = manager.enqueueRemoteDelete(
            QStringLiteral("/obsolete/file"), false, batch);
        batch.dependsOnTaskId = first;
        manager.enqueueRemoteDelete(QStringLiteral("/obsolete"), true, batch);
        manager.persistNow();
    }

    TransferManager restored;
    test.check(restored.enablePersistence(queuePath),
               "delete queue tasks should restore");
    const auto tasks = restored.tasksSnapshot();
    test.check(tasks.size() == 2,
               "both remote deletion task kinds should be persisted");
    if (tasks.size() == 2) {
        test.check(tasks[0].type == TransferTask::Type::DeleteRemoteFile &&
                       tasks[1].type ==
                           TransferTask::Type::DeleteRemoteDirectory,
                   "remote deletion task types should round-trip");
        test.check(tasks[1].dependsOnTaskId == tasks[0].taskId,
                   "ordered deletion dependencies should round-trip");
    }
}

OPENSCP_TEST(testCorruptPersistenceIsPreserved, test) {
    TemporaryDir root;
    const QString queuePath = root.filePath("transfer-queue-v1.json");
    QFile file(queuePath);
    test.check(file.open(QIODevice::WriteOnly),
               "corrupt queue fixture should be writable");
    const QByteArray corrupt("{ definitely-not-json");
    file.write(corrupt);
    file.close();

    TransferManager manager;
    test.check(!manager.enablePersistence(queuePath),
               "corrupt persistence should fail closed");
    manager.enqueueDownload(QStringLiteral("/remote/new"),
                            root.filePath("new"));
    manager.persistNow();

    test.check(file.open(QIODevice::ReadOnly) && file.readAll() == corrupt,
               "corrupt persistence should never be overwritten");
}

OPENSCP_TEST(testFuturePersistenceIsPreserved, test) {
    TemporaryDir root;
    const QString queuePath = root.filePath("transfer-queue-v1.json");
    QFile file(queuePath);
    const QByteArray future(
        "{\"schemaVersion\":3,\"tasks\":[{\"future\":true}]}");
    test.check(file.open(QIODevice::WriteOnly),
               "future queue fixture should be writable");
    file.write(future);
    file.close();

    TransferManager manager;
    test.check(!manager.enablePersistence(queuePath),
               "future persistence schema should fail closed");
    manager.enqueueDownload(QStringLiteral("/remote/new"),
                            root.filePath("new"));
    manager.persistNow();
    test.check(file.open(QIODevice::ReadOnly) && file.readAll() == future,
               "future persistence schema should never be overwritten");
}

OPENSCP_TEST(testStructurallyInvalidPersistenceFailsClosed, test) {
    TemporaryDir root;
    const QString queuePath = root.filePath("transfer-queue-v1.json");
    const std::array<QByteArray, 5> invalidDocuments{
        QByteArray(
            R"({"schemaVersion":1,"tasks":[{"id":"1","batchId":"1","type":"download","source":"/a","destination":"/b","operation":"copy","conflictPolicy":"ask","phase":"transfer"},{"id":"1","batchId":"1","type":"download","source":"/c","destination":"/d","operation":"copy","conflictPolicy":"ask","phase":"transfer"}]})"),
        QByteArray(
            R"({"schemaVersion":1,"tasks":[{"id":1.5,"batchId":"1","type":"download","source":"/a","destination":"/b","operation":"copy","conflictPolicy":"ask","phase":"transfer"}]})"),
        QByteArray(
            R"({"schemaVersion":1,"tasks":[{"id":"1","batchId":"1","type":"future-task","source":"/a","destination":"/b","operation":"copy","conflictPolicy":"ask","phase":"transfer"}]})"),
        QByteArray(
            R"({"schemaVersion":1,"tasks":[{"id":1,"batchId":"1","type":"download","sessionKey":"site","source":"/a","destination":"/b","resumeHint":false,"speedLimitKBps":0,"attempts":0,"maxAttempts":3,"operation":"copy","conflictPolicy":"ask","phase":"transfer","commitUncertain":false,"queuedAtMs":"1"}]})"),
        QByteArray(
            R"({"schemaVersion":1,"tasks":[{"id":"1","batchId":"1","type":"download","sessionKey":"site","source":"/a","destination":"/b","resumeHint":false,"speedLimitKBps":0,"attempts":0,"maxAttempts":3,"conflictPolicy":"ask","phase":"transfer","commitUncertain":false,"queuedAtMs":"1"}]})")};

    for (const QByteArray &invalid : invalidDocuments) {
        QFile file(queuePath);
        test.check(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
                   "invalid queue fixture should be writable");
        file.write(invalid);
        file.close();

        TransferManager manager;
        test.check(!manager.enablePersistence(queuePath),
                   "invalid queue structure should fail closed without "
                   "throwing");
        test.check(manager.tasksSnapshot().isEmpty(),
                   "an invalid queue must not be partially restored");
        manager.enqueueDownload(QStringLiteral("/remote/new"),
                                root.filePath("new"));
        manager.persistNow();
        test.check(file.open(QIODevice::ReadOnly) && file.readAll() == invalid,
                   "invalid queue persistence must remain untouched");
    }
}

OPENSCP_TEST(testPersistenceUsesDebouncedAutomaticSave, test) {
    TemporaryDir root;
    const QString queuePath = root.filePath("transfer-queue-v1.json");
    TransferManager manager;
    test.check(manager.enablePersistence(queuePath),
               "debounce persistence fixture should initialize");
    manager.enqueueDownload(QStringLiteral("/remote/debounced"),
                            root.filePath("debounced"));
    test.check(!QFileInfo::exists(queuePath),
               "enqueue should not synchronously write the queue file");
    test.check(waitUntil([&] { return QFileInfo::exists(queuePath); }, 1500ms),
               "the 250 ms debounce should automatically persist the queue");
}

OPENSCP_TEST(testShutdownUnblocksConcurrentClearSessionWithoutRace, test) {
    auto probe = std::make_shared<LifecycleProbe>();
    CancelLifecycleClient baseClient(probe);
    auto manager = std::make_unique<TransferManager>();
    manager->setMaxConcurrent(1);
    configureManager(*manager, baseClient, testOptions());
    TemporaryDir destination;

    const quint64 taskId = manager->enqueueDownload(
        QStringLiteral("/remote/shutdown-race"),
        destination.filePath("shutdown"), testBatchOptions());
    test.check(taskId > 0, "enqueued task ID should be valid");
    test.check(waitUntil([&] { return probe->gets.load() == 1; }),
               "worker transfer should start");

    std::atomic<bool> clearFinished{false};
    std::thread clearing([&] {
        manager->clearSession();
        clearFinished.store(true);
    });

    // Concurrently invoke shutdown while clearSession is in flight
    manager->shutdown();

    // Multiple calls to shutdown must be idempotent and safe
    manager->shutdown();

    clearing.join();
    test.check(clearFinished.load(),
               "clearSession should unblock quickly on shutdown");

    // Destructor of manager should run cleanly after shutdown
    manager.reset();
}

OPENSCP_TEST(testBandwidthLimiterExceptionSafetyAndCleanup, test) {
    BandwidthLimiter limiter;
    limiter.setLimitKBps(32);
    test.check(limiter.queuedWaiters() == 0, "initial queue should be empty");

    // 1. Exception thrown during shouldCancel unwinds stack and cleans up
    // waiter via RAII
    bool exceptionCaught = false;
    try {
        [[maybe_unused]] const bool ignored =
            limiter.acquire(1024 * 1024, []() -> bool {
                throw std::runtime_error("Simulated cancel callback exception");
            });
    } catch (const std::runtime_error &) {
        exceptionCaught = true;
    }
    test.check(exceptionCaught, "exception should propagate out of acquire");
    test.check(limiter.queuedWaiters() == 0,
               "waiter should be removed from queue on exception unwind");

    // 2. Cancellation via shouldCancel returning true cleans up waiter
    const bool acquiredCanceled =
        limiter.acquire(1024 * 1024, [] { return true; });
    test.check(!acquiredCanceled, "canceled task should return false");
    test.check(limiter.queuedWaiters() == 0,
               "canceled waiter should be cleaned up from queue");

    // 3. Dynamic limit disable unblocks queued waiters cleanly
    std::atomic<bool> workerFinished{false};
    std::thread worker([&] {
        const bool ok = limiter.acquire(512 * 1024, [] { return false; });
        workerFinished.store(ok);
    });

    test.check(waitUntil([&] { return limiter.queuedWaiters() > 0; }),
               "worker should be queued waiting for rate tokens");

    limiter.setLimitKBps(0);
    worker.join();
    test.check(workerFinished.load(),
               "worker should finish successfully after limit set to 0");
    test.check(limiter.queuedWaiters() == 0,
               "queue should be empty after unblocking");
}

OPENSCP_TEST(testBandwidthLimiterConcurrentFifoFairness, test) {
    BandwidthLimiter limiter;
    limiter.setLimitKBps(64);

    constexpr int kWorkerCount = 4;
    std::atomic<int> completedWorkers{0};
    std::vector<std::thread> workers;
    workers.reserve(kWorkerCount);

    for (int i = 0; i < kWorkerCount; ++i) {
        workers.emplace_back([&] {
            if (limiter.acquire(4096, [] { return false; }))
                completedWorkers.fetch_add(1);
        });
    }

    for (auto &w : workers) {
        w.join();
    }

    test.check(completedWorkers.load() == kWorkerCount,
               "all concurrent workers should acquire tokens successfully");
    test.check(limiter.queuedWaiters() == 0,
               "queue should be completely empty after all workers finish");
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    QCoreApplication::setApplicationName(
        QStringLiteral("openscp-transfer-manager-tests"));
    openscp::test::TestHarness harness("transfer manager");
    return harness.run(argc, argv);
}
