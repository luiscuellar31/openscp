#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/remote/RemoteActionController.hpp"
#include "logic/remote/RemoteOperationController.hpp"
#include "mock/MockSftpClient.hpp"

#include <QApplication>
#include <QMessageBox>
#include <QStatusBar>
#include <QTimer>

#include <atomic>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>

namespace {

using openscp::testsupport::waitUntil;

OPENSCP_TEST(testDisconnectedState, test) {
    openscp::ProtocolCapabilities capabilities;
    capabilities.can_upload = true;
    capabilities.can_delete = true;
    const auto result =
        openscpui::RemoteActionController::availability(capabilities, false);
    test.check(!result.canMutate && !result.canUpload && !result.canDelete,
               "disconnected sessions should disable every remote action");
}

OPENSCP_TEST(testIndependentCapabilities, test) {
    openscp::ProtocolCapabilities capabilities;
    capabilities.can_mkdir = true;
    capabilities.can_rename = true;
    const auto result =
        openscpui::RemoteActionController::availability(capabilities);
    test.check(result.canMutate && result.canCreateDirectory &&
                   result.canRename,
               "supported mutations should be exposed independently");
    test.check(!result.canUpload && !result.canCreateFile &&
                   !result.canDelete && !result.canMoveToLocal,
               "unsupported actions should remain disabled");
}

OPENSCP_TEST(testMoveRequiresDownloadAndDelete, test) {
    openscp::ProtocolCapabilities capabilities;
    capabilities.can_download = true;
    auto result = openscpui::RemoteActionController::availability(capabilities);
    test.check(!result.canMoveToLocal,
               "download alone is insufficient for a remote move");

    capabilities.can_delete = true;
    result = openscpui::RemoteActionController::availability(capabilities);
    test.check(result.canMoveToLocal,
               "remote move should require both download and delete");
}

OPENSCP_TEST(testFolderDeletionRemovesLinks, test) {
    using openscpui::RemoteActionController;
    const auto folder = RemoteActionController::deleteRequest(
        QStringLiteral("/srv"), {QStringLiteral("app"), true});
    test.check(folder.path == QStringLiteral("/srv/app") && folder.recursive &&
                   !folder.traversal.skipSymlinks,
               "deleting a folder should delete the links inside it");

    const auto file = RemoteActionController::deleteRequest(
        QStringLiteral("/srv"), {QStringLiteral("current"), false});
    test.check(file.path == QStringLiteral("/srv/current") && !file.recursive,
               "deleting a file or link should not walk a tree");

    // Its parent's contents would be deleted instead.
    const auto blank = RemoteActionController::deleteRequest(
        QStringLiteral("/srv"), {QStringLiteral(" "), true});
    test.check(blank.path == QStringLiteral("/srv/ "),
               "deleting a folder named with a space should delete only it");
}

// Loses its connection once the server is gone.
class LosingClient final : public openscp::MockSftpClient {
    public:
    explicit LosingClient(const std::atomic_bool &online) : online_(online) {}
    bool isConnected() const override { return online_.load(); }

    private:
    const std::atomic_bool &online_;
};

OPENSCP_TEST(testALostConnectionIsReportedOnce, test) {
    std::atomic_bool online{true};
    RemoteOperationController operations;
    operations.installSession(std::make_unique<LosingClient>(online),
                              [](std::stop_token, std::string &error)
                                  -> std::unique_ptr<openscp::RemoteClient> {
                                  error = "Network is unreachable";
                                  return nullptr;
                              });
    openscpui::RemoteActionController actions;
    openscpui::RemoteActionController::Context context;
    context.operations = &operations;
    actions.setContext(context);
    // hasRequestedSession() is true before the worker takes the session, which
    // would then be lost before the command starts.
    bool started = false;
    QObject::connect(&operations, &RemoteOperationController::statCompleted,
                     &actions, [&] { started = true; });
    operations.submit(RemoteOperationController::StatRequest{"/"});
    test.check(waitUntil([&] { return started; }), "the session should start");

    int lost = 0;
    int boxes = 0;
    bool finished = false;
    QObject::connect(&operations, &RemoteOperationController::sessionLost,
                     &actions, [&] { ++lost; });
    QObject::connect(&operations, &RemoteOperationController::mutationCompleted,
                     &actions, [&] { finished = true; });
    QTimer closer;
    QObject::connect(&closer, &QTimer::timeout, &actions, [&] {
        if (auto *box = qobject_cast<QMessageBox *>(
                QApplication::activeModalWidget())) {
            ++boxes;
            box->close();
        }
    });
    closer.start(5);
    online.store(false);
    actions.createDirectory(QStringLiteral("/srv"), QStringLiteral("logs"));
    test.check(waitUntil([&] { return finished; }) && lost == 1 && boxes == 0,
               "only the window should report the lost connection, not also a "
               "box about the folder");
}

// The only words that tell a wrong folder or a selection too large.
OPENSCP_TEST(testADeletionSaysWhatWouldGo, test) {
    const std::atomic_bool online{true};
    RemoteOperationController operations;
    operations.installSession(std::make_unique<LosingClient>(online));
    openscpui::RemoteActionController actions;
    openscpui::RemoteActionController::Context context;
    context.operations = &operations;
    actions.setContext(context);
    test.check(waitUntil([&] { return operations.hasRequestedSession(); }),
               "the session should start");
    const auto question =
        [&](const QVector<openscpui::RemoteActionController::Entry> &entries) {
            QString text;
            QTimer::singleShot(0, &actions, [&text] {
                if (auto *box = qobject_cast<QMessageBox *>(
                        QApplication::activeModalWidget())) {
                    text = box->text() + u'\n' + box->informativeText();
                    box->done(QMessageBox::Cancel);
                }
            });
            actions.remove(QStringLiteral("/srv"), entries);
            return text;
        };
    const QString one = question({{QStringLiteral("app"), true}});
    test.check(one.endsWith(QStringLiteral("\n/srv/app")),
               "the question should name the only item: " + one.toStdString());
    const QString several = question(
        {{QStringLiteral("app"), true}, {QStringLiteral("log"), false}});
    test.check(several.contains(QStringLiteral("2 items")) &&
                   several.endsWith(QStringLiteral("\n/srv")),
               "the question should count the items and name their folder: " +
                   several.toStdString());
}

std::unique_ptr<openscp::MockSftpClient>
connectedClient(openscp::test::TestContext &test) {
    auto client = std::make_unique<openscp::MockSftpClient>();
    openscp::SessionOptions options;
    options.host = "demo.example";
    options.username = "tester";
    std::string error;
    test.check(client->connect(options, error), error);
    return client;
}

// A link to "/" would change the permissions of the whole server.
OPENSCP_TEST(testPermissionsDoNotGoThroughALink, test) {
    RemoteOperationController operations;
    operations.installSession(connectedClient(test));
    openscpui::RemoteActionController actions;
    openscpui::RemoteActionController::Context context;
    context.operations = &operations;
    std::optional<bool> offeredAsFolder;
    context.requestPermissions = [&](const QString &, std::uint32_t,
                                     bool isDirectory) {
        offeredAsFolder = isDirectory;
        return openscpui::RemoteActionController::PermissionSelection{0700,
                                                                      true};
    };
    actions.setContext(context);
    std::optional<quint64> changed;
    QObject::connect(
        &operations, &RemoteOperationController::mutationCompleted, &actions,
        [&](const RemoteOperationController::MutationResult &result) {
            changed = result.affectedEntries;
        });
    const auto change = [&](bool isDirectory) {
        changed.reset();
        actions.changePermissions(QStringLiteral("/home"),
                                  {QStringLiteral("demo"), isDirectory});
        return waitUntil([&] { return changed.has_value(); });
    };
    test.check(change(true) && offeredAsFolder == true && changed > 1U,
               "a folder should be changed with all it holds");
    test.check(change(false) && offeredAsFolder == false && changed == 1U,
               "a link to a folder should change only that folder");
}

// A message that lasted a few seconds told that a file was created and nothing
// told the rest, and the one that said "Checking remote file…" stayed after
// the question was declined.
OPENSCP_TEST(testTheStatusBarLearnsHowEachActionEnded, test) {
    using openscpui::ActionResult;
    RemoteOperationController operations;
    operations.installSession(connectedClient(test));
    QStatusBar statusBar;
    openscpui::RemoteActionController actions;
    openscpui::RemoteActionController::Context context;
    context.operations = &operations;
    context.statusBar = &statusBar;
    std::optional<openscpui::ActionReport> report;
    context.actionEnded = [&](const openscpui::ActionReport &ended) {
        report = ended;
    };
    context.requestPermissions = [](const QString &, std::uint32_t, bool) {
        return openscpui::RemoteActionController::PermissionSelection{0600,
                                                                      false};
    };
    actions.setContext(context);
    QMessageBox::StandardButton answer = QMessageBox::No;
    int boxes = 0;
    QTimer answers;
    QObject::connect(&answers, &QTimer::timeout, &actions, [&] {
        if (auto *box = qobject_cast<QMessageBox *>(
                QApplication::activeModalWidget())) {
            ++boxes;
            box->done(answer);
        }
    });
    answers.start(5);

    const QString home = QStringLiteral("/home");
    const QString file = QStringLiteral("notes.md");
    actions.createFile(home, file);
    test.check(waitUntil([&] { return boxes == 1; }) &&
                   statusBar.currentMessage().isEmpty() && !report,
               "a file that is not replaced should leave no message: " +
                   statusBar.currentMessage().toStdString());

    answer = QMessageBox::Yes;
    const auto ends = [&](const char *text, ActionResult result) {
        test.check(waitUntil([&] { return report.has_value(); }) &&
                       report->text == QString::fromLatin1(text) &&
                       report->result == result,
                   "it should say \"" + std::string(text) + "\": " +
                       (report ? report->text.toStdString() : "nothing"));
        report.reset();
    };
    actions.createDirectory(home, QStringLiteral("logs"));
    ends("Created the folder logs", ActionResult::Done);
    // The mock takes no uploads.
    actions.createFile(home, QStringLiteral("draft.md"));
    ends("Could not create the file draft.md", ActionResult::Failed);
    actions.changePermissions(home, {file, false});
    ends("Changed the permissions of notes.md", ActionResult::Done);
    actions.rename(home, file, QStringLiteral("final.md"));
    ends("Renamed notes.md to final.md", ActionResult::Done);
    actions.rename(home, file, QStringLiteral("other.md"));
    ends("Could not rename notes.md", ActionResult::Failed);
    actions.remove(home, {{QStringLiteral("final.md"), false}});
    ends("Deleted final.md", ActionResult::Done);
    actions.remove(home, {{QStringLiteral("logs"), true}, {file, false}});
    ends("Deleted 1 items, 1 failed", ActionResult::Failed);
}

// Deletes the first thing it is asked to and nothing else.
class StuckClient final : public openscp::MockSftpClient {
    public:
    bool removeFile(const std::string &path, std::string &error) override {
        return allows(error) && MockSftpClient::removeFile(path, error);
    }
    bool removeDir(const std::string &path, std::string &error) override {
        return allows(error) && MockSftpClient::removeDir(path, error);
    }

    private:
    bool allows(std::string &error) {
        if (!std::exchange(used_, true))
            return true;
        error = "The disk is read-only.";
        return false;
    }

    bool used_ = false;
};

// "Could not delete demo" hid that part of what it held was gone.
OPENSCP_TEST(testAPartialDeletionSaysSo, test) {
    auto client = std::make_unique<StuckClient>();
    openscp::SessionOptions options;
    options.host = "demo.example";
    options.username = "tester";
    std::string error;
    test.check(client->connect(options, error), error);
    RemoteOperationController operations;
    operations.installSession(std::move(client));
    openscpui::RemoteActionController actions;
    openscpui::RemoteActionController::Context context;
    context.operations = &operations;
    std::optional<openscpui::ActionReport> report;
    context.actionEnded = [&](const openscpui::ActionReport &ended) {
        report = ended;
    };
    actions.setContext(context);
    QTimer answers;
    QObject::connect(&answers, &QTimer::timeout, &actions, [] {
        if (auto *box =
                qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
            box->done(QMessageBox::Yes);
    });
    answers.start(5);
    actions.remove(QStringLiteral("/home"), {{QStringLiteral("demo"), true}});
    test.check(waitUntil([&] { return report.has_value(); }) &&
                   report->text == QStringLiteral("Could not delete demo") &&
                   report->detail ==
                       QStringLiteral("Part of the contents was already "
                                      "deleted.\nThe disk is read-only."),
               "it should say that part of the folder is gone: " +
                   (report ? report->detail.toStdString() : "nothing"));
}

// The name alone does not say in which folder a file would be emptied.
OPENSCP_TEST(testANewFileNamesTheOneItWouldReplace, test) {
    RemoteOperationController operations;
    operations.installSession(connectedClient(test));
    openscpui::RemoteActionController actions;
    openscpui::RemoteActionController::Context context;
    context.operations = &operations;
    actions.setContext(context);
    QString question;
    QTimer answers;
    QObject::connect(&answers, &QTimer::timeout, &actions, [&question] {
        if (auto *box = qobject_cast<QMessageBox *>(
                QApplication::activeModalWidget())) {
            question = box->text();
            box->done(QMessageBox::No);
        }
    });
    answers.start(5);
    actions.createFile(QStringLiteral("/home"), QStringLiteral("notes.md"));
    test.check(waitUntil([&] { return !question.isEmpty(); }) &&
                   question.contains(QStringLiteral("/home/notes.md")),
               "the question should name the whole path: " +
                   question.toStdString());
}

} // namespace

int main(int argc, char **argv) {
    openscp::test::TestHarness harness("remote action controller");
    return harness.runWithApplication<QApplication>(argc, argv);
}
