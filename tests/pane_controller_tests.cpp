#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/navigation/PaneController.hpp"
#include "logic/remote/RemoteModel.hpp"
#include "logic/remote/RemoteOperationController.hpp"
#include "mock/MockSftpClient.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QLineEdit>
#include <QListWidget>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeView>

#include <algorithm>
#include <memory>

namespace {

using openscp::testsupport::waitUntil;

// Searches the subfolders for `pattern` and returns the paths of the results,
// a folder's with a slash at the end.
QStringList searchSubfolders(openscpui::PaneController &controller,
                             openscpui::PaneController::SearchContext context,
                             const QString &pattern) {
    QWidget window;
    QTreeView view(&window);
    QStandardItemModel model;
    view.setModel(&model);
    QStatusBar statusBar(&window);
    context.dialogParent = &window;
    context.view = &view;
    context.statusBar = &statusBar;
    context.panelLabel = QStringLiteral("Panel");

    QStringList found;
    QTimer answers;
    QObject::connect(&answers, &QTimer::timeout, &answers, [&] {
        auto *dialog =
            qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        if (auto *results = dialog->findChild<QListWidget *>()) {
            for (int row = 0; row < results->count(); ++row)
                found.append(results->item(row)->text());
            dialog->reject();
            return;
        }
        auto *field = dialog->findChild<QLineEdit *>();
        auto *subfolders = dialog->findChild<QCheckBox *>();
        if (!field || !subfolders)
            return;
        field->setText(pattern);
        subfolders->setChecked(true);
        dialog->accept();
    });
    answers.start(5);
    controller.search(context);
    waitUntil([&] { return !statusBar.currentMessage().isEmpty(); });
    std::sort(found.begin(), found.end());
    found.append(statusBar.currentMessage());
    return found;
}

OPENSCP_TEST(testLiteralPattern, test) {
    QString error;
    const auto expression = openscpui::PaneController::compileSearchPattern(
        QStringLiteral("report"), &error);
    test.check(expression.isValid() && error.isEmpty(),
               "literal search patterns should compile");
    test.check(expression.match(QStringLiteral("Annual REPORT.pdf")).hasMatch(),
               "literal searches should be substring and case insensitive");
}

OPENSCP_TEST(testWildcardPattern, test) {
    const auto expression = openscpui::PaneController::compileSearchPattern(
        QStringLiteral("report-??.pdf"));
    test.check(expression.match(QStringLiteral("report-01.pdf")).hasMatch(),
               "question-mark wildcards should match one character");
    test.check(
        !expression.match(QStringLiteral("old-report-01.pdf")).hasMatch(),
        "wildcard searches should remain anchored");
}

OPENSCP_TEST(testRegularExpression, test) {
    const auto expression = openscpui::PaneController::compileSearchPattern(
        QStringLiteral("^invoice_[0-9]+\\.csv$"));
    test.check(expression.match(QStringLiteral("invoice_42.csv")).hasMatch(),
               "explicit regular expressions should remain supported");
    test.check(!expression.match(QStringLiteral("invoice_x.csv")).hasMatch(),
               "regular-expression constraints should be preserved");
}

OPENSCP_TEST(testInvalidExpression, test) {
    QString error;
    const auto expression = openscpui::PaneController::compileSearchPattern(
        QStringLiteral("[unfinished"), &error);
    test.check(!expression.isValid() && !error.isEmpty(),
               "invalid regular expressions should return their error");
}

OPENSCP_TEST(testSearchInLocalSubfolders, test) {
    QTemporaryDir folder;
    const QDir base(folder.path());
    test.check(base.mkpath(QStringLiteral("docs/reports")),
               "the search needs its folders");
    for (const char *name : {"report.txt", "docs/Report-2.pdf", "docs/notes",
                             "docs/reports/last"}) {
        QFile file(base.filePath(QString::fromLatin1(name)));
        test.check(file.open(QIODevice::WriteOnly), name);
    }

    openscpui::PaneController controller;
    openscpui::PaneController::SearchContext context;
    context.localBasePath = folder.path();
    const QStringList found =
        searchSubfolders(controller, context, QStringLiteral("report"));
    test.check(found == QStringList({QStringLiteral("docs/Report-2.pdf"),
                                     QStringLiteral("docs/reports/"),
                                     QStringLiteral("report.txt"),
                                     QStringLiteral("Found 3 recursive matches "
                                                    "in Panel.")}),
               "a search should find files and folders below a local folder: " +
                   found.join(QStringLiteral(", ")).toStdString());
    test.check(searchSubfolders(controller, context, QStringLiteral("absent"))
                       .constFirst() ==
                   QStringLiteral("No recursive matches found in Panel."),
               "a search without results should say so");

#ifndef Q_OS_WIN
    const QString spaced = QStringLiteral("ends in a space ");
    test.check(base.mkpath(spaced + QStringLiteral("/report")),
               "the search needs its folder");
    context.localBasePath = base.filePath(spaced);
    test.check(searchSubfolders(controller, context, QStringLiteral("report"))
                       .constFirst() == QStringLiteral("report/"),
               "a search should reach a folder whose name ends in a space");
#endif
}

// It listed them with the panel hiding them, and the remote search did not.
OPENSCP_TEST(testLocalSearchHidesWhatThePanelHides, test) {
#ifdef Q_OS_WIN
    test.skip("a dot does not hide a file on Windows");
#else
    QTemporaryDir folder;
    const QDir base(folder.path());
    test.check(base.mkpath(QStringLiteral(".cache")), "a hidden folder");
    for (const char *name : {".report", ".cache/report", "report"}) {
        QFile file(base.filePath(QString::fromLatin1(name)));
        test.check(file.open(QIODevice::WriteOnly), name);
    }
    openscpui::PaneController controller;
    openscpui::PaneController::SearchContext context;
    context.localBasePath = folder.path();
    const QStringList visible =
        searchSubfolders(controller, context, QStringLiteral("report"));
    test.check(visible.size() == 2 &&
                   visible.constFirst() == QStringLiteral("report"),
               "a search should leave out what the panel hides: " +
                   visible.join(QStringLiteral(", ")).toStdString());
    context.includeHidden = true;
    test.check(searchSubfolders(controller, context, QStringLiteral("report"))
                       .size() == 4,
               "a search should find hidden files when the panel shows them");
#endif
}

OPENSCP_TEST(testSearchInRemoteSubfolders, test) {
    auto client = std::make_unique<openscp::MockSftpClient>();
    openscp::SessionOptions options;
    options.host = "search.test";
    options.username = "tester";
    std::string error;
    test.check(client->connect(options, error), error);
    RemoteOperationController operations;
    operations.installSession(std::move(client));
    RemoteModel model;
    model.setEntries(QStringLiteral("/home"), {});
    int activities = 0;

    openscpui::PaneController controller;
    openscpui::PaneController::SearchContext context;
    context.isRemote = true;
    context.remoteModel = &model;
    context.remoteOperations = &operations;
    context.remoteActivitySucceeded = [&activities] { ++activities; };
    const QStringList found =
        searchSubfolders(controller, context, QStringLiteral("*o*"));
    test.check(
        found ==
            QStringList(
                {QStringLiteral("demo/"), QStringLiteral("demo/photo.jpg"),
                 QStringLiteral("demo/projects/"), QStringLiteral("notes.md"),
                 QStringLiteral("Found 4 recursive matches "
                                "in Panel.")}),
        "a search should find files and folders below a remote folder: " +
            found.join(QStringLiteral(", ")).toStdString());
    test.check(activities == 1,
               "a finished search should count as activity of the session");
}

} // namespace

int main(int argc, char **argv) {
    openscp::test::TestHarness harness("pane controller");
    return harness.runWithApplication<QApplication>(argc, argv);
}
