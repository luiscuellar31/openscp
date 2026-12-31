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
        // It lists nothing again for the path it has, and the system does not
        // tell of every change in a network folder.
        if (model.rootPath() == wanted)
            model.setRootPath({});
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

QString MainWindow::savedLocalFolder(const char *key) const {
    const openscpui::AppSettings settings;
    const bool reopen =
        settings.value(openscpui::settingskeys::kUiReopenLocalFolders, false)
            .toBool();
    return reopen ? settings.value(key).toString() : QString();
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
            tr("Move %n items?\nSource: %1\nDestination: %2\nIf they go to "
               "another disk, they are copied first and deleted from here at "
               "the end.",
               nullptr, pluralCount(sources.size()))
                .arg(QDir::toNativeSeparators(from),
                     QDir::toNativeSeparators(destination.path()));
        if (!UiAlerts::confirm(this, QMessageBox::NoIcon, tr("Move"), question,
                               tr("Move")))
            return;
    }
    int skipped = 0;
    const auto selectedPairs = buildLocalDestinationPairsWithOverwritePrompt(
        this, sources, destination, &skipped);
    runLocalFsOperation(selectedPairs, deleteSource, skipped);
}

void MainWindow::chooseLeftDir() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Choose the folder of the left panel"), leftPath_->path());
    if (!dir.isEmpty())
        setLeftRoot(dir);
}

// Browse and set the right pane root directory (local mode).
void MainWindow::chooseRightDir() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Choose the folder of the right panel"), rightPath_->path());
    if (!dir.isEmpty())
        openRightFolder(dir);
}

void MainWindow::warnMissingFolder(const QString &title, const QString &path) {
    UiAlerts::warning(this, title,
                      tr("This folder does not exist.\n%1")
                          .arg(QDir::toNativeSeparators(path)));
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
        warnMissingFolder(tr("This computer"), path);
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
        warnMissingFolder(tr("This computer"), path);
    }
}

void MainWindow::openRightFolder(const QString &path) {
    setRightRoot(path);
    showRightLocalFolder(true);
}

void MainWindow::refreshLeftPanel() {
    setLeftRoot(closestLocalFolder(leftPath_->path()));
}

void MainWindow::refreshRightPanel() {
    if (rightIsRemote_)
        refreshRightRemotePanel();
    else
        setRightRoot(closestLocalFolder(rightPath_->path()));
}

void MainWindow::reloadLocalPanels() {
    refreshLeftPanel();
    if (!rightIsRemote_)
        refreshRightPanel();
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
    using openscpui::EntryOperation;
    const EntryOperation operation =
        deleteSource ? EntryOperation::Move : EntryOperation::Copy;
    if (pairs.isEmpty()) {
        if (skippedCount > 0) {
            openscpui::EntryOutcome outcome;
            outcome.skipped = skippedCount;
            reportAction(openscpui::describe(operation, outcome));
        }
        if (onFinished)
            onFinished(true);
        return;
    }

    LocalFsJob job;
    job.operation = operation;
    job.skipped = skippedCount;
    job.title = deleteSource ? tr("Move") : tr("Copy");
    job.label = deleteSource ? tr("Moving…") : tr("Copying…");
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

                openscpui::EntryOutcome outcome;
                if (job.paths.size() == 1)
                    outcome.name = QFileInfo(job.paths.front()).fileName();
                outcome.succeeded = successCount;
                outcome.failed = failureCount;
                outcome.skipped = job.skipped;
                outcome.canceled = wasCanceled;
                outcome.error = lastError;
                self->reportAction(openscpui::describe(job.operation, outcome));
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::copyLeftToRight() {
    if (rightIsRemote_) {
        // ---- REMOTE branch: upload files (PUT) to the current remote
        // directory ----
        if (!sessionController_->hasSession()) {
            UiAlerts::warning(this, tr("Server"),
                              tr("There is no connection to a server."));
            return;
        }
        const bool scpMode = isScpTransferMode();
        if (!scpMode && !rightRemoteModel_) {
            UiAlerts::warning(this, tr("Server"),
                              tr("There is no connection to a server."));
            return;
        }

        // Selection on the left panel (local source)
        const auto rows = openscpui::selectedRows(*leftView_);
        if (rows.isEmpty()) {
            UiAlerts::information(
                this, tr("Copy"),
                tr("Select something in the left panel first."));
            return;
        }

        const QString remoteBase =
            scpMode ? normalizeRemotePath(rightPath_ ? rightPath_->path()
                                                     : QString())
                    : rightRemoteModel_->rootPath();
        QVector<QPair<QString, QString>> roots;
        roots.reserve(rows.size());
        bool skippedFolders = false;
        for (const QModelIndex &idx : rows) {
            const QFileInfo sourceFileInfo = leftModel_->fileInfo(idx);
            if (sourceFileInfo.isDir()) {
                if (scpMode) {
                    skippedFolders = true;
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
        if (roots.isEmpty() && skippedFolders) {
            UiAlerts::information(this, tr("Upload"),
                                  tr("With this protocol only files can be "
                                     "uploaded, not folders."));
        } else if (skippedFolders) {
            statusBar()->showMessage(
                tr("Only the files are uploaded: with this protocol folders "
                   "cannot be uploaded."),
                5000);
        }
        return;
    }

    // ---- LOCAL→LOCAL branch: existing logic as-is ----
    const QString dstDirPath = rightPath_->path();
    QDir dstDir(dstDirPath);
    if (!dstDir.exists()) {
        warnMissingFolder(tr("Copy"), dstDirPath);
        return;
    }

    const auto rows = openscpui::selectedRows(*leftView_);
    if (rows.isEmpty()) {
        UiAlerts::information(this, tr("Copy"),
                              tr("Select something in the left panel first."));
        return;
    }

    runLocalFsSelection(localEntries(leftModel_, rows), dstDir, false);
}

void MainWindow::moveLeftToRight() {
    if (rightIsRemote_) {
        if (!rightRemoteModel_ || !transferMgr_ ||
            !sessionController_->hasSession()) {
            UiAlerts::warning(this, tr("Server"),
                              tr("There is no connection to a server."));
            return;
        }
        const auto rows = openscpui::selectedRows(*leftView_);
        if (rows.isEmpty()) {
            UiAlerts::information(
                this, tr("Move"),
                tr("Select something in the left panel first."));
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
            const int count = pluralCount(roots.size());
#ifdef Q_OS_WIN
            const QString question =
                tr("Upload %n items and delete them from this computer?\n"
                   "Source: %1\nDestination: %2",
                   nullptr, count);
            const QString action = tr("Move");
#else
            // See removeLocalFileIfUnchanged().
            const QString question =
                tr("Upload %n items to the server?\nSource: %1\n"
                   "Destination: %2\nThe originals stay on this computer: on "
                   "this system OpenSCP cannot delete them without risk. Check "
                   "the copies and delete them yourself.",
                   nullptr, count);
            const QString action = tr("Upload");
#endif
            if (!UiAlerts::confirm(
                    this, QMessageBox::NoIcon, tr("Move"),
                    question.arg(QDir::toNativeSeparators(from), remoteBase),
                    action))
                return;
        }
        startLocalUploadDiscovery(roots, true);
        return;
    }

    // ---- Existing LOCAL→LOCAL branch ----
    const QString dstDirPath = rightPath_->path();
    QDir dstDir(dstDirPath);
    if (!dstDir.exists()) {
        warnMissingFolder(tr("Move"), dstDirPath);
        return;
    }
    const auto rows = openscpui::selectedRows(*leftView_);
    if (rows.isEmpty()) {
        UiAlerts::information(this, tr("Move"),
                              tr("Select something in the left panel first."));
        return;
    }
    runLocalFsSelection(localEntries(leftModel_, rows), dstDir, true);
}

void MainWindow::deleteFromLeft() {
    const auto rows = openscpui::selectedRows(*leftView_);
    if (rows.isEmpty()) {
        UiAlerts::information(this, tr("Delete"),
                              tr("Select something in the left panel first."));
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
            one ? tr("Permanently delete this item from this computer?\n%1")
                : tr("Permanently delete %n items from this folder on this "
                     "computer?\n%1",
                     nullptr, count);
        deleteLocalEntries(paths, question.arg(what));
        return;
    }

    const QString question =
        one ? tr("Move this item to the Trash?\n%1")
            : tr("Move %n items from this folder to the Trash?\n%1", nullptr,
                 count);
    if (!UiAlerts::confirm(this, QMessageBox::NoIcon, tr("Delete"),
                           question.arg(what), tr("Move to the Trash")))
        return;

    LocalFsJob job;
    job.operation = openscpui::EntryOperation::MoveToTrash;
    job.title = tr("Delete");
    job.label = tr("Moving to the Trash…");
    job.paths = paths;
    const auto notMoved = std::make_shared<QStringList>();
    job.step = [paths, notMoved](qsizetype index, QString &error,
                                 const std::function<bool()> &) {
        const LocalTrashResult result = trashLocalEntry(paths[index], &error);
        if (result == LocalTrashResult::Failed)
            notMoved->push_back(paths[index]);
        return result == LocalTrashResult::Moved;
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
            deleteLocalEntries(
                paths, tr("Permanently delete %n items?\nThey could not be "
                          "moved to the Trash:\n%1",
                          nullptr, pluralCount(paths.size()))
                           .arg(named.join(QLatin1Char('\n'))));
        });
    };
    runLocalFsJob(job);
}

void MainWindow::deleteLocalEntries(const QStringList &paths,
                                    const QString &question) {
    if (!UiAlerts::confirm(this, QMessageBox::Warning, tr("Delete"), question,
                           tr("Delete")))
        return;

    // A large tree, or a network volume, can take long to delete.
    LocalFsJob job;
    job.operation = openscpui::EntryOperation::Delete;
    job.title = tr("Delete");
    job.label = tr("Deleting…");
    job.paths = paths;
    job.step = [paths](qsizetype index, QString &error,
                       const std::function<bool()> &shouldCancel) {
        return removeLocalEntry(paths[index], &error, shouldCancel);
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
    box.setWindowTitle(tr("Open file"));
    UiAlerts::setText(box, tr("What do you want to do with “%1”?")
                               .arg(QFileInfo(localPath).fileName()));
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
                              EntryNameTarget::Local))
        return false;
    const QString newPath =
        QDir(selectedFileInfo.absolutePath()).filePath(newName);
    QFile entry(selectedFileInfo.absoluteFilePath());
    bool renamed = entry.rename(newPath);
    if (!renamed)
        renamed = QDir(selectedFileInfo.absolutePath())
                      .rename(selectedFileInfo.absoluteFilePath(), newPath);
    if (!renamed) {
        reportLocalNameFailure(
            tr("Could not rename %1").arg(selectedFileInfo.fileName()), newPath,
            entry.errorString());
        return false;
    }
    reportAction(
        {tr("Renamed %1 to %2").arg(selectedFileInfo.fileName(), newName)});
    return true;
}

void MainWindow::renameLeftSelected() {
    const auto rows = openscpui::selectedRows(*leftView_);
    if (rows.size() != 1) {
        UiAlerts::information(this, tr("Rename"), tr("Select only one item."));
        return;
    }
    const QFileInfo selectedFileInfo = leftModel_->fileInfo(rows.first());
    if (!renameLocalSelectedEntry(selectedFileInfo))
        return;
    setLeftRoot(leftPath_->path());
}

void MainWindow::reportLocalNameFailure(const QString &text,
                                        const QString &path,
                                        const QString &problem) {
    const QString reason = newEntryProblem(path, problem);
    reportAction({text, openscpui::ActionResult::Failed, reason});
    UiAlerts::critical(this, tr("This computer"),
                       text + QLatin1Char('\n') + reason);
}

bool MainWindow::createLocalDirectory(const QDir &base, const QString &name) {
    const QString path = base.filePath(name);
    QString problem;
    if (!createLocalFolder(path, &problem)) {
        reportLocalNameFailure(tr("Could not create the folder %1").arg(name),
                               path, problem);
        return false;
    }
    reportAction({tr("Created the folder %1").arg(name)});
    return true;
}

bool MainWindow::createLocalFile(const QDir &base, const QString &name) {
    const QString path = base.filePath(name);
    const QFileInfo existing(path);
    if (existing.exists() || isLocalLink(existing)) {
        if (!UiAlerts::confirm(
                this, QMessageBox::NoIcon, tr("Already exists"),
                tr("“%1” already exists.\nOverwriting it deletes its contents.")
                    .arg(QDir::toNativeSeparators(path)),
                tr("Overwrite")))
            return false;
        // Opening a link would empty the file it leads to.
        QFile::remove(path);
    }
    // One that shows up meanwhile stays: nobody agreed to replace it.
    QFile newFile(path);
    if (!newFile.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        reportLocalNameFailure(tr("Could not create the file %1").arg(name),
                               path, newFile.errorString());
        return false;
    }
    newFile.close();
    reportAction({tr("Created the file %1").arg(name)});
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
