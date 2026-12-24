#include "logic/common/ActionReport.hpp"

#include <QCoreApplication>

namespace openscpui {
namespace {

// Named when it was a single entry, or else how many went well.
QString doneText(EntryOperation operation, const EntryOutcome &outcome) {
    const QString &name = outcome.name;
    const bool one = !name.isEmpty();
    const int count = outcome.succeeded;
    switch (operation) {
    case EntryOperation::Copy:
        return one ? QCoreApplication::translate("MainWindow", "Copied %1")
                         .arg(name)
                   : QCoreApplication::translate(
                         "MainWindow", "Copied %n items", nullptr, count);
    case EntryOperation::Move:
        return one ? QCoreApplication::translate("MainWindow", "Moved %1")
                         .arg(name)
                   : QCoreApplication::translate("MainWindow", "Moved %n items",
                                                 nullptr, count);
    case EntryOperation::MoveToTrash:
        return one ? QCoreApplication::translate("MainWindow",
                                                 "Moved %1 to the Trash")
                         .arg(name)
                   : QCoreApplication::translate("MainWindow",
                                                 "Moved %n items to the Trash",
                                                 nullptr, count);
    case EntryOperation::Delete:
        break;
    }
    return one ? QCoreApplication::translate("MainWindow", "Deleted %1")
                     .arg(name)
               : QCoreApplication::translate("MainWindow", "Deleted %n items",
                                             nullptr, count);
}

QString failedText(EntryOperation operation, const EntryOutcome &outcome) {
    const QString &name = outcome.name;
    const bool one = !name.isEmpty();
    const int count = outcome.failed;
    switch (operation) {
    case EntryOperation::Copy:
        return one ? QCoreApplication::translate("MainWindow",
                                                 "Could not copy %1")
                         .arg(name)
                   : QCoreApplication::translate("MainWindow",
                                                 "Could not copy %n items",
                                                 nullptr, count);
    case EntryOperation::Move:
        return one ? QCoreApplication::translate("MainWindow",
                                                 "Could not move %1")
                         .arg(name)
                   : QCoreApplication::translate("MainWindow",
                                                 "Could not move %n items",
                                                 nullptr, count);
    case EntryOperation::MoveToTrash:
        return one ? QCoreApplication::translate(
                         "MainWindow", "Could not move %1 to the Trash")
                         .arg(name)
                   : QCoreApplication::translate(
                         "MainWindow", "Could not move %n items to the Trash",
                         nullptr, count);
    case EntryOperation::Delete:
        break;
    }
    return one ? QCoreApplication::translate("MainWindow",
                                             "Could not delete %1")
                     .arg(name)
               : QCoreApplication::translate(
                     "MainWindow", "Could not delete %n items", nullptr, count);
}

} // namespace

ActionReport describe(EntryOperation operation, const EntryOutcome &outcome) {
    ActionReport report;
    report.detail = outcome.error;
    if (outcome.succeeded > 0)
        report.text = doneText(operation, outcome);
    else
        report.result = ActionResult::Canceled;

    if (outcome.failed > 0) {
        report.result = ActionResult::Failed;
        report.text =
            report.text.isEmpty()
                ? failedText(operation, outcome)
                : QCoreApplication::translate("MainWindow", "%1, %n failed",
                                              nullptr, outcome.failed)
                      .arg(report.text);
    }
    if (outcome.skipped > 0) {
        report.text =
            report.text.isEmpty()
                ? QCoreApplication::translate("MainWindow", "Skipped %n items",
                                              nullptr, outcome.skipped)
                : QCoreApplication::translate("MainWindow", "%1, %n skipped",
                                              nullptr, outcome.skipped)
                      .arg(report.text);
    }
    if (outcome.canceled) {
        // A folder may have lost part of what it held.
        const bool nothingEnded = outcome.succeeded + outcome.failed == 0;
        report.text = nothingEnded
                          ? QCoreApplication::translate(
                                "MainWindow", "Canceled before finishing")
                          : QCoreApplication::translate("MainWindow",
                                                        "%1 before canceling")
                                .arg(report.text);
        if (report.result == ActionResult::Done)
            report.result = ActionResult::Canceled;
    }
    return report;
}

} // namespace openscpui
