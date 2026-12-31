// Sync dialog tests: how the folder comparison reaches the preview.
#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/common/UiFormatters.hpp"
#include "widgets/dialogs/SyncDialog.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QEvent>
#include <QHeaderView>
#include <QLabel>
#include <QLayoutItem>
#include <QLineEdit>
#include <QLocale>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableView>
#include <QTextDocumentFragment>
#include <QThreadPool>

#include <algorithm>
#include <chrono>
#include <iostream>

namespace {

using openscp::testsupport::waitUntil;

QVector<SyncSnapshotEntry> snapshotWith(const QString &uniqueName, int files) {
    QVector<SyncSnapshotEntry> entries;
    entries.reserve(files + 2);
    SyncSnapshotEntry folder;
    folder.relativePath = QStringLiteral("shared");
    folder.type = SyncEntryType::Directory;
    folder.modifiedMs = 1;
    entries.push_back(folder);
    for (int file = 0; file < files; ++file) {
        SyncSnapshotEntry item;
        item.relativePath = QStringLiteral("shared/file-%1.dat").arg(file);
        item.size = 10;
        item.modifiedMs = 1;
        entries.push_back(item);
    }
    SyncSnapshotEntry unique;
    unique.relativePath = QStringLiteral("shared/") + uniqueName;
    unique.size = 10;
    unique.modifiedMs = 1;
    entries.push_back(unique);
    return entries;
}

bool hasItemFor(const SyncDialog &dialog, const QString &relativePath) {
    const auto items = dialog.comparisonItems();
    return std::any_of(items.cbegin(), items.cend(),
                       [&](const SyncComparisonItem &item) {
                           return item.relativePath == relativePath;
                       });
}

QPushButton *synchronizeButton(const SyncDialog &dialog) {
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    return buttons ? buttons->button(QDialogButtonBox::Ok) : nullptr;
}

QCheckBox *mirrorCheck(const SyncDialog &dialog) {
    for (QCheckBox *check : dialog.findChildren<QCheckBox *>()) {
        if (check->text().startsWith(
                QStringLiteral("Delete what the source does not have")))
            return check;
    }
    return nullptr;
}

QComboBox *directionCombo(const SyncDialog &dialog) {
    for (QComboBox *combo : dialog.findChildren<QComboBox *>()) {
        if (combo->findText(QStringLiteral("Server → This computer")) >= 0)
            return combo;
    }
    return nullptr;
}

OPENSCP_TEST(testComparisonWithoutSnapshotsIsReadyAtOnce, test) {
    SyncDialog dialog;
    test.check(dialog.comparisonItems().isEmpty(),
               "a dialog without snapshots should have an empty preview");
    QPushButton *synchronize = synchronizeButton(dialog);
    test.check(synchronize && synchronize->isEnabled(),
               "an empty comparison should leave the dialog usable");
}

// On macOS each form sat centered on its own, so the fields of Direction and
// Filters started at different places.
OPENSCP_TEST(testFormsLineUpTheirFields, test) {
    SyncDialog dialog;
    dialog.show();
    QApplication::processEvents();
    QComboBox *direction = directionCombo(dialog);
    auto *exclude = dialog.findChild<QPlainTextEdit *>();
    test.check(direction && exclude, "both forms should have their fields");
    if (!direction || !exclude)
        return;
    // Where the layout puts it: the macOS style draws a combo box a few pixels
    // outside that place.
    const auto start = [&dialog](QWidget *field) {
        const QPoint inLayout = QWidgetItem(field).geometry().topLeft();
        return field->parentWidget()->mapTo(&dialog, inLayout).x();
    };
    test.check(start(direction) == start(exclude),
               "the fields of both forms should start in one column");
}

// The comparison showed times as 2026-11-27 20:43:56, unlike the panels.
OPENSCP_TEST(testComparisonShowsTimesAsThePanels, test) {
    const QDateTime modified(QDate(2026, 11, 27), QTime(20, 43, 56));
    QVector<SyncSnapshotEntry> local = snapshotWith(QStringLiteral("a.dat"), 0);
    local.last().modifiedMs = modified.toMSecsSinceEpoch();
    SyncDialog dialog;
    dialog.setSnapshots(local, {});
    test.check(waitUntil([&] {
                   return hasItemFor(dialog, QStringLiteral("shared/a.dat"));
               }),
               "the comparison should reach the preview");
    const auto *table = dialog.findChild<QTableView *>();
    QString shown;
    for (int row = 0;
         table && table->model() && row < table->model()->rowCount(); ++row) {
        if (table->model()->index(row, 0).data().toString() ==
            QStringLiteral("shared/a.dat"))
            shown = table->model()->index(row, 1).data().toString();
    }
    const QLocale locale = QLocale::system();
    test.check(shown.contains(
                   locale.toString(modified.date(), QLocale::ShortFormat)) &&
                   shown.contains(QStringLiteral("56")),
               "a time should read as in the panels, with its seconds: " +
                   shown.toStdString());
}

// In a small window, only their first letter was left.
OPENSCP_TEST(testThePathsCanBeReadInASmallWindow, test) {
    SyncDialog dialog;
    dialog.setSnapshots(snapshotWith(QStringLiteral("a.dat"), 0), {});
    dialog.resize(300, 300);
    dialog.show();
    const auto *table = dialog.findChild<QTableView *>();
    test.check(waitUntil([&] {
                   return table->model()->rowCount() > 0 &&
                          table->columnWidth(0) == 150;
               }),
               "the table should scroll sideways instead: " +
                   std::to_string(table->columnWidth(0)));
    dialog.resize(1600, 600);
    test.check(waitUntil([&] {
                   return table->columnWidth(0) > 150 &&
                          table->horizontalHeader()->length() ==
                              table->viewport()->width();
               }),
               "with room, they should take it: " +
                   std::to_string(table->columnWidth(0)));
}

OPENSCP_TEST(testPreviewToolTipShowsNamesAsText, test) {
    // A server could make a name such as <img width=4000 height=4000>
    // into markup in the tooltip of its row.
    SyncDialog dialog;
    const QString path = QStringLiteral("shared/<b>x.dat");
    dialog.setSnapshots(snapshotWith(QStringLiteral("<b>x.dat"), 0), {});
    test.check(waitUntil([&] { return hasItemFor(dialog, path); }),
               "the comparison should reach the preview");
    const auto *table = dialog.findChild<QTableView *>();
    bool shownAsText = false;
    for (int row = 0;
         table && table->model() && row < table->model()->rowCount(); ++row) {
        const QString tip =
            table->model()->index(row, 0).data(Qt::ToolTipRole).toString();
        shownAsText =
            shownAsText ||
            QTextDocumentFragment::fromHtml(tip).toPlainText().startsWith(path);
    }
    test.check(shownAsText, "the name should show as text in its tooltip");
}

OPENSCP_TEST(testFoldersShowTheirNamesAsText, test) {
    // A server could name a folder so that the dialog showed it as markup.
    SyncDialog dialog;
    const QString remote = QStringLiteral("/data/<b>x");
    dialog.setRootPaths(QStringLiteral("/local"), remote);
    const auto labels = dialog.findChildren<QLabel *>();
    const auto label =
        std::find_if(labels.cbegin(), labels.cend(),
                     [&](QLabel *shown) { return shown->text() == remote; });
    test.check(label != labels.cend() &&
                   (*label)->textFormat() == Qt::PlainText &&
                   QTextDocumentFragment::fromHtml((*label)->toolTip())
                           .toPlainText() == remote,
               "the folder should show as text, also in its tooltip");
}

// It counted "operations", which did not say that some of them delete.
OPENSCP_TEST(testSummarySaysWhatSynchronizeWillDo, test) {
    SyncDialog dialog;
    QVector<SyncSnapshotEntry> local = snapshotWith(QStringLiteral("a.dat"), 0);
    SyncSnapshotEntry folder;
    folder.relativePath = QStringLiteral("new");
    folder.type = SyncEntryType::Directory;
    local.push_back(folder);
    dialog.setSnapshots(local, snapshotWith(QStringLiteral("old.dat"), 0));
    QCheckBox *mirror = mirrorCheck(dialog);
    test.check(mirror, "the box that deletes should exist");
    if (!mirror)
        return;
    const auto says = [&dialog](const QString &summary) {
        const auto labels = dialog.findChildren<QLabel *>();
        return std::any_of(labels.cbegin(), labels.cend(),
                           [&summary](const QLabel *label) {
                               return label->text() == summary;
                           });
    };
    const QString copies = QStringLiteral("1 files to copy, %1, 1 folders to "
                                          "create")
                               .arg(formatByteSize(10));
    test.check(waitUntil([&] { return says(copies); }),
               "the summary should count copies and new folders");
    mirror->setChecked(true);
    test.check(waitUntil([&] {
                   return says(copies + QStringLiteral(", 1 items to delete"));
               }),
               "the summary should count what will be deleted");
    dialog.setSnapshots({}, {});
    test.check(says(QStringLiteral("Nothing to synchronize")),
               "the summary should say when nothing will be done");
}

OPENSCP_TEST(testAnEmptyIncludeFieldComparesEverything, test) {
    SyncDialog dialog;
    auto *include = dialog.findChild<QLineEdit *>();
    test.check(
        include && include->text().isEmpty() &&
            include->placeholderText().startsWith(QStringLiteral("Everything")),
        "the field should say in words that every file is compared");
    dialog.setSnapshots(snapshotWith(QStringLiteral("a.dat"), 0), {});
    test.check(waitUntil([&] {
                   return hasItemFor(dialog, QStringLiteral("shared/a.dat"));
               }),
               "an empty field should leave nothing out");
}

OPENSCP_TEST(testComparisonRunsWithoutBlockingTheDialog, test) {
    SyncDialog dialog;
    dialog.setSnapshots(snapshotWith(QStringLiteral("only-source.dat"), 400),
                        {});
    QPushButton *synchronize = synchronizeButton(dialog);
    test.check(synchronize && !synchronize->isEnabled(),
               "the dialog should not synchronize a comparison in progress");
    test.check(waitUntil([&] {
                   return hasItemFor(dialog,
                                     QStringLiteral("shared/only-source.dat"));
               }),
               "the comparison should reach the preview when it finishes");
    test.check(synchronize && synchronize->isEnabled(),
               "the dialog should be usable once the comparison lands");
}

OPENSCP_TEST(testOnlyTheNewestComparisonReachesThePreview, test) {
    SyncDialog dialog;
    // Replacing a large comparison should cancel it and show the new snapshot.
    dialog.setSnapshots(snapshotWith(QStringLiteral("stale.dat"), 100'000), {});
    dialog.setSnapshots(snapshotWith(QStringLiteral("newest.dat"), 50), {});
    test.check(waitUntil([&] {
                   return hasItemFor(dialog,
                                     QStringLiteral("shared/newest.dat"));
               }),
               "the newest comparison should reach the preview");
    const bool staleArrived = waitUntil(
        [&] { return hasItemFor(dialog, QStringLiteral("shared/stale.dat")); },
        std::chrono::milliseconds(2000));
    test.check(!staleArrived,
               "a superseded comparison should not overwrite the newest one");
}

OPENSCP_TEST(testPendingMirrorChangeCannotAcceptStalePreview, test) {
    SyncDialog dialog;
    dialog.setSnapshots({}, snapshotWith(QStringLiteral("extra.dat"), 0));
    QCheckBox *mirror = mirrorCheck(dialog);
    QPushButton *synchronize = synchronizeButton(dialog);
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    test.check(mirror && synchronize && buttons,
               "mirror control and accept button should exist");
    if (!mirror || !synchronize || !buttons)
        return;

    mirror->setChecked(true);
    test.check(waitUntil([&] {
                   return !dialog.executionPlan().deletes.isEmpty() &&
                          synchronize->isEnabled();
               }),
               "mirror deletion should reach the ready preview");

    mirror->setChecked(false);
    test.check(!synchronize->isEnabled(),
               "changing mirror should immediately disable synchronization");
    QMetaObject::invokeMethod(buttons, "accepted", Qt::DirectConnection);
    test.check(dialog.result() != QDialog::Accepted,
               "accepting during the debounce must not execute stale items");
    test.check(waitUntil([&] {
                   return synchronize->isEnabled() &&
                          dialog.executionPlan().deletes.isEmpty();
               }),
               "the refreshed preview should contain no deletions");
}

OPENSCP_TEST(testMirrorPreviewKeepsUnverifiedSourcePaths, test) {
    SyncDialog dialog;
    SyncScanCoverage coverage;
    coverage.localUnscannedPaths.insert(QStringLiteral("shared/protected.dat"));
    dialog.setScanCoverage(coverage);
    auto remote = snapshotWith(QStringLiteral("protected.dat"), 0);
    SyncSnapshotEntry healthy;
    healthy.relativePath = QStringLiteral("shared/healthy.dat");
    remote.push_back(healthy);
    dialog.setSnapshots({}, remote);
    QCheckBox *mirror = mirrorCheck(dialog);
    QPushButton *synchronize = synchronizeButton(dialog);
    test.check(mirror && synchronize, "mirror controls should exist");
    if (!mirror || !synchronize)
        return;

    mirror->setChecked(true);
    test.check(waitUntil([&] {
                   return synchronize->isEnabled() &&
                          dialog.executionPlan().deletes.size() == 1;
               }),
               "mirror preview should finish with one verified deletion");
    const auto plan = dialog.executionPlan();
    test.check(plan.deletes.front().relativePath ==
                   QStringLiteral("shared/healthy.dat"),
               "dialog must pass source coverage to the final plan");
    const auto items = dialog.comparisonItems();
    const auto protectedItem = std::find_if(
        items.cbegin(), items.cend(), [](const SyncComparisonItem &item) {
            return item.relativePath == QStringLiteral("shared/protected.dat");
        });
    test.check(protectedItem != items.cend() &&
                   protectedItem->action == SyncAction::Keep,
               "preview should explain that an unverified path is kept");
}

OPENSCP_TEST(testPendingChangeIgnoresEarlierQueuedComparison, test) {
    SyncDialog dialog;
    dialog.setSnapshots({}, snapshotWith(QStringLiteral("extra.dat"), 0));
    QCheckBox *mirror = mirrorCheck(dialog);
    QPushButton *synchronize = synchronizeButton(dialog);
    test.check(mirror && synchronize, "mirror controls should exist");
    if (!mirror || !synchronize)
        return;

    // The worker has finished, but its result is still queued for the UI.
    test.check(QThreadPool::globalInstance()->waitForDone(5000),
               "the earlier comparison should finish before delivering it");
    mirror->setChecked(true);
    QCoreApplication::sendPostedEvents(qApp, QEvent::MetaCall);
    test.check(!synchronize->isEnabled(),
               "a superseded result must not enable synchronization");
    test.check(waitUntil([&] {
                   return synchronize->isEnabled() &&
                          !dialog.executionPlan().deletes.isEmpty();
               }),
               "only the comparison with the current options should apply");
}

OPENSCP_TEST(testPendingDirectionAndFilterChangesCannotAccept, test) {
    SyncDialog dialog;
    dialog.setSnapshots(snapshotWith(QStringLiteral("local-only.dat"), 0),
                        snapshotWith(QStringLiteral("remote-only.dat"), 0));
    QComboBox *direction = directionCombo(dialog);
    QPushButton *synchronize = synchronizeButton(dialog);
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    auto *exclude = dialog.findChild<QPlainTextEdit *>();
    test.check(direction && synchronize && buttons && exclude,
               "direction, filter and accept controls should exist");
    if (!direction || !synchronize || !buttons || !exclude)
        return;
    test.check(waitUntil([&] {
                   return synchronize->isEnabled() &&
                          dialog.executionPlan().copies.size() == 1;
               }),
               "initial comparison should be ready");

    direction->setCurrentIndex(
        direction->findData(static_cast<int>(SyncDirection::RemoteToLocal)));
    test.check(!synchronize->isEnabled(),
               "changing direction should immediately disable synchronization");
    QMetaObject::invokeMethod(buttons, "accepted", Qt::DirectConnection);
    test.check(dialog.result() != QDialog::Accepted,
               "pending direction must not accept the old copy operation");
    test.check(waitUntil([&] {
                   const auto plan = dialog.executionPlan();
                   return synchronize->isEnabled() && plan.copies.size() == 1 &&
                          plan.copies.front().relativePath ==
                              QStringLiteral("shared/remote-only.dat");
               }),
               "reverse direction should show the remote source file");

    exclude->setPlainText(QStringLiteral("remote-only.dat"));
    test.check(!synchronize->isEnabled(),
               "changing filters should immediately disable synchronization");
    QMetaObject::invokeMethod(buttons, "accepted", Qt::DirectConnection);
    test.check(dialog.result() != QDialog::Accepted,
               "pending filter must not accept a now excluded copy");
    test.check(waitUntil([&] {
                   return synchronize->isEnabled() &&
                          dialog.executionPlan().copies.isEmpty();
               }),
               "refreshed filter should exclude the remote source file");
}

} // namespace

int main(int argc, char **argv) {
    QApplication application(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("OpenSCP-tests"));
    QApplication::setApplicationName(QStringLiteral("sync-dialog-tests"));

    openscp::testsupport::IsolatedSettings settingsRoot;
    if (!settingsRoot.isValid()) {
        std::cerr << "[FAIL] could not create isolated settings directory\n";
        return 1;
    }
    openscp::test::TestHarness harness("Sync dialog");
    return harness.run(argc, argv);
}
