#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/common/RowSelection.hpp"
#include "logic/navigation/PaneController.hpp"
#include "logic/remote/RemoteModel.hpp"
#include "logic/remote/RemoteOperationController.hpp"
#include "mock/MockSftpClient.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileSystemModel>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QTimer>
#include <QTreeView>
#include <QVector>

#include <algorithm>
#include <memory>

namespace {

using openscp::testsupport::TemporaryDir;
using openscp::testsupport::waitUntil;

// Searches the subfolders for `pattern` and returns the paths of the results,
// a folder's with a slash at the end, and then what it says of them.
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

    QStringList found;
    QString said;
    QTimer answers;
    QObject::connect(&answers, &QTimer::timeout, &answers, [&] {
        auto *dialog =
            qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        if (auto *results = dialog->findChild<QListWidget *>()) {
            for (int row = 0; row < results->count(); ++row)
                found.append(results->item(row)->text());
            if (auto *label = dialog->findChild<QLabel *>())
                said = label->text();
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
    waitUntil([&] {
        if (said.isEmpty())
            said = statusBar.currentMessage();
        return !said.isEmpty();
    });
    std::sort(found.begin(), found.end());
    found.append(said);
    return found;
}

OPENSCP_TEST(testLiteralPattern, test) {
    const auto expression = openscpui::PaneController::compileSearchPattern(
        QStringLiteral("report"));
    test.check(expression.isValid(), "literal search patterns should compile");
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

// "photo (1)" was only taken as a regular expression, which finds "photo 1",
// and "[draft" or "photo (*)" as one with a mistake.
OPENSCP_TEST(testNamesWithTheSignsOfARegularExpression, test) {
    const auto finds = [](const char *pattern, const char *name) {
        return openscpui::PaneController::compileSearchPattern(
                   QString::fromUtf8(pattern))
            .match(QString::fromUtf8(name))
            .hasMatch();
    };
    test.check(finds("photo (1)", "Photo (1).jpg"),
               "a name with parentheses should be found as it is written");
    test.check(finds("[draft", "[draft] report.txt") &&
                   !finds("[draft", "draft.txt"),
               "part of a name should be enough, whatever it has");
    test.check(finds("photo (*).jpg", "photo (12).jpg") &&
                   !finds("photo (*).jpg", "photo 12.jpg"),
               "wildcards should work next to parentheses");
    test.check(finds("jpg|png", "a.png") && !finds("jpg|png", "a.gif"),
               "a regular expression should still work");
    // Escaped in halves, an emoji matched nothing.
    test.check(finds("🎉 party", "🎉 Party.jpg") &&
                   finds("🎉*.jpg", "🎉 party.jpg") &&
                   finds("? party.jpg", "🎉 party.jpg"),
               "a name with an emoji should be found");
}

OPENSCP_TEST(testSearchInLocalSubfolders, test) {
    TemporaryDir folder;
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
    test.check(found ==
                   QStringList({QStringLiteral("docs/Report-2.pdf"),
                                QStringLiteral("docs/reports/"),
                                QStringLiteral("report.txt"),
                                QStringLiteral("3 items found in ") +
                                    QDir::toNativeSeparators(folder.path())}),
               "a search should find files and folders below a local folder: " +
                   found.join(QStringLiteral(", ")).toStdString());
    test.check(searchSubfolders(controller, context, QStringLiteral("absent"))
                       .constFirst() ==
                   QStringLiteral("Nothing found with that name"),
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
    TemporaryDir folder;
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
                 QStringLiteral("4 items found in /home")}),
        "a search should find files and folders below a remote folder: " +
            found.join(QStringLiteral(", ")).toStdString());
    test.check(activities == 1,
               "a finished search should count as activity of the session");
}

// Confirming the search then read the model that went with the connection.
OPENSCP_TEST(testASearchEndsWithTheConnection, test) {
    QWidget window;
    QTreeView view(&window);
    QStandardItemModel local(1, 1);
    view.setModel(&local);
    auto remote = std::make_unique<RemoteModel>();
    remote->setEntries(QStringLiteral("/home"), {});

    openscpui::PaneController controller;
    openscpui::PaneController::SearchContext context;
    context.dialogParent = &window;
    context.view = &view;
    context.remoteModel = remote.get();
    context.isRemote = true;
    QString warning;
    QTimer answers;
    QObject::connect(&answers, &QTimer::timeout, &answers, [&] {
        auto *dialog =
            qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        if (auto *box = qobject_cast<QMessageBox *>(dialog)) {
            warning = box->text();
            box->reject();
        } else if (auto *field = dialog->findChild<QLineEdit *>()) {
            remote.reset();
            field->setText(QStringLiteral("*"));
            dialog->accept();
        }
    });
    answers.start(5);
    controller.search(context);
    test.check(warning == QStringLiteral("There is no connection to a server."),
               "a search without its connection should say so: " +
                   warning.toStdString());
}

// Qt's selectedRows() took 145 ms for 5000 separate rows, and the panel's
// summary asked for them after every change of the selection.
OPENSCP_TEST(testSelectedRowsMatchesQt, test) {
    QStandardItemModel rows(10, 3);
    QTreeView view;
    test.check(openscpui::selectedRows(view).isEmpty(),
               "a view without rows should give none");
    view.setModel(&rows);
    test.check(openscpui::selectedRows(view).isEmpty(),
               "no selection should give no rows");
    for (const QVector<int> &chosen :
         {QVector<int>{2, 3, 4}, QVector<int>{0, 2, 4, 5, 9}}) {
        view.selectionModel()->select(openscpui::rowSelection(rows, {}, chosen),
                                      QItemSelectionModel::ClearAndSelect);
        test.check(openscpui::selectedRows(view) ==
                           view.selectionModel()->selectedRows() &&
                       openscpui::selectedRows(view).size() == chosen.size(),
                   "the rows should be the ones Qt gives");
    }

    RemoteModel remote;
    remote.setLoading(QStringLiteral("/"));
    view.setModel(&remote);
    view.selectionModel()->select(openscpui::rowSelection(remote, {}, {0}),
                                  QItemSelectionModel::ClearAndSelect);
    test.check(openscpui::selectedRows(view).isEmpty(),
               "the loading row cannot be selected");
}

// Commands take these rows. One of a folder that is not in view, or the disk
// itself in a panel that lost its folder, would be deleted or moved unseen.
OPENSCP_TEST(testSelectedRowsKeepToTheFolderInView, test) {
    TemporaryDir temporary;
    const QDir base(temporary.path());
    const QString shown = base.filePath(QStringLiteral("shown"));
    const QString other = base.filePath(QStringLiteral("other"));
    test.check(base.mkpath(QStringLiteral("shown/chosen")) &&
                   base.mkpath(QStringLiteral("other/unseen")),
               "the panel needs its folders");
    QFileSystemModel files;
    QTreeView view;
    view.setModel(&files);
    view.setRootIndex(files.setRootPath(shown));
    const auto select = [&](const QString &path) {
        view.selectionModel()->select(files.index(path),
                                      QItemSelectionModel::Select |
                                          QItemSelectionModel::Rows);
    };
    const QString chosen = QDir(shown).filePath(QStringLiteral("chosen"));
    select(chosen);
    select(QDir(other).filePath(QStringLiteral("unseen")));
    select(shown);
    test.check(view.selectionModel()->selectedRows().size() == 3,
               "rows of three folders should be selected");
    test.check(openscpui::selectedRows(view) ==
                   QModelIndexList{files.index(chosen)},
               "only the row of the folder in view should count");

    view.setRootIndex({});
    select(QDir::rootPath());
    test.check(!view.selectionModel()->selectedRows().isEmpty() &&
                   openscpui::selectedRows(view).isEmpty(),
               "a panel without its folder should give no rows");
}

} // namespace

int main(int argc, char **argv) {
    openscp::test::TestHarness harness("pane controller");
    return harness.runWithApplication<QApplication>(argc, argv);
}
