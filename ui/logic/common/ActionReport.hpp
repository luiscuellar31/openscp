// How something that the user asked for ended, for the status bar to say.
#pragma once

#include <QString>

namespace openscpui {

// A warning is done as far as OpenSCP knows, but someone has to check it.
enum class ActionResult { Done, Warning, Failed, Canceled };

struct ActionReport {
    QString text;
    ActionResult result = ActionResult::Done;
    // More about it, such as why it failed.
    QString detail = {};

    // Whether the detail has to be in sight.
    bool needsAttention() const {
        return result == ActionResult::Failed ||
               result == ActionResult::Warning;
    }
};

enum class EntryOperation { Copy, Move, MoveToTrash, Delete };

// How an operation on some files and folders ended. A folder counts as one,
// with everything it holds.
struct EntryOutcome {
    // Of the entry, when there was only one.
    QString name;
    int succeeded = 0;
    int failed = 0;
    int skipped = 0;
    bool canceled = false;
    QString error = {};
};

ActionReport describe(EntryOperation operation, const EntryOutcome &outcome);

} // namespace openscpui
