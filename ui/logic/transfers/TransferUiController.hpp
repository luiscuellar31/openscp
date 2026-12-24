#pragma once

#include "logic/common/ActionReport.hpp"
#include "logic/transfers/TransferTypes.hpp"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

namespace openscpui {

struct TransferUiUpdate {
    // An upload added a folder to the visible remote folder, or a deletion
    // took an entry from it, so it has to be listed again.
    bool scheduleRemoteRefresh = false;
    // Files uploaded directly to the visible remote folder, whose rows can be
    // updated one by one. A folder's cannot: its name can be a link that was
    // there, and only a listing tells the link from the folder behind it.
    QStringList uploadsInRemoteRoot;
    // What the batches in the report have done, when one of their transfers
    // has just ended; without a text otherwise.
    ActionReport report;
    QStringList completedDownloadPathsToOpen;
};

class TransferUiController {
    public:
    void initialize(const QVector<TransferTask> &snapshot);
    // `isListed` tells whether the visible remote folder lists an entry by a
    // name; an upload into one of its folders that it lists changes nothing
    // it shows.
    TransferUiUpdate
    observe(const QVector<TransferTask> &upserts,
            const QVector<quint64> &removedIds, bool remotePanelActive,
            const QString &remoteRoot,
            const std::function<bool(const QString &name)> &isListed = {});
    // Opens the download where it was saved, which "Rename" on a conflict
    // makes another path than the one requested.
    void openDownloadWhenCompleted(quint64 taskId);
    // Whether a task is running or about to be tried again. The queued ones
    // may be waiting for one that is paused.
    bool transfersRunning() const { return !runningTaskIds_.isEmpty(); }
    // What ends next is told apart. The rest of a batch still counts with what
    // the batch had done: it may have been paused, or a scan may find its files
    // slower than they are copied.
    void startNewReport() { reportedBatches_.clear(); }
    // The queue is at rest. A batch with nothing left to do has been told: if
    // something of it runs later, such as another try, it is told apart too.
    void endReport(const QSet<quint64> &unfinishedBatches);
    // The connection changed.
    void reset();

    private:
    // How a transfer that ended counts. A move whose original is still there is
    // done, and has to be checked.
    enum class Ending { Done, DoneToCheck, ToCheck, Failed, Canceled, Skipped };
    static Ending endingOf(const TransferTask &task);

    // What the transfers of a batch, or of several, have done.
    struct Tally {
        void add(const Tally &other);
        void count(Ending ending, TransferTask::Type type, int by);

        int uploaded = 0;
        int downloaded = 0;
        // Folders made and entries deleted, which come with a copy or a
        // synchronization.
        int changed = 0;
        int failed = 0;
        // They may be done, but someone has to look.
        int toCheck = 0;
        int canceled = 0;
        int skipped = 0;
        // Named while it is the only one, and the first that failed, which can
        // be why others did. Without an ID once it is tried again.
        TransferTask done;
        TransferTask failure;
        TransferTask doubt;
        // The ones that can be tried again.
        QHash<quint64, Ending> endings;
    };

    void addToTally(const TransferTask &task);
    void takeFromTally(const TransferTask &task);
    ActionReport describeReport() const;

    // The path of `candidatePath` below `rootPath`, or a null string when it
    // is not inside it.
    static QString pathBelowRemoteRoot(const QString &candidatePath,
                                       const QString &rootPath);

    QSet<quint64> finishedTaskIds_;
    QSet<quint64> downloadsToOpen_;
    QSet<quint64> runningTaskIds_;
    QHash<quint64, Tally> tallies_;
    // In the order in which each one had something to tell.
    QVector<quint64> reportedBatches_;
};

} // namespace openscpui
