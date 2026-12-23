#pragma once

#include "logic/transfers/TransferTypes.hpp"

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
    QString completionMessage;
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
    void reset();

    private:
    // The path of `candidatePath` below `rootPath`, or a null string when it
    // is not inside it.
    static QString pathBelowRemoteRoot(const QString &candidatePath,
                                       const QString &rootPath);

    QSet<quint64> completedTaskIds_;
    QSet<quint64> downloadsToOpen_;
    QSet<quint64> runningTaskIds_;
};

} // namespace openscpui
