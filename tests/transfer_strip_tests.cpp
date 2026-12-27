// Transfer strip tests: what stays in view of the transfers under way.
#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/transfers/TransferManager.hpp"
#include "widgets/transfers/TransferStrip.hpp"

#include <QApplication>
#include <QLabel>
#include <QPaintEvent>
#include <QProgressBar>
#include <QPushButton>
#include <QRegion>
#include <QToolButton>
#include <QVBoxLayout>

#include <iostream>

namespace {

using openscp::testsupport::flushUiEvents;
using openscp::testsupport::waitUntil;
using openscpui::ActionResult;
using openscpui::TransferStrip;
using Status = TransferTask::Status;

constexpr int kInTheIcon = 16;

// Where a widget is painted again.
class PaintWatcher final : public QObject {
    public:
    QRegion painted;

    protected:
    bool eventFilter(QObject *, QEvent *event) override {
        if (event->type() == QEvent::Paint)
            painted += static_cast<QPaintEvent *>(event)->region();
        return false;
    }
};

// A strip under a button, as it is under the panels, that follows a queue where
// nothing runs by itself.
struct StripWindow {
    TransferManager manager;
    QWidget window;
    QPushButton *panel = new QPushButton(&window);
    TransferStrip *strip = new TransferStrip(&manager, &window);

    StripWindow() {
        manager.setSessionIdentity(QStringLiteral("test-session"));
        const auto follow = [this](const QVector<quint64> &ids) {
            strip->observe(manager.tasksSnapshot(ids), {});
        };
        QObject::connect(&manager, &TransferManager::tasksAdded, strip, follow);
        QObject::connect(&manager, &TransferManager::tasksUpdated, strip,
                         follow);
        auto *column = new QVBoxLayout(&window);
        column->addWidget(panel);
        column->addWidget(strip);
        window.show();
        flushUiEvents();
    }

    quint64 add(const char *name) {
        return manager.enqueueUpload(
            QStringLiteral("/here/") + QLatin1String(name),
            QStringLiteral("/there/") + QLatin1String(name));
    }

    // What the workers would tell, without a server.
    void tell(quint64 taskId, Status status, int progress = 0) {
        TransferTask task = *manager.taskSnapshot(taskId);
        task.status = status;
        task.progress = progress;
        strip->observe({task}, {});
    }

    // The files in view, from top to bottom.
    QStringList names() const {
        QStringList names;
        for (const auto *bar : strip->findChildren<QProgressBar *>()) {
            if (bar->isVisible())
                names << bar->accessibleName();
        }
        return names;
    }

    bool appears() const {
        return waitUntil([this] { return strip->isVisible(); });
    }

    QToolButton *button(const char *does, const char *file) const {
        for (auto *button : strip->findChildren<QToolButton *>()) {
            if (button->isVisible() &&
                button->accessibleName() == QLatin1String(does) &&
                button->accessibleDescription() == QLatin1String(file))
                return button;
        }
        return nullptr;
    }

    bool shows(const QString &text) const {
        for (const auto *label : strip->findChildren<QLabel *>()) {
            if (label->isVisible() && label->text() == text)
                return true;
        }
        return false;
    }
};

OPENSCP_TEST(testTheStripShowsAFewTransfersAtATime, test) {
    StripWindow shown;
    QVector<quint64> ids;
    for (const char *name : {"a", "b", "c", "d", "e"})
        ids << shown.add(name);
    test.check(!shown.strip->isVisible(),
               "the panels should not move for something that is about to end");
    shown.tell(ids[3], Status::Running, 42);
    test.check(shown.appears(), "what takes a while should be in view");
    test.check(shown.names() == QStringList{"d", "a", "b"},
               "one that runs should go before those that wait: " +
                   shown.names().join(' ').toStdString());
    test.check(shown.shows(QStringLiteral("and 2 more")),
               "the rest should be counted");
    shown.tell(ids[3], Status::Running, 43);
    const auto *bar = shown.strip->findChild<QProgressBar *>();
    test.check(bar->value() == 43 && shown.shows(QStringLiteral("43%")),
               "its progress should be told");
}

OPENSCP_TEST(testWhatEndsAtOnceMovesNothing, test) {
    StripWindow shown;
    const quint64 id = shown.add("small");
    shown.tell(id, Status::Running);
    shown.tell(id, Status::Done, 100);
    test.check(!waitUntil([&] { return shown.strip->isVisible(); },
                          std::chrono::milliseconds(1100)),
               "a small file should leave the panels as they are");
}

// The next transfer took the place of one that ended, under the pointer of
// whoever was about to cancel it.
OPENSCP_TEST(testARowKeepsItsTransferForAWhileAfterItEnds, test) {
    StripWindow shown;
    QVector<quint64> ids;
    for (const char *name : {"a", "b", "c", "d"})
        ids << shown.add(name);
    test.check(shown.appears(), "the transfers should be in view");
    shown.tell(ids[0], Status::Done, 100);
    test.check(shown.names() == QStringList{"a", "b", "c"} &&
                   shown.shows(QStringLiteral("Completed")) &&
                   shown.shows(QStringLiteral("and 1 more")),
               "what ended should say so in its place: " +
                   shown.names().join(' ').toStdString());
    test.check(waitUntil([&] {
                   return shown.names() == QStringList{"d", "b", "c"};
               }),
               "and then leave it to the next one, without moving the rest: " +
                   shown.names().join(' ').toStdString());
    for (const quint64 id : {ids[1], ids[2], ids[3]})
        shown.tell(id, Status::Done, 100);
    test.check(waitUntil([&] { return !shown.strip->isVisible(); }),
               "the strip should leave once nothing is under way");
}

OPENSCP_TEST(testATransferIsPausedAndCanceledFromItsRow, test) {
    StripWindow shown;
    const quint64 first = shown.add("first");
    const quint64 second = shown.add("second");
    test.check(shown.appears(), "the transfers should be in view");
    QToolButton *pause = shown.button("Pause", "second");
    test.check(pause != nullptr, "a button should say which file it is for");
    if (!pause)
        return;
    pause->click();
    test.check(shown.manager.taskSnapshot(second)->status == Status::Paused &&
                   shown.manager.taskSnapshot(first)->status == Status::Queued,
               "only that transfer should be paused");
    QToolButton *resume = shown.button("Resume", "second");
    test.check(resume && shown.shows(QStringLiteral("Paused")),
               "one that is paused should stay, to go on with it");
    if (resume)
        resume->click();
    test.check(shown.manager.taskSnapshot(second)->status == Status::Queued,
               "the same button should go on with it");
    shown.button("Cancel", "first")->click();
    test.check(shown.manager.taskSnapshot(first)->status == Status::Canceled &&
                   shown.shows(QStringLiteral("Canceled")),
               "a transfer should be canceled from its row");
}

OPENSCP_TEST(testAFailureStaysUntilSomeoneDismissesIt, test) {
    StripWindow shown;
    QList<bool> told;
    int queue = 0;
    QObject::connect(shown.strip, &TransferStrip::failureShown, shown.strip,
                     [&told](bool here) { told << here; });
    QObject::connect(shown.strip, &TransferStrip::queueRequested, shown.strip,
                     [&queue] { ++queue; });
    const quint64 id = shown.add("report.pdf");
    test.check(shown.appears(), "the transfer should be in view");
    shown.tell(id, Status::Error);
    shown.strip->setOutcome({QStringLiteral("Could not upload report.pdf"),
                             ActionResult::Failed,
                             QStringLiteral("permission\ndenied")});
    test.check(told == QList<bool>{false},
               "the row should say it first, and the status bar with it");
    test.check(waitUntil([&] {
                   return shown.shows(
                       QStringLiteral("Could not upload report.pdf"));
               }) &&
                   shown.names().isEmpty() &&
                   shown.shows(QStringLiteral("permission denied")),
               "a failure should stay in view with its reason");
    test.check(told.constLast(), "and then nobody else has to tell it");

    shown.strip->findChild<QPushButton *>()->click();
    test.check(queue == 1, "the queue should be one click away");
    QToolButton *dismiss = shown.button("Dismiss", "");
    test.check(dismiss != nullptr, "the failure should have a way out");
    if (dismiss)
        dismiss->click();
    test.check(!shown.strip->isVisible() && !told.constLast(),
               "once dismissed, the strip should be gone");
    shown.strip->setOutcome(
        {QStringLiteral("Uploaded report.pdf"), ActionResult::Done, {}});
    test.check(!shown.strip->isVisible(), "what goes well needs no notice");
    const auto *showQueue = shown.strip->findChild<QPushButton *>();
    shown.strip->setOutcome(
        {QStringLiteral("Nothing was uploaded"), ActionResult::Failed, {}},
        false);
    test.check(shown.strip->isVisible() && !showQueue->isVisible(),
               "the queue has nothing to add when nothing reached it");
    shown.strip->setOutcome({QStringLiteral("Could not upload report.pdf"),
                             ActionResult::Failed,
                             {}});
    test.check(showQueue->isVisible(), "and otherwise the notice leads to it");
    flushUiEvents();
    PaintWatcher watcher;
    shown.strip->installEventFilter(&watcher);
    shown.strip->setOutcome({QStringLiteral("Uploaded 2 files, 2 to check"),
                             ActionResult::Warning,
                             QStringLiteral("The originals are still here")});
    test.check(shown.strip->isVisible() &&
                   shown.shows(QStringLiteral("The originals are still here")),
               "what someone has to check should stay in view too");
    flushUiEvents();
    test.check(
        watcher.painted.contains(QPoint(kInTheIcon, shown.strip->height() / 2)),
        "and its icon should take the place of the one of the failure");
}

// The focus went to the first button of the window, which can be the one that
// disconnects.
OPENSCP_TEST(testTheFocusIsNotLeftToChanceWhenARowGoes, test) {
    StripWindow shown;
    QObject::connect(shown.strip, &TransferStrip::focusLost, shown.panel,
                     [&shown] { shown.panel->setFocus(); });
    auto *other = new QPushButton(&shown.window);
    shown.window.layout()->addWidget(other);
    const quint64 id = shown.add("last");
    test.check(shown.appears(), "the transfer should be in view");
    QToolButton *cancel = shown.button("Cancel", "last");
    test.check(cancel != nullptr, "a transfer should have its buttons");
    if (!cancel)
        return;
    cancel->setFocus();
    shown.manager.cancelTask(id);
    test.check(shown.window.focusWidget() == cancel,
               "the focus should stay while its row does");
    test.check(waitUntil([&] { return !shown.strip->isVisible(); }) &&
                   shown.window.focusWidget() == shown.panel,
               "and then go where the window says");
}

// With the queue paused, what had just been added seemed to be ignored.
OPENSCP_TEST(testAPausedQueueShowsWhatItHolds, test) {
    StripWindow shown;
    shown.manager.pauseAll();
    const quint64 id = shown.add("held");
    test.check(shown.appears() && shown.shows(QStringLiteral("Paused")),
               "what does not start should say why");
    QToolButton *resume = shown.button("Resume", "held");
    test.check(resume != nullptr, "and how to start it");
    if (resume)
        resume->click();
    test.check(shown.manager.taskSnapshot(id)->status == Status::Queued,
               "it should start from there");
}

OPENSCP_TEST(testOnlyTheConnectionInUseIsInView, test) {
    StripWindow shown;
    shown.add("left for later");
    test.check(shown.appears(), "the transfer should be in view");
    shown.strip->clear();
    test.check(!shown.strip->isVisible(),
               "the strip should go with its connection");
    shown.manager.setSessionIdentity(QStringLiteral("another-session"));
    shown.manager.pauseAll();
    test.check(!waitUntil([&] { return shown.strip->isVisible(); },
                          std::chrono::milliseconds(1100)),
               "what waits for another server should stay out");
}

} // namespace

int main(int argc, char **argv) {
    QApplication application(argc, argv);
    openscp::test::TestHarness harness("Transfer strip");
    const int result = harness.run(argc, argv);
    openscp::testsupport::drainThreadPool();
    return result;
}
