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
    test.check(!first.report.text.isEmpty(),
               "a newly completed transfer should produce one notification");

    const auto repeated =
        controller.observe(completion, {}, true, QStringLiteral("/team"));
    test.check(!repeated.scheduleRemoteRefresh &&
                   repeated.uploadsInRemoteRoot.isEmpty() &&
                   repeated.report.text.isEmpty(),
               "unchanged terminal tasks should not repeat UI effects");

    TransferTask moved = completedUpload(2, QStringLiteral("/team/moved.txt"));
    moved.status = TransferTask::Status::Warning;
    moved.phase = TransferPhase::DeleteSource;
    test.check(
        controller.observe({moved}, {}, true, QStringLiteral("/team"))
                .uploadsInRemoteRoot ==
            QStringList{QStringLiteral("/team/moved.txt")},
        "a moved file should show even if its original could not be deleted");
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
    test.check(update.report.text == QStringLiteral("Transferred 2 files"),
               "simultaneous completions should be summarized once: " +
                   update.report.text.toStdString());
    test.check(!update.scheduleRemoteRefresh &&
                   update.uploadsInRemoteRoot.isEmpty(),
               "local mode should not schedule a remote refresh");
}

OPENSCP_TEST(testANewConnectionDoesNotRepeatWhatEnded, test) {
    openscpui::TransferUiController controller;
    const QVector<TransferTask> tasks{
        completedUpload(5, QStringLiteral("/a.txt"))};
    (void)controller.observe(tasks, {}, true, QStringLiteral("/"));
    controller.reset();
    const auto update =
        controller.observe(tasks, {}, true, QStringLiteral("/"));
    test.check(update.uploadsInRemoteRoot.isEmpty() &&
                   update.report.text.isEmpty(),
               "an upload of the connection before should not be told again");
}

OPENSCP_TEST(testInitializationAndRemovalDeltas, test) {
    openscpui::TransferUiController controller;
    const TransferTask completed =
        completedUpload(6, QStringLiteral("/existing.txt"));
    controller.initialize({completed});
    const auto unchanged =
        controller.observe({completed}, {}, true, QStringLiteral("/"));
    test.check(unchanged.uploadsInRemoteRoot.isEmpty() &&
                   unchanged.report.text.isEmpty(),
               "initial terminal tasks should not replay UI effects");

    (void)controller.observe({}, {completed.taskId}, true, QStringLiteral("/"));
    const auto reinserted =
        controller.observe({completed}, {}, true, QStringLiteral("/"));
    test.check(!reinserted.uploadsInRemoteRoot.isEmpty() &&
                   !reinserted.report.text.isEmpty(),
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
        test.check(update.report.text.isEmpty() &&
                       update.uploadsInRemoteRoot.isEmpty(),
                   "non-terminal deltas should not produce UI effects");
    }
    changing.status = TransferTask::Status::Done;
    const auto completed =
        controller.observe({changing}, {}, true, QStringLiteral("/bulk"));
    test.check(
        !completed.uploadsInRemoteRoot.isEmpty() &&
            !completed.report.text.isEmpty(),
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
    // synchronization deleted stayed in it.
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
        return controller.observe({task}, {}, true, QStringLiteral("/team"),
                                  listed);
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

// A single file was announced by its name even when it was the last of many,
// and nothing told how many had failed or been skipped.
OPENSCP_TEST(testTheReportCountsWhatTheTransfersDid, test) {
    using openscpui::ActionResult;
    using Status = TransferTask::Status;
    using Type = TransferTask::Type;
    openscpui::TransferUiController controller;
    quint64 nextId = 0;
    quint64 batch = 0;
    openscpui::ActionReport report;
    const auto end = [&](Type type, const QString &path, Status status,
                         const QString &error = {}) {
        TransferTask task;
        task.taskId = ++nextId;
        task.batchId = batch;
        task.type = type;
        task.src = task.dst = path;
        task.status = status;
        task.error = error;
        report = controller.observe({task}, {}, false, {}).report;
    };
    const auto says = [&](const char *text, ActionResult result) {
        test.check(report.text == QString::fromUtf8(text) &&
                       report.result == result,
                   "it should say \"" + std::string(text) +
                       "\": " + report.text.toStdString());
    };
    // What someone starts once the queue is at rest.
    const auto startBatch = [&] {
        controller.startNewReport();
        ++batch;
    };
    const QString folder = QStringLiteral("/srv/photos");
    const QString first = QStringLiteral("/srv/photos/a.jpg");
    const QString second = QStringLiteral("/srv/photos/b.jpg");
    end(Type::CreateRemoteDirectory, folder, Status::Done);
    says("Created the folder photos", ActionResult::Done);
    end(Type::Upload, first, Status::Done);
    says("Uploaded a.jpg", ActionResult::Done);
    end(Type::Upload, second, Status::Done);
    says("Uploaded 2 files", ActionResult::Done);
    end(Type::Upload, second, Status::Error, QStringLiteral("Disk full"));
    says("Uploaded 2 files, 1 failed", ActionResult::Failed);
    test.check(report.detail == QStringLiteral("b.jpg: Disk full"),
               "it should name what failed and why: " +
                   report.detail.toStdString());
    end(Type::Upload, first, Status::Canceled);
    end(Type::Upload, first, Status::Skipped);
    says("Uploaded 2 files, 1 failed, 1 canceled, 1 skipped",
         ActionResult::Failed);

    startBatch();
    end(Type::Download, first, Status::Error, QStringLiteral("Gone"));
    says("Could not download a.jpg", ActionResult::Failed);
    test.check(report.detail == QStringLiteral("Gone"),
               "a failure already named should only add its reason: " +
                   report.detail.toStdString());
    end(Type::Download, second, Status::Error);
    says("2 transfers failed", ActionResult::Failed);

    // One that waited for another that failed did not run.
    TransferTask waiting;
    waiting.taskId = ++nextId;
    waiting.batchId = batch;
    waiting.status = Status::Skipped;
    waiting.skippedByFailedDependency = true;
    report = controller.observe({waiting}, {}, false, {}).report;
    says("3 transfers failed", ActionResult::Failed);

    // Tried again, it is no longer one of them.
    waiting.status = Status::Queued;
    test.check(
        controller.observe({waiting}, {}, false, {}).report.text.isEmpty(),
        "a transfer that has not ended should not be told");
    end(Type::Download, second, Status::Done);
    says("Downloaded b.jpg, 2 failed", ActionResult::Failed);

    startBatch();
    end(Type::Upload, first, Status::Canceled);
    end(Type::Upload, second, Status::Canceled);
    says("2 transfers canceled", ActionResult::Canceled);
    startBatch();
    end(Type::Upload, first, Status::Skipped);
    end(Type::Upload, second, Status::Skipped);
    says("Skipped 2 items", ActionResult::Canceled);
    startBatch();
    end(Type::DeleteRemoteFile, first, Status::Done);
    says("Deleted a.jpg", ActionResult::Done);
    end(Type::DeleteRemoteFile, second, Status::Done);
    says("Made 2 changes", ActionResult::Done);
}

// Moving to the server from macOS or Linux leaves the originals to the user,
// and every one of them was told as a transfer that failed.
OPENSCP_TEST(testWhatHasToBeCheckedDidNotFail, test) {
    using openscpui::ActionResult;
    using Status = TransferTask::Status;
    openscpui::TransferUiController controller;
    TransferTask task;
    task.type = TransferTask::Type::Upload;
    openscpui::ActionReport report;
    const auto end = [&](const char *name, Status status, const char *why = "",
                         TransferPhase phase = TransferPhase::Finished) {
        ++task.taskId;
        task.src = task.dst = QStringLiteral("/srv/") + QLatin1String(name);
        task.status = status;
        task.phase = phase;
        task.error = QLatin1String(why);
        report = controller.observe({task}, {}, false, {}).report;
    };
    const auto move = [&](const char *name) {
        end(name, Status::Warning, "Still here", TransferPhase::DeleteSource);
    };
    const auto says = [&](const char *text, const char *detail,
                          ActionResult result) {
        test.check(report.text == QLatin1String(text) &&
                       report.detail == QLatin1String(detail) &&
                       report.result == result,
                   "it should say \"" + std::string(text) + "\" and \"" +
                       detail + "\": " + report.text.toStdString() + " / " +
                       report.detail.toStdString());
    };
    move("a.jpg");
    says("Uploaded a.jpg", "Still here", ActionResult::Warning);
    // The deletion of the original is tried again, and fails again.
    task.status = Status::Queued;
    (void)controller.observe({task}, {}, false, {});
    --task.taskId;
    move("a.jpg");
    says("Uploaded a.jpg", "Still here", ActionResult::Warning);
    move("b.jpg");
    says("Uploaded 2 files, 2 to check", "a.jpg: Still here",
         ActionResult::Warning);
    end("c.jpg", Status::Error, "Disk full");
    says("Uploaded 2 files, 1 failed, 2 to check", "c.jpg: Disk full",
         ActionResult::Failed);

    // The server did not confirm these, so they may not be there.
    ++task.batchId;
    controller.startNewReport();
    end("a.jpg", Status::Warning, "No answer");
    says("Check a.jpg", "No answer", ActionResult::Warning);
    end("b.jpg", Status::Warning, "No answer");
    says("2 transfers to check", "a.jpg: No answer", ActionResult::Warning);
    end("c.jpg", Status::Done);
    says("Uploaded c.jpg, 2 to check", "a.jpg: No answer",
         ActionResult::Warning);
}

// After a pause, or the next connection, the rest of a batch ended as if none
// of its transfers had failed before.
OPENSCP_TEST(testABatchGoesOnWithWhatItHadDone, test) {
    using openscpui::ActionResult;
    using Status = TransferTask::Status;
    openscpui::TransferUiController controller;
    quint64 nextId = 0;
    const auto end = [&](quint64 batch, const char *name, Status status) {
        TransferTask task;
        task.type = TransferTask::Type::Upload;
        task.taskId = ++nextId;
        task.batchId = batch;
        task.src = task.dst = QStringLiteral("/srv/") + QLatin1String(name);
        task.status = status;
        return controller.observe({task}, {}, false, {}).report.text;
    };
    // Someone tries again one that failed, and now it goes well.
    const auto tryAgain = [&](quint64 batch, quint64 taskId, const char *name) {
        TransferTask task;
        task.type = TransferTask::Type::Upload;
        task.taskId = taskId;
        task.batchId = batch;
        task.src = task.dst = QStringLiteral("/srv/") + QLatin1String(name);
        (void)controller.observe({task}, {}, false, {});
        task.status = Status::Done;
        return controller.observe({task}, {}, false, {}).report;
    };
    const auto check = [&](const QString &said, const char *expected) {
        test.check(said == QLatin1String(expected),
                   "it should say \"" + std::string(expected) +
                       "\": " + said.toStdString());
    };
    check(end(1, "a.jpg", Status::Error), "Could not upload a.jpg");
    controller.startNewReport();
    check(end(2, "other.txt", Status::Done), "Uploaded other.txt");
    controller.startNewReport();
    check(end(1, "b.jpg", Status::Done), "Uploaded b.jpg, 1 failed");
    controller.reset();
    check(end(1, "c.jpg", Status::Done), "Uploaded 2 files, 1 failed");
    // Batches that overlap are told together.
    check(end(3, "folder.zip", Status::Skipped),
          "Uploaded 2 files, 1 failed, 1 skipped");
    check(end(2, "last.txt", Status::Done),
          "Uploaded 4 files, 1 failed, 1 skipped");

    // The one that failed is tried again, also after another connection.
    controller.reset();
    check(tryAgain(1, 1, "a.jpg").text, "Uploaded 3 files");

    // That one goes well does not hide that another failed. Its reason is in
    // the queue, as only the one of the first is known here.
    controller.startNewReport();
    const quint64 firstFailed = nextId + 1;
    check(end(4, "d.jpg", Status::Error), "Could not upload d.jpg");
    check(end(4, "e.jpg", Status::Error), "2 transfers failed");
    const auto report = tryAgain(4, firstFailed, "d.jpg");
    check(report.text, "Uploaded d.jpg, 1 failed");
    test.check(report.detail.isEmpty(),
               "it should not give the reason of the one that went well: " +
                   report.detail.toStdString());

    // Once the queue is at rest, what runs later in a batch that had ended,
    // such as deleting an incomplete file, does not tell its failure again.
    check(end(5, "f.jpg", Status::Error), "Uploaded d.jpg, 2 failed");
    controller.endReport({5});
    check(end(4, "g.jpg", Status::Done), "Uploaded g.jpg");
    controller.startNewReport();
    check(end(5, "h.jpg", Status::Done), "Uploaded h.jpg, 1 failed");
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
