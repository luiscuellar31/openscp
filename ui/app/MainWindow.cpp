// MainWindow orchestrator: builds UI shell, wires actions, and applies
// preferences. Detailed local/remote/transfer logic lives in dedicated units.
#include "app/MainWindow.hpp"

#include "logic/common/AppSettings.hpp"
#include "logic/common/KeepAwake.hpp"
#include "logic/common/MainWindowSharedUtils.hpp"
#include "logic/common/RowSelection.hpp"
#include "logic/common/StagingStore.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/connections/SessionController.hpp"
#include "logic/navigation/NavigationScope.hpp"
#include "logic/navigation/PaneController.hpp"
#include "logic/navigation/RemotePath.hpp"
#include "logic/persistence/SecretStore.hpp"
#include "logic/remote/LocalTreeDiscovery.hpp"
#include "logic/remote/RemoteActionController.hpp"
#include "logic/remote/RemoteModel.hpp"
#include "logic/remote/RemoteOperationController.hpp"
#include "logic/transfers/TransferAutoClear.hpp"
#include "logic/transfers/TransferManager.hpp"
#include "logic/updates/MacUpdater.hpp"
#include "logic/updates/UpdateController.hpp"
#include "widgets/common/AppIcon.hpp"
#include "widgets/common/FocusTraversalController.hpp"
#include "widgets/common/InputModalityTracker.hpp"
#include "widgets/common/PaletteIcon.hpp"
#include "widgets/common/ToolbarKeyboardNavigation.hpp"
#include "widgets/dialogs/AboutDialog.hpp"
#include "widgets/dialogs/ConnectionDialog.hpp"
#include "widgets/dialogs/PermissionsDialog.hpp"
#include "widgets/dialogs/SettingsDialog.hpp"
#include "widgets/dialogs/SiteManagerDialog.hpp"
#include "widgets/dialogs/TransferQueueDialog.hpp"
#include "widgets/files/DragAwareTreeView.hpp"
#include "widgets/navigation/OpenPathDialog.hpp"
#include "widgets/navigation/PathNavigationBar.hpp"
#include "widgets/navigation/PlacesDialogs.hpp"
#include "widgets/platform/PlatformFilePicker.hpp"

#include <QApplication>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFont>
#include <QGuiApplication>
#include <QHeaderView>
#include <QIcon>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QShowEvent>
#include <QSize>
#include <QSizePolicy>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QThreadPool>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <optional>
#include <thread>
#include <utility>

namespace {

#ifdef Q_OS_MACOS
// Without an end the icon would bounce until OpenSCP is opened.
constexpr int kFinishedAlertMs = 2000;
#else
constexpr int kFinishedAlertMs = 0;
#endif

QIcon mainWindowActionIcon(const char *name) {
    return openscpui::paletteIcon(QStringLiteral(":/assets/icons/") +
                                  QLatin1String(name));
}

bool isActiveTransfer(const TransferTask &task) {
    switch (task.status) {
    case TransferTask::Status::Queued:
    case TransferTask::Status::Running:
    case TransferTask::Status::Paused:
    case TransferTask::Status::WaitingForConnection:
    case TransferTask::Status::RetryWaiting:
        return true;
    default:
        return false;
    }
}

void setEvenPanelSizes(QSplitter *splitter, int referenceWidth) {
    if (!splitter)
        return;
    const int halfWidth = qMax(220, referenceWidth / 2);
    splitter->setSizes({halfWidth, halfWidth});
}

QString formatConnectionElapsed(qint64 totalSeconds) {
    if (totalSeconds < 0)
        totalSeconds = 0;
    const qint64 hours = totalSeconds / 3600;
    const qint64 minutes = (totalSeconds % 3600) / 60;
    const qint64 seconds = totalSeconds % 60;
    return QStringLiteral("%1:%2:%3")
        .arg(hours, 2, 10, QLatin1Char('0'))
        .arg(minutes, 2, 10, QLatin1Char('0'))
        .arg(seconds, 2, 10, QLatin1Char('0'));
}

} // namespace

MainWindow::~MainWindow() {
    // Stop updater callbacks while the window's state still exists. QObject
    // children would otherwise be destroyed after the derived-class members.
    delete macUpdater_;
    macUpdater_ = nullptr;
    delete updates_;
    updates_ = nullptr;
    hostKeyPromptCoordinator_.cancel();
    sessionHealthMonitor_.stop();
    // The focus still moves while the base class closes the window.
    disconnect(qApp, nullptr, this, nullptr);
    if (sessionController_)
        sessionController_->requestConnectionCancellation();
    cancelLocalUploadDiscoveries();
    // Each one takes itself out of the set when it goes.
    qDeleteAll(activeLocalUploadDiscoveries_.values());
    if (remoteScanCancelRequested_)
        remoteScanCancelRequested_->store(true);
    if (transferMgr_)
        transferMgr_->shutdown();
    if (transferCleanupFuture_.valid())
        transferCleanupFuture_.wait();
    localFsCanceled_->store(true);
    localFsPool_.waitForDone();
    QThreadPool::globalInstance()->waitForDone();
}

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent) {
    Q_INIT_RESOURCE(app_icons);
    Q_INIT_RESOURCE(credits);
    localFsPool_.setMaxThreadCount(2);
    focusTraversalController_ = new openscpui::FocusTraversalController(this);
    uploadSourcePicker_ = openscpui::createPlatformFilePicker();
    QPointer<MainWindow> self(this);
    hostKeyPromptCoordinator_.setPresentPrompt(
        [self](const openscpui::HostKeyPromptCoordinator::Prompt &prompt) {
            if (!self)
                return;
            QMetaObject::invokeMethod(
                self,
                [self, prompt] {
                    if (!self)
                        return;
                    const auto pending =
                        self->hostKeyPromptCoordinator_.pendingPrompt();
                    if (pending && pending->requestId == prompt.requestId)
                        self->showHostKeyPrompt(prompt);
                },
                Qt::QueuedConnection);
        });
    // A label of its own, which the next status message cannot replace.
    navigationStore_.setSaveFailureHandler([self](const QString &error) {
        if (!self)
            return;
        auto *label = new QLabel(
            tr("History and favorites could not be saved: %1").arg(error),
            self->statusBar());
        label->setTextFormat(Qt::PlainText);
        self->statusBar()->addPermanentWidget(label, 0);
        QTimer::singleShot(15000, label, [self, label] {
            if (self)
                self->statusBar()->removeWidget(label);
            label->deleteLater();
        });
    });
    sessionController_ = new openscpui::SessionController(this);
    paneController_ = new openscpui::PaneController(this);
    initializePanels(
        initialLocalFolder(openscpui::settingskeys::kMainWindowLeftFolder),
        initialLocalFolder(openscpui::settingskeys::kMainWindowRightFolder));
    initializeMainToolbar();
    initializeMenuBarActions();
    initializePanelInteractions();
    initializeRuntimeState();
    initializeUpdates();
}

void MainWindow::initializeMainToolbar() {
    // The menu of a right click would only offer to hide the toolbar.
    setContextMenuPolicy(Qt::NoContextMenu);
    mainToolbar_ = addToolBar("Main");
    auto *mainToolbar = mainToolbar_;
    mainToolbar->setObjectName("mainToolbar");
    mainToolbar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    mainToolbar->setMovable(false);
    // On macOS the toolbar shares the title bar, as in Finder; Qt advises
    // against it only for OpenGL content and movable toolbars.
    setUnifiedTitleAndToolBarOnMac(true);
    // The icons, drawn for 16 points, read well below the styles' toolbar
    // size; the panels' are a little smaller.
    mainToolbar->setIconSize(QSize(20, 20));
    // The File menu shares these actions. Their tooltips use iconText(),
    // which leaves out the "&" of the menu's access key.
    actConnect_ = mainToolbar->addAction(tr("&Connect"), this,
                                         &MainWindow::connectRemote);
    actConnect_->setObjectName(QStringLiteral("connectAction"));
    actConnect_->setIcon(mainWindowActionIcon("action-connect.svg"));
    actConnect_->setToolTip(actConnect_->iconText());
    actDisconnect_ = mainToolbar->addAction(tr("&Disconnect"), this,
                                            &MainWindow::disconnectRemote);
    actDisconnect_->setIcon(mainWindowActionIcon("action-disconnect.svg"));
    actDisconnect_->setToolTip(actDisconnect_->iconText());
    actDisconnect_->setEnabled(false);

    actSites_ = mainToolbar->addAction(tr("Sa&ved sites"), [this] {
        // Raise the open Site Manager: the main window refreshes only that one.
        if (siteManager_) {
            siteManager_->show();
            siteManager_->raise();
            siteManager_->activateWindow();
            return;
        }
        const QPointer<QWidget> previousFocus = QApplication::focusWidget();
        SiteManagerDialog dlg(this);
        siteManager_ = &dlg;
        bool connectionStarted = false;
        if (dlg.exec() == QDialog::Accepted) {
            SiteEntry site;
            if (dlg.selectedSite(site)) {
                startSavedSiteConnect(site);
                connectionStarted = true;
            }
        }
        if (!connectionStarted)
            restoreFocusAfterDialog(previousFocus);
    });
    actSites_->setIcon(mainWindowActionIcon("action-open-saved-sites.svg"));
    actSites_->setToolTip(actSites_->iconText());
    mainToolbar->addSeparator();
    // Moving files is what the window is for, so it comes right after the
    // connection.
    actUploadRight_->setIconText(tr("Upload"));
    mainToolbar->addAction(actUploadRight_);
    mainToolbar->addAction(actDownloadF7_);
    mainToolbar->addSeparator();
    actSync_ =
        mainToolbar->addAction(tr("S&ync"), this, &MainWindow::showSyncDialog);
    actSync_->setIcon(mainWindowActionIcon("action-sync.svg"));
    actSync_->setToolTip(tr("Compare and synchronize the current folders"));
    actShowQueue_ = mainToolbar->addAction(tr("&Transfers"),
                                           [this] { showTransferQueue(); });
    actShowQueue_->setIcon(
        mainWindowActionIcon("action-open-transfer-queue.svg"));
    actShowQueue_->setToolTip(actShowQueue_->iconText());
    // History, favorites and settings go to the far right.
    {
        QWidget *spacer = new QWidget(this);
        spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        mainToolbar->addWidget(spacer);
    }
    actShowHistory_ = mainToolbar->addAction(tr("&History"), this,
                                             &MainWindow::showHistoryMenu);
    actShowHistory_->setIcon(mainWindowActionIcon("action-open-history.svg"));
    actShowHistory_->setToolTip(actShowHistory_->iconText());
    actShowFavorites_ = mainToolbar->addAction(
        tr("&Favorites"), this, &MainWindow::showFavoritesDialog);
    actShowFavorites_->setObjectName(QStringLiteral("showFavoritesAction"));
    actShowFavorites_->setIcon(
        mainWindowActionIcon("action-open-favorites.svg"));
    actShowFavorites_->setToolTip(actShowFavorites_->iconText());

    // Global shortcut to open the transfer queue
    actShowQueue_->setShortcut(QKeySequence(Qt::Key_F12));
    actShowQueue_->setShortcutContext(Qt::ApplicationShortcut);
    this->addAction(actShowQueue_);
    // Global shortcut to open recent history
    actShowHistory_->setShortcut(QKeySequence::fromString(
        QStringLiteral("Ctrl+Shift+H"), QKeySequence::PortableText));
    actShowHistory_->setShortcutContext(Qt::ApplicationShortcut);
    this->addAction(actShowHistory_);

    // Global fullscreen toggle (standard platform shortcut)
    // macOS: Ctrl+Cmd+F, Linux: F11
    {
        QAction *actToggleFs = new QAction(tr("Full screen"), this);
        actToggleFs->setShortcut(QKeySequence::FullScreen);
        actToggleFs->setShortcutContext(Qt::ApplicationShortcut);
        connect(actToggleFs, &QAction::triggered, this, [this] {
            const bool isFullScreen = (windowState() & Qt::WindowFullScreen);
            if (isFullScreen)
                setWindowState(windowState() & ~Qt::WindowFullScreen);
            else
                setWindowState(windowState() | Qt::WindowFullScreen);
        });
        this->addAction(actToggleFs);
    }

    // Settings button (far right), only its icon; About is in the menus.
    actPrefsToolbar_ = mainToolbar->addAction(
        mainWindowActionIcon("action-open-settings.svg"), tr("Settings"), this,
        &MainWindow::showSettingsDialog);
    actPrefsToolbar_->setToolTip(actPrefsToolbar_->text());
    if (auto *button = qobject_cast<QToolButton *>(
            mainToolbar->widgetForAction(actPrefsToolbar_)))
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    openscpui::configureToolbarKeyboardNavigation(mainToolbar);
}

void MainWindow::updateTransfersButton() {
    if (!actShowQueue_)
        return;
    // The button shows the icon text, which counts the unfinished transfers.
    actShowQueue_->setIconText(
        activeTransferIds_.isEmpty()
            ? tr("Transfers")
            : tr("Transfers (%1)").arg(activeTransferIds_.size()));
}

bool MainWindow::focusNextPrevChild(bool next) {
    QList<QWidget *> order;
    const auto appendToolbar = [&order](QToolBar *toolbar) {
        order.append(openscpui::toolbarKeyboardFocusWidgets(toolbar));
    };

    appendToolbar(mainToolbar_);
    appendToolbar(leftPaneBar_);
    order.push_back(leftView_);
    appendToolbar(rightPaneBar_);
    order.push_back(rightView_);
    order.push_back(scpQuickUploadBtn_);
    order.push_back(scpQuickDownloadBtn_);

    QWidget *current = QApplication::focusWidget();
    if (focusTraversalController_ &&
        focusTraversalController_->moveFocus(order, current, next)) {
        return true;
    }
    return QMainWindow::focusNextPrevChild(next);
}

void MainWindow::initializeMenuBarActions() {
    // Menu bar (native on macOS)
    // Duplicate actions so users who prefer the classic menu can use it.
    // Windows and Linux open a menu, or choose one of its items, with Alt and
    // the letter after "&"; macOS menus leave the "&" out.
    appMenu_ = menuBar()->addMenu(tr("&OpenSCP"));
    actAbout_ = appMenu_->addAction(tr("&About OpenSCP"), this,
                                    &MainWindow::showAboutDialog);
    actAbout_->setMenuRole(QAction::AboutRole);
    actPrefs_ = appMenu_->addAction(tr("&Settings…"), this,
                                    &MainWindow::showSettingsDialog);
    actPrefs_->setMenuRole(QAction::PreferencesRole);
    // The platform's standard shortcuts, such as Cmd+, and Cmd+Q on macOS.
    // Qt has none for these on Windows, nor for settings under GNOME; there
    // they get Ctrl+, and Ctrl+Q.
    const auto standardShortcutsOr = [](QKeySequence::StandardKey key,
                                        const QString &fallback) {
        const QList<QKeySequence> standard = QKeySequence::keyBindings(key);
        return standard.isEmpty()
                   ? QList<QKeySequence>{QKeySequence::fromString(
                         fallback, QKeySequence::PortableText)}
                   : standard;
    };
    actPrefs_->setObjectName(QStringLiteral("settingsAction"));
    actPrefs_->setShortcuts(standardShortcutsOr(QKeySequence::Preferences,
                                                QStringLiteral("Ctrl+,")));
    appMenu_->addSeparator();
    actQuit_ = appMenu_->addAction(tr("&Quit"), this, &QWidget::close);
    actQuit_->setObjectName(QStringLiteral("quitAction"));
    actQuit_->setMenuRole(QAction::QuitRole);
    actQuit_->setShortcuts(
        standardShortcutsOr(QKeySequence::Quit, QStringLiteral("Ctrl+Q")));

    fileMenu_ = menuBar()->addMenu(tr("&File"));
    fileMenu_->addAction(actChooseLeft_);
    fileMenu_->addAction(actChooseRight_);
    fileMenu_->addSeparator();
    fileMenu_->addAction(actConnect_);
    fileMenu_->addAction(actDisconnect_);
    fileMenu_->addAction(actSites_);
    fileMenu_->addAction(actShowQueue_);
    fileMenu_->addAction(actSync_);
    fileMenu_->addAction(actShowHistory_);
    fileMenu_->addAction(actShowFavorites_);
    // On non‑macOS platforms, also show Preferences and Quit under "File"
    // to provide a familiar UX on Linux/Windows; Linux keeps the "OpenSCP" app
    // menu as well.
#ifndef Q_OS_MAC
    fileMenu_->addSeparator();
    fileMenu_->addAction(actPrefs_);
    fileMenu_->addAction(actQuit_);
#endif

    // Help (avoid native help menu to skip the search box)
    helpMenu_ = menuBar()->addMenu(tr("&Help"));
    // On macOS, a menu titled exactly "Help" triggers the native search bar.
    // Keep visible label "Help" but avoid detection by inserting a zero‑width
    // space.
#ifdef Q_OS_MAC
    {
        const QString helpMenuTitle =
            helpMenu_->title().remove(QLatin1Char('&'));
        if (helpMenuTitle.compare(QStringLiteral("Help"),
                                  Qt::CaseInsensitive) == 0) {
            helpMenu_->setTitle(QStringLiteral("Hel") + QChar(0x200B) +
                                QStringLiteral("p"));
        }
    }
#endif
    helpMenu_->menuAction()->setMenuRole(QAction::NoRole);
    // Prevent macOS from moving actions to the app menu: force NoRole
    {
        QAction *helpAboutAct = new QAction(tr("&About OpenSCP"), this);
        helpAboutAct->setMenuRole(QAction::NoRole);
        connect(helpAboutAct, &QAction::triggered, this,
                &MainWindow::showAboutDialog);
        helpMenu_->addAction(helpAboutAct);
    }
    {
        QAction *reportAct = new QAction(tr("&Report a bug"), this);
        reportAct->setMenuRole(QAction::NoRole);
        connect(reportAct, &QAction::triggered, this, [] {
            QDesktopServices::openUrl(
                QUrl("https://github.com/luiscuellar31/openscp/issues"));
        });
        helpMenu_->addAction(reportAct);
    }
#ifdef Q_OS_WIN
    // Windows programs have no menu named after themselves: Settings and Quit
    // are under File, About under Help, and initializeUpdates() puts the
    // update actions there too.
    appMenu_->menuAction()->setVisible(false);
#endif
}

void MainWindow::initializePanelInteractions() {
    // Double click/Enter navigation on both panes
    connect(rightView_, &QTreeView::activated, this,
            &MainWindow::rightItemActivated);
    connect(leftView_, &QTreeView::activated, this,
            &MainWindow::leftItemActivated);

    // Context menu on right pane
    rightView_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(rightView_, &QWidget::customContextMenuRequested, this,
            &MainWindow::showRightContextMenu);
    if (rightView_->selectionModel()) {
        connect(rightView_->selectionModel(),
                &QItemSelectionModel::selectionChanged, this,
                [this] { refreshActionStates(); });
    }

    // Context menu on left pane (local)
    leftView_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(leftView_, &QWidget::customContextMenuRequested, this,
            &MainWindow::showLeftContextMenu);

    // Enable delete shortcut only when there is a selection on the left pane
    if (leftView_->selectionModel()) {
        connect(leftView_->selectionModel(),
                &QItemSelectionModel::selectionChanged, this,
                [this] { refreshActionStates(); });
    }
}

void MainWindow::initializeRuntimeState() {
    {
        openscpui::AppSettings settings;
        downloadDir_ = defaultDownloadDirFromSettings(settings);
    }
    QDir().mkpath(downloadDir_);

    initializeConnectionSessionIndicators();
    setWindowTitle(QStringLiteral("OpenSCP"));
    resize(1100, 650);
    // Smaller, the panels and toolbars stop being usable; this still fits a
    // 1024×600 screen.
    setMinimumSize(760, 480);
    refreshLeftPathNavigation();
    refreshRightPathNavigation();
    restoreMainWindowUiState();

    remoteOps_ = new RemoteOperationController(this);
    openscpui::SessionHealthMonitor::Callbacks healthCallbacks;
    healthCallbacks.canProbe = [this] {
        return rightIsRemote_ && sessionController_->hasSession() &&
               remoteOps_ && remoteOps_->hasRequestedSession() &&
               sessionController_->options().has_value() &&
               !sessionController_->isDisconnecting() &&
               !sessionController_->isConnecting();
    };
    healthCallbacks.probePath = [this] {
        return (rightRemoteModel_ && !rightRemoteModel_->rootPath().isEmpty())
                   ? rightRemoteModel_->rootPath()
                   : QStringLiteral("/");
    };
    healthCallbacks.submitProbe = [this](const QString &path) {
        if (!remoteOps_)
            return quint64{0};
        RemoteOperationController::HealthCheckRequest request;
        request.path = path;
        return remoteOps_->submit(request);
    };
    healthCallbacks.cancelProbe = [this](quint64 jobId) {
        if (remoteOps_)
            remoteOps_->cancel(jobId);
    };
    healthCallbacks.periodicReason = [] { return tr("periodic"); };
    healthCallbacks.resumeReason = [](qint64 inactiveSeconds) {
        return tr("resume (%1s)").arg(inactiveSeconds);
    };
    healthCallbacks.probeSucceeded =
        [this](const openscpui::SessionHealthMonitor::ProbeContext &context) {
            if (context.forced && !context.reason.isEmpty()) {
                statusBar()->showMessage(
                    tr("Remote session validated (%1)").arg(context.reason),
                    2500);
            }
        };
    healthCallbacks.probeFailed =
        [this](const openscpui::SessionHealthMonitor::ProbeContext &context,
               const openscp::RemoteError &error) {
            // A dropped connection is opened again, or sessionLost says that
            // it could not be; a server that never answers ends the session.
            if (!rightIsRemote_ || !sessionController_->hasSession() ||
                sessionController_->isDisconnecting() ||
                !remoteOps_->hasRequestedSession() ||
                error.kind != openscp::RemoteErrorKind::Timeout) {
                return;
            }
            UiAlerts::warning(
                this, tr("Connection lost"),
                tr("The remote session no longer responds (%1).\n"
                   "OpenSCP will disconnect to avoid inconsistent "
                   "operations.\n%2")
                    .arg(context.reason,
                         shortRemoteError(QString::fromStdString(error.message),
                                          tr("Transport error."))));
            disconnectRemote();
        };
    sessionHealthMonitor_.setCallbacks(std::move(healthCallbacks));

    remoteActionController_ = new openscpui::RemoteActionController(this);
    openscpui::RemoteActionController::Context remoteActionContext;
    remoteActionContext.dialogParent = this;
    remoteActionContext.statusBar = statusBar();
    remoteActionContext.operations = remoteOps_;
    remoteActionContext.isSessionActive = [this] { return rightIsRemote_; };
    remoteActionContext.refreshPath = [this](const QString &path) {
        // Whoever opened another folder meanwhile stays there.
        if (rightRemoteModel_ && rightRemoteModel_->rootPath() == path)
            requestRemoteListing(path, true);
    };
    remoteActionContext.remoteActivitySucceeded = [this] {
        sessionHealthMonitor_.recordActivity();
    };
    remoteActionContext.requestPermissions =
        [this](const QString &path, std::uint32_t currentMode, bool isDirectory)
        -> std::optional<
            openscpui::RemoteActionController::PermissionSelection> {
        PermissionsDialog dialog(path, this);
        dialog.setMode(currentMode);
        if (dialog.exec() != QDialog::Accepted)
            return std::nullopt;
        openscpui::RemoteActionController::PermissionSelection selection;
        selection.mode = dialog.mode();
        selection.recursive = dialog.recursive() && isDirectory;
        return selection;
    };
    remoteActionController_->setContext(std::move(remoteActionContext));
    connect(remoteOps_, &RemoteOperationController::statCompleted, this,
            [this](const RemoteOperationController::StatResult &result) {
                if (!uploadStatJobs_.remove(result.result.job.id) ||
                    !rightIsRemote_ || !rightRemoteModel_ ||
                    rightRemoteModel_->isLoading() ||
                    !sessionController_->options()) {
                    return;
                }
                const openscp::SessionOptions &options =
                    *sessionController_->options();
                const QString root = rightRemoteModel_->rootPath();
                const QString name = result.path.section(QLatin1Char('/'), -1);
                // The controller runs one job at a time, so a listing that
                // is still to come started after the upload and shows it.
                if (joinRemotePath(root, name) != result.path ||
                    activeRemoteListJob_ != 0) {
                    return;
                }
                // A listing replaces what one row cannot: the upload's
                // partial file if it was listed, an entry it replaced under
                // another case on a server that ignores case, and the
                // permissions an FTP server without MLST leaves out of a stat.
                const QString partialName =
                    partialPathFor(result.path, openscp::uploadPartialSuffix(
                                                    options.protocol,
                                                    options.scp_transfer_mode))
                        .section(QLatin1Char('/'), -1);
                if (result.result.outcome !=
                        RemoteOperationController::Outcome::Succeeded ||
                    !result.found || (result.info.mode & 07777u) == 0 ||
                    rightRemoteModel_->hasEntry(partialName) ||
                    (!rightRemoteModel_->hasEntry(name) &&
                     rightRemoteModel_->hasEntry(name, Qt::CaseInsensitive))) {
                    requestRemoteListing(root, true);
                    return;
                }
                openscp::FileInfo info = result.info;
                info.name = name.toStdString();
                rightRemoteModel_->upsertEntry(info);
            });
    connect(
        remoteOps_, &RemoteOperationController::listCompleted, this,
        [this](const RemoteOperationController::ListResult &result) {
            if (result.result.job.id != activeRemoteListJob_ ||
                !rightIsRemote_ || !rightRemoteModel_) {
                return;
            }
            activeRemoteListJob_ = 0;
            if (result.result.outcome !=
                RemoteOperationController::Outcome::Succeeded) {
                remoteRefreshPending_ = false;
                const bool sessionLost = !remoteOps_->hasRequestedSession();
                if (!sessionLost && activeRemoteListIsInitial_ &&
                    !initialRemoteFallbackAttempted_ &&
                    requestedRemotePath_ != QStringLiteral("/")) {
                    initialRemoteFallbackAttempted_ = true;
                    requestRemoteListing(QStringLiteral("/"), false, true);
                    return;
                }
                rightRemoteModel_->clearLoading();
                openscpui::enableRestoringFocus(
                    rightView_, std::exchange(remoteViewHadFocus_, false));
                // The user is told once, by the handler of sessionLost.
                if (sessionLost)
                    return;
                statusBar()->showMessage(
                    tr("Remote folder unavailable. The session remains "
                       "connected; use Refresh to retry."),
                    7000);
                UiAlerts::warning(this, tr("Remote error"),
                                  tr("Could not open the remote folder.\n%1")
                                      .arg(result.result.error));
                return;
            }

            // The view stayed usable during a refresh, so keep the selection
            // and scroll position it has now.
            QSet<QString> selectedNames;
            int scrollValue = 0;
            if (activeRemoteListIsRefresh_ && rightView_->selectionModel()) {
                const QModelIndexList selected =
                    openscpui::selectedRows(*rightView_);
                for (const QModelIndex &index : selected) {
                    const QString name = rightRemoteModel_->nameAt(index);
                    if (!name.isEmpty())
                        selectedNames.insert(name);
                }
                if (rightView_->verticalScrollBar())
                    scrollValue = rightView_->verticalScrollBar()->value();
            }
            rightRemoteModel_->setEntries(result.path, result.entries);
            if (statusBar()->currentMessage() == remoteListingMessage_)
                statusBar()->clearMessage();
            openscpui::enableRestoringFocus(
                rightView_, std::exchange(remoteViewHadFocus_, false));
            sessionHealthMonitor_.recordActivity();

            if (activeRemoteListIsRefresh_ && rightView_->selectionModel()) {
                QItemSelectionModel *selection = rightView_->selectionModel();
                selection->clearSelection();
                QModelIndex first;
                QVector<int> restoredRows;
                for (int row = 0; row < rightRemoteModel_->rowCount(); ++row) {
                    const QModelIndex index = rightRemoteModel_->index(row, 0);
                    if (!selectedNames.contains(
                            rightRemoteModel_->nameAt(index))) {
                        continue;
                    }
                    restoredRows.push_back(row);
                    if (!first.isValid())
                        first = index;
                }
                if (!restoredRows.isEmpty()) {
                    selection->select(
                        openscpui::rowSelection(*rightRemoteModel_, {},
                                                std::move(restoredRows)),
                        QItemSelectionModel::Select |
                            QItemSelectionModel::Rows);
                }
                if (first.isValid())
                    selection->setCurrentIndex(first,
                                               QItemSelectionModel::NoUpdate);
                if (rightView_->verticalScrollBar()) {
                    rightView_->verticalScrollBar()->setValue(scrollValue);
                }
            } else if (rightView_->selectionModel()) {
                rightView_->selectionModel()->clear();
                if (rightView_->verticalScrollBar())
                    rightView_->verticalScrollBar()->setValue(0);
            }
            activeRemoteListIsRefresh_ = false;
            activeRemoteListIsInitial_ = false;
            if (std::exchange(remoteRefreshPending_, false))
                requestRemoteListing(requestedRemotePath_, true);
        });
    connect(remoteOps_, &RemoteOperationController::sessionLost, this,
            [this](const QString &reason) {
                if (!rightIsRemote_ || !sessionController_->hasSession() ||
                    sessionController_->isDisconnecting())
                    return;
                UiAlerts::warning(
                    this, tr("Connection lost"),
                    tr("The connection to the server was lost and could not be "
                       "opened again.\n%1")
                        .arg(shortRemoteError(reason, tr("Transport error."))));
                // Whoever stays, for the transfers, gets another try.
                if (!disconnectRemote() && sessionController_->hasSession())
                    remoteOps_->keepSession();
            });
    connect(remoteOps_, &RemoteOperationController::healthCheckCompleted, this,
            [this](const RemoteOperationController::HealthResult &result) {
                using HealthOutcome =
                    openscpui::SessionHealthMonitor::ProbeOutcome;
                HealthOutcome outcome = HealthOutcome::Failed;
                switch (result.result.outcome) {
                case RemoteOperationController::Outcome::Succeeded:
                    outcome = HealthOutcome::Succeeded;
                    break;
                case RemoteOperationController::Outcome::Canceled:
                    outcome = HealthOutcome::Canceled;
                    break;
                case RemoteOperationController::Outcome::Superseded:
                    outcome = HealthOutcome::Superseded;
                    break;
                case RemoteOperationController::Outcome::Failed:
                    outcome = HealthOutcome::Failed;
                    break;
                }
                (void)sessionHealthMonitor_.completeProbe(
                    result.result.job.id, outcome, result.result.remoteError);
            });

    // Transfer queue
    transferMgr_ = new TransferManager(this);
    connect(transferMgr_, &TransferManager::persistenceWarning, this,
            [this](const QString &warning) {
                statusBar()->showMessage(warning, 8000);
                UiAlerts::warning(this, tr("Transfer queue"), warning);
            });
    connect(transferMgr_, &TransferManager::transfersWaitingForConnection, this,
            [this](const QString &error) {
                statusBar()->showMessage(
                    tr("Transfers are waiting: no connection to the server "
                       "could be opened (%1). Resume them once it is "
                       "reachable.")
                        .arg(shortRemoteError(error, tr("Transport error."))),
                    0);
            });
    (void)transferMgr_->enablePersistence();
    // A single cold snapshot seeds the delta-based UI observer at startup.
    const QVector<TransferTask> restoredTasks = transferMgr_->tasksSnapshot();
    transferUiController_.initialize(restoredTasks);
    for (const TransferTask &task : restoredTasks) {
        if (isActiveTransfer(task))
            activeTransferIds_.insert(task.taskId);
    }
    updateTransfersButton();
    // Uploads in a batch finish close together, so the visible folder is
    // updated once they stop finishing rather than after each one.
    uploadRefreshTimer_ = new QTimer(this);
    uploadRefreshTimer_->setSingleShot(true);
    uploadRefreshTimer_->setInterval(1000);
    connect(uploadRefreshTimer_, &QTimer::timeout, this, [this] {
        const QSet<QString> uploaded = std::exchange(uploadedRemoteRows_, {});
        const bool needsListing =
            std::exchange(uploadRefreshNeedsListing_, false);
        if (!rightIsRemote_ || !rightRemoteModel_ || !remoteOps_)
            return;
        // Looking up a few files costs less than listing a large folder
        // again; many files cost more.
        constexpr qsizetype kMostRowsToLookUp = 16;
        if (needsListing || uploaded.size() > kMostRowsToLookUp) {
            requestRemoteListing(rightRemoteModel_->rootPath(), true);
            return;
        }
        for (const QString &path : uploaded) {
            RemoteOperationController::StatRequest request;
            request.path = path;
            if (const auto job = remoteOps_->submit(request))
                uploadStatJobs_.insert(job);
        }
    });
    // Nothing runs for a moment between two files, so the work is over once
    // the queue has been quiet for a while.
    transferActivityTimer_ = new QTimer(this);
    transferActivityTimer_->setSingleShot(true);
    transferActivityTimer_->setInterval(2000);
    connect(transferActivityTimer_, &QTimer::timeout, this,
            &MainWindow::followTransferActivity);
    connect(transferMgr_, &TransferManager::tasksAdded, this,
            [this](const QVector<quint64> &ids) {
                handleTransferUiUpdate(ids, {});
            });
    connect(transferMgr_, &TransferManager::tasksUpdated, this,
            [this](const QVector<quint64> &ids) {
                handleTransferUiUpdate(ids, {});
            });
    connect(transferMgr_, &TransferManager::tasksRemoved, this,
            [this](const QVector<quint64> &ids) {
                handleTransferUiUpdate({}, ids);
            });
    // Provide transfer manager to views (for async remote drag-out staging)
    if (auto *leftDragView = qobject_cast<DragAwareTreeView *>(leftView_)) {
        leftDragView->setTransferManager(transferMgr_);
        leftDragView->setRemoteOperationController(remoteOps_);
    }
    if (auto *rightDragView = qobject_cast<DragAwareTreeView *>(rightView_)) {
        rightDragView->setTransferManager(transferMgr_);
        rightDragView->setRemoteOperationController(remoteOps_);
    }
    initializeSyncCoordinator();

    // Startup cleanup (deferred): remove old staging batches if
    // autoCleanStaging is enabled
    QTimer::singleShot(0, this, [] {
        openscpui::AppSettings settings;
        const bool autoClean =
            settings.value(openscpui::settingskeys::kAutoCleanStaging, true)
                .toBool();
        if (!autoClean)
            return;
        const QStringList roots =
            openscpui::stagingRootsForStartupCleanup(settings);
        const int retentionDays = qBound(
            1,
            settings.value(openscpui::settingskeys::kStagingRetentionDays, 7)
                .toInt(),
            365);
        const QDateTime cutoff =
            QDateTime::currentDateTimeUtc().addDays(-retentionDays);
        // Batches can hold whole downloads, so they go away off the UI thread.
        QThreadPool::globalInstance()->start([roots, cutoff] {
            for (const QString &root : roots)
                (void)openscpui::removeStagingBatchesOlderThan(root, cutoff);
        });
    });

    // Warn if insecure storage is active (non‑Apple only when explicitly
    // enabled)
    if (SecretStore::insecureFallbackActive()) {
        auto *warn = new QLabel(
            tr("Warning: unencrypted secrets storage active (fallback)"), this);
        QFont warningFont = warn->font();
        warningFont.setBold(true);
        warn->setFont(warningFont);
        warn->setContentsMargins(6, 2, 6, 2);
        warn->setToolTip(
            tr("You are using unencrypted credentials storage enabled via "
               "environment variable. Disable "
               "OPENSCP_ENABLE_INSECURE_FALLBACK to hide this warning."));
        warn->setAccessibleDescription(warn->toolTip());
        statusBar()->addPermanentWidget(warn, 0);
    }

    // Apply user preferences (hidden files, click mode, etc.)
    applyPreferences();
    refreshActionStates();

    // Startup preferences
    {
        openscpui::AppSettings settings;
        openSiteManagerOnStartup_ =
            settings
                .value(openscpui::settingskeys::kUiShowConnectionOnStart, true)
                .toBool();
        openSiteManagerOnDisconnect_ =
            settings
                .value(openscpui::settingskeys::kUiOpenSiteManagerOnDisconnect,
                       true)
                .toBool();
        if (openSiteManagerOnStartup_ && !QCoreApplication::closingDown() &&
            !sessionController_->hasSession()) {
            QTimer::singleShot(0, this, [this] { showSiteManagerNonModal(); });
        }
    }
}

void MainWindow::rebuildContextMenu(QMenu *menu,
                                    const QVector<QAction *> &entries) const {
    if (!menu)
        return;

    menu->clear();
    bool lastWasSeparator = true;
    for (QAction *entry : entries) {
        if (!entry) {
            if (!lastWasSeparator && !menu->actions().isEmpty()) {
                menu->addSeparator();
                lastWasSeparator = true;
            }
            continue;
        }
        menu->addAction(entry);
        lastWasSeparator = false;
    }

    const QList<QAction *> actions = menu->actions();
    if (!actions.isEmpty() && actions.back()->isSeparator())
        menu->removeAction(actions.back());
}

void MainWindow::initializeConnectionSessionIndicators() {
    if (!statusBar())
        return;

    if (!connectionTypeLabel_) {
        connectionTypeLabel_ = new QLabel(this);
        connectionTypeLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        // Wide enough that the label does not move as the time ticks.
        connectionTypeLabel_->setMinimumWidth(
            connectionTypeLabel_->fontMetrics().horizontalAdvance(
                QStringLiteral("WebDAV · 000:00:00")) +
            12);
        statusBar()->addPermanentWidget(connectionTypeLabel_);
    }

    connectionStatusCoordinator_.setRenderCallback(
        [this](
            const openscpui::ConnectionStatusCoordinator::Snapshot &snapshot) {
            if (!connectionTypeLabel_)
                return;
            // Without a connection it would only say there is none.
            connectionTypeLabel_->setVisible(snapshot.connected);
            if (!snapshot.connected)
                return;
            const bool insecure = !activeSecurityWarning_.trimmed().isEmpty();
            QStringList parts{snapshot.connectionType,
                              formatConnectionElapsed(snapshot.elapsedSeconds)};
            if (insecure)
                parts << tr("UNSAFE");
            connectionTypeLabel_->setText(parts.join(QStringLiteral(" · ")));
            QFont connectionTypeFont = connectionTypeLabel_->font();
            connectionTypeFont.setBold(insecure);
            connectionTypeLabel_->setFont(connectionTypeFont);
            connectionTypeLabel_->setToolTip(
                insecure ? activeSecurityWarning_
                         : tr("Protocol and time connected"));
            connectionTypeLabel_->setAccessibleDescription(
                connectionTypeLabel_->toolTip());
        });
    resetConnectionSessionIndicators();
}

void MainWindow::startConnectionSessionIndicators(
    const QString &connectionType) {
    if (!connectionTypeLabel_)
        initializeConnectionSessionIndicators();

    const QString normalizedType = connectionType.trimmed();
    connectionStatusCoordinator_.start(
        normalizedType.isEmpty() ? tr("Unknown") : normalizedType);
}

void MainWindow::resetConnectionSessionIndicators() {
    activeSecurityWarning_.clear();
    sessionNoHostVerification_ = false;
    connectionStatusCoordinator_.reset();
}

// Show the application About dialog.
void MainWindow::showAboutDialog() {
    const QPointer<QWidget> previousFocus = QApplication::focusWidget();
    AboutDialog dlg(this);
    dlg.exec();
    restoreFocusAfterDialog(previousFocus);
}

// Open the Settings dialog and apply changes when accepted.
void MainWindow::showSettingsDialog() {
    const QPointer<QWidget> previousFocus = QApplication::focusWidget();
    SettingsDialog dlg(this);
    // Settings change only through Apply, which emits settingsApplied.
    connect(&dlg, &SettingsDialog::settingsApplied, this,
            &MainWindow::applyPreferences);
    dlg.exec();
    restoreFocusAfterDialog(previousFocus);
}

void MainWindow::restoreFocusAfterDialog(
    const QPointer<QWidget> &previousFocus) {
    QTimer::singleShot(0, this, [this, previousFocus] {
        if (previousFocus && previousFocus->window() == this &&
            previousFocus->isVisibleTo(this) && previousFocus->isEnabled()) {
            previousFocus->setFocus(Qt::OtherFocusReason);
            return;
        }

        const auto *tracker = openscpui::inputModalityTracker();
        if (tracker && tracker->isKeyboardActive() && mainToolbar_ &&
            actConnect_) {
            if (QWidget *connectButton =
                    mainToolbar_->widgetForAction(actConnect_)) {
                connectButton->setFocus(Qt::OtherFocusReason);
                return;
            }
        }

        QWidget *currentFocus = QApplication::focusWidget();
        if (currentFocus && currentFocus->window() == this)
            currentFocus->clearFocus();
    });
}

void MainWindow::showEvent(QShowEvent *e) {
    QMainWindow::showEvent(e);
    if (firstShow_) {
        firstShow_ = false;
        if (!restoredSplitterState_)
            setEvenPanelSizes(mainSplitter_, mainSplitter_->width());
        if (restoredWindowGeometry_)
            return;
        QRect avail;
        if (this->screen())
            avail = this->screen()->availableGeometry();
        else if (auto primaryScreen = QGuiApplication::primaryScreen())
            avail = primaryScreen->availableGeometry();
        if (avail.isValid()) {
            const QSize sz = size();
            const int centeredX = avail.center().x() - sz.width() / 2;
            const int centeredY = avail.center().y() - sz.height() / 2;
            move(centeredX, centeredY);
        }
    }
}

void MainWindow::closeEvent(QCloseEvent *e) {
    if (updates_ && updates_->installing()) {
        e->ignore();
        return;
    }
    // Nothing is stopped before the window is sure to close: the user may
    // still stay connected, or let the local copies finish. A disconnect
    // closes the window when it ends, which asks about the local copies then.
    if (transferCleanupInProgress_) {
        pendingCloseAfterDisconnect_ = true;
        e->ignore();
        return;
    }
    if (sessionController_->isDisconnecting()) {
        pendingCloseAfterDisconnect_ = true;
        e->ignore();
        return;
    }
    if (rightIsRemote_) {
        pendingCloseAfterDisconnect_ = true;
        if (!disconnectRemote())
            pendingCloseAfterDisconnect_ = false;
        e->ignore();
        return;
    }
    if (localFsJobsInFlight_.load() > 0) {
        if (UiAlerts::question(
                this, tr("Local operations running"),
                tr("Local copies, moves or deletions are still running. Stop "
                   "them and quit?\n\nWhat they already did is not undone, "
                   "and the rest stays as it was.")) != QMessageBox::Yes) {
            e->ignore();
            return;
        }
        // Each stops at its next entry; one large file still finishes.
        localFsCanceled_->store(true);
        localFsPool_.waitForDone();
    }
    if (sessionController_->isConnecting()) {
        sessionController_->requestConnectionCancellation();
    }
    if (updates_)
        updates_->cancel();
    saveMainWindowUiState();
    QMainWindow::closeEvent(e);
}

void MainWindow::resetMainWindowLayoutToDefaults() {
    {
        openscpui::AppSettings settings;
        settings.remove(openscpui::settingskeys::kMainWindowGeometry);
        settings.remove(openscpui::settingskeys::kMainWindowState);
        settings.remove(openscpui::settingskeys::kMainWindowSplitterState);
        settings.remove(openscpui::settingskeys::kMainWindowLeftHeaderState);
        settings.remove(openscpui::settingskeys::kMainWindowRightHeaderLocal);
        settings.remove(openscpui::settingskeys::kMainWindowRightHeaderRemote);
        settings.sync();
    }

    restoredWindowGeometry_ = false;
    restoredSplitterState_ = false;

    resize(1100, 650);
    setEvenPanelSizes(mainSplitter_, width());

    applyDefaultPanelColumns(leftView_, false);
    // A classic SCP session keeps the local model in this panel.
    applyDefaultPanelColumns(rightView_, rightRemoteModel_ != nullptr);

    statusBar()->showMessage(tr("Window layout restored to defaults"), 3500);
}

void MainWindow::saveRightHeaderState() const {
    if (!rightView_ || !rightView_->header())
        return;
    openscpui::AppSettings settings;
    // In a classic SCP session the view still has the local columns.
    const QString key =
        rightRemoteModel_
            ? QString::fromLatin1(
                  openscpui::settingskeys::kMainWindowRightHeaderRemote)
            : QString::fromLatin1(
                  openscpui::settingskeys::kMainWindowRightHeaderLocal);
    settings.setValue(key, rightView_->header()->saveState());
}

void MainWindow::restoreRightHeaderState(bool remoteMode) {
    if (!rightView_ || !rightView_->header())
        return;
    openscpui::AppSettings settings;
    const QString key =
        remoteMode ? QString::fromLatin1(
                         openscpui::settingskeys::kMainWindowRightHeaderRemote)
                   : QString::fromLatin1(
                         openscpui::settingskeys::kMainWindowRightHeaderLocal);
    rightView_->header()->restoreState(settings.value(key).toByteArray());
    // The window can have another width now.
    if (auto *files = qobject_cast<DragAwareTreeView *>(rightView_))
        files->fitNameColumn();
}

void MainWindow::saveMainWindowUiState() const {
    openscpui::AppSettings settings;
    settings.setValue(openscpui::settingskeys::kMainWindowGeometry,
                      saveGeometry());
    settings.setValue(openscpui::settingskeys::kMainWindowState, saveState());
    if (mainSplitter_)
        settings.setValue(openscpui::settingskeys::kMainWindowSplitterState,
                          mainSplitter_->saveState());
    if (leftView_ && leftView_->header())
        settings.setValue(openscpui::settingskeys::kMainWindowLeftHeaderState,
                          leftView_->header()->saveState());
    saveRightHeaderState();
    if (settings.value(openscpui::settingskeys::kUiReopenLocalFolders, false)
            .toBool()) {
        settings.setValue(openscpui::settingskeys::kMainWindowLeftFolder,
                          leftModel_->rootPath());
        settings.setValue(openscpui::settingskeys::kMainWindowRightFolder,
                          rightLocalModel_->rootPath());
    }
    settings.sync();
}

void MainWindow::restoreMainWindowUiState() {
    openscpui::AppSettings settings;
    const QByteArray geometry =
        settings.value(openscpui::settingskeys::kMainWindowGeometry)
            .toByteArray();
    if (!geometry.isEmpty()) {
        restoreGeometry(geometry);
        restoredWindowGeometry_ = true;
    }
    const QByteArray winState =
        settings.value(openscpui::settingskeys::kMainWindowState).toByteArray();
    if (!winState.isEmpty())
        restoreState(winState);
    // Earlier versions let the user hide it, with no way to show it again.
    mainToolbar_->show();
    if (mainSplitter_) {
        const QByteArray splitterState =
            settings.value(openscpui::settingskeys::kMainWindowSplitterState)
                .toByteArray();
        if (!splitterState.isEmpty())
            restoredSplitterState_ = mainSplitter_->restoreState(splitterState);
    }
    if (leftView_ && leftView_->header()) {
        const QByteArray leftHeader =
            settings.value(openscpui::settingskeys::kMainWindowLeftHeaderState)
                .toByteArray();
        if (!leftHeader.isEmpty())
            leftView_->header()->restoreState(leftHeader);
    }
    restoreRightHeaderState(false);
}

void MainWindow::refreshLeftPathNavigation() {
    const QString path = leftPath_ ? leftPath_->path() : QString();
    if (leftPath_)
        leftPath_->setPathFlavor(openscpui::PathFlavor::Local);
    refreshFavoriteToggleAction(actFavoriteToggleLeft_, path, false);
}

void MainWindow::refreshRightPathNavigation() {
    const QString path = rightPath_ ? rightPath_->path() : QString();
    if (rightPath_) {
        rightPath_->setPathFlavor(rightIsRemote_
                                      ? openscpui::PathFlavor::Remote
                                      : openscpui::PathFlavor::Local);
    }
    refreshFavoriteToggleAction(actFavoriteToggleRight_, path, rightIsRemote_);
}

void MainWindow::searchPanel(bool right) {
    openscpui::PaneController::SearchContext context;
    context.dialogParent = this;
    context.statusBar = statusBar();
    context.view = right ? rightView_ : leftView_;
    context.remoteModel = rightRemoteModel_;
    context.remoteOperations = remoteOps_;
    if (rightIsRemote_)
        context.panelLabel = right ? tr("Remote panel") : tr("Local panel");
    else
        context.panelLabel =
            right ? tr("Local panel - right") : tr("Local panel - left");
    context.localBasePath = (right ? rightPath_ : leftPath_)->path();
    context.isRemote = right && rightIsRemote_;
    context.includeHidden = prefShowHidden_;
    context.remoteActivitySucceeded = [this] {
        sessionHealthMonitor_.recordActivity();
    };
    paneController_->search(context);
}

void MainWindow::followTransferActivity() {
    // With this many tasks waiting, maybe for a paused queue, a scan may be
    // held, so then only the ones that run tell.
    const bool scanning = activeTransferIds_.size() < kScanResumesBelow &&
                          (remoteScanInProgress_.load() ||
                           !activeLocalUploadDiscoveries_.isEmpty());
    const bool busy = transferUiController_.transfersRunning() || scanning;
    if (busy) {
        transferActivityTimer_->start();
    } else {
        updateFreeSpace();
        if (prefAlertWhenFinished_ && !QApplication::activeWindow())
            QApplication::alert(this, kFinishedAlertMs);
    }
    openscpui::keepComputerAwake(busy && prefKeepAwake_);
}

void MainWindow::handleTransferUiUpdate(const QVector<quint64> &upsertIds,
                                        const QVector<quint64> &removedIds) {
    if (!transferMgr_) {
        transferUiController_.reset();
        return;
    }
    const QString remoteRoot =
        rightRemoteModel_ ? rightRemoteModel_->rootPath() : QString();
    const QVector<TransferTask> upserts =
        transferMgr_->tasksSnapshot(upsertIds);
    for (const TransferTask &task : upserts) {
        if (isActiveTransfer(task))
            activeTransferIds_.insert(task.taskId);
        else
            activeTransferIds_.remove(task.taskId);
    }
    for (quint64 taskId : removedIds)
        activeTransferIds_.remove(taskId);
    updateTransfersButton();
    const openscpui::TransferUiUpdate update = transferUiController_.observe(
        upserts, removedIds, rightIsRemote_ && rightRemoteModel_, remoteRoot,
        [this](const QString &name) {
            // A hidden folder that the view hides needs no listing either.
            return (!rightRemoteModel_->showHidden() &&
                    name.startsWith(QLatin1Char('.'))) ||
                   rightRemoteModel_->hasEntry(name);
        });
    if (transferUiController_.transfersRunning())
        followTransferActivity();
    if (!update.completionMessage.isEmpty())
        statusBar()->showMessage(update.completionMessage, 5000);
    for (const QString &localPath : update.completedDownloadPathsToOpen) {
        openLocalPathWithPreference(localPath);
        statusBar()->showMessage(tr("Downloaded: ") + localPath, 5000);
    }
    for (const QString &path : update.uploadsInRemoteRoot)
        uploadedRemoteRows_.insert(path);
    uploadRefreshNeedsListing_ =
        uploadRefreshNeedsListing_ || update.scheduleRemoteRefresh;
    if (update.scheduleRemoteRefresh || !update.uploadsInRemoteRoot.isEmpty())
        uploadRefreshTimer_->start();
}

bool MainWindow::isScpTransferMode() const {
    const auto &options = sessionController_->options();
    if (!rightIsRemote_ || !options.has_value())
        return false;
    const openscp::ProtocolCapabilities caps =
        openscp::capabilitiesForProtocol(options->protocol);
    return (caps.can_upload || caps.can_download) && !caps.can_list;
}

void MainWindow::activateScpTransferModeUi(bool enabled) {
    if (!rightContentStack_ || !rightView_)
        return;
    if (enabled && scpTransferPanel_) {
        rightContentStack_->setCurrentWidget(scpTransferPanel_);
        if (rightPath_) {
            if (rightPath_->path().trimmed().isEmpty())
                rightPath_->setPath(QStringLiteral("/"));
        }
        if (scpModeHintLabel_) {
            scpModeHintLabel_->setText(
                tr("This protocol works in transfer-only mode.\n"
                   "Uploads use the remote folder path above.\n"
                   "Downloads require entering a remote file path."));
        }
        return;
    }

    rightContentStack_->setCurrentWidget(rightView_);
}

void MainWindow::applyPreferences() {
    openscpui::AppSettings settings;
    const bool showHidden =
        settings.value(openscpui::settingskeys::kUiShowHidden, false).toBool();
    const bool singleClick =
        settings.value(openscpui::settingskeys::kUiSingleClick, false).toBool();
    QString openBehaviorMode =
        settings
            .value(openscpui::settingskeys::kUiOpenBehaviorMode,
                   QStringLiteral("ask"))
            .toString()
            .trimmed()
            .toLower();
    if (openBehaviorMode != QStringLiteral("ask") &&
        openBehaviorMode != QStringLiteral("reveal") &&
        openBehaviorMode != QStringLiteral("open")) {
        openBehaviorMode = QStringLiteral("ask");
    }
    prefOpenBehaviorMode_ = openBehaviorMode;
    prefDeleteToTrash_ =
        settings.value(openscpui::settingskeys::kUiLocalDeleteMode)
            .toString() != QStringLiteral("permanent");
    prefShowQueueOnEnqueue_ =
        settings.value(openscpui::settingskeys::kUiShowQueueOnEnqueue, true)
            .toBool();
    prefNoHostVerificationTtlMin_ =
        openscpui::effectiveNoHostVerificationTtlMinutes(settings);
    const int sessionHealthIntervalMs =
        qBound(
            60,
            settings
                .value(openscpui::settingskeys::kSessionHealthIntervalSeconds,
                       600)
                .toInt(),
            86400) *
        1000;
    sessionHealthMonitor_.setInterval(sessionHealthIntervalMs);
    downloadDir_ = defaultDownloadDirFromSettings(settings);
    QDir().mkpath(downloadDir_);
    // The queue applies its cleanup even if its window never opens.
    if (transferMgr_)
        transferMgr_->setAutoClear(storedTransferAutoClearRule(settings));
    if (actShowQueue_) {
        const QString queueShortcutText =
            settings
                .value(openscpui::settingskeys::kShortcutOpenTransfers,
                       QStringLiteral("F12"))
                .toString()
                .trimmed();
        actShowQueue_->setShortcut(QKeySequence::fromString(
            queueShortcutText, QKeySequence::PortableText));
        actShowQueue_->setShortcutContext(Qt::ApplicationShortcut);
    }
    if (actShowHistory_) {
        const QString historyShortcutText =
            settings
                .value(openscpui::settingskeys::kShortcutOpenHistory,
                       QStringLiteral("Ctrl+Shift+H"))
                .toString()
                .trimmed();
        actShowHistory_->setShortcut(QKeySequence::fromString(
            historyShortcutText, QKeySequence::PortableText));
        actShowHistory_->setShortcutContext(Qt::ApplicationShortcut);
    }
    // Keep Site Manager auto-open preference up to date
    openSiteManagerOnDisconnect_ =
        settings
            .value(openscpui::settingskeys::kUiOpenSiteManagerOnDisconnect,
                   true)
            .toBool();
    // Windows, and the Dock on macOS, show the chosen icon while running.
    QApplication::setWindowIcon(
        openscpui::appIcon(openscpui::savedAppIconStyle(settings)));
    applyTransferPreferences();

    // Local: model filters (hidden on/off)
    auto applyLocalFilters = [&](QFileSystemModel *fileModel) {
        if (!fileModel)
            return;
        QDir::Filters filters =
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::AllDirs;
        if (showHidden)
            filters = filters | QDir::Hidden | QDir::System;
        fileModel->setFilter(filters);
    };
    applyLocalFilters(leftModel_);
    applyLocalFilters(rightLocalModel_);

    // Remote: re-list only when the hidden filter changed
    const bool showHiddenChanged = prefShowHidden_ != showHidden;
    prefShowHidden_ = showHidden;
    if (rightRemoteModel_) {
        rightRemoteModel_->setShowHidden(showHidden);
        if (showHiddenChanged)
            requestRemoteListing(rightRemoteModel_->rootPath(), true);
    }

    // Single-click activation (connect/disconnect to clicked())
    if (prefSingleClick_ != singleClick) {
        // Disconnect previous connections if they existed
        if (leftClickConn_) {
            QObject::disconnect(leftClickConn_);
            leftClickConn_ = QMetaObject::Connection();
        }
        if (rightClickConn_) {
            QObject::disconnect(rightClickConn_);
            rightClickConn_ = QMetaObject::Connection();
        }
        if (singleClick) {
            if (leftView_)
                leftClickConn_ = connect(leftView_, &QTreeView::clicked, this,
                                         &MainWindow::leftItemActivated);
            if (rightView_)
                rightClickConn_ = connect(rightView_, &QTreeView::clicked, this,
                                          &MainWindow::rightItemActivated);
        }
        prefSingleClick_ = singleClick;
    }
}

void MainWindow::applyTransferPreferences() {
    if (!transferMgr_)
        return;
    openscpui::AppSettings settings;
    const int maxConcurrent = qBound(
        1,
        settings.value(openscpui::settingskeys::kTransferMaxConcurrent, 2)
            .toInt(),
        8);
    const int globalSpeed = qMax(
        0, settings.value(openscpui::settingskeys::kTransferGlobalSpeedKbps, 0)
               .toInt());
    transferMgr_->setMaxConcurrent(maxConcurrent);
    // The queue's window can set another limit for this run, which saving some
    // other setting should not undo.
    if (std::exchange(prefGlobalSpeedKBps_, globalSpeed) != globalSpeed)
        transferMgr_->setGlobalSpeedLimitKBps(globalSpeed);
    prefExistingFilePolicy_ = storedExistingFilePolicy(settings);
    prefSkipSystemFiles_ =
        settings.value(openscpui::settingskeys::kTransferSkipSystemFiles, false)
            .toBool();
    prefKeepAwake_ =
        settings.value(openscpui::settingskeys::kTransferKeepAwake, false)
            .toBool();
    prefAlertWhenFinished_ =
        settings
            .value(openscpui::settingskeys::kTransferAlertWhenFinished, false)
            .toBool();
    applyLocalFileDurabilityPreference();
    if (transferDlg_)
        QMetaObject::invokeMethod(transferDlg_, "refresh",
                                  Qt::QueuedConnection);
}

void MainWindow::addRecentLocalPath(const QString &path) {
    navigationStore_.addRecentLocalPath(path);
}

QString MainWindow::remoteNavigationScope() const {
    if (activeSavedSiteContext_ &&
        !activeSavedSiteContext_->siteId.trimmed().isEmpty()) {
        return openscpui::savedSiteNavigationScope(
            activeSavedSiteContext_->siteId);
    }
    const auto &options = sessionController_->options();
    if (!options)
        return {};
    return openscpui::remoteEndpointScope(*options);
}

void MainWindow::showOpenPathDialog(bool rightPane) {
    const bool remote = rightPane && rightIsRemote_;
    const auto location = remote ? openscpui::NavigationStore::Location::Remote
                                 : openscpui::NavigationStore::Location::Local;
    const QString remoteScope = remote ? remoteNavigationScope() : QString();
    const QString currentPath =
        rightPane ? (rightPath_ ? rightPath_->path() : QString())
                  : (leftPath_ ? leftPath_->path() : QString());
    const QStringList recentPaths =
        remote ? navigationStore_.recentRemotePaths(remoteScope)
               : navigationStore_.recentLocalPaths();

    openscpui::OpenPathDialog dialog(
        currentPath, recentPaths,
        navigationStore_.favorites(location, remoteScope),
        openscpui::NavigationStore::pathCaseSensitivity(location),
        mainWindowActionIcon(remote ? "action-open-folder-remote.svg"
                                    : "action-open-folder.svg"),
        this);

    const auto refreshDialogFavorites = [&] {
        dialog.setFavorites(navigationStore_.favorites(location, remoteScope));
    };
    connect(&dialog, &openscpui::OpenPathDialog::addFavoriteRequested, &dialog,
            [&, location, remote, remoteScope](const QString &path) {
                const QString normalized =
                    remote
                        ? openscpui::NavigationStore::normalizeRemotePath(path)
                        : openscpui::NavigationStore::normalizeLocalPath(path);
                if (normalized.isEmpty() || (remote && remoteScope.isEmpty())) {
                    return;
                }
                if (!navigationStore_.isFavorite(location, normalized,
                                                 remoteScope)) {
                    navigationStore_.toggleFavorite(location, normalized,
                                                    remoteScope);
                    statusBar()->showMessage(tr("Favorite added"), 2500);
                }
                refreshFavoritesActions();
                refreshDialogFavorites();
            });
    connect(
        &dialog, &openscpui::OpenPathDialog::removeFavoriteRequested, &dialog,
        [&, location, remote, remoteScope](const QString &path) {
            const QString normalized =
                remote ? openscpui::NavigationStore::normalizeRemotePath(path)
                       : openscpui::NavigationStore::normalizeLocalPath(path);
            if (normalized.isEmpty() ||
                !navigationStore_.isFavorite(location, normalized,
                                             remoteScope)) {
                return;
            }
            navigationStore_.toggleFavorite(location, normalized, remoteScope);
            refreshFavoritesActions();
            refreshDialogFavorites();
            statusBar()->showMessage(tr("Favorite removed"), 2500);
        });

    if (dialog.exec() != QDialog::Accepted)
        return;

    const QString selectedPath = dialog.selectedPath();
    if (remote)
        setRightRemoteRoot(selectedPath);
    else if (rightPane)
        setRightRoot(selectedPath);
    else
        setLeftRoot(selectedPath);
}

void MainWindow::toggleCurrentFavorite(bool rightPane) {
    const bool remote = rightPane && rightIsRemote_;
    const auto location = remote ? openscpui::NavigationStore::Location::Remote
                                 : openscpui::NavigationStore::Location::Local;
    const QString remoteScope = remote ? remoteNavigationScope() : QString();
    if (remote && remoteScope.isEmpty()) {
        statusBar()->showMessage(
            tr("Connect to a remote server to use remote favorites"), 3500);
        return;
    }

    const QString currentPath =
        rightPane ? (rightPath_ ? rightPath_->path() : QString())
                  : (leftPath_ ? leftPath_->path() : QString());
    const QString normalizedCurrent =
        remote ? openscpui::NavigationStore::normalizeRemotePath(currentPath)
               : openscpui::NavigationStore::normalizeLocalPath(currentPath);
    if (normalizedCurrent.isEmpty()) {
        refreshFavoritesActions();
        return;
    }

    const bool added = navigationStore_.toggleFavorite(
        location, normalizedCurrent, remoteScope);
    refreshFavoritesActions();
    statusBar()->showMessage(
        added ? tr("Favorite added") : tr("Favorite removed"), 2500);
}

void MainWindow::refreshFavoriteToggleAction(QAction *favoriteAction,
                                             const QString &currentPath,
                                             bool remote) {
    if (!favoriteAction)
        return;

    const auto location = remote ? openscpui::NavigationStore::Location::Remote
                                 : openscpui::NavigationStore::Location::Local;
    const QString remoteScope = remote ? remoteNavigationScope() : QString();
    if (remote && remoteScope.isEmpty()) {
        favoriteAction->setEnabled(false);
        favoriteAction->setIcon(
            mainWindowActionIcon("action-favorite-inactive.svg"));
        favoriteAction->setText(
            tr("Connect to a remote server to use remote favorites"));
        favoriteAction->setToolTip(
            tr("Connect to a remote server to use remote favorites"));
        return;
    }

    const QString normalizedCurrent =
        remote ? openscpui::NavigationStore::normalizeRemotePath(currentPath)
               : openscpui::NavigationStore::normalizeLocalPath(currentPath);
    if (normalizedCurrent.isEmpty()) {
        favoriteAction->setEnabled(false);
        favoriteAction->setIcon(
            mainWindowActionIcon("action-favorite-inactive.svg"));
        favoriteAction->setText(tr("Add current path to favorites"));
        favoriteAction->setToolTip(tr("Add current path to favorites"));
        return;
    }

    const bool currentIsFavorite =
        navigationStore_.isFavorite(location, normalizedCurrent, remoteScope);
    const QString actionText = currentIsFavorite
                                   ? tr("Remove current path from favorites")
                                   : tr("Add current path to favorites");
    favoriteAction->setEnabled(true);
    favoriteAction->setIcon(mainWindowActionIcon(
        currentIsFavorite ? "action-favorite-active.svg"
                          : "action-favorite-inactive.svg"));
    favoriteAction->setText(actionText);
    favoriteAction->setToolTip(actionText);
}

void MainWindow::refreshFavoritesActions() {
    refreshFavoriteToggleAction(actFavoriteToggleLeft_,
                                leftPath_ ? leftPath_->path() : QString(),
                                false);
    refreshFavoriteToggleAction(actFavoriteToggleRight_,
                                rightPath_ ? rightPath_->path() : QString(),
                                rightIsRemote_);
}

void MainWindow::addRecentRemotePath(const QString &path) {
    navigationStore_.addRecentRemotePath(remoteNavigationScope(), path);
}

void MainWindow::addRecentServer(const openscp::SessionOptions &opt) {
    navigationStore_.addRecentServer(opt);
}

void MainWindow::showPlaces(openscpui::PlacesDialog &dialog,
                            const QString &needsConnection) {
    using openscpui::PlacesDialog;
    using Place = PlacesDialog::Place;
    std::optional<Place> chosen;
    QString value;
    connect(&dialog, &PlacesDialog::favoritesChanged, this,
            &MainWindow::refreshFavoritesActions);
    connect(&dialog, &PlacesDialog::statusMessage, statusBar(),
            &QStatusBar::showMessage);
    connect(&dialog, &PlacesDialog::openRequested, this,
            [&](Place place, const QString &requested) {
                // The session can end while the dialog is open.
                if (place == Place::RemoteFolder && !rightIsRemote_) {
                    statusBar()->showMessage(needsConnection, 3500);
                    return;
                }
                if (place == Place::Server && rightIsRemote_) {
                    statusBar()->showMessage(
                        tr("Disconnect the current remote session before "
                           "opening another server."),
                        4000);
                    return;
                }
                chosen = place;
                value = requested;
                dialog.accept();
            });
    dialog.exec();
    if (!chosen)
        return;

    switch (*chosen) {
    case Place::LocalFolder:
        if (!rightIsRemote_ && rightPanelActive_)
            setRightRoot(value);
        else
            setLeftRoot(value);
        break;
    case Place::RemoteFolder:
        setRightRemoteRoot(value);
        break;
    case Place::Server: {
        openscp::SessionOptions preset;
        if (openscpui::NavigationStore::decodeRecentServer(value, &preset))
            openConnectDialogWithPreset(preset);
        break;
    }
    }
}

void MainWindow::showFavoritesDialog() {
    openscpui::FavoritesDialog dialog(
        navigationStore_, rightIsRemote_ ? remoteNavigationScope() : QString(),
        this);
    showPlaces(dialog,
               tr("Connect to a remote server to use remote favorites"));
}

void MainWindow::showHistoryMenu() {
    openscpui::HistoryDialog dialog(navigationStore_, remoteNavigationScope(),
                                    this);
    showPlaces(dialog,
               tr("Connect to a remote server to open remote path history."));
}

bool MainWindow::canGoUpRight() const {
    if (!rightIsRemote_)
        return canGoUpLocally(rightPath_->path());
    const QString path = normalizeRemotePath(
        rightRemoteModel_ ? rightRemoteModel_->rootPath() : rightPath_->path());
    return !path.isEmpty() && path != QLatin1String("/");
}

void MainWindow::refreshActionStates() {
    // It runs whenever a panel's folder or selection changes.
    schedulePanelSummary();
    const auto enable = [](QAction *action, bool enabled) {
        if (action)
            action->setEnabled(enabled);
    };
    // The panes select whole rows, so any selection is a row selection, and
    // asking for the selected rows would walk the whole selection.
    const auto hasSelection = [](const QTreeView *view) {
        return view && view->selectionModel() &&
               view->selectionModel()->hasSelection();
    };
    // SCP transfers files without listing them.
    const bool scpMode = isScpTransferMode();

    const bool leftSelected = hasSelection(leftView_);
    enable(actCopyF5_, leftSelected);
    enable(actMoveF6_, leftSelected && !scpMode);
    enable(actDelete_, leftSelected);
    enable(actRenameLeft_, leftSelected);
    enable(actUpLeft_, canGoUpLocally(leftPath_->path()));

    // The files of this computer take every operation, and those of a server
    // the ones that its protocol has.
    const bool local = !rightIsRemote_;
    const openscp::ProtocolCapabilities caps =
        sessionController_->capabilities();
    const auto remote = openscpui::RemoteActionController::availability(
        caps, remoteTakesChanges());
    const bool rightSelected = !scpMode && hasSelection(rightView_);
    enable(actCopyRight_, rightSelected);
    enable(actMoveRight_, rightSelected && (local || remote.canMoveToLocal));
    enable(actDeleteRight_, rightSelected && (local || remote.canDelete));
    enable(actRenameRight_, rightSelected && (local || remote.canRename));
    enable(actNewDirRight_, local || remote.canCreateDirectory);
    enable(actNewFileRight_, local || remote.canCreateFile);
    enable(actSearchRight_, !scpMode);
    enable(actUpRight_, canGoUpRight());

    enable(actUploadRight_, scpMode || remote.canUpload);
    // Without a selection it downloads the whole folder.
    enable(actDownloadF7_, rightIsRemote_);
    enable(actRefreshRight_, rightIsRemote_ && !scpMode);
    enable(actOpenTerminalRight_,
           rightIsRemote_ && sessionController_->options().has_value());
    enable(actSync_,
           rightIsRemote_ && !scpMode && caps.can_upload && caps.can_download);
}
