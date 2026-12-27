// MainWindow remote-side operations and writeability state.
#include "app/MainWindow.hpp"
#include "logic/common/AppSettings.hpp"
#include "logic/common/MainWindowSharedUtils.hpp"
#include "logic/common/RowSelection.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/connections/SessionController.hpp"
#include "logic/connections/TerminalCommandBuilder.hpp"
#include "logic/remote/RemoteActionController.hpp"
#include "logic/remote/RemoteModel.hpp"
#include "logic/remote/RemoteOperationController.hpp"
#include "logic/transfers/TransferManager.hpp"
#include "widgets/common/FocusTraversalController.hpp"
#include "widgets/common/PaletteIcon.hpp"
#include "widgets/dialogs/PermissionsDialog.hpp"
#include "widgets/navigation/PathNavigationBar.hpp"
#include "widgets/platform/PlatformFilePicker.hpp"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QScrollBar>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>

namespace {

// Double-clicking a remote file downloads it into the folder chosen for
// downloads, set in Settings or by the last "Download to" choice.
QString downloadPathFor(const QString &downloadDir, const QString &remoteName) {
    QDir().mkpath(downloadDir);
    return QDir(downloadDir).filePath(remoteName);
}

// The remote entries at those rows. See MainWindow::localEntries().
QVector<openscpui::RemoteActionController::Entry>
remoteEntries(const RemoteModel &model, const QModelIndexList &rows) {
    QVector<openscpui::RemoteActionController::Entry> entries;
    entries.reserve(rows.size());
    for (const QModelIndex &row : rows)
        entries.push_back({model.nameAt(row), model.isDir(row)});
    return entries;
}

} // namespace

// Reveal a file in the system file manager (select/highlight when possible),

void MainWindow::goUpRight() {
    if (rightIsRemote_) {
        QString cur = rightRemoteModel_
                          ? rightRemoteModel_->rootPath()
                          : (rightPath_ ? rightPath_->path() : QString());
        cur = normalizeRemotePath(cur);
        if (cur == "/" || cur.isEmpty())
            return;
        if (cur.endsWith('/'))
            cur.chop(1);
        const qsizetype slash = cur.lastIndexOf('/');
        QString parent = (slash <= 0) ? "/" : cur.left(slash);
        setRightRemoteRoot(parent);
    } else {
        QString cur = rightPath_->path();
        QDir currentDir(cur);
        if (!currentDir.cdUp()) {
            const QString drive = chooseLocalDrive(
                rightPaneBar_->widgetForAction(actUpRight_), cur);
            if (!drive.isEmpty())
                setRightRoot(drive);
            return;
        }
        setRightRoot(currentDir.absolutePath());
    }
}

void MainWindow::goHomeRight() {
    if (rightIsRemote_) {
        // SFTP does not provide a portable remote HOME query; use root
        // fallback.
        setRightRemoteRoot(QStringLiteral("/"));
    } else {
        setRightRoot(preferredLocalHomePath());
    }
}

void MainWindow::openRightRemoteTerminal() {
    const auto &options = sessionController_->options();
    if (!rightIsRemote_ || !options.has_value()) {
        UiAlerts::information(this, tr("Open in terminal"),
                              tr("There is no connection to a server."));
        return;
    }

    const openscp::SessionOptions &sessionOptions = *options;
    const QString remotePath = normalizeRemotePath(
        rightRemoteModel_ ? rightRemoteModel_->rootPath()
                          : (rightPath_ ? rightPath_->path() : QString()));
    openscpui::AppSettings settings;
    const bool forceInteractiveLogin =
        settings
            .value(openscpui::settingskeys::kTerminalForceInteractiveLogin,
                   false)
            .toBool();
    const bool enableSftpCliFallback =
        settings
            .value(openscpui::settingskeys::kTerminalEnableSftpCliFallback,
                   true)
            .toBool();

    const openscpui::TerminalCommandBuilder terminalCommands;
    const openscpui::TerminalCommandResult command =
        terminalCommands.prepare(sessionOptions, remotePath,
                                 forceInteractiveLogin, enableSftpCliFallback);
    if (!command.isValid()) {
        UiAlerts::warning(this, tr("Open in terminal"),
                          tr("Could not open a terminal on the server.\n%1")
                              .arg(command.error.isEmpty()
                                       ? tr("Unknown error.")
                                       : command.error));
        return;
    }

    QString launchError;
    if (!terminalCommands.launch(command, &launchError)) {
        UiAlerts::warning(this, tr("Open in terminal"),
                          tr("Could not open a terminal on the server.\n%1")
                              .arg(launchError.isEmpty() ? tr("Unknown error.")
                                                         : launchError));
        return;
    }

    const bool hasPrivateKey = sessionOptions.private_key_path.has_value() &&
                               !sessionOptions.private_key_path->empty();
    const bool hasSavedPassword = sessionOptions.password.has_value() &&
                                  !sessionOptions.password->empty() &&
                                  !hasPrivateKey;
    QString statusMessage =
        tr("Opening a terminal on the server in %1").arg(remotePath);
    if (forceInteractiveLogin) {
        statusMessage += tr(" (you have to log in again)");
    } else if (hasSavedPassword) {
        statusMessage += tr(" (it may ask for your password again)");
    }
    statusBar()->showMessage(statusMessage, 6000);
}

void MainWindow::setRightRemoteRoot(const QString &path) {
    if (!rightIsRemote_)
        return;
    if (!rightRemoteModel_) {
        const QString normalized = normalizeRemotePath(path);
        rightPath_->setPath(normalized);
        addRecentRemotePath(normalized);
        refreshRightPathNavigation();
        refreshActionStates();
        statusBar()->showMessage(tr("Folder on the server: %1").arg(normalized),
                                 3000);
        return;
    }
    requestRemoteListing(path, false);
}

void MainWindow::refreshRightRemotePanel() {
    if (!rightIsRemote_)
        return;
    if (!rightRemoteModel_) {
        statusBar()->showMessage(
            tr("There is nothing to refresh: with this protocol the server "
               "does not show its files."),
            3000);
        return;
    }

    requestRemoteListing(rightRemoteModel_->rootPath(), true);
}

void MainWindow::requestRemoteListing(const QString &path, bool refresh,
                                      bool initialLoad) {
    if (!rightIsRemote_ || !rightRemoteModel_ || !remoteOps_ ||
        !remoteOps_->hasRequestedSession()) {
        statusBar()->showMessage(tr("There is no connection to a server."),
                                 4000);
        return;
    }

    const QString normalized = normalizeRemotePath(path);
    // A refresh of the folder being listed waits for that listing: replacing
    // it would discard its result, and uploads that keep finishing would keep
    // every listing from showing.
    if (refresh && activeRemoteListJob_ != 0 &&
        requestedRemotePath_ == normalized) {
        remoteRefreshPending_ = true;
        return;
    }
    remoteRefreshPending_ = false;
    // The new listing replaces the old one; interrupting it would drop the
    // control connection and make the next listing log in again.
    if (activeRemoteListJob_ != 0)
        remoteOps_->cancel(activeRemoteListJob_,
                           RemoteOperationController::Interrupt::No);

    requestedRemotePath_ = normalized;
    activeRemoteListIsRefresh_ = refresh;
    activeRemoteListIsInitial_ = initialLoad;
    if (initialLoad && normalized != QStringLiteral("/"))
        initialRemoteFallbackAttempted_ = false;
    rightPath_->setPath(normalized);
    refreshRightPathNavigation();
    // A refresh keeps the current entries usable until the new ones arrive.
    if (!refresh) {
        rightRemoteModel_->setLoading(normalized);
        // Disabling the focused view would pass the focus to "Disconnect",
        // where the next Enter disconnects; the view gets it back after the
        // listing.
        remoteViewHadFocus_ =
            openscpui::disableWithoutPassingFocus(rightView_) ||
            remoteViewHadFocus_;
    }
    RemoteOperationController::ListRequest request;
    request.path = normalized;
    request.includeHidden = prefShowHidden_;
    activeRemoteListJob_ = remoteOps_->submit(request);

    // Most take an instant, in which the message would only flash over what
    // was done last.
    constexpr int kSlowListingMs = 400;
    QTimer::singleShot(
        kSlowListingMs, this, [this, refresh, job = activeRemoteListJob_] {
            if (job == 0 || job != activeRemoteListJob_)
                return;
            // A refresh keeps the entries usable, so it leaves another message
            // in place.
            const QString shown = statusBar()->currentMessage();
            if (refresh && !shown.isEmpty() && shown != remoteListingMessage_)
                return;
            remoteListingMessage_ = refresh ? tr("Refreshing the folder…")
                                            : tr("Opening the folder…");
            statusBar()->showMessage(remoteListingMessage_, 0);
        });
}

void MainWindow::rightItemActivated(const QModelIndex &idx) {
    // Local mode (right panel is local): navigate into directories
    if (!rightIsRemote_) {
        if (!rightLocalModel_)
            return;
        const QFileInfo localFileInfo = rightLocalModel_->fileInfo(idx);
        if (localFileInfo.isDir()) {
            // See leftItemActivated().
            setRightRoot(localFileInfo.isShortcut()
                             ? localFileInfo.symLinkTarget()
                             : localFileInfo.absoluteFilePath());
        } else if (localFileInfo.isFile()) {
            openLocalPathWithPreference(localFileInfo.absoluteFilePath());
        }
        return;
    }
    // Remote mode: navigate or download/open file
    if (!rightRemoteModel_)
        return;
    if (rightRemoteModel_->isDir(idx)) {
        const QString name = rightRemoteModel_->nameAt(idx);
        const QString next =
            joinRemotePath(rightRemoteModel_->rootPath(), name);
        setRightRemoteRoot(next);
        return;
    }
    const QString name = rightRemoteModel_->nameAt(idx);
    {
        QString why;
        if (!isValidLocalEntryName(name, &why)) {
            UiAlerts::warning(this, tr("Invalid name"), why);
            return;
        }
    }
    const QString remotePath =
        joinRemotePath(rightRemoteModel_->rootPath(), name);
    const QString localPath = downloadPathFor(downloadDir_, name);
    // Reuse the exact active transfer for this session so repeated activation
    // opens the result once without creating process-global listener state.
    const std::optional<quint64> activeTaskId =
        transferMgr_->activeTaskIdForPaths(TransferTask::Type::Download,
                                           remotePath, localPath);
    quint64 taskId = activeTaskId.value_or(0);
    if (taskId == 0) {
        // Enqueue download so it appears in the queue (instead of direct
        // download)
        taskId = transferMgr_->enqueueDownload(remotePath, localPath);
        statusBar()->showMessage(tr("Queued: %n downloads", nullptr, 1), 3000);
        maybeShowTransferQueue();
    } else {
        // There was already an identical task in the queue; optionally show it
        maybeShowTransferQueue();
        statusBar()->showMessage(tr("That download is already in the queue"),
                                 2000);
    }
    if (taskId != 0) {
        transferUiController_.openDownloadWhenCompleted(taskId);
        // The task can complete very quickly, including before enqueueDownload
        // returns. Reconcile its current snapshot after registering intent.
        handleTransferUiUpdate({taskId}, {});
    }
}

void MainWindow::downloadRightToLeft() {
    if (!rightIsRemote_) {
        UiAlerts::information(this, tr("Download"),
                              tr("There is no connection to a server."));
        return;
    }
    if (!sessionController_->hasSession()) {
        UiAlerts::warning(this, tr("Server"),
                          tr("There is no connection to a server."));
        return;
    }
    if (isScpTransferMode()) {
        const QString baseRemote = normalizeRemotePath(
            rightPath_ ? rightPath_->path() : QStringLiteral("/"));
        const std::optional<QDir> dst = chooseDownloadFolder();
        if (!dst)
            return;
        bool inputAccepted = false;
        QString remoteInput = QInputDialog::getText(
            this, tr("Download"),
            tr("Path of the file (if it does not start with /, it is looked "
               "for in %1):")
                .arg(baseRemote),
            QLineEdit::Normal, baseRemote, &inputAccepted);
        if (!inputAccepted)
            return;
        remoteInput = remoteInput.trimmed();
        if (remoteInput.isEmpty())
            return;
        QString remotePath = remoteInput;
        if (!remotePath.startsWith('/'))
            remotePath = joinRemotePath(baseRemote, remotePath);
        remotePath = normalizeRemotePath(remotePath);
        const QString name = QFileInfo(remotePath).fileName();
        if (name.isEmpty()) {
            UiAlerts::warning(this, tr("Download"),
                              tr("Write the path of a file."));
            return;
        }
        // The connection can be lost while this is asked.
        if (!sessionController_->hasSession()) {
            UiAlerts::warning(this, tr("Server"),
                              tr("There is no connection to a server."));
            return;
        }
        TransferBatchOptions options;
        options.conflictPolicy = prefExistingFilePolicy_;
        transferMgr_->enqueueDownload(remotePath, dst->filePath(name), options);
        statusBar()->showMessage(tr("Queued: %n downloads", nullptr, 1), 4000);
        maybeShowTransferQueue();
        const qsizetype slash = remotePath.lastIndexOf('/');
        const QString parent =
            (slash <= 0) ? QStringLiteral("/") : remotePath.left(slash);
        setRightRemoteRoot(parent);
        return;
    }
    if (!rightRemoteModel_) {
        UiAlerts::warning(this, tr("Server"),
                          tr("There is no connection to a server."));
        return;
    }
    QModelIndexList rows = openscpui::selectedRows(*rightView_);
    if (rows.isEmpty()) {
        // Download everything visible (first level) if there is no selection
        int rowCount = rightRemoteModel_ ? rightRemoteModel_->rowCount() : 0;
        for (int rowIndex = 0; rowIndex < rowCount; ++rowIndex)
            rows << rightRemoteModel_->index(rowIndex, kNameColumn);
        if (rows.isEmpty()) {
            UiAlerts::information(this, tr("Download"),
                                  tr("Nothing to download."));
            return;
        }
    }
    downloadRemoteRows(rows, std::nullopt);
}

std::optional<QDir> MainWindow::chooseDownloadFolder() {
    const QString picked = QFileDialog::getExistingDirectory(
        this, tr("Select destination folder (local)"),
        downloadDir_.isEmpty() ? QDir::homePath() : downloadDir_);
    if (picked.isEmpty())
        return std::nullopt;
    downloadDir_ = picked;
    QDir folder(downloadDir_);
    if (!folder.exists()) {
        UiAlerts::warning(this, tr("Invalid destination"),
                          tr("Destination folder does not exist."));
        return std::nullopt;
    }
    return folder;
}

void MainWindow::downloadRemoteRows(const QModelIndexList &rows,
                                    std::optional<QDir> destination,
                                    bool moveSources) {
    const QString remoteBase = rightRemoteModel_->rootPath();
    const auto entries = remoteEntries(*rightRemoteModel_, rows);
    if (!destination)
        destination = chooseDownloadFolder();
    if (!destination)
        return;
    int skippedInvalidCount = 0;
    QVector<RemoteDownloadSeed> seeds;
    seeds.reserve(entries.size());
    for (const auto &entry : entries) {
        if (!isValidLocalEntryName(entry.name)) {
            ++skippedInvalidCount;
            continue;
        }
        seeds.push_back({joinRemotePath(remoteBase, entry.name),
                         destination->filePath(entry.name), entry.isDirectory});
    }
    if (moveSources && !seeds.isEmpty()) {
        const QString question =
            tr("Download %n items and delete them from the server?\n"
               "Source: %1\nDestination: %2",
               nullptr, pluralCount(seeds.size()))
                .arg(seeds.size() == 1 ? seeds.front().remotePath : remoteBase,
                     QDir::toNativeSeparators(destination->path()));
        if (!UiAlerts::confirm(this, QMessageBox::NoIcon, tr("Move"), question,
                               tr("Move")))
            return;
    }
    runRemoteDownloadPrescan(seeds, skippedInvalidCount, moveSources);
}

// Copy the selection from the right panel to the left.
// - Remote -> enqueue downloads (non-blocking).
// - Local  -> local-to-local copy (with overwrite policy).
void MainWindow::copyRightToLeft() {
    QDir dst(leftPath_->path());
    if (!dst.exists()) {
        UiAlerts::warning(
            this, tr("Invalid destination"),
            tr("The destination folder (left panel) does not exist."));
        return;
    }
    const auto rows = openscpui::selectedRows(*rightView_);
    if (rows.isEmpty()) {
        UiAlerts::information(this, tr("Copy"), tr("Nothing selected."));
        return;
    }

    if (!rightIsRemote_) {
        runLocalFsSelection(localEntries(rightLocalModel_, rows), dst, false);
        return;
    }

    // Remote -> Local: enqueue downloads
    if (!sessionController_->hasSession() || !rightRemoteModel_) {
        UiAlerts::warning(this, tr("Server"),
                          tr("There is no connection to a server."));
        return;
    }
    downloadRemoteRows(rows, dst);
}

// Move the selection from the right panel to the left.
// - Remote -> download with progress and delete remotely on success.
// - Local  -> local copy and delete the source.
void MainWindow::moveRightToLeft() {
    const auto rows = openscpui::selectedRows(*rightView_);
    if (rows.isEmpty()) {
        UiAlerts::information(this, tr("Move"), tr("Nothing selected."));
        return;
    }
    QDir dst(leftPath_->path());
    if (!dst.exists()) {
        UiAlerts::warning(
            this, tr("Invalid destination"),
            tr("The destination folder (left panel) does not exist."));
        return;
    }

    if (!rightIsRemote_) {
        runLocalFsSelection(localEntries(rightLocalModel_, rows), dst, true);
        return;
    }
    if (!rightRemoteModel_) {
        UiAlerts::warning(this, tr("Server"),
                          tr("There is no connection to a server."));
        return;
    }

    downloadRemoteRows(rows, dst, true);
}

void MainWindow::uploadViaDialog() {
    if (!rightIsRemote_ || !sessionController_->hasSession()) {
        UiAlerts::information(this, tr("Upload"),
                              tr("There is no connection to a server."));
        return;
    }
    const bool scpMode = isScpTransferMode();
    if (!scpMode && !rightRemoteModel_) {
        UiAlerts::warning(this, tr("Server"),
                          tr("There is no connection to a server."));
        return;
    }
    // The connection can be lost while the files are chosen, and the panel
    // then shows a local folder.
    const QString remoteBase = scpMode ? normalizeRemotePath(rightPath_->path())
                                       : rightRemoteModel_->rootPath();
    const QString startDir =
        uploadDir_.isEmpty() ? QDir::homePath() : uploadDir_;
    if (scpMode) {
        const QStringList picks = QFileDialog::getOpenFileNames(
            this, tr("Select files to upload"), startDir);
        if (picks.isEmpty())
            return;
        uploadDir_ = QFileInfo(picks.first()).dir().absolutePath();
        if (!sessionController_->hasSession()) {
            UiAlerts::warning(this, tr("Server"),
                              tr("There is no connection to a server."));
            return;
        }
        TransferBatchOptions options;
        options.conflictPolicy = prefExistingFilePolicy_;
        int enqueuedCount = 0;
        for (const QString &localPath : picks) {
            const QFileInfo localFileInfo(localPath);
            if (!localFileInfo.isFile())
                continue;
            transferMgr_->enqueueUpload(
                localFileInfo.absoluteFilePath(),
                joinRemotePath(remoteBase, localFileInfo.fileName()), options);
            ++enqueuedCount;
        }
        if (enqueuedCount > 0) {
            statusBar()->showMessage(
                tr("Queued: %n uploads", nullptr, enqueuedCount), 4000);
            maybeShowTransferQueue();
        }
        return;
    }
    const openscpui::PlatformFilePickerResult selection =
        uploadSourcePicker_->selectUploadSources(
            this, tr("Select files or folders to upload"), startDir);
    if (selection.failed()) {
        UiAlerts::warning(this, tr("Upload"), selection.errorMessage);
        return;
    }
    const QStringList &picks = selection.paths;
    if (picks.isEmpty())
        return;
    QVector<QPair<QString, QString>> roots;
    roots.reserve(picks.size());
    for (const QString &pickedPath : picks) {
        const QFileInfo selectedPathInfo(pickedPath);
        if (!selectedPathInfo.isDir() && !selectedPathInfo.isFile())
            continue;
        if (roots.isEmpty()) {
            uploadDir_ = selectedPathInfo.isDir()
                             ? selectedPathInfo.absoluteFilePath()
                             : selectedPathInfo.dir().absolutePath();
        }
        roots.push_back(
            {selectedPathInfo.absoluteFilePath(),
             joinRemotePath(remoteBase, selectedPathInfo.fileName())});
    }
    if (roots.isEmpty()) {
        statusBar()->showMessage(tr("Nothing to upload."), 4000);
        return;
    }
    startLocalUploadDiscovery(roots, false);
}

void MainWindow::newDirRight() {
    // The panel can change sides while the name is typed.
    const bool remote = rightIsRemote_;
    if (remote && (!remoteActionController_ || !rightRemoteModel_))
        return;
    const QString folder =
        remote ? rightRemoteModel_->rootPath() : rightPath_->path();
    QString name;
    if (!promptValidEntryName(this, tr("New folder"), tr("Name:"), {}, name,
                              remote ? EntryNameTarget::Remote
                                     : EntryNameTarget::Local))
        return;
    if (remote) {
        remoteActionController_->createDirectory(folder, name);
    } else {
        const QDir base(folder);
        if (!createLocalDirectory(base, name))
            return;
        setRightRoot(base.absolutePath());
    }
}

// Create a new empty file in the right pane (local only).
void MainWindow::newFileRight() {
    // See newDirRight().
    const bool remote = rightIsRemote_;
    if (remote && (!remoteActionController_ || !rightRemoteModel_))
        return;
    const QString folder =
        remote ? rightRemoteModel_->rootPath() : rightPath_->path();
    QString name;
    if (!promptValidEntryName(this, tr("New file"), tr("Name:"), {}, name,
                              remote ? EntryNameTarget::Remote
                                     : EntryNameTarget::Local))
        return;
    if (remote) {
        remoteActionController_->createFile(folder, name);
    } else {
        const QDir base(folder);
        if (!createLocalFile(base, name))
            return;
        setRightRoot(base.absolutePath());
    }
}

// Rename the selected entry on the right pane (local or remote).
void MainWindow::renameRightSelected() {
    const auto rows = openscpui::selectedRows(*rightView_);
    if (rows.size() != 1) {
        UiAlerts::information(this, tr("Rename"),
                              tr("Select exactly one item."));
        return;
    }
    if (rightIsRemote_) {
        if (!remoteActionController_ || !rightRemoteModel_)
            return;
        const QString folder = rightRemoteModel_->rootPath();
        const QString oldName = rightRemoteModel_->nameAt(rows.first());
        bool inputAccepted = false;
        const QString newName =
            QInputDialog::getText(this, tr("Rename"), tr("New name:"),
                                  QLineEdit::Normal, oldName, &inputAccepted);
        if (!inputAccepted || newName.isEmpty() || newName == oldName)
            return;
        QString invalidReason;
        if (!isValidEntryName(newName, &invalidReason)) {
            UiAlerts::warning(this, tr("Invalid name"), invalidReason);
            return;
        }
        remoteActionController_->rename(folder, oldName, newName);
    } else {
        const QFileInfo selectedFileInfo =
            rightLocalModel_->fileInfo(rows.first());
        if (!renameLocalSelectedEntry(selectedFileInfo))
            return;
        setRightRoot(rightPath_->path());
    }
}

void MainWindow::deleteRightSelected() {
    const auto rows = openscpui::selectedRows(*rightView_);
    if (rows.isEmpty()) {
        UiAlerts::information(this, tr("Delete"), tr("Nothing selected."));
        return;
    }
    if (rightIsRemote_) {
        if (!remoteActionController_ || !rightRemoteModel_)
            return;
        remoteActionController_->remove(
            rightRemoteModel_->rootPath(),
            remoteEntries(*rightRemoteModel_, rows));
        return;
    }

    runLocalDelete(localEntries(rightLocalModel_, rows));
}

// Show context menu for the right pane based on current state.
void MainWindow::showRightContextMenu(const QPoint &pos) {
    if (!rightContextMenu_)
        rightContextMenu_ = new QMenu(this);

    // Selection state and ability to go up
    const auto *selectionModel = rightView_->selectionModel();
    const bool hasSel = selectionModel && selectionModel->hasSelection();
    const bool canGoUp = canGoUpRight();

    if (isScpTransferMode()) {
        QVector<QAction *> entries;
        if (canGoUp)
            entries.push_back(actUpRight_);
        entries.push_back(actUploadRight_);
        entries.push_back(actDownloadF7_);
        entries.push_back(actOpenTerminalRight_);
        rebuildContextMenu(rightContextMenu_, entries);
        rightContextMenu_->popup(rightView_->viewport()->mapToGlobal(pos));
        return;
    }

    QVector<QAction *> entries;
    if (rightIsRemote_) {
        const auto &options = sessionController_->options();
        const bool supportsRemotePermissions =
            options.has_value() &&
            openscp::capabilitiesForProtocol(options->protocol)
                .can_set_permissions;
        // Up option (if applicable)
        if (canGoUp)
            entries.push_back(actUpRight_);
        entries.push_back(actFavoriteToggleRight_);
        entries.push_back(nullptr);

        // Always show "Download" on remote, regardless of selection
        entries.push_back(actDownloadF7_);

        if (!hasSel) {
            // No selection: creation and navigation
            if (remoteTakesChanges()) {
                entries.push_back(actNewFileRight_);
                entries.push_back(actNewDirRight_);
            }
        } else {
            // With selection on remote
            entries.push_back(actCopyRight_);
            if (remoteTakesChanges()) {
                entries.push_back(nullptr);
                entries.push_back(actUploadRight_);
                entries.push_back(actNewFileRight_);
                entries.push_back(actNewDirRight_);
                entries.push_back(actRenameRight_);
                entries.push_back(actDeleteRight_);
                entries.push_back(actMoveRight_);
                if (supportsRemotePermissions) {
                    entries.push_back(nullptr);
                    auto *changePerms = new QAction(
                        openscpui::paletteIcon(QStringLiteral(
                            ":/assets/icons/action-permissions.svg")),
                        tr("Change permissions…"), rightContextMenu_);
                    connect(changePerms, &QAction::triggered, this,
                            &MainWindow::changeRemotePermissions);
                    entries.push_back(changePerms);
                }
            }
        }
        entries.push_back(nullptr);
        entries.push_back(actOpenTerminalRight_);
    } else {
        // Local: Up option if applicable
        if (canGoUp)
            entries.push_back(actUpRight_);
        entries.push_back(actFavoriteToggleRight_);
        entries.push_back(nullptr);
        if (!hasSel) {
            // No selection: creation
            entries.push_back(actNewFileRight_);
            entries.push_back(actNewDirRight_);
        } else {
            // With selection: local operations + copy/move from left
            entries.push_back(actNewFileRight_);
            entries.push_back(actNewDirRight_);
            entries.push_back(actRenameRight_);
            entries.push_back(actDeleteRight_);
            entries.push_back(nullptr);
            // Copy/move the selection from the right panel to the left
            entries.push_back(actCopyRight_);
            entries.push_back(actMoveRight_);
        }
    }
    rebuildContextMenu(rightContextMenu_, entries);
    rightContextMenu_->popup(rightView_->viewport()->mapToGlobal(pos));
}

void MainWindow::changeRemotePermissions() {
    if (!rightIsRemote_ || !remoteActionController_ || !rightRemoteModel_) {
        return;
    }
    const auto &options = sessionController_->options();
    const auto capabilities =
        options.has_value()
            ? openscp::capabilitiesForProtocol(options->protocol)
            : openscp::ProtocolCapabilities{};
    if (!capabilities.can_set_permissions) {
        UiAlerts::information(this, tr("Permissions"),
                              tr("This protocol cannot change permissions."));
        return;
    }
    const auto rows = openscpui::selectedRows(*rightView_);
    if (rows.size() != 1) {
        UiAlerts::information(this, tr("Permissions"),
                              tr("Select only one item."));
        return;
    }
    const QModelIndex index = rows.first();
    remoteActionController_->changePermissions(
        rightRemoteModel_->rootPath(),
        {rightRemoteModel_->nameAt(index), rightRemoteModel_->isDir(index)});
}

bool MainWindow::remoteTakesChanges() const {
    return rightIsRemote_ && rightRemoteModel_ &&
           sessionController_->hasSession() &&
           openscpui::RemoteActionController::availability(
               sessionController_->capabilities())
               .canMutate;
}
