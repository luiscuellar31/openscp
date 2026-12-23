#include "TestHarness.hpp"
#include "logic/transfers/TransferUiController.hpp"

#include <QCoreApplication>

namespace {

TransferTask completedUpload(quint64 id, const QString &destination) {
    TransferTask task;
    task.taskId = id;
    task.type = TransferTask::Type::Upload;
    task.src = QStringLiteral("/local/report.txt");
    task.dst = destination;
    task.status = TransferTask::Status::Done;
    return task;
}

TransferTask queuedUpload(quint64 id, const QString &destination) {
    TransferTask task = completedUpload(id, destination);
    task.status = TransferTask::Status::Queued;
    return task;
}

TransferTask downloadWithStatus(quint64 id, const QString &destination,
                                TransferTask::Status status) {
    TransferTask task;
    task.taskId = id;
    task.type = TransferTask::Type::Download;
    task.src = QStringLiteral("/remote/report.txt");
    task.dst = destination;
    task.status = status;
    return task;
}

OPENSCP_TEST(testCompletionIsNotRepeated, test) {
    openscpui::TransferUiController controller;
    controller.initialize(
        {queuedUpload(1, QStringLiteral("/team/report.txt"))});
    const QVector<TransferTask> completion{
        completedUpload(1, QStringLiteral("/team/report.txt"))};
    const auto first =
        controller.observe(completion, {}, true, QStringLiteral("/team"));
    test.check(first.uploadsInRemoteRoot ==
                       QStringList{QStringLiteral("/team/report.txt")} &&
                   !first.scheduleRemoteRefresh,
               "a completed upload in the visible folder should update its "
               "row");
    test.check(!first.completionMessage.isEmpty(),
               "a newly completed transfer should produce one notification");

    const auto repeated =
        controller.observe(completion, {}, true, QStringLiteral("/team"));
    test.check(!repeated.scheduleRemoteRefresh &&
                   repeated.uploadsInRemoteRoot.isEmpty() &&
                   repeated.completionMessage.isEmpty(),
               "unchanged terminal tasks should not repeat UI effects");
}

// The computer is kept awake meanwhile, so nothing else may count.
OPENSCP_TEST(testOnlyRunningAndRetriedTransfersAreRunning, test) {
    using Status = TransferTask::Status;
    openscpui::TransferUiController controller;
    const auto runningAfter = [&controller](Status status) {
        (void)controller.observe(
            {downloadWithStatus(1, QStringLiteral("/local/a.txt"), status)}, {},
            false, {});
        return controller.transfersRunning();
    };
    for (const Status status :
         {Status::Queued, Status::Paused, Status::WaitingForConnection,
          Status::Done, Status::Error, Status::Canceled, Status::Skipped,
          Status::Warning}) {
        test.check(runningAfter(Status::Running) && !runningAfter(status) &&
                       runningAfter(Status::RetryWaiting) &&
                       !runningAfter(status),
                   "a transfer that stops should not count as running: " +
                       std::to_string(static_cast<int>(status)));
    }
    test.check(runningAfter(Status::Running), "it should run again");
    (void)controller.observe({}, {1}, false, {});
    test.check(!controller.transfersRunning(),
               "a transfer that leaves the queue should not count");
}

OPENSCP_TEST(testRemoteRootBoundaries, test) {
    openscpui::TransferUiController controller;
    const QVector<TransferTask> tasks{
        completedUpload(2, QStringLiteral("/teammate/report.txt"))};
    const auto update =
        controller.observe(tasks, {}, true, QStringLiteral("/team"));
    test.check(!update.scheduleRemoteRefresh &&
                   update.uploadsInRemoteRoot.isEmpty(),
               "similar path prefixes must not cross directory boundaries");
}

OPENSCP_TEST(testBatchNotification, test) {
    openscpui::TransferUiController controller;
    TransferTask download;
    download.taskId = 4;
    download.type = TransferTask::Type::Download;
    download.dst = QStringLiteral("/local/a.txt");
    download.status = TransferTask::Status::Done;
    const QVector<TransferTask> tasks{
        completedUpload(3, QStringLiteral("/remote/a.txt")), download};
    const auto update = controller.observe(tasks, {}, false, {});
    test.check(update.completionMessage.contains(QStringLiteral("2")),
               "simultaneous completions should be summarized once");
    test.check(!update.scheduleRemoteRefresh &&
                   update.uploadsInRemoteRoot.isEmpty(),
               "local mode should not schedule a remote refresh");
}

OPENSCP_TEST(testResetAllowsFreshSessionEffects, test) {
    openscpui::TransferUiController controller;
    const QVector<TransferTask> tasks{
        completedUpload(5, QStringLiteral("/a.txt"))};
    (void)controller.observe(tasks, {}, true, QStringLiteral("/"));
    controller.reset();
    const auto update =
        controller.observe(tasks, {}, true, QStringLiteral("/"));
    test.check(!update.uploadsInRemoteRoot.isEmpty() &&
                   !update.completionMessage.isEmpty(),
               "session reset should discard prior UI observation state");
}

OPENSCP_TEST(testInitializationAndRemovalDeltas, test) {
    openscpui::TransferUiController controller;
    const TransferTask completed =
        completedUpload(6, QStringLiteral("/existing.txt"));
    controller.initialize({completed});
    const auto unchanged =
        controller.observe({completed}, {}, true, QStringLiteral("/"));
    test.check(unchanged.uploadsInRemoteRoot.isEmpty() &&
                   unchanged.completionMessage.isEmpty(),
               "initial terminal tasks should not replay UI effects");

    (void)controller.observe({}, {completed.taskId}, true, QStringLiteral("/"));
    const auto reinserted =
        controller.observe({completed}, {}, true, QStringLiteral("/"));
    test.check(!reinserted.uploadsInRemoteRoot.isEmpty() &&
                   !reinserted.completionMessage.isEmpty(),
               "removal deltas should release per-task observation state");
}

OPENSCP_TEST(testFrequentDeltasStayIncremental, test) {
    openscpui::TransferUiController controller;
    QVector<TransferTask> initial;
    initial.reserve(10'000);
    for (quint64 id = 1; id <= 10'000; ++id)
        initial.push_back(queuedUpload(id, QStringLiteral("/bulk/%1").arg(id)));
    controller.initialize(initial);

    TransferTask changing = initial.back();
    changing.status = TransferTask::Status::Running;
    for (int updateIndex = 0; updateIndex < 1'000; ++updateIndex) {
        changing.progress = updateIndex % 100;
        const auto update =
            controller.observe({changing}, {}, true, QStringLiteral("/bulk"));
        test.check(update.completionMessage.isEmpty() &&
                       update.uploadsInRemoteRoot.isEmpty(),
                   "non-terminal deltas should not produce UI effects");
    }
    changing.status = TransferTask::Status::Done;
    const auto completed =
        controller.observe({changing}, {}, true, QStringLiteral("/bulk"));
    test.check(
        !completed.uploadsInRemoteRoot.isEmpty() &&
            !completed.completionMessage.isEmpty(),
        "one terminal delta should complete independently of queue size");
}

OPENSCP_TEST(testOnlyAnUploadThatAddsAFolderListsTheFolderAgain, test) {
    // Every upload below the visible folder listed it again, which takes
    // seconds for a large folder, though only one that adds a folder to it
    // changes what it shows.
    openscpui::TransferUiController controller;
    const auto listed = [](const QString &name) {
        return name == QStringLiteral("docs");
    };
    const auto intoListed = controller.observe(
        {completedUpload(1, QStringLiteral("/team/docs/2026/report.txt"))}, {},
        true, QStringLiteral("/team"), listed);
    test.check(!intoListed.scheduleRemoteRefresh &&
                   intoListed.uploadsInRemoteRoot.isEmpty(),
               "an upload into a listed folder should change nothing shown");
    const auto newFolder = controller.observe(
        {completedUpload(2, QStringLiteral("/team/photos/beach.jpg"))}, {},
        true, QStringLiteral("/team"), listed);
    test.check(newFolder.scheduleRemoteRefresh &&
                   newFolder.uploadsInRemoteRoot.isEmpty(),
               "an upload that adds a folder should list the folder again");
    const auto fromRoot = controller.observe(
        {completedUpload(3, QStringLiteral("/docs/notes.txt"))}, {}, true,
        QStringLiteral("/"), listed);
    test.check(!fromRoot.scheduleRemoteRefresh,
               "the top folder should apply the same rule");
}

OPENSCP_TEST(testFoldersAndDeletionsShowInTheRemotePanel, test) {
    // An uploaded empty folder did not appear in the panel, and what a
    // synchronization deleted stayed in it, announced as "Download completed".
    openscpui::TransferUiController controller;
    const auto listed = [](const QString &name) {
        return name == QStringLiteral("old.txt");
    };
    quint64 nextId = 0;
    const auto observe = [&](TransferTask::Type type, const QString &path) {
        TransferTask task;
        task.taskId = ++nextId;
        task.type = type;
        task.dst = path;
        task.status = TransferTask::Status::Done;
        const auto update = controller.observe({task}, {}, true,
                                               QStringLiteral("/team"), listed);
        test.check(update.completionMessage.isEmpty(),
                   "only files copied should be announced, not " +
                       path.toStdString());
        return update;
    };
    using Type = TransferTask::Type;
    test.check(
        observe(Type::CreateRemoteDirectory, QStringLiteral("/team/empty"))
            .scheduleRemoteRefresh,
        "a folder created in the visible one should show in it");
    // The name can be a link that was there. Looked up alone, its row became
    // the folder behind it, and deleting that emptied it.
    const auto kept =
        observe(Type::CreateRemoteDirectory, QStringLiteral("/team/old.txt"));
    test.check(!kept.scheduleRemoteRefresh &&
                   kept.uploadsInRemoteRoot.isEmpty(),
               "an entry that was there should keep its row");
    test.check(observe(Type::DeleteRemoteFile, QStringLiteral("/team/old.txt"))
                   .scheduleRemoteRefresh,
               "a deletion in the visible folder should list it again");
    test.check(
        !observe(Type::DeleteRemoteDirectory,
                 QStringLiteral("/team/old.txt/inner"))
                .scheduleRemoteRefresh &&
            !observe(Type::DeleteRemoteFile,
                     QStringLiteral("/team/already-gone.txt"))
                 .scheduleRemoteRefresh &&
            !observe(Type::DeleteRemoteFile, QStringLiteral("/other/old.txt"))
                 .scheduleRemoteRefresh &&
            !observe(Type::DeleteLocalFile, QStringLiteral("/team/old.txt"))
                 .scheduleRemoteRefresh,
        "a deletion the panel does not show should list nothing");
}

OPENSCP_TEST(testDownloadOpenIntentFollowsTaskLifecycle, test) {
    openscpui::TransferUiController controller;
    const QString localPath = QStringLiteral("/local/report.txt");
    controller.openDownloadWhenCompleted(20);

    const auto running = controller.observe(
        {downloadWithStatus(20, localPath, TransferTask::Status::Running)}, {},
        false, {});
    test.check(running.completedDownloadPathsToOpen.isEmpty(),
               "an active download must not open prematurely");

    const auto completed = controller.observe(
        {downloadWithStatus(20, localPath, TransferTask::Status::Done)}, {},
        false, {});
    test.check(completed.completedDownloadPathsToOpen == QStringList{localPath},
               "a successful tracked task should request opening once");

    const auto repeated = controller.observe(
        {downloadWithStatus(20, localPath, TransferTask::Status::Done)}, {},
        false, {});
    test.check(repeated.completedDownloadPathsToOpen.isEmpty(),
               "a completed task must not request opening twice");
}

OPENSCP_TEST(testDownloadOpenIntentOpensTheFinalDestination, test) {
    // "Rename" on a conflict downloads to "report (1).txt"; the requested
    // path still holds the old copy.
    openscpui::TransferUiController controller;
    controller.openDownloadWhenCompleted(24);
    const QString renamed = QStringLiteral("/local/report (1).txt");
    const auto completed = controller.observe(
        {downloadWithStatus(24, renamed, TransferTask::Status::Done)}, {},
        false, {});
    test.check(completed.completedDownloadPathsToOpen == QStringList{renamed},
               "a renamed download should open where it was saved");
}

OPENSCP_TEST(testDownloadOpenIntentClearsOnFailureRemovalAndReset, test) {
    openscpui::TransferUiController controller;
    const QString localPath = QStringLiteral("/local/report.txt");

    controller.openDownloadWhenCompleted(21);
    const auto failed = controller.observe(
        {downloadWithStatus(21, localPath, TransferTask::Status::Error)}, {},
        false, {});
    test.check(failed.completedDownloadPathsToOpen.isEmpty(),
               "failed downloads must clear intent without opening");

    controller.openDownloadWhenCompleted(22);
    (void)controller.observe({}, {22}, false, {});
    const auto removedThenCompleted = controller.observe(
        {downloadWithStatus(22, localPath, TransferTask::Status::Done)}, {},
        false, {});
    test.check(removedThenCompleted.completedDownloadPathsToOpen.isEmpty(),
               "removed tasks must release their pending open intent");

    controller.openDownloadWhenCompleted(23);
    controller.reset();
    const auto resetThenCompleted = controller.observe(
        {downloadWithStatus(23, localPath, TransferTask::Status::Done)}, {},
        false, {});
    test.check(resetThenCompleted.completedDownloadPathsToOpen.isEmpty(),
               "reset must not retain open intent across sessions");
}

} // namespace

int main(int argc, char **argv) {
    openscp::test::TestHarness harness("transfer UI controller");
    return harness.runWithApplication<QCoreApplication>(argc, argv);
}
