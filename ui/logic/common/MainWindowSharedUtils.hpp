// Shared helper utilities for MainWindow split implementation files.
#pragma once

#include "logic/navigation/RemotePath.hpp"
#include "logic/transfers/TransferTypes.hpp"
#include "openscp/RemoteError.hpp"

#include <QDir>
#include <QFileInfo>
#include <QPair>
#include <QString>
#include <QVector>
#include <QWidget>

#include <functional>
#include <string>

class QSettings;

inline constexpr int kNameColumn = 0;

struct PathDepthComparator {
    bool deepestFirst = false;

    bool operator()(const QString &left, const QString &right) const;
};

// Creates a folder, and fails when something with that name is there already.
bool createLocalFolder(const QString &path, QString *error = nullptr);

// Why nothing could be created at `path`, or renamed to it: `problem`, unless
// there is a plainer reason.
QString newEntryProblem(const QString &path, const QString &problem);

// The name the disk keeps for the entry that `info` names. A volume that
// ignores case can keep another one, as "Makefile" for "makefile".
QString storedLocalName(const QFileInfo &info);

enum class LocalRenameResult { Moved, CrossDevice, Failed };

// Attempts only the filesystem's native rename operation. Callers can choose
// whether a cross-volume move should fall back to copying.
LocalRenameResult renameLocalEntry(const QString &sourcePath,
                                   const QString &targetPath,
                                   QString *error = nullptr);

// Removes a file, a directory tree, or a symbolic link. A link is removed
// itself, never through its target. A missing entry counts as removed.
//
// This is the last barrier before files are gone, so it does not trust its
// caller: it refuses a path that is not absolute, a whole disk, and the home
// folder or one that holds it. A folder that cannot be removed itself keeps
// all it holds, and other disks mounted inside one are left alone.
// `shouldCancel` is asked before each entry.
bool removeLocalEntry(const QString &path, QString *error = nullptr,
                      const std::function<bool()> &shouldCancel = {});

enum class LocalTrashResult { Moved, Failed, Refused };

// Moves a file, a folder, or a link itself to the Trash of the system. It
// refuses what removeLocalEntry() refuses, and a folder with another disk
// mounted inside, which emptying the Trash could then empty. `Failed` leaves
// the entry where it was, as on a disk without a Trash, and never deletes it.
LocalTrashResult trashLocalEntry(const QString &path, QString *error = nullptr);

// How trashLocalEntry() asks the system. The tests set their own, so that none
// of them can reach the real Trash.
extern bool (*moveToSystemTrash)(const QString &path);

// Copies a file, folder tree, or link through a staged sibling. Once the copy
// is complete it replaces an existing destination, or fails without `replace`.
// Hidden entries are included and links are recreated, not followed. Special
// files, copying a folder into itself, replacing what removeLocalEntry()
// refuses to delete and whatever cannot be read fail. `shouldCancel` is asked
// before each entry; a canceled or failed copy removes what it staged and
// leaves the destination as it was.
bool copyLocalEntry(const QString &srcPath, const QString &dstPath,
                    QString &error,
                    const std::function<bool()> &shouldCancel = {},
                    bool replace = false);

// Renames the entry, with `replace` as in copyLocalEntry(). Across volumes it
// falls back to that one and removes the source only after the copy succeeds
// and while nothing was added or changed there meanwhile.
bool moveLocalEntry(const QString &srcPath, const QString &dstPath,
                    QString &error,
                    const std::function<bool()> &shouldCancel = {},
                    bool replace = false);

// Whether a local panel showing `path` can go up. Windows has no single root
// above its drives, so there a drive or share root goes up to a choice of
// drives (chooseLocalDrive()).
bool canGoUpLocally(const QString &path);

// Shows the mounted drives below `anchor` and returns the chosen one's root,
// or an empty string. Windows only; elsewhere it returns an empty string.
QString chooseLocalDrive(QWidget *anchor, const QString &currentPath);

bool isValidEntryName(const QString &name, QString *why = nullptr);
// isValidEntryName(), and also a valid name for a local file or folder on this
// computer: Windows refuses some names that servers accept, such as "a:b",
// "CON" or one ending in a dot. Use it wherever a name becomes local.
bool isValidLocalEntryName(const QString &name, QString *why = nullptr);

// Where a name typed in promptValidEntryName() will be used.
enum class EntryNameTarget { Remote, Local };
// Asks for a name, and again while it is not valid. False when there is no name
// to use: the user canceled, or left it empty or as it was.
bool promptValidEntryName(QWidget *parent, const QString &dialogTitle,
                          const QString &labelText, const QString &initialValue,
                          QString &nameOut,
                          EntryNameTarget target = EntryNameTarget::Remote);
QString shortRemoteError(const QString &raw, const QString &fallback);
// Why a connection could not be opened, and what to check, in plain words.
QString connectionProblem(const QString &raw);
// Why an operation failed, in plain words when the kind of error says it. Many
// servers give no reason: `hint` then says what it could be.
QString remoteProblem(const openscp::RemoteError &error, const std::string &raw,
                      const QString &hint = {});

// What a scan of remote folders left out.
struct LeftOutEntries {
    quint64 invalidNames = 0;
    quint64 unlistedFolders = 0;
    quint64 unreadableItems = 0;
    quint64 skippedLinks = 0;
    quint64 systemFiles = 0;
    quint64 depthLimits = 0;
};
// "Left out: 2 items with invalid names, 1 link", in the same order wherever
// a scan reports it, without the counts that are zero; empty when nothing
// was left out.
QString leftOutSummary(const LeftOutEntries &leftOut);

// What Settings says to do with a file that is already at the destination of
// a transfer. An unknown value asks.
TransferConflictPolicy storedExistingFilePolicy(const QSettings &settings);

struct LocalFsPair {
    QString sourcePath;
    QString targetPath;
    // The user agreed to replace what is at the target. Without it, what shows
    // up there later is kept.
    bool replace = false;
};
QVector<LocalFsPair> buildLocalDestinationPairsWithOverwritePrompt(
    QWidget *parent, const QVector<QFileInfo> &sources,
    const QDir &destinationDir, int *skippedCount = nullptr);
