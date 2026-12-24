// MainWindow local-side filesystem operations and local navigation.
#include "app/MainWindow.hpp"
#include "logic/common/LocalLinks.hpp"
#include "logic/common/MainWindowSharedUtils.hpp"
#include "logic/common/RowSelection.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/common/UiFormatters.hpp"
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
#include <QTimer>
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
    UiAlerts::showLabelAsText(*progress);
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

// Shows a folder in a local panel, or the closest one above it that Qt opens,
// and returns the one it shows. What was selected in the previous one, such as
// the folder that a click selects and opens, would stay selected unseen.
QString showLocalFolder(QTreeView &view, QFileSystemModel &model,
                        QString path) {
    const QPersistentModelIndex previous(view.rootIndex());
    const auto open = [&model](const QString &wanted) {
        // index() alone finds no folder inside a hidden one, such as AppData
        // or ~/.config, once the model has listed it while hidden entries
        // are filtered out; setRootPath() makes the path visible.
        QModelIndex folder = model.setRootPath(wanted);
        // It does so only for a path other than the one it has, and gives the
        // folder it had when it remembers that the new one did not exist, as
        // behind a link to a disk connected later.
        if (QFileInfo(model.filePath(folder)) != QFileInfo(wanted)) {
            model.setRootPath({});
            folder = model.setRootPath(wanted);
        }
        return folder;
    };
    QModelIndex folder = open(path);
    while (!folder.isValid()) {
        // Listing the folder above also makes Qt look at this one again.
        const QString above = QFileInfo(path).absolutePath();
        if (above == path)
            break;
        path = above;
        folder = open(path);
    }
    view.setRootIndex(folder);
    if (view.rootIndex() != previous)
        view.selectionModel()->clear();
    return path;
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

QString MainWindow::initialLocalFolder(const char *key) const {
    const openscpui::AppSettings settings;
    const bool reopen =
        settings.value(openscpui::settingskeys::kUiReopenLocalFolders, false)
            .toBool();
    return closestLocalFolder(reopen ? settings.value(key).toString()
                                     : QString());
}

QString MainWindow::closestLocalFolder(QString path) const {
    while (!path.isEmpty() && !QDir(path).exists()) {
        const QString above = QFileInfo(path).absolutePath();
        path = above == path ? QString() : above;
    }
    return path.isEmpty() ? preferredLocalHomePath() : path;
}

QVector<QFileInfo> MainWindow::localEntries(const QFileSystemModel *model,
                                            const QModelIndexList &rows) {
    QVector<QFileInfo> entries;
    entries.reserve(rows.size());
    for (const QModelIndex &index : rows)
        entries.push_back(model->fileInfo(index));
    return entries;
}

void MainWindow::runLocalFsSelection(const QVector<QFileInfo> &sources,
                                     const QDir &destination,
                                     bool deleteSource) {
    if (deleteSource) {
        const QFileInfo &first = sources.front();
        const QString from = sources.size() == 1 ? first.absoluteFilePath()
                                                 : first.absolutePath();
        const QString question =
            tr("Move %n items?\nSource: %1\nDestination: %2\n"
               "Items on another volume will be copied and then removed.",
               nullptr, pluralCount(sources.size()))
                .arg(QDir::toNativeSeparators(from),
                     QDir::toNativeSeparators(destination.path()));
        if (UiAlerts::question(this, tr("Confirm move"), question) !=
            QMessageBox::Yes)
            return;
    }
    int skipped = 0;
    const auto selectedPairs = buildLocalDestinationPairsWithOverwritePrompt(
        this, sources, destination, &skipped);
    runLocalFsOperation(selectedPairs, deleteSource, skipped);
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
    // An empty path would be the folder where the program started.
    if (!path.isEmpty() && QDir(path).exists()) {
        const QString folder =
            showLocalFolder(*leftView_, *leftModel_, QDir(path).absolutePath());
        leftPath_->setPath(folder);
        addRecentLocalPath(folder);
        refreshLeftPathNavigation();
        refreshActionStates();
        updateFreeSpace();
    } else {
        UiAlerts::warning(this, tr("Invalid path"),
                          tr("Folder does not exist."));
    }
}

// Set the right (local) pane root and update view/status.
void MainWindow::setRightRoot(const QString &path) {
    // A connection can be made while a dialog of the local panel is open.
    if (rightIsRemote_)
        return;
    if (!path.isEmpty() && QDir(path).exists()) {
        const QString folder = showLocalFolder(*rightView_, *rightLocalModel_,
                                               QDir(path).absolutePath());
        rightPath_->setPath(folder);
        addRecentLocalPath(folder);
        refreshRightPathNavigation();
        refreshActionStates();
    } else {
        UiAlerts::warning(this, tr("Invalid path"),
                          tr("Folder does not exist."));
    }
}

void MainWindow::reloadLocalPanels() {
    setLeftRoot(closestLocalFolder(leftPath_->path()));
    if (!rightIsRemote_)
        setRightRoot(closestLocalFolder(rightPath_->path()));
}

void MainWindow::reopenLostLocalFolders() {
    if (!leftView_->rootIndex().isValid())
        setLeftRoot(closestLocalFolder(leftPath_->path()));
    if (!rightIsRemote_ && !rightView_->rootIndex().isValid())
        setRightRoot(closestLocalFolder(rightPath_->path()));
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

    LocalFsJob job;
    job.title = deleteSource ? tr("Move") : tr("Copy");
    job.label = deleteSource ? tr("Moving selected items...")
                             : tr("Copying selected items...");
    for (const LocalFsPair &pair : pairs)
        job.paths.push_back(pair.sourcePath);
    job.step = [pairs,
                deleteSource](qsizetype index, QString &error,
                              const std::function<bool()> &shouldCancel) {
        const LocalFsPair &pair = pairs[index];
        return deleteSource ? moveLocalEntry(pair.sourcePath, pair.targetPath,
                                             error, shouldCancel, pair.replace)
                            : copyLocalEntry(pair.sourcePath, pair.targetPath,
                                             error, shouldCancel, pair.replace);
    };
    job.summary = [deleteSource, skippedCount](int succeeded, int failed) {
        return buildLocalFsSummaryMessage(deleteSource, succeeded, failed,
                                          skippedCount);
    };
    job.onFinished = [onFinished = std::move(onFinished)](bool allSucceeded,
                                                          bool) {
        if (onFinished)
            onFinished(allSucceeded);
    };
    runLocalFsJob(job);
}

void MainWindow::runLocalFsJob(const LocalFsJob &job) {
    ++localFsJobsInFlight_;
    statusBar()->showMessage(job.label, 1500);

    // Canceling stops before the next entry; a file being copied finishes
    // first.
    auto operationCanceled = std::make_shared<std::atomic_bool>(false);
    const QPointer<QProgressDialog> progressDialog(createLocalFsProgress(
        this, job.title, job.label, job.paths.size(), operationCanceled));

    QPointer<MainWindow> self(this);
    localFsPool_.start([self, job, progressDialog, operationCanceled,
                        canceled = localFsCanceled_]() {
        int successCount = 0;
        int failureCount = 0;
        QString lastError;
        const auto shouldCancel = [canceled, operationCanceled] {
            return canceled->load() || operationCanceled->load();
        };

        bool wasCanceled = false;
        for (qsizetype index = 0; index < job.paths.size(); ++index) {
            if (shouldCancel()) {
                wasCanceled = true;
                break;
            }
            if (QObject *const app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [progressDialog, index,
                     text = job.label + QLatin1Char('\n') +
                            QFileInfo(job.paths[index]).fileName()] {
                        if (!progressDialog)
                            return;
                        progressDialog->setLabelText(text);
                        if (progressDialog->maximum() > 0)
                            progressDialog->setValue(static_cast<int>(index));
                    },
                    Qt::QueuedConnection);
            }
            QString operationError;
            if (job.step(index, operationError, shouldCancel)) {
                ++successCount;
            } else if (shouldCancel()) {
                // A canceled entry did not fail.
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
            [self, job, successCount, failureCount, lastError, progressDialog,
             wasCanceled]() {
                if (progressDialog)
                    progressDialog->deleteLater();
                if (!self)
                    return;

                --self->localFsJobsInFlight_;
                if (job.onFinished)
                    job.onFinished(failureCount == 0 && !wasCanceled,
                                   wasCanceled);

                // Refreshing the panels shows their paths, so the result,
                // with its errors, comes after.
                self->reloadLocalPanels();
                self->refreshActionStates();

                QString statusMessage = job.summary(successCount, failureCount);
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
        const auto rows = openscpui::selectedRows(*leftView_);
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

    const auto rows = openscpui::selectedRows(*leftView_);
    if (rows.isEmpty()) {
        UiAlerts::information(this, tr("Copy"),
                              tr("No entries selected in the left panel."));
        return;
    }

    runLocalFsSelection(localEntries(leftModel_, rows), dstDir, false);
}

void MainWindow::moveLeftToRight() {
    if (rightIsRemote_) {
        if (!rightRemoteModel_ || !transferMgr_ ||
            !sessionController_->hasSession()) {
            UiAlerts::warning(this, tr("Remote"),
                              tr("No active remote session."));
            return;
        }
        const auto rows = openscpui::selectedRows(*leftView_);
        if (rows.isEmpty()) {
            UiAlerts::information(this, tr("Move"),
                                  tr("No entries selected in the left panel."));
            return;
        }
        QVector<QPair<QString, QString>> roots;
        roots.reserve(rows.size());
        const QString remoteBase = rightRemoteModel_->rootPath();
        for (const QFileInfo &source : localEntries(leftModel_, rows)) {
            if (!source.isFile() && !source.isDir())
                continue;
            roots.push_back({source.absoluteFilePath(),
                             joinRemotePath(remoteBase, source.fileName())});
        }
        if (!roots.isEmpty()) {
            const QString &first = roots.front().first;
            const QString from =
                roots.size() == 1 ? first : QFileInfo(first).absolutePath();
            const QString question =
                tr("Upload %n items and delete them from this computer?\n"
                   "Source: %1\nDestination: %2",
                   nullptr, pluralCount(roots.size()))
                    .arg(QDir::toNativeSeparators(from), remoteBase);
            if (UiAlerts::question(this, tr("Confirm move"), question) !=
                QMessageBox::Yes)
                return;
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
    const auto rows = openscpui::selectedRows(*leftView_);
    if (rows.isEmpty()) {
        UiAlerts::information(this, tr("Move"),
                              tr("No entries selected in the left panel."));
        return;
    }
    runLocalFsSelection(localEntries(leftModel_, rows), dstDir, true);
}

void MainWindow::deleteFromLeft() {
    const auto rows = openscpui::selectedRows(*leftView_);
    if (rows.isEmpty()) {
        UiAlerts::information(this, tr("Delete"),
                              tr("No entries selected in the left panel."));
        return;
    }
    runLocalDelete(localEntries(leftModel_, rows));
}

void MainWindow::runLocalDelete(const QVector<QFileInfo> &entries) {
    if (entries.isEmpty())
        return;
    const QFileInfo &first = entries.front();
    const bool one = entries.size() == 1;
    const QString what = QDir::toNativeSeparators(one ? first.absoluteFilePath()
                                                      : first.absolutePath());
    const int count = pluralCount(entries.size());
    QStringList paths;
    for (const QFileInfo &entry : entries)
        paths.push_back(entry.absoluteFilePath());

    if (!prefDeleteToTrash_) {
        const QString question =
            one ? tr("This will permanently delete this item from this "
                     "computer:\n%1\nContinue?")
                : tr("This will permanently delete %n items from this folder "
                     "on this computer:\n%1\nContinue?",
                     nullptr, count);
        deleteLocalEntries(paths, question.arg(what));
        return;
    }

    const QString question =
        one ? tr("Move this item to the Trash?\n%1")
            : tr("Move %n items from this folder to the Trash?\n%1", nullptr,
                 count);
    if (UiAlerts::question(this, tr("Confirm delete"), question.arg(what)) !=
        QMessageBox::Yes)
        return;

    LocalFsJob job;
    job.title = tr("Delete");
    job.label = tr("Moving selected items to the Trash...");
    job.paths = paths;
    const auto notMoved = std::make_shared<QStringList>();
    job.step = [paths, notMoved](qsizetype index, QString &error,
                                 const std::function<bool()> &) {
        const LocalTrashResult result = trashLocalEntry(paths[index], &error);
        if (result == LocalTrashResult::Failed)
            notMoved->push_back(paths[index]);
        return result == LocalTrashResult::Moved;
    };
    job.summary = [](int moved, int failed) {
        return tr("Moved to the Trash: %1  |  Failed: %2")
            .arg(moved)
            .arg(failed);
    };
    job.onFinished = [this, notMoved](bool, bool canceled) {
        // Who canceled wanted nothing else to go.
        if (canceled || notMoved->isEmpty())
            return;
        // Once the panels show what is left.
        QTimer::singleShot(0, this, [this, paths = *notMoved] {
            // Nothing else tells which ones they are.
            constexpr qsizetype kNamedPaths = 5;
            QStringList named = paths.mid(0, kNamedPaths);
            for (QString &path : named)
                path = QDir::toNativeSeparators(path);
            if (paths.size() > kNamedPaths)
                named.push_back(QStringLiteral("…"));
            deleteLocalEntries(paths, tr("%n items could not be moved to the "
                                         "Trash:\n%1\nDelete them permanently?",
                                         nullptr, pluralCount(paths.size()))
                                          .arg(named.join(QLatin1Char('\n'))));
        });
    };
    runLocalFsJob(job);
}

void MainWindow::deleteLocalEntries(const QStringList &paths,
                                    const QString &question) {
    if (UiAlerts::warning(this, tr("Confirm delete"), question,
                          QMessageBox::Yes | QMessageBox::No) !=
        QMessageBox::Yes)
        return;

    // A large tree, or a network volume, can take long to delete.
    LocalFsJob job;
    job.title = tr("Delete");
    job.label = tr("Deleting selected items...");
    job.paths = paths;
    job.step = [paths](qsizetype index, QString &error,
                       const std::function<bool()> &shouldCancel) {
        return removeLocalEntry(paths[index], &error, shouldCancel);
    };
    job.summary = [](int deleted, int failed) {
        return tr("Deleted: %1  |  Failed: %2").arg(deleted).arg(failed);
    };
    runLocalFsJob(job);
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
}

void MainWindow::goHomeLeft() {
    setLeftRoot(preferredLocalHomePath());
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
    // Without it, Esc and closing the question would count as "Open file".
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(btnReveal);
    box.exec();
    if (box.clickedButton() == btnOpen) {
        reportPathActionResult(
            openscpui::PlatformPathActions::openFile(localPath));
    } else if (box.clickedButton() == btnReveal) {
        reportPathActionResult(
            openscpui::PlatformPathActions::revealPath(localPath));
    }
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
    const auto rows = openscpui::selectedRows(*leftView_);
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
    const QFileInfo existing(path);
    if (existing.exists() || isLocalLink(existing)) {
        if (UiAlerts::question(this, tr("File exists"),
                               tr("«%1» already exists.\nOverwrite?")
                                   .arg(QDir::toNativeSeparators(path)),
                               QMessageBox::Yes | QMessageBox::No) !=
            QMessageBox::Yes)
            return false;
        // Opening a link would empty the file it leads to.
        QFile::remove(path);
    }
    // One that shows up meanwhile stays: nobody agreed to replace it.
    QFile newFile(path);
    if (!newFile.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        UiAlerts::critical(this, tr("Local"), tr("Could not create file."));
        return false;
    }
    newFile.close();
    return true;
}

// Create a new directory in the left (local) pane.
void MainWindow::newDirLeft() {
    // The panel can change folders while the name is typed.
    const QDir base(leftPath_->path());
    QString name;
    if (!promptValidEntryName(this, tr("New folder"), tr("Name:"), {}, name,
                              EntryNameTarget::Local))
        return;
    if (!createLocalDirectory(base, name))
        return;
    setLeftRoot(base.absolutePath());
}

// Create a new empty file in the left (local) pane.
void MainWindow::newFileLeft() {
    // See newDirLeft().
    const QDir base(leftPath_->path());
    QString name;
    if (!promptValidEntryName(this, tr("New file"), tr("Name:"), {}, name,
                              EntryNameTarget::Local))
        return;
    if (!createLocalFile(base, name))
        return;
    setLeftRoot(base.absolutePath());
    statusBar()->showMessage(tr("File created: ") + base.filePath(name), 4000);
}

void MainWindow::showLeftContextMenu(const QPoint &pos) {
    if (!leftContextMenu_)
        leftContextMenu_ = new QMenu(this);
    // Selection and ability to go up
    const auto *selectionModel = leftView_->selectionModel();
    const bool hasSel = selectionModel && selectionModel->hasSelection();
    const bool canGoUp =
        canGoUpLocally(leftPath_ ? leftPath_->path() : QString());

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
        entries.push_back(actCopyF5_);
        entries.push_back(actMoveF6_);
        entries.push_back(actDelete_);
    }
    rebuildContextMenu(leftContextMenu_, entries);

    leftContextMenu_->popup(leftView_->viewport()->mapToGlobal(pos));
}
