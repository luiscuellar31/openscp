// MainWindow local-side filesystem operations and local navigation.
#include "app/MainWindow.hpp"
#include "logic/common/MainWindowSharedUtils.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/connections/SessionController.hpp"
#include "logic/remote/RemoteModel.hpp"
#include "logic/remote/RemoteOperationController.hpp"
#include "logic/transfers/TransferManager.hpp"
#include "widgets/navigation/PathNavigationBar.hpp"
#include "widgets/platform/PlatformPathActions.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QStatusBar>
#include <QThreadPool>
#include <QToolBar>

#include <algorithm>
#include <functional>
#include <memory>

namespace {

QString buildLocalFsSummaryMessage(bool deleteSource, int successCount,
                                   int failureCount, int skippedCount) {
    if (deleteSource) {
        return QString(QCoreApplication::translate(
                           "MainWindow",
                           "Moved OK: %1  |  Failed: %2  |  Skipped: %3"))
            .arg(successCount)
            .arg(failureCount)
            .arg(skippedCount);
    }
    if (skippedCount > 0) {
        return QString(QCoreApplication::translate(
                           "MainWindow",
                           "Copied: %1  |  Failed: %2  |  Skipped: %3"))
            .arg(successCount)
            .arg(failureCount)
            .arg(skippedCount);
    }
    return QString(QCoreApplication::translate("MainWindow",
                                               "Copied: %1  |  Failed: %2"))
        .arg(successCount)
        .arg(failureCount);
}

// The progress of a local operation on `items` entries. It shows once the
// operation has taken a second, so a short one never flashes it, and its
// Cancel sets `canceled`.
QProgressDialog *
createLocalFsProgress(QWidget *parent, const QString &title,
                      const QString &label, qsizetype items,
                      const std::shared_ptr<std::atomic_bool> &canceled) {
    auto *progress = new QProgressDialog(
        label, QCoreApplication::translate("MainWindow", "Cancel"), 0,
        items > 1 ? static_cast<int>(items) : 0, parent);
    progress->setObjectName(QStringLiteral("localOperationProgress"));
    progress->setWindowTitle(title);
    // Its only button, Cancel would otherwise take Enter and stop the
    // operation by accident.
    if (auto *cancel = progress->findChild<QPushButton *>())
        cancel->setAutoDefault(false);
    progress->setWindowModality(Qt::NonModal);
    progress->setAutoClose(false);
    progress->setAutoReset(false);
    progress->setMinimumDuration(1000);
    // Starts the wait; without a value the dialog never shows by itself.
    progress->setValue(0);
    QObject::connect(progress, &QProgressDialog::canceled, progress,
                     [canceled] { canceled->store(true); });
    return progress;
}

} // namespace

QString MainWindow::preferredLocalHomePath() const {
    const QString home = QDir::homePath();
    if (!home.isEmpty()) {
        const QString absoluteHome = QDir(home).absolutePath();
        if (QDir(absoluteHome).exists())
            return absoluteHome;
    }
    return QDir::rootPath();
}

QVector<MainWindow::LocalFsPair>
MainWindow::toLocalFsPairs(const QVector<QPair<QString, QString>> &pairs) {
    QVector<LocalFsPair> localFsPairs;
    localFsPairs.reserve(pairs.size());
    for (const auto &pair : pairs)
        localFsPairs.push_back({pair.first, pair.second});
    return localFsPairs;
}

void MainWindow::runLocalFsSelection(const QModelIndexList &rows,
                                     QFileSystemModel *sourceModel,
                                     const QDir &destination,
                                     bool deleteSource) {
    QVector<QFileInfo> sources;
    sources.reserve(rows.size());
    for (const QModelIndex &index : rows)
        sources.push_back(sourceModel->fileInfo(index));

    int skipped = 0;
    const auto selectedPairs = buildLocalDestinationPairsWithOverwritePrompt(
        this, sources, destination, &skipped);
    runLocalFsOperation(toLocalFsPairs(selectedPairs), deleteSource, skipped);
}

void MainWindow::chooseLeftDir() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Select left folder"), leftPath_->path());
    if (!dir.isEmpty())
        setLeftRoot(dir);
}

// Browse and set the right pane root directory (local mode).
void MainWindow::chooseRightDir() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Select right folder"), rightPath_->path());
    if (!dir.isEmpty())
        setRightRoot(dir);
}

// Set the left pane root, validating the path and updating view/status.
void MainWindow::setLeftRoot(const QString &path) {
    if (QDir(path).exists()) {
        const QString normalized = QDir(path).absolutePath();
        leftPath_->setPath(normalized);
        // index() alone finds no folder inside a hidden one, such as AppData
        // or ~/.config, once the model has listed it while hidden entries
        // are filtered out; setRootPath() makes the path visible.
        leftView_->setRootIndex(leftModel_->setRootPath(normalized));
        addRecentLocalPath(normalized);
        refreshLeftPathNavigation();
        updateDeleteShortcutEnables();
    } else {
        UiAlerts::warning(this, tr("Invalid path"),
                          tr("Folder does not exist."));
    }
}

// Set the right (local) pane root and update view/status.
void MainWindow::setRightRoot(const QString &path) {
    if (QDir(path).exists()) {
        const QString normalized = QDir(path).absolutePath();
        rightPath_->setPath(normalized);
        // See setLeftRoot().
        rightView_->setRootIndex(rightLocalModel_->setRootPath(normalized));
        addRecentLocalPath(normalized);
        refreshRightPathNavigation();
        updateDeleteShortcutEnables();
    } else {
        UiAlerts::warning(this, tr("Invalid path"),
                          tr("Folder does not exist."));
    }
}

void MainWindow::runLocalFsOperation(
    const QVector<LocalFsPair> &pairs, bool deleteSource, int skippedCount,
    std::function<void(bool allSucceeded)> onFinished) {
    if (pairs.isEmpty()) {
        statusBar()->showMessage(
            buildLocalFsSummaryMessage(deleteSource, 0, 0, skippedCount), 5000);
        if (onFinished)
            onFinished(true);
        return;
    }

    ++localFsJobsInFlight_;
    const QString label = deleteSource ? tr("Moving selected items...")
                                       : tr("Copying selected items...");
    statusBar()->showMessage(label, 1500);

    // Canceling stops before the next entry; a file being copied finishes
    // first.
    auto operationCanceled = std::make_shared<std::atomic_bool>(false);
    const QPointer<QProgressDialog> progressDialog(
        createLocalFsProgress(this, deleteSource ? tr("Move") : tr("Copy"),
                              label, pairs.size(), operationCanceled));

    QPointer<MainWindow> self(this);
    localFsPool_.start([self, pairs, deleteSource, skippedCount, onFinished,
                        label, progressDialog, operationCanceled,
                        canceled = localFsCanceled_]() {
        int successCount = 0;
        int failureCount = 0;
        QString lastError;
        const auto shouldCancel = [canceled, operationCanceled] {
            return canceled->load() || operationCanceled->load();
        };

        bool wasCanceled = false;
        for (qsizetype index = 0; index < pairs.size(); ++index) {
            if (shouldCancel()) {
                wasCanceled = true;
                break;
            }
            const LocalFsPair &pair = pairs[index];
            if (QObject *const app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [progressDialog, index,
                     text = label + QLatin1Char('\n') +
                            QFileInfo(pair.sourcePath).fileName()] {
                        if (!progressDialog)
                            return;
                        progressDialog->setLabelText(text);
                        if (progressDialog->maximum() > 0)
                            progressDialog->setValue(static_cast<int>(index));
                    },
                    Qt::QueuedConnection);
            }
            QString operationError;
            const bool succeeded =
                deleteSource ? moveLocalEntry(pair.sourcePath, pair.targetPath,
                                              operationError, shouldCancel)
                             : copyLocalEntry(pair.sourcePath, pair.targetPath,
                                              operationError, shouldCancel);
            if (succeeded) {
                ++successCount;
            } else if (shouldCancel()) {
                // A canceled entry is left as it was, not failed.
                wasCanceled = true;
                break;
            } else {
                ++failureCount;
                lastError = operationError;
            }
        }

        QObject *const app = QCoreApplication::instance();
        if (!app)
            return;
        QMetaObject::invokeMethod(
            app,
            [self, successCount, failureCount, skippedCount, lastError,
             deleteSource, onFinished, progressDialog, wasCanceled]() {
                if (progressDialog)
                    progressDialog->deleteLater();
                if (!self)
                    return;

                --self->localFsJobsInFlight_;
                if (onFinished)
                    onFinished(failureCount == 0 && !wasCanceled);

                // Refreshing the panels shows their paths, so the result,
                // with its errors, comes after.
                self->setLeftRoot(self->leftPath_->path());
                if (!self->rightIsRemote_) {
                    self->setRightRoot(self->rightPath_->path());
                }
                self->updateDeleteShortcutEnables();

                QString statusMessage = buildLocalFsSummaryMessage(
                    deleteSource, successCount, failureCount, skippedCount);
                if (wasCanceled) {
                    statusMessage +=
                        QStringLiteral("  |  ") +
                        QCoreApplication::translate("MainWindow", "Canceled");
                }
                if (failureCount > 0 && !lastError.isEmpty()) {
                    statusMessage += "\n" +
                                     QCoreApplication::translate(
                                         "MainWindow", "Last error: ") +
                                     lastError;
                }
                self->statusBar()->showMessage(statusMessage, 6000);
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::copyLeftToRight() {
    if (rightIsRemote_) {
        // ---- REMOTE branch: upload files (PUT) to the current remote
        // directory ----
        if (!sessionController_->hasSession()) {
            UiAlerts::warning(this, tr("Remote"),
                              tr("No active remote session."));
            return;
        }
        const bool scpMode = isScpTransferMode();
        if (!scpMode && !rightRemoteModel_) {
            UiAlerts::warning(this, tr("Remote"),
                              tr("No active remote session."));
            return;
        }

        // Selection on the left panel (local source)
        auto selectionModel = leftView_->selectionModel();
        if (!selectionModel) {
            UiAlerts::warning(this, tr("Copy"), tr("No selection available."));
            return;
        }
        const auto rows = selectionModel->selectedRows(kNameColumn);
        if (rows.isEmpty()) {
            UiAlerts::information(this, tr("Copy"),
                                  tr("No entries selected in the left panel."));
            return;
        }

        const QString remoteBase =
            scpMode ? normalizeRemotePath(rightPath_ ? rightPath_->path()
                                                     : QString())
                    : rightRemoteModel_->rootPath();
        QVector<QPair<QString, QString>> roots;
        roots.reserve(rows.size());
        int skippedDirs = 0;
        for (const QModelIndex &idx : rows) {
            const QFileInfo sourceFileInfo = leftModel_->fileInfo(idx);
            if (sourceFileInfo.isDir()) {
                if (scpMode) {
                    ++skippedDirs;
                    continue;
                }
            } else if (!sourceFileInfo.isFile()) {
                continue;
            }
            roots.push_back(
                {sourceFileInfo.absoluteFilePath(),
                 joinRemotePath(remoteBase, sourceFileInfo.fileName())});
        }
        if (!roots.isEmpty())
            startLocalUploadDiscovery(roots, false);
        if (roots.isEmpty() && skippedDirs > 0) {
            UiAlerts::information(
                this, tr("Upload"),
                tr("Transfer-only mode currently supports uploading files "
                   "only."));
        } else if (skippedDirs > 0) {
            statusBar()->showMessage(
                tr("Preparing uploads; folders skipped in transfer-only "
                   "mode: %1")
                    .arg(skippedDirs),
                5000);
        }
        return;
    }

    // ---- LOCAL→LOCAL branch: existing logic as-is ----
    const QString dstDirPath = rightPath_->path();
    QDir dstDir(dstDirPath);
    if (!dstDir.exists()) {
        UiAlerts::warning(this, tr("Invalid destination"),
                          tr("Destination folder does not exist."));
        return;
    }

    auto selectionModel = leftView_->selectionModel();
    if (!selectionModel) {
        UiAlerts::warning(this, tr("Copy"), tr("No selection available."));
        return;
    }
    const auto rows = selectionModel->selectedRows(kNameColumn);
    if (rows.isEmpty()) {
        UiAlerts::information(this, tr("Copy"),
                              tr("No entries selected in the left panel."));
        return;
    }

    runLocalFsSelection(rows, leftModel_, dstDir, false);
}

void MainWindow::moveLeftToRight() {
    if (rightIsRemote_) {
        if (!rightRemoteModel_ || !transferMgr_ ||
            !sessionController_->hasSession()) {
            UiAlerts::warning(this, tr("Remote"),
                              tr("No active remote session."));
            return;
        }
        auto *selection = leftView_->selectionModel();
        const auto rows = selection ? selection->selectedRows(kNameColumn)
                                    : QModelIndexList{};
        if (rows.isEmpty()) {
            UiAlerts::information(this, tr("Move"),
                                  tr("No entries selected in the left panel."));
            return;
        }
        if (UiAlerts::question(this, tr("Confirm move"),
                               tr("This will upload to the server and "
                                  "delete the local source.\nContinue?")) !=
            QMessageBox::Yes) {
            return;
        }

        QVector<QPair<QString, QString>> roots;
        roots.reserve(rows.size());
        const QString remoteBase = rightRemoteModel_->rootPath();
        for (const QModelIndex &index : rows) {
            const QFileInfo source = leftModel_->fileInfo(index);
            if (!source.isFile() && !source.isDir())
                continue;
            roots.push_back({source.absoluteFilePath(),
                             joinRemotePath(remoteBase, source.fileName())});
        }
        startLocalUploadDiscovery(roots, true);
        return;
    }

    // ---- Existing LOCAL→LOCAL branch ----
    const QString dstDirPath = rightPath_->path();
    QDir dstDir(dstDirPath);
    if (!dstDir.exists()) {
        UiAlerts::warning(this, tr("Invalid destination"),
                          tr("Destination folder does not exist."));
        return;
    }
    const auto rows = leftView_->selectionModel()->selectedRows(kNameColumn);
    if (rows.isEmpty()) {
        UiAlerts::information(this, tr("Move"),
                              tr("No entries selected in the left panel."));
        return;
    }
    if (UiAlerts::question(
            this, tr("Confirm move"),
            tr("Move the selected items to the other panel?\n"
               "Items on another volume will be copied and then removed.")) !=
        QMessageBox::Yes)
        return;
    runLocalFsSelection(rows, leftModel_, dstDir, true);
}

void MainWindow::deleteFromLeft() {
    const auto rows = leftView_->selectionModel()->selectedRows(kNameColumn);
    if (rows.isEmpty()) {
        UiAlerts::information(this, tr("Delete"),
                              tr("No entries selected in the left panel."));
        return;
    }
    if (UiAlerts::warning(this, tr("Confirm delete"),
                          tr("This will permanently delete the selected "
                             "items in the left panel.\nContinue?"),
                          QMessageBox::Yes | QMessageBox::No) !=
        QMessageBox::Yes)
        return;
    QStringList paths;
    for (const QModelIndex &idx : rows)
        paths.push_back(leftModel_->fileInfo(idx).absoluteFilePath());
    runLocalDelete(paths);
}

void MainWindow::runLocalDelete(const QStringList &paths) {
    if (paths.isEmpty())
        return;
    // A large tree, or a network volume, can take long to delete, so it runs
    // on the local pool rather than on the UI thread.
    ++localFsJobsInFlight_;
    QPointer<MainWindow> self(this);
    localFsPool_.start([self, paths, canceled = localFsCanceled_]() {
        int deletedCount = 0;
        int failedCount = 0;
        for (const QString &path : paths) {
            if (canceled->load())
                break;
            removeLocalEntry(path) ? ++deletedCount : ++failedCount;
        }
        QObject *const app = QCoreApplication::instance();
        if (!app)
            return;
        QMetaObject::invokeMethod(
            app,
            [self, deletedCount, failedCount]() {
                if (!self)
                    return;
                --self->localFsJobsInFlight_;
                // As after a copy, the result comes after the refresh.
                self->setLeftRoot(self->leftPath_->path());
                if (!self->rightIsRemote_)
                    self->setRightRoot(self->rightPath_->path());
                self->updateDeleteShortcutEnables();
                self->statusBar()->showMessage(tr("Deleted: %1  |  Failed: %2")
                                                   .arg(deletedCount)
                                                   .arg(failedCount),
                                               5000);
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::goUpLeft() {
    QString currentPath = leftPath_->path();
    QDir currentDir(currentPath);
    if (!currentDir.cdUp()) {
        const QString drive = chooseLocalDrive(
            leftPaneBar_->widgetForAction(actUpLeft_), currentPath);
        if (!drive.isEmpty())
            setLeftRoot(drive);
        return;
    }
    setLeftRoot(currentDir.absolutePath());
    updateDeleteShortcutEnables();
}

void MainWindow::goHomeLeft() {
    setLeftRoot(preferredLocalHomePath());
    updateDeleteShortcutEnables();
}

void MainWindow::reportPathActionResult(
    const openscpui::PathActionResult &result) {
    if (result.failed())
        UiAlerts::warning(this, tr("Open location"), result.error);
}

void MainWindow::openLocalPathWithPreference(const QString &localPath) {
    if (localPath.isEmpty())
        return;

    const QString mode = prefOpenBehaviorMode_.trimmed().toLower();
    if (mode == QStringLiteral("reveal")) {
        reportPathActionResult(
            openscpui::PlatformPathActions::revealPath(localPath));
        return;
    }
    if (mode == QStringLiteral("open")) {
        reportPathActionResult(
            openscpui::PlatformPathActions::openFile(localPath));
        return;
    }

    QMessageBox box(this);
    UiAlerts::configure(box);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(tr("Opening preference"));
    box.setText(tr("How do you want to open this file?"));
    QPushButton *btnOpen = box.addButton(tr("Open file"), QMessageBox::NoRole);
    QPushButton *btnReveal =
        box.addButton(tr("Show folder"), QMessageBox::AcceptRole);
    box.setDefaultButton(btnReveal);
    box.exec();
    if (box.clickedButton() == btnOpen) {
        reportPathActionResult(
            openscpui::PlatformPathActions::openFile(localPath));
        return;
    }
    reportPathActionResult(
        openscpui::PlatformPathActions::revealPath(localPath));
}

void MainWindow::leftItemActivated(const QModelIndex &idx) {
    if (!leftModel_)
        return;
    const QFileInfo selectedFileInfo = leftModel_->fileInfo(idx);
    if (selectedFileInfo.isDir()) {
        // As in Explorer, a shortcut to a folder opens that folder.
        setLeftRoot(selectedFileInfo.isShortcut()
                        ? selectedFileInfo.symLinkTarget()
                        : selectedFileInfo.absoluteFilePath());
    } else if (selectedFileInfo.isFile()) {
        openLocalPathWithPreference(selectedFileInfo.absoluteFilePath());
    }
}

bool MainWindow::renameLocalSelectedEntry(const QFileInfo &selectedFileInfo) {
    QString newName;
    if (!promptValidEntryName(this, tr("Rename"), tr("New name:"),
                              selectedFileInfo.fileName(), newName,
                              EntryNameTarget::Local) ||
        newName == selectedFileInfo.fileName())
        return false;
    const QString newPath =
        QDir(selectedFileInfo.absolutePath()).filePath(newName);
    bool renamed = QFile::rename(selectedFileInfo.absoluteFilePath(), newPath);
    if (!renamed)
        renamed = QDir(selectedFileInfo.absolutePath())
                      .rename(selectedFileInfo.absoluteFilePath(), newPath);
    if (!renamed) {
        UiAlerts::critical(this, tr("Local"), tr("Could not rename."));
        return false;
    }
    return true;
}

void MainWindow::renameLeftSelected() {
    auto selectionModel = leftView_->selectionModel();
    if (!selectionModel)
        return;
    const auto rows = selectionModel->selectedRows();
    if (rows.size() != 1) {
        UiAlerts::information(this, tr("Rename"),
                              tr("Select exactly one item."));
        return;
    }
    const QFileInfo selectedFileInfo = leftModel_->fileInfo(rows.first());
    if (!renameLocalSelectedEntry(selectedFileInfo))
        return;
    setLeftRoot(leftPath_->path());
}

bool MainWindow::createLocalDirectory(const QDir &base, const QString &name) {
    if (base.mkpath(base.filePath(name)))
        return true;
    UiAlerts::critical(this, tr("Local"), tr("Could not create folder."));
    return false;
}

bool MainWindow::createLocalFile(const QDir &base, const QString &name) {
    const QString path = base.filePath(name);
    if (QFileInfo::exists(path) &&
        UiAlerts::question(this, tr("File exists"),
                           tr("«%1» already exists.\nOverwrite?").arg(name),
                           QMessageBox::Yes | QMessageBox::No) !=
            QMessageBox::Yes) {
        return false;
    }
    QFile newFile(path);
    if (!newFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        UiAlerts::critical(this, tr("Local"), tr("Could not create file."));
        return false;
    }
    newFile.close();
    return true;
}

// Create a new directory in the left (local) pane.
void MainWindow::newDirLeft() {
    QString name;
    if (!promptValidEntryName(this, tr("New folder"), tr("Name:"), {}, name,
                              EntryNameTarget::Local))
        return;
    QDir base(leftPath_->path());
    if (!createLocalDirectory(base, name))
        return;
    setLeftRoot(base.absolutePath());
}

// Create a new empty file in the left (local) pane.
void MainWindow::newFileLeft() {
    QString name;
    if (!promptValidEntryName(this, tr("New file"), tr("Name:"), {}, name,
                              EntryNameTarget::Local))
        return;
    QDir base(leftPath_->path());
    if (!createLocalFile(base, name))
        return;
    setLeftRoot(base.absolutePath());
    statusBar()->showMessage(tr("File created: ") + base.filePath(name), 4000);
}

void MainWindow::showLeftContextMenu(const QPoint &pos) {
    if (!leftContextMenu_)
        leftContextMenu_ = new QMenu(this);
    // Selection and ability to go up
    bool hasSel = false;
    if (auto selectionModel = leftView_->selectionModel()) {
        hasSel = !selectionModel->selectedRows(kNameColumn).isEmpty();
    }
    const bool canGoUp =
        canGoUpLocally(leftPath_ ? leftPath_->path() : QString());

    QAction *copyToRight = nullptr;
    QAction *moveToRight = nullptr;
    if (hasSel) {
        copyToRight = new QAction(tr("Copy to right panel"), leftContextMenu_);
        connect(copyToRight, &QAction::triggered, this,
                &MainWindow::copyLeftToRight);
        moveToRight = new QAction(tr("Move to right panel"), leftContextMenu_);
        connect(moveToRight, &QAction::triggered, this,
                &MainWindow::moveLeftToRight);
    }

    QVector<QAction *> entries;
    if (canGoUp)
        entries.push_back(actUpLeft_);
    entries.push_back(actFavoriteToggleLeft_);
    entries.push_back(nullptr);
    entries.push_back(actNewFileLeft_);
    entries.push_back(actNewDirLeft_);
    if (hasSel) {
        entries.push_back(actRenameLeft_);
        entries.push_back(nullptr);
        entries.push_back(copyToRight);
        entries.push_back(moveToRight);
        entries.push_back(actDelete_);
    }
    rebuildContextMenu(leftContextMenu_, entries);

    leftContextMenu_->popup(leftView_->viewport()->mapToGlobal(pos));
}
