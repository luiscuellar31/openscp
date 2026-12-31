// Transfer queue dialog tests: what the table shows as the queue changes.
#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/common/AppSettings.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/transfers/TransferAutoClear.hpp"
#include "logic/transfers/TransferManager.hpp"
#include "mock/MockSftpClient.hpp"
#include "widgets/dialogs/TransferQueueDialog.hpp"

#include <QAbstractItemModel>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QItemSelectionModel>
#include <QMenu>
#include <QMessageBox>
#include <QPersistentModelIndex>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QTableView>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QWindow>

#include <algorithm>
#include <iostream>

namespace {

using openscp::testsupport::flushUiEvents;
using openscp::testsupport::TemporaryDir;
using openscp::testsupport::waitUntil;

// The destination column; its logical id is fixed by the dialog.
constexpr int kDestinationColumn = 3;

QStringList destinations(const QAbstractItemModel *model) {
    QStringList result;
    for (int row = 0; row < model->rowCount(); ++row)
        result.push_back(
            model->index(row, kDestinationColumn).data().toString());
    return result;
}

QPushButton *pauseSelectedButton(const QWidget &dialog) {
    for (auto *button : dialog.findChildren<QPushButton *>()) {
        if (button->toolTip() ==
            TransferQueueDialog::tr("Pause the selected transfers"))
            return button;
    }
    return nullptr;
}

// A filter's text, which carries its count.
QString filterText(const QWidget *dialog, const QString &objectName) {
    const auto *filter = dialog->findChild<QPushButton *>(objectName);
    return filter ? filter->text() : QString();
}

OPENSCP_TEST(testQueueSummaryFollowsTaskStates, test) {
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");

    TransferQueueDialog dialog(&manager);
    dialog.resize(dialog.minimumSize());
    dialog.show();
    flushUiEvents();

    QVector<quint64> ids;
    for (int index = 0; index < 4; ++index) {
        ids.push_back(manager.enqueueRemoteDelete(
            QStringLiteral("/summary-%1").arg(index), false, batch));
    }
    test.check(waitUntil([&] {
                   return filterText(&dialog,
                                     QStringLiteral("transferFilterAll")) ==
                          TransferQueueDialog::tr("All (%1)").arg(4);
               }),
               "the filters should count the tasks that were queued");

    manager.cancelTask(ids[0]);
    manager.cancelTask(ids[1]);
    test.check(
        waitUntil([&] {
            return filterText(&dialog,
                              QStringLiteral("transferFilterCanceled")) ==
                       TransferQueueDialog::tr("Canceled (%1)").arg(2) &&
                   filterText(&dialog, QStringLiteral("transferFilterAll")) ==
                       TransferQueueDialog::tr("All (%1)").arg(4);
        }),
        "the counts should follow the state of each task");

    manager.removeTasks({ids[0], ids[1]});
    test.check(
        waitUntil([&] {
            return filterText(&dialog, QStringLiteral("transferFilterAll")) ==
                       TransferQueueDialog::tr("All (%1)").arg(2) &&
                   filterText(&dialog,
                              QStringLiteral("transferFilterCanceled")) ==
                       TransferQueueDialog::tr("Canceled (%1)").arg(0);
        }),
        "removed tasks should leave the counts");
}

OPENSCP_TEST(testClosingTheWindowNeverWaitsForItsAnimation, test) {
    // Qt closes every window to quit, as when the session ends, and stops at
    // one that stays visible. The animation runs only on real platforms.
    TransferManager manager;
    TransferQueueDialog dialog(&manager);
    int finished = 0;
    QObject::connect(&dialog, &QDialog::finished, &dialog,
                     [&finished] { ++finished; });
    const QRect geometry(120, 120, 900, 500);
    for (const bool stillOpening : {true, false}) {
        dialog.setGeometry(geometry);
        dialog.presentAnimated();
        test.check(stillOpening ||
                       waitUntil([&] { return dialog.geometry() == geometry; }),
                   "the queue should open where it was placed");
        test.check(dialog.close() && !dialog.isVisible(),
                   "the queue should not refuse to close");
        test.check(dialog.geometry() == geometry &&
                       dialog.windowOpacity() == 1.0,
                   "closing should leave the window as it was");
    }
    test.check(finished == 2, "closing should save the layout, once each time");
}

OPENSCP_TEST(testTheWindowOnlyFadesWhileItCloses, test) {
    // It turned opaque again just before it was hidden, and flashed. The
    // animation runs only on real platforms.
    TransferManager manager;
    TransferQueueDialog dialog(&manager);
    const QRect geometry(120, 120, 900, 500);
    dialog.setGeometry(geometry);
    for (const bool quitting : {false, true}) {
        dialog.presentAnimated();
        test.check(waitUntil([&] {
                       return dialog.geometry() == geometry &&
                              dialog.windowOpacity() == 1.0;
                   }),
                   "the queue should open with the size that it had");
        bool cameBack = false;
        qreal last = 1.0;
        QObject::connect(dialog.windowHandle(), &QWindow::opacityChanged,
                         &dialog, [&](qreal opacity) {
                             cameBack |= dialog.isVisible() && opacity > last;
                             last = opacity;
                         });
        dialog.reject();
        const bool animated = dialog.isVisible();
        if (quitting) {
            waitUntil([&] {
                return !dialog.isVisible() || dialog.windowOpacity() < 0.5;
            });
            dialog.close();
        }
        test.check(waitUntil([&] { return !dialog.isVisible(); }) && !cameBack,
                   "the queue should not show again while it closes");
        // The system can still change a window that it is hiding.
        test.check(!animated ||
                       !waitUntil([&] { return dialog.geometry() != geometry; },
                                  std::chrono::milliseconds(300)),
                   "the queue should keep its size once closed");
        dialog.windowHandle()->disconnect(&dialog);
    }
}

OPENSCP_TEST(testTheQueueFollowsTheCleanupInSettingsUntilItHasItsOwn, test) {
    // Closing the window once fixed the cleanup it showed, and the default in
    // Settings no longer did anything.
    openscpui::AppSettings settings;
    settings.remove(openscpui::settingskeys::kTransferQueueAutoClearMode);
    settings.remove(openscpui::settingskeys::kTransferQueueAutoClearMinutes);
    TransferManager manager;
    TransferQueueDialog dialog(&manager);
    dialog.show();
    dialog.close();
    const auto setDefault = [&settings](TransferAutoClearMode mode) {
        settings.setValue(
            openscpui::settingskeys::kTransferDefaultQueueAutoClearMode,
            static_cast<int>(mode));
    };
    setDefault(TransferAutoClearMode::Completed);
    test.check(storedTransferAutoClearRule(settings).mode ==
                   TransferAutoClearMode::Completed,
               "the queue should follow the default in Settings");
    auto *mode = dialog.findChild<QComboBox *>(
        QStringLiteral("transferQueueAutoClearMode"));
    QMetaObject::invokeMethod(&dialog, "onOpenQueueOptions");
    test.check(mode && mode->currentData().toInt() ==
                           static_cast<int>(TransferAutoClearMode::Completed),
               "the queue's options should show the default in use");
    if (mode) {
        mode->setCurrentIndex(mode->findData(
            static_cast<int>(TransferAutoClearMode::FailedCanceled)));
    }
    setDefault(TransferAutoClearMode::Finished);
    test.check(storedTransferAutoClearRule(settings).mode ==
                   TransferAutoClearMode::FailedCanceled,
               "the queue should keep the cleanup chosen in its window");
    for (const char *key :
         {openscpui::settingskeys::kTransferDefaultQueueAutoClearMode,
          openscpui::settingskeys::kTransferQueueAutoClearMode,
          openscpui::settingskeys::kTransferQueueAutoClearMinutes})
        settings.remove(key);
}

OPENSCP_TEST(testSkippedDependentsCountAsErrors, test) {
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    TransferQueueDialog dialog(&manager);
    dialog.show();
    flushUiEvents();

    const quint64 prerequisite = manager.enqueueRemoteDelete(
        QStringLiteral("/prerequisite"), false, batch);
    batch.dependsOnTaskId = prerequisite;
    manager.enqueueRemoteDelete(QStringLiteral("/dependent"), false, batch);
    manager.cancelTask(prerequisite);
    test.check(
        waitUntil([&] {
            return filterText(&dialog,
                              QStringLiteral("transferFilterErrors")) ==
                       TransferQueueDialog::tr("Errors (%1)").arg(1) &&
                   filterText(&dialog,
                              QStringLiteral("transferFilterCompleted")) ==
                       TransferQueueDialog::tr("Completed (%1)").arg(0);
        }),
        "a task skipped after a failed prerequisite should count as an error");

    // The column with the errors is hidden at first, so the state tells the
    // reason too.
    constexpr int kStatusColumn = 4;
    const auto *table = dialog.findChild<QTableView *>();
    const QModelIndex status = table->model()->index(1, kStatusColumn);
    const QString reason = manager.tasksSnapshot().constLast().error;
    test.check(!reason.isEmpty() &&
                   status.data(Qt::AccessibleDescriptionRole) == reason &&
                   QTextDocumentFragment::fromHtml(
                       status.data(Qt::ToolTipRole).toString())
                           .toPlainText() == reason,
               "a state should say why the task ended that way");

    manager.removeTask(prerequisite);
    const auto *queueMenu = dialog.findChild<QPushButton *>(
        QStringLiteral("transferQueueMenuButton"));
    QAction *clearFailed = nullptr;
    for (QAction *action : queueMenu->menu()->actions()) {
        if (action->text() ==
            TransferQueueDialog::tr("Remove failed or canceled"))
            clearFailed = action;
    }
    test.check(clearFailed && waitUntil([&] {
                   return filterText(&dialog,
                                     QStringLiteral("transferFilterAll")) ==
                          TransferQueueDialog::tr("All (%1)").arg(1);
               }) &&
                   clearFailed->isEnabled(),
               "a skipped task left alone should be possible to clear");
}

OPENSCP_TEST(testQueueWideChangesReachTheFilterTogether, test) {
    // A filter takes about as long for one row as for all of them, so telling
    // it row by row made canceling 10,000 tasks take seconds.
    constexpr int kTasks = 60;
    TransferManager manager;
    TransferQueueDialog dialog(&manager);
    TransferBatchOptions batch;
    QVector<quint64> ids;
    for (int row = 0; row < kTasks; ++row) {
        ids.push_back(manager.enqueueRemoteDelete(
            QStringLiteral("/queued-%1").arg(row), false, batch));
    }
    constexpr int kActiveFilter = 1;
    QMetaObject::invokeMethod(&dialog, "onFilterChanged",
                              Q_ARG(int, kActiveFilter));
    const auto *table = dialog.findChild<QTableView *>();
    const auto *shown =
        qobject_cast<const QSortFilterProxyModel *>(table->model());
    int announcements = 0;
    QObject::connect(shown->sourceModel(), &QAbstractItemModel::dataChanged,
                     &dialog, [&announcements] { ++announcements; });
    // Leaves two groups of neighbors to change.
    manager.pauseTask(ids[kTasks / 2]);
    flushUiEvents();
    announcements = 0;
    manager.cancelAll();
    flushUiEvents();
    test.check(shown->rowCount() == 0 && announcements == 1,
               "canceling the queue should tell the table once, not " +
                   std::to_string(announcements) + " times");

    announcements = 0;
    manager.retryTask(ids[3]);
    manager.retryTask(ids[4]);
    flushUiEvents();
    test.check(shown->rowCount() == 2 && announcements >= 1,
               "tasks that change alone should still reach the table");
    QMetaObject::invokeMethod(&dialog, "onFilterChanged", Q_ARG(int, 0));
}

OPENSCP_TEST(testQueueTableFollowsRemovedTasks, test) {
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    QVector<quint64> ids;
    for (int index = 0; index < 6; ++index) {
        ids.push_back(manager.enqueueRemoteDelete(
            QStringLiteral("/queued-%1").arg(index), false, batch));
    }

    TransferQueueDialog dialog(&manager);
    dialog.resize(dialog.minimumSize());
    dialog.show();
    flushUiEvents();

    auto *table =
        dialog.findChild<QTableView *>(QStringLiteral("transferQueueTable"));
    test.check(table != nullptr && table->model() != nullptr,
               "the transfer table should be discoverable");
    if (!table || !table->model())
        return;
    test.check(table->model()->rowCount() == 6,
               "the table should show the queued tasks");

    // A contiguous run and a separate row, as a selection usually removes.
    manager.removeTasks({ids[1], ids[2], ids[3], ids[5]});
    flushUiEvents();
    test.check(destinations(table->model()) ==
                   QStringList{QStringLiteral("/queued-0"),
                               QStringLiteral("/queued-4")},
               "the table should keep the rows the queue kept, in order");

    manager.removeTasks({ids[0], ids[4]});
    flushUiEvents();
    test.check(table->model()->rowCount() == 0,
               "removing the rest should empty the table");

    // Rows added after a removal have to reach the table's index too.
    const quint64 late = manager.enqueueRemoteDelete(
        QStringLiteral("/queued-late"), false, batch);
    const quint64 later = manager.enqueueRemoteDelete(
        QStringLiteral("/queued-later"), false, batch);
    flushUiEvents();
    manager.removeTasks({late});
    flushUiEvents();
    test.check(destinations(table->model()) ==
                   QStringList{QStringLiteral("/queued-later")},
               "the table should still find the rows it added later");
    test.check(manager.taskSnapshot(later).has_value(),
               "removing by id should not touch the other task");
}

OPENSCP_TEST(testToolTipsShowPathsAsText, test) {
    // A server could word a name such as <img width=4000 height=4000> as
    // markup in the tooltip of its row.
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    const QString path = QStringLiteral("/<b>x  y.dat");
    manager.enqueueRemoteDelete(path, false, batch);

    TransferQueueDialog dialog(&manager);
    dialog.show();
    flushUiEvents();
    const auto *table =
        dialog.findChild<QTableView *>(QStringLiteral("transferQueueTable"));
    const bool listed =
        table && table->model() && table->model()->rowCount() == 1;
    test.check(listed, "the table should show the queued task");
    if (!listed)
        return;
    const QString tip = table->model()
                            ->index(0, kDestinationColumn)
                            .data(Qt::ToolTipRole)
                            .toString();
    test.check(QTextDocumentFragment::fromHtml(tip).toPlainText() == path,
               "the path should show as text in its tooltip: " +
                   tip.toStdString());
}

OPENSCP_TEST(testNamesSayWhatEachTaskDoes, test) {
    TransferManager manager;
    manager.enqueueUpload(QStringLiteral("/local/a.txt"),
                          QStringLiteral("/remote/a.txt"));
    manager.enqueueRemoteDelete(QStringLiteral("/remote/b.txt"), false,
                                TransferBatchOptions{});

    TransferQueueDialog dialog(&manager);
    const auto *table =
        dialog.findChild<QTableView *>(QStringLiteral("transferQueueTable"));
    const bool listed =
        table && table->model() && table->model()->rowCount() == 2;
    test.check(listed, "the table should show both tasks");
    if (!listed)
        return;
    constexpr int kNameColumn = 1;
    const auto name = [table](int row) {
        return table->model()->index(row, kNameColumn);
    };
    test.check(name(0).data(Qt::AccessibleDescriptionRole).toString() ==
                   QStringLiteral("/local/a.txt → /remote/a.txt"),
               "a transfer should say where it comes from and where it goes");
    test.check(name(1).data(Qt::AccessibleDescriptionRole).toString() ==
                   QStringLiteral("/remote/b.txt"),
               "a deletion should name only the path it deletes");
    const auto iconOf = [](const QModelIndex &index) {
        return index.data(Qt::DecorationRole)
            .value<QIcon>()
            .pixmap(QSize(16, 16))
            .toImage();
    };
    const QImage upload = iconOf(name(0));
    const QImage deletion = iconOf(name(1));
    test.check(!upload.isNull() && !deletion.isNull() && upload != deletion,
               "the icon beside each name should say what the task does");
}

OPENSCP_TEST(testStatesShowTheirOwnIcons, test) {
    TransferManager manager;
    TransferBatchOptions batch;
    manager.enqueueRemoteDelete(QStringLiteral("/queued"), false, batch);
    manager.cancelTask(
        manager.enqueueRemoteDelete(QStringLiteral("/canceled"), false, batch));

    TransferQueueDialog dialog(&manager);
    const auto *table =
        dialog.findChild<QTableView *>(QStringLiteral("transferQueueTable"));
    const bool listed =
        table && table->model() && table->model()->rowCount() == 2;
    test.check(listed, "the table should show both tasks");
    if (!listed)
        return;
    constexpr int kStatusColumn = 4;
    const auto iconOf = [table](int row) {
        return table->model()
            ->index(row, kStatusColumn)
            .data(Qt::DecorationRole)
            .value<QIcon>()
            .pixmap(QSize(16, 16))
            .toImage();
    };
    const QImage queued = iconOf(0);
    const QImage canceled = iconOf(1);
    test.check(!queued.isNull() && !canceled.isNull() && queued != canceled,
               "each state should show its own icon beside its word");
}

OPENSCP_TEST(testSelectedActionsUseTaskSnapshots, test) {
    TransferManager manager;
    manager.setSessionIdentity(QStringLiteral("test-session"));
    TransferBatchOptions batch;
    batch.sessionKey = QStringLiteral("test-session");
    const quint64 first = manager.enqueueRemoteDelete(
        QStringLiteral("/selected-first"), false, batch);
    const quint64 unselected = manager.enqueueRemoteDelete(
        QStringLiteral("/unselected"), false, batch);
    const quint64 last = manager.enqueueRemoteDelete(
        QStringLiteral("/selected-last"), false, batch);

    TransferQueueDialog dialog(&manager);
    dialog.show();
    flushUiEvents();
    auto *table =
        dialog.findChild<QTableView *>(QStringLiteral("transferQueueTable"));
    test.check(table && table->model() && table->model()->rowCount() == 3,
               "all queued tasks should appear for selection");
    if (!table || !table->model() || table->model()->rowCount() != 3)
        return;

    auto *selection = table->selectionModel();
    selection->select(table->model()->index(0, 0),
                      QItemSelectionModel::Select | QItemSelectionModel::Rows);
    selection->select(table->model()->index(2, 0),
                      QItemSelectionModel::Select | QItemSelectionModel::Rows);

    test.check(QMetaObject::invokeMethod(&dialog, "onCopyDestinationPath"),
               "copy selected paths should be callable");
    test.check(QGuiApplication::clipboard()->text() ==
                   QStringLiteral("/selected-first\n/selected-last"),
               "copy should use only selected task destinations in row order");

    test.check(QMetaObject::invokeMethod(&dialog, "onPauseSelected"),
               "pause selected should be callable");
    const auto pausedFirst = manager.taskSnapshot(first);
    const auto pausedLast = manager.taskSnapshot(last);
    const auto untouched = manager.taskSnapshot(unselected);
    test.check(pausedFirst && pausedLast && untouched &&
                   pausedFirst->status == TransferTask::Status::Paused &&
                   pausedLast->status == TransferTask::Status::Paused &&
                   untouched->status != TransferTask::Status::Paused,
               "pause should affect only selected tasks");

    test.check(QMetaObject::invokeMethod(&dialog, "onStopSelected"),
               "cancel selected should be callable");
    const auto canceledFirst = manager.taskSnapshot(first);
    const auto canceledLast = manager.taskSnapshot(last);
    const auto stillUntouched = manager.taskSnapshot(unselected);
    test.check(canceledFirst && canceledLast && stillUntouched &&
                   canceledFirst->status == TransferTask::Status::Canceled &&
                   canceledLast->status == TransferTask::Status::Canceled &&
                   stillUntouched->status != TransferTask::Status::Canceled,
               "cancel should affect only selected tasks");
}

OPENSCP_TEST(testSelectedActionsComeFromTheTable, test) {
    // The summary runs with every batch of progress. It takes the selected
    // tasks from the table, never from the queue under the lock its workers
    // hold, so a change the table has not heard of yet does not show.
    TransferManager manager;
    const quint64 id = manager.enqueueRemoteDelete(
        QStringLiteral("/selected"), false, TransferBatchOptions{});
    TransferQueueDialog dialog(&manager);
    dialog.show();
    flushUiEvents();
    auto *table =
        dialog.findChild<QTableView *>(QStringLiteral("transferQueueTable"));
    QPushButton *pauseSelected = pauseSelectedButton(dialog);
    test.check(table && table->model()->rowCount() == 1 && pauseSelected &&
                   !pauseSelected->isEnabled(),
               "the queued task should show, with nothing selected yet");
    if (!table || !pauseSelected || table->model()->rowCount() != 1)
        return;

    manager.blockSignals(true);
    manager.pauseTask(id);
    table->selectionModel()->select(table->model()->index(0, 0),
                                    QItemSelectionModel::Select |
                                        QItemSelectionModel::Rows);
    const bool pausable = pauseSelected->isEnabled();
    manager.blockSignals(false);
    test.check(pausable, "the actions of a selected task should follow the "
                         "table, which still shows it queued");
}

OPENSCP_TEST(testSelectedActionsFollowAFilterThatHidesTheSelection, test) {
    // A filter that hides every selected row empties the selection without
    // a selection signal, so the summary must not keep the old selection.
    TransferManager manager;
    manager.enqueueRemoteDelete(QStringLiteral("/queued"), false,
                                TransferBatchOptions{});
    TransferQueueDialog dialog(&manager);
    dialog.show();
    flushUiEvents();
    auto *table =
        dialog.findChild<QTableView *>(QStringLiteral("transferQueueTable"));
    QPushButton *pauseSelected = pauseSelectedButton(dialog);
    test.check(table && table->model()->rowCount() == 1 && pauseSelected,
               "the queued task should show");
    if (!table || !pauseSelected || table->model()->rowCount() != 1)
        return;
    table->selectionModel()->select(table->model()->index(0, 0),
                                    QItemSelectionModel::Select |
                                        QItemSelectionModel::Rows);
    test.check(pauseSelected->isEnabled(),
               "selecting a queued task should let it be paused");

    constexpr int kCompletedFilter = 3;
    test.check(QMetaObject::invokeMethod(&dialog, "onFilterChanged",
                                         Q_ARG(int, kCompletedFilter)),
               "the filter should be changeable");
    flushUiEvents();
    test.check(table->model()->rowCount() == 0 &&
                   !table->selectionModel()->hasSelection() &&
                   !pauseSelected->isEnabled(),
               "with the selected task filtered out, nothing is selected "
               "and its actions should be disabled");
}

OPENSCP_TEST(testDiscontinuousRemovalPreservesIndexesAndSelection, test) {
    TransferManager manager;
    TransferBatchOptions batch;
    QVector<quint64> ids;
    for (int row = 0; row < 48; ++row)
        ids.push_back(manager.enqueueRemoteDelete(
            QStringLiteral("/bulk-%1").arg(row), false, batch));

    TransferQueueDialog dialog(&manager);
    auto *table =
        dialog.findChild<QTableView *>(QStringLiteral("transferQueueTable"));
    auto *proxy =
        table ? qobject_cast<QSortFilterProxyModel *>(table->model()) : nullptr;
    test.check(proxy && proxy->rowCount() == 48,
               "bulk-removal table should expose all tasks");
    if (!proxy || proxy->rowCount() != 48)
        return;
    auto *source = proxy->sourceModel();
    auto *selection = table->selectionModel();
    selection->select(QItemSelection(proxy->index(10, 0), proxy->index(20, 10)),
                      QItemSelectionModel::Select);
    selection->setCurrentIndex(proxy->index(19, kDestinationColumn),
                               QItemSelectionModel::NoUpdate);
    QPersistentModelIndex sourceSurvivor(source->index(19, kDestinationColumn));
    QPersistentModelIndex proxySurvivor(proxy->index(19, kDestinationColumn));
    QPersistentModelIndex sourceRemoved(source->index(10, kDestinationColumn));
    QPersistentModelIndex proxyRemoved(proxy->index(10, kDestinationColumn));
    QPersistentModelIndex createdDuringNotification;
    int layouts = 0;
    int resets = 0;
    int removals = 0;
    QObject::connect(
        source, &QAbstractItemModel::layoutAboutToBeChanged, &dialog, [&] {
            test.check(source->rowCount() == 48,
                       "layout notification must precede compaction");
            createdDuringNotification = source->index(45, kDestinationColumn);
        });
    QObject::connect(source, &QAbstractItemModel::layoutChanged, &dialog,
                     [&] { ++layouts; });
    QObject::connect(source, &QAbstractItemModel::modelReset, &dialog,
                     [&] { ++resets; });
    QObject::connect(source, &QAbstractItemModel::rowsRemoved, &dialog,
                     [&] { ++removals; });

    QVector<quint64> removed{ids[0], ids[47]};
    QStringList expected;
    for (int row = 1; row < 47; ++row) {
        if (row % 2 == 0)
            removed.push_back(ids[row]);
        else
            expected.push_back(QStringLiteral("/bulk-%1").arg(row));
    }
    manager.removeTasks(removed);
    flushUiEvents();
    test.check(
        layouts == 1 && resets == 0 && removals == 0,
        "discontinuous removal should use one layout change without reset");
    test.check(destinations(source) == expected &&
                   destinations(proxy) == expected,
               "source and proxy must retain surviving tasks in order");
    test.check(sourceSurvivor.isValid() && proxySurvivor.isValid() &&
                   sourceSurvivor.row() == 9 && proxySurvivor.row() == 9 &&
                   sourceSurvivor.data().toString() ==
                       QStringLiteral("/bulk-19") &&
                   proxySurvivor.data() == sourceSurvivor.data(),
               "persistent source and proxy indexes must retain task identity");
    test.check(!sourceRemoved.isValid() && !proxyRemoved.isValid(),
               "removed tasks must invalidate persistent indexes");
    test.check(createdDuringNotification.isValid() &&
                   createdDuringNotification.data().toString() ==
                       QStringLiteral("/bulk-45"),
               "indexes created by layout observers must also be remapped");
    QStringList selected;
    for (const auto &index : selection->selectedRows(kDestinationColumn))
        selected.push_back(index.data().toString());
    std::sort(selected.begin(), selected.end());
    test.check(selected == QStringList{"/bulk-11", "/bulk-13", "/bulk-15",
                                       "/bulk-17", "/bulk-19"},
               "selection ranges must retain only their surviving tasks");
    test.check(selection->currentIndex().data().toString() ==
                   QStringLiteral("/bulk-19"),
               "current surviving task must remain current");

    test.check(QMetaObject::invokeMethod(&dialog, "onTasksRemoved",
                                         Q_ARG(QVector<quint64>, removed)),
               "stale removal notification should be accepted");
    test.check(layouts == 1 && destinations(source) == expected,
               "already absent ids must produce no structural notification");
    manager.pauseTask(ids[19]);
    flushUiEvents();
    test.check(source->index(9, 4).data().toString() ==
                   TransferQueueDialog::tr("Paused"),
               "later updates must find the compacted row by task id");
    test.check(waitUntil([&] {
                   return filterText(&dialog, "transferFilterAll") ==
                          TransferQueueDialog::tr("All (%1)").arg(23);
               }),
               "summary counts must match the compacted table");
}

OPENSCP_TEST(benchmarkDiscontinuousRemoval, test) {
    if (!qEnvironmentVariableIsSet("OPENSCP_BENCH_QUEUE_MODEL"))
        return;
    for (int size : {2000, 4000, 8000}) {
        TransferManager manager;
        TransferBatchOptions batch;
        QVector<quint64> removed;
        for (int row = 0; row < size; ++row) {
            const auto id = manager.enqueueRemoteDelete(
                QStringLiteral("/benchmark-%1").arg(row), false, batch);
            if (row % 2 == 0)
                removed.push_back(id);
        }
        TransferQueueDialog dialog(&manager);
        QElapsedTimer timer;
        timer.start();
        // Isolate model/proxy work from TransferManager's queue compaction.
        test.check(QMetaObject::invokeMethod(&dialog, "onTasksRemoved",
                                             Q_ARG(QVector<quint64>, removed)),
                   "benchmark removal should invoke the dialog update");
        std::cout << "BENCH discontinuous_model_" << size
                  << "_us=" << timer.nsecsElapsed() / 1000 << '\n';
    }
}

OPENSCP_TEST(testColumnsFitOnlyTheRowsOnScreen, test) {
    // The columns that fit their content are measured after each change of a
    // row. Measuring rows off screen, or a hidden window, costs about 20 ms
    // per change once the history holds 1000 tasks.
    constexpr int kNameColumn = 1;
    constexpr int kLongRow = 150;
    const QString longName(160, QLatin1Char('n'));
    openscpui::AppSettings().remove(
        openscpui::settingskeys::kTransferQueueHeaderState);
    {
        // Earlier versions saved these defaults of Qt with the header.
        TransferManager manager;
        TransferQueueDialog dialog(&manager);
        auto *header = dialog.findChild<QTableView *>()->horizontalHeader();
        header->setResizeContentsPrecision(1000);
        header->setHighlightSections(true);
        openscpui::AppSettings().setValue(
            openscpui::settingskeys::kTransferQueueHeaderState,
            header->saveState());
    }

    TransferManager manager;
    TransferBatchOptions batch;
    QVector<quint64> ids;
    for (int row = 0; row < 200; ++row) {
        const QString name =
            row == kLongRow ? longName : QStringLiteral("row-%1").arg(row);
        ids.push_back(
            manager.enqueueRemoteDelete(QLatin1Char('/') + name, false, batch));
    }
    TransferQueueDialog dialog(&manager);
    QMetaObject::invokeMethod(&dialog, "onFilterChanged", Q_ARG(int, 0));
    auto *table = dialog.findChild<QTableView *>();
    test.check(!table->horizontalHeader()->highlightSections(),
               "the titles over a chosen row should not turn bold");
    // What the columns that fit their text ask for. The names stretch, but one
    // of them is long enough to tell which rows were measured.
    const auto fittedWidth = [table] {
        return static_cast<const QAbstractItemView *>(table)->sizeHintForColumn(
            kNameColumn);
    };
    const int longWidth = table->fontMetrics().horizontalAdvance(longName);
    flushUiEvents();
    test.check(fittedWidth() < longWidth,
               "a hidden queue should not measure its rows");

    dialog.show();
    flushUiEvents();
    test.check(fittedWidth() < longWidth,
               "a column should not fit a row off screen");

    table->scrollTo(table->model()->index(kLongRow, kNameColumn),
                    QAbstractItemView::PositionAtCenter);
    manager.pauseTask(ids[kLongRow]);
    flushUiEvents();
    test.check(fittedWidth() >= longWidth,
               "a column should fit the rows on screen");

    dialog.hide();
    table->scrollToTop();
    dialog.show();
    flushUiEvents();
    test.check(fittedWidth() < longWidth,
               "showing the queue again should fit the rows then on screen");

    openscpui::AppSettings().remove(
        openscpui::settingskeys::kTransferQueueHeaderState);
}

// With every column shown, or in a small window, only their icons were left.
OPENSCP_TEST(testNamesCanBeReadWithEveryColumn, test) {
    TransferManager manager;
    TransferQueueDialog dialog(&manager);
    auto *table = dialog.findChild<QTableView *>();
    constexpr int kNameColumn = 1;
    dialog.resize(dialog.minimumSize());
    dialog.show();
    QApplication::processEvents();
    const auto room = [table] {
        return table->viewport()->width() - table->horizontalHeader()->length();
    };
    const int alone = table->columnWidth(kNameColumn);
    test.check(alone > 150 && room() == 0,
               "the names should take the room that the others leave");

    for (int column = 0; column < table->model()->columnCount(); ++column)
        table->setColumnHidden(column, false);
    test.check(openscp::testsupport::waitUntil([&] {
                   return table->columnWidth(kNameColumn) == 150 && room() < 0;
               }),
               "without room, the table should scroll instead: " +
                   std::to_string(table->columnWidth(kNameColumn)));

    dialog.resize(2400, dialog.height());
    test.check(openscp::testsupport::waitUntil([&] {
                   return table->columnWidth(kNameColumn) > 150 && room() == 0;
               }),
               "with room again, they should take it: " +
                   std::to_string(table->columnWidth(kNameColumn)));
}

OPENSCP_TEST(benchmarkRowUpdates, test) {
    if (!qEnvironmentVariableIsSet("OPENSCP_BENCH_QUEUE_MODEL"))
        return;
    TransferManager manager;
    TransferBatchOptions batch;
    QVector<quint64> ids;
    for (int row = 0; row < 3000; ++row) {
        ids.push_back(manager.enqueueRemoteDelete(
            QStringLiteral("/benchmark-%1").arg(row), false, batch));
    }
    TransferQueueDialog dialog(&manager);
    const auto *table = dialog.findChild<QTableView *>();
    test.check(table && table->model()->rowCount() == 3000,
               "the benchmark table should show every task");
    for (const bool visible : {true, false}) {
        dialog.setVisible(visible);
        flushUiEvents();
        constexpr int kUpdates = 100;
        QElapsedTimer timer;
        timer.start();
        for (int update = 0; update < kUpdates; ++update) {
            if (update % 2 == 0)
                manager.pauseTask(ids.front());
            else
                manager.resumeTask(ids.front());
            flushUiEvents();
        }
        std::cout << "BENCH row_update_3000_" << (visible ? "shown" : "hidden")
                  << "_us=" << timer.nsecsElapsed() / 1000 / kUpdates << '\n';
    }
}

OPENSCP_TEST(testBulkRemovalThroughSortedFilterAndFullClear, test) {
    TransferManager manager;
    TransferBatchOptions batch;
    QVector<quint64> ids;
    for (int row = 0; row < 24; ++row) {
        ids.push_back(manager.enqueueRemoteDelete(
            QStringLiteral("/filtered-%1").arg(row, 2, 10, QChar('0')), false,
            batch));
        if (row % 2 != 0)
            manager.cancelTask(ids.back());
    }
    TransferQueueDialog dialog(&manager);
    auto *table =
        dialog.findChild<QTableView *>(QStringLiteral("transferQueueTable"));
    auto *proxy =
        table ? qobject_cast<QSortFilterProxyModel *>(table->model()) : nullptr;
    test.check(proxy != nullptr, "filtered queue should expose its proxy");
    if (!proxy)
        return;
    test.check(
        QMetaObject::invokeMethod(&dialog, "onFilterChanged", Q_ARG(int, 4)),
        "canceled filter should be callable");
    proxy->sort(kDestinationColumn, Qt::DescendingOrder);
    test.check(proxy->rowCount() == 12 &&
                   proxy->index(0, kDestinationColumn).data().toString() ==
                       QStringLiteral("/filtered-23"),
               "proxy should filter statuses and reverse task order");
    if (proxy->rowCount() != 12)
        return;
    auto *source = proxy->sourceModel();
    auto *selection = table->selectionModel();
    selection->select(QItemSelection(proxy->index(0, 0), proxy->index(2, 10)),
                      QItemSelectionModel::Select);
    selection->setCurrentIndex(proxy->index(0, kDestinationColumn),
                               QItemSelectionModel::NoUpdate);
    QPersistentModelIndex survivor(proxy->index(1, kDestinationColumn));
    QPersistentModelIndex removedIndex(proxy->index(0, kDestinationColumn));
    int layouts = 0;
    int rowRemovals = 0;
    QObject::connect(source, &QAbstractItemModel::layoutChanged, &dialog,
                     [&] { ++layouts; });
    QObject::connect(source, &QAbstractItemModel::rowsRemoved, &dialog,
                     [&](const QModelIndex &, int first, int last) {
                         ++rowRemovals;
                         test.check(
                             first == 0 && last == 9 && source->rowCount() == 0,
                             "full clear should announce one valid range");
                     });
    QVector<quint64> removed{ids[19], ids[23]};
    for (int row = 0; row < 24; row += 2)
        removed.push_back(ids[row]);
    QVector<quint64> notification = removed;
    notification += QVector<quint64>{ids[19], ids[0], 0};
    // Exercise duplicate/unknown IDs in a notification, then bring the manager
    // into the same state; its subsequent notification must be a no-op.
    test.check(QMetaObject::invokeMethod(&dialog, "onTasksRemoved",
                                         Q_ARG(QVector<quint64>, notification)),
               "duplicate removal ids should be accepted");
    manager.removeTasks(removed);
    flushUiEvents();
    QStringList expected;
    QVector<quint64> remaining;
    for (int row = 21; row >= 1; row -= 2) {
        if (row == 19)
            continue;
        expected.push_back(
            QStringLiteral("/filtered-%1").arg(row, 2, 10, QChar('0')));
        remaining.push_back(ids[row]);
    }
    test.check(layouts == 1 && rowRemovals == 0 &&
                   destinations(proxy) == expected,
               "bulk removal must update a sorted filter with one layout");
    test.check(
        survivor.isValid() && survivor.row() == 0 &&
            survivor.data().toString() == QStringLiteral("/filtered-21") &&
            !removedIndex.isValid() && !selection->currentIndex().isValid(),
        "surviving identity must persist and removed current task must clear");
    const auto selected = selection->selectedRows(kDestinationColumn);
    test.check(selected.size() == 1 && selected[0].data().toString() ==
                                           QStringLiteral("/filtered-21"),
               "filtered selection must drop removed tasks without selecting "
               "neighbors");

    manager.removeTasks(remaining);
    flushUiEvents();
    test.check(source->rowCount() == 0 && proxy->rowCount() == 0 &&
                   table->verticalHeader()->count() == 0 &&
                   !survivor.isValid() && selection->selectedRows().isEmpty() &&
                   layouts == 1 && rowRemovals == 1,
               "full contiguous clear must empty view, selection and indexes");
}

// Two versions of a file can have almost the same size.
OPENSCP_TEST(testAConflictTellsItsTwoFilesApart, test) {
    const TemporaryDir folder;
    const QString path = folder.filePath(QStringLiteral("readme.txt"));
    // The one on the server has 1280 bytes and no date.
    const auto question = [&](qsizetype localSize) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) ||
            file.write(QByteArray(localSize, 'x')) != localSize)
            return QString();
        file.close();
        TransferManager manager;
        manager.setSessionIdentity(QStringLiteral("test-session"));
        manager.setConnectionFactory(
            [](std::stop_token,
               std::string &error) -> std::unique_ptr<openscp::RemoteClient> {
                auto client = std::make_unique<openscp::MockSftpClient>();
                openscp::SessionOptions options;
                options.host = "demo.example";
                options.username = "tester";
                if (!client->connect(options, error))
                    return nullptr;
                return client;
            });
        QString details;
        QTimer answerer;
        QObject::connect(&answerer, &QTimer::timeout, &answerer, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(
                    QApplication::activeModalWidget())) {
                details = box->informativeText();
                test.check(box->text().contains(
                               QStringLiteral("exists on this computer")) &&
                               box->defaultButton() &&
                               box->buttonRole(box->defaultButton()) ==
                                   QMessageBox::RejectRole,
                           "the question should say where the file is, and "
                           "Enter should leave it alone");
                box->reject();
            }
        });
        answerer.start(10);
        manager.enqueueDownload(QStringLiteral("/readme.txt"), path);
        waitUntil([&details] { return !details.isEmpty(); });
        return details;
    };

    const QString other = question(5);
    test.check(other.contains(QStringLiteral("On the server: ") +
                              formatByteSize(1280) +
                              QStringLiteral(", unknown date")) &&
                   other.contains(QStringLiteral("On this computer: ") +
                                  formatByteSize(5) + QStringLiteral(", ")),
               "the question should tell the size and the date of both: " +
                   other.toStdString());
    const QString alike = question(1281);
    test.check(alike.contains(formatExactByteSize(1280)) &&
                   alike.contains(formatExactByteSize(1281)),
               "sizes that differ in one byte should not read the same: " +
                   alike.toStdString());
}

} // namespace

int main(int argc, char **argv) {
    QApplication application(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("OpenSCP-tests"));
    QApplication::setApplicationName(
        QStringLiteral("transfer-queue-dialog-tests"));

    openscp::testsupport::IsolatedSettings settingsRoot;
    if (!settingsRoot.isValid()) {
        std::cerr << "[FAIL] could not create isolated settings directory\n";
        return 1;
    }
    openscp::test::TestHarness harness("Transfer queue dialog");
    const int result = harness.run(argc, argv);
    openscp::testsupport::drainThreadPool();
    return result;
}
