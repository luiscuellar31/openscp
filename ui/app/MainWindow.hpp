// Declaration of the main window and its state/actions.
#pragma once
#include "logic/common/ActionReport.hpp"
#include "logic/connections/ConnectionStatusCoordinator.hpp"
#include "logic/connections/HostKeyPromptCoordinator.hpp"
#include "logic/connections/SessionHealthMonitor.hpp"
#include "logic/navigation/NavigationStore.hpp"
#include "logic/transfers/TransferUiController.hpp"
#include "openscp/SessionOptions.hpp"

#include <QAction>
#include <QDir>
#include <QFileSystemModel>
#include <QHash>
#include <QMainWindow>
#include <QPair>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QThreadPool>
#include <QTreeView>
#include <QVector>

#include <atomic>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>

class RemoteModel; // fwd
class RemoteOperationController;
class LocalTreeDiscovery;
class SyncCoordinator;
class SyncDialog;
struct SyncPreparationResult;
struct SyncSnapshotEntry;
namespace openscpui {
class FocusTraversalController;
class PaneController;
class PanelHeader;
class PanelWarning;
class PathNavigationBar;
class PlacesDialog;
class PlatformFilePicker;
struct PathActionResult;
class RemoteActionController;
class SavedSiteList;
class SessionController;
class StatusCell;
class TransferStrip;
class UpdateController;
class MacUpdater;
struct UpdateRelease;
} // namespace openscpui
struct LocalFsPair;
struct SiteEntry;  // fwd
class QModelIndex; // fwd for slot signatures
class QFileInfo;
class QToolBar;       // fwd
class QToolButton;    // fwd
class QMenu;          // fwd
class QEvent;         // fwd for eventFilter
class QCloseEvent;    // fwd for closeEvent
class QDialog;        // fwd
class QLabel;         // fwd
class QStackedWidget; // fwd
class QTimer;         // fwd
class QSplitter;      // fwd
class QPushButton;    // fwd
class QProgressDialog;
namespace openscp {
class RemoteClient;
struct SessionOptions;
} // namespace openscp

class MainWindow : public QMainWindow {
    Q_OBJECT
    public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow();
    Q_INVOKABLE void resetMainWindowLayoutToDefaults();

    protected:
    bool eventFilter(QObject *eventSource, QEvent *event) override;
    bool focusNextPrevChild(bool next) override;
    void showEvent(QShowEvent *e) override;
    void closeEvent(QCloseEvent *e) override;

    private slots:
    void chooseLeftDir();
    void chooseRightDir();
    void copyLeftToRight();         // F5
    void copyRightToLeft();         // remote -> left (no dialog)
    void moveRightToLeft();         // move selection from right panel to left
    void moveLeftToRight();         // F6
    void deleteFromLeft();          // Delete
    void goUpRight();               // Go up one level (right)
    void goUpLeft();                // Go up one level (left)
    void goHomeRight();             // Go to home/root (right)
    void goHomeLeft();              // Go to local home (left)
    void openRightRemoteTerminal(); // Open SSH terminal at current right path
    void refreshRightRemotePanel(); // Refresh current remote folder (right)
    void showHistoryMenu();         // Show recent routes/servers
    void showFavoritesDialog();     // Browse and manage saved paths

    void connectRemote();
    bool disconnectRemote(); // false when the user chooses to stay connected
    void completeDisconnectRemote(quint64 disconnectSeq, bool forced);
    void rightItemActivated(const QModelIndex &idx); // double click on remote
    void
    leftItemActivated(const QModelIndex &idx); // double click on local (left)
    void downloadRightToLeft();                // remote -> local
    void uploadViaDialog(); // local -> remote (dialog: files or folder)
    void newDirRight();
    void newFileRight();
    void renameRightSelected();
    void deleteRightSelected();
    void showRightContextMenu(const QPoint &pos);
    void changeRemotePermissions();
    void showLeftContextMenu(const QPoint &pos);
    void newDirLeft();
    void newFileLeft();
    void renameLeftSelected();

    // Application menu
    void showAboutDialog();
    void showSettingsDialog();
    void showSyncDialog();

    private:
    struct PendingSiteSaveRequest {
        QString siteName;
        QString initialLocalPath;
        QString initialRemotePath = QStringLiteral("/");
        bool saveCredentials = false;
        bool rememberLastPaths = false;
    };
    struct SavedSiteContext {
        QString siteId;
        QString siteName;
        QString initialLocalPath;
        QString initialRemotePath = QStringLiteral("/");
        bool rememberLastPaths = false;
    };

    // The only place that decides which panel actions are enabled. Whatever
    // changes a panel's mode, folder or selection calls it.
    void refreshActionStates();
    bool canGoUpRight() const;
    void initializePanels(const QString &leftFolder,
                          const QString &rightFolder);
    void createLeftPanelActions();
    void createRightPanelActions();
    void createPanelShortcuts();
    // With a view, `shortcut` runs it while the focus is there.
    QAction *createPanelAction(const QString &text, const char *icon,
                               void (MainWindow::*run)() = nullptr,
                               QTreeView *view = nullptr,
                               const QKeySequence &shortcut = {});
    QWidget *createScpTransferPanel();
    openscpui::SavedSiteList *createSavedSiteList();
    // Adds a panel made of these parts, from top to bottom.
    void addPanel(const QList<QWidget *> &parts);
    void createTransferStrip();
    void initializeMainToolbar();
    void initializeFileToolbar();
    // Follows the connection, the selection and the panel in use.
    void refreshToolbars();
    void initializeStatusBar();
    void initializeMenuBarActions();
    void initializePanelInteractions();
    void initializeRuntimeState();
    void initializeUpdates();
    bool canInstallUpdate() const;
    void showAvailableUpdate(const openscpui::UpdateRelease &release);
    openscpui::UpdateController *updates_ = nullptr;
    openscpui::MacUpdater *macUpdater_ = nullptr;
    void initializeSyncCoordinator();
    QProgressDialog *makeComparisonProgress(const QString &label);
    void onSyncPreparationReady(const SyncPreparationResult &prepared);
    void connectChecksumFlow(SyncDialog &dialog, const QString &localRoot,
                             const QString &remoteRoot,
                             QVector<SyncSnapshotEntry> &localSnapshot,
                             QVector<SyncSnapshotEntry> &remoteSnapshot);
    bool isScpTransferMode() const;
    // The right panel has them until there is a connection, unless the user
    // opened a folder of this computer in it.
    bool showsSavedSites() const;
    void showOpenPathDialog(bool rightPane);
    void applyPreferences();
    // Remote state (a single active session)
    RemoteOperationController *remoteOps_ = nullptr;
    SyncCoordinator *syncCoordinator_ = nullptr;
    openscpui::PaneController *paneController_ = nullptr;
    openscpui::RemoteActionController *remoteActionController_ = nullptr;
    openscpui::SessionController *sessionController_ = nullptr;
    bool rightIsRemote_ = false;
    openscpui::NavigationStore navigationStore_;

    void setLeftRoot(const QString &path);
    void setRightRoot(const QString &path); // local
    // Shows a folder of this computer in the right panel.
    void openRightFolder(const QString &path);
    void showRightLocalFolder(bool show);
    // Shows again the folder of each local panel, or the closest one above it
    // when it is gone, as after deleting the folder that the other one shows.
    void reloadLocalPanels();
    // Qt drops the folder of a panel from its model when a list of the folder
    // above that was read before this one existed arrives late, or when a
    // hidden folder changes. The panel then shows the whole disk.
    void reopenLostLocalFolders();
    void setRightRemoteRoot(const QString &path); // remote
    bool createLocalDirectory(const QDir &base, const QString &name);
    bool createLocalFile(const QDir &base, const QString &name);
    bool renameLocalSelectedEntry(const QFileInfo &selectedFileInfo);
    void warnMissingFolder(const QString &title, const QString &path);
    // Says that nothing could be created at `path`, or renamed to it, and why.
    void reportLocalNameFailure(const QString &text, const QString &path,
                                const QString &problem);
    void requestRemoteListing(const QString &path, bool refresh,
                              bool initialLoad = false);

    // Models
    QFileSystemModel *leftModel_ = nullptr;
    QFileSystemModel *rightLocalModel_ = nullptr;
    RemoteModel *rightRemoteModel_ = nullptr;

    // Views and path inputs
    QTreeView *leftView_ = nullptr;
    QTreeView *rightView_ = nullptr;
    QStackedWidget *rightContentStack_ = nullptr;
    openscpui::SavedSiteList *savedSites_ = nullptr;
    // Back from a folder of this computer to the saved sites.
    QToolButton *showSitesButton_ = nullptr;
    QWidget *scpTransferPanel_ = nullptr;
    QPushButton *scpQuickUploadBtn_ = nullptr;
    QPushButton *scpQuickDownloadBtn_ = nullptr;

    openscpui::PathNavigationBar *leftPath_ = nullptr;
    openscpui::PathNavigationBar *rightPath_ = nullptr;
    // Whose files each panel shows, over it, and what it holds, under it.
    openscpui::PanelHeader *leftHeader_ = nullptr;
    openscpui::PanelHeader *rightHeader_ = nullptr;
    // Why the connection of the right panel is not secure.
    openscpui::PanelWarning *securityWarning_ = nullptr;
    QLabel *leftFooter_ = nullptr;
    QLabel *rightFooter_ = nullptr;
    QSplitter *mainSplitter_ = nullptr;

    // Actions
    QAction *actChooseLeft_ = nullptr;
    QAction *actChooseRight_ = nullptr;
    QAction *actCopyF5_ = nullptr;    // left panel to right
    QAction *actMoveF6_ = nullptr;    // left panel to right
    QAction *actCopyRight_ = nullptr; // right panel to left
    QAction *actMoveRight_ = nullptr; // right panel to left
    QAction *actDelete_ = nullptr;
    QAction *actConnect_ = nullptr;
    QAction *actDisconnect_ = nullptr;
    // What is selected, between this computer and the server.
    QAction *actUpload_ = nullptr;
    QAction *actDownload_ = nullptr;
    QAction *actDownloadF7_ = nullptr;
    QAction *actUploadRight_ = nullptr;
    QAction *actRefreshRight_ = nullptr;
    QAction *actOpenTerminalRight_ = nullptr;
    QAction *actSearchLeft_ = nullptr;
    QAction *actSearchRight_ = nullptr;
    QAction *actFavoriteToggleLeft_ = nullptr;
    QAction *actFavoriteToggleRight_ = nullptr;
    QAction *actNewDirRight_ = nullptr;
    QAction *actNewFileRight_ = nullptr;
    QAction *actRenameRight_ = nullptr;
    QAction *actDeleteRight_ = nullptr;
    QAction *actNewDirLeft_ = nullptr;
    QAction *actNewFileLeft_ = nullptr;
    QAction *actRenameLeft_ = nullptr;

    // Sub-toolbar actions
    QAction *actUpLeft_ = nullptr;
    QAction *actHomeLeft_ = nullptr;
    QAction *actUpRight_ = nullptr;
    QAction *actHomeRight_ = nullptr;

    // Sub-toolbars
    QToolBar *mainToolbar_ = nullptr;
    // What can be done with the files of the panel in use, and which one it is.
    QToolBar *fileToolbar_ = nullptr;
    QLabel *fileToolbarPlace_ = nullptr;
    struct FileCommand {
        QAction *shown = nullptr;
        QAction *left = nullptr;
        QAction *right = nullptr;
    };
    QVector<FileCommand> fileCommands_;
    QToolBar *leftPaneBar_ = nullptr;
    QToolBar *rightPaneBar_ = nullptr;
    QMenu *rightContextMenu_ = nullptr;
    QMenu *leftContextMenu_ = nullptr;

    // Transfer queue
    class TransferManager *transferMgr_ = nullptr;
    class TransferQueueDialog *transferDlg_ = nullptr;
    openscpui::TransferStrip *transferStrip_ = nullptr;
    QAction *actShowQueue_ = nullptr;
    QAction *actShowHistory_ = nullptr;
    QAction *actShowFavorites_ = nullptr;
    QAction *actSync_ = nullptr;
    QAction *actSites_ = nullptr;        // site manager
    QAction *actPrefsToolbar_ = nullptr; // settings button

    // Top menu
    QMenu *appMenu_ = nullptr;  // OpenSCP
    QMenu *fileMenu_ = nullptr; // File
    QMenu *helpMenu_ = nullptr; // Help
    QAction *actAbout_ = nullptr;
    QAction *actPrefs_ = nullptr;
    QAction *actQuit_ = nullptr;

    // Downloads
    QString downloadDir_; // last local folder chosen for downloads
    QString uploadDir_;   // last local folder chosen for uploads
    std::unique_ptr<openscpui::PlatformFilePicker> uploadSourcePicker_;

    void showHostKeyPrompt(
        const openscpui::HostKeyPromptCoordinator::Prompt &prompt);
    void onTofuFinished(int dialogResult);
    bool consumeTofuDialogDecision(int result);
    void restoreFocusAfterDialog(const QPointer<QWidget> &previousFocus);
    bool
    confirmInsecureHostPolicyForSession(const openscp::SessionOptions &opt);
    void updateHostPolicyRiskBanner();
    void startConnectionSessionIndicators(const QString &connectionType);
    void resetConnectionSessionIndicators();
    void updateTransfersButton();
    void applyDefaultPanelColumns(QTreeView *view, bool remote);
    QAction *addPanelMenuButton(QToolBar *bar, QTreeView *view,
                                void (MainWindow::*showMenu)(const QPoint &));
    void setActivePanel(bool right);
    // As in "user@host", and the name of its saved site when it has one.
    QString connectedAccount() const;
    QString connectedServerName() const;
    void updateRightPanel();
    void refreshSavedSites();
    void updateFreeSpace();
    // Leaves in the status bar what was done last, and when.
    void reportAction(const openscpui::ActionReport &report);
    void followPanelModel(QAbstractItemModel *model);
    void schedulePanelSummary();
    QString panelSummary(const QTreeView &view) const;
    void showTransferQueue();
    void maybeShowTransferQueue();
    void openLocalPathWithPreference(const QString &localPath);
    void reportPathActionResult(const openscpui::PathActionResult &result);
    void openConnectDialogWithPreset(
        const std::optional<openscp::SessionOptions> &preset);
    void addRecentLocalPath(const QString &path);
    void addRecentRemotePath(const QString &path);
    void addRecentServer(const openscp::SessionOptions &opt);
    QString remoteNavigationScope() const;
    void toggleCurrentFavorite(bool rightPane);
    void reportFavorite(const QString &path, bool added);
    void refreshFavoriteToggleAction(QAction *action,
                                     const QString &currentPath, bool remote);
    void refreshFavoritesActions();
    // Shows the favorites or the history and opens what the user picks.
    // `needsConnection` says why a remote folder cannot open without one.
    void showPlaces(openscpui::PlacesDialog &dialog,
                    const QString &needsConnection);
    void applyTransferPreferences();
    void applyLocalFileDurabilityPreference();
    static QString
    defaultDownloadDirFromSettings(const class QSettings &settings);

    // Helpers for connecting and wiring up the remote UI
    bool startRemoteConnection(
        openscp::SessionOptions opt,
        std::optional<PendingSiteSaveRequest> saveRequest = std::nullopt);
    void connectToSavedSite(SiteEntry site);
    void startSavedSiteConnect(const SiteEntry &site);
    void persistActiveSitePaths();
    bool validateConnectionStart(const openscp::SessionOptions &opt);
    void initializeConnectionUiState(
        const std::shared_ptr<std::atomic<bool>> &cancelFlag);
    void configureConnectionCallbacks(openscp::SessionOptions &opt);
    void launchConnectionWorker(
        openscp::SessionOptions opt, const openscp::SessionOptions &uiOpt,
        std::optional<PendingSiteSaveRequest> saveRequest,
        const std::shared_ptr<std::atomic<bool>> &cancelFlag);
    void finalizeConnection(bool connectionOk, const QString &errorText,
                            openscp::RemoteClient *controlClient,
                            const openscp::ProtocolCapabilities &capabilities,
                            const openscp::SessionOptions &uiOpt,
                            std::optional<PendingSiteSaveRequest> saveRequest,
                            bool canceledByUser);
    quint64 beginDisconnectFlow();
    void applyDisconnectLocalUiState();
    bool runDisconnectTransferCleanupAsync(quint64 disconnectSeq);
    void scheduleDisconnectWatchdog(quint64 disconnectSeq);
    void applyRemoteConnectedUI(const openscp::SessionOptions &opt);
    void maybePersistQuickConnectSite(const openscp::SessionOptions &opt,
                                      const PendingSiteSaveRequest &req,
                                      bool connectionEstablished);
    // The entries at those rows. Read them before asking anything: the folder
    // can change while a question is open, and its rows are then others.
    static QVector<QFileInfo> localEntries(const QFileSystemModel *model,
                                           const QModelIndexList &rows);
    void runLocalFsSelection(const QVector<QFileInfo> &sources,
                             const QDir &destination, bool deleteSource);
    // One operation on local entries. `step` runs on the local pool with the
    // index of each path, and the rest on the UI thread.
    struct LocalFsJob {
        openscpui::EntryOperation operation = openscpui::EntryOperation::Copy;
        QString title;
        QString label;
        QStringList paths;
        // How many others were left out before it started.
        int skipped = 0;
        std::function<bool(qsizetype index, QString &error,
                           const std::function<bool()> &shouldCancel)>
            step;
        std::function<void(bool allSucceeded, bool canceled)> onFinished;
    };
    // Shows its progress, which can cancel it, and then its result; closing
    // the window waits for it.
    void runLocalFsJob(const LocalFsJob &job);
    // Asks, naming what would go, and moves the entries of one local folder to
    // the Trash or deletes them, as Settings say. What the Trash does not take
    // is only deleted after a second question.
    void runLocalDelete(const QVector<QFileInfo> &entries);
    // Asks `question` and deletes the entries at `paths` for good.
    void deleteLocalEntries(const QStringList &paths, const QString &question);
    // `onFinished` runs on the UI thread once the job ends, told whether
    // every pair succeeded.
    void
    runLocalFsOperation(const QVector<LocalFsPair> &pairs, bool deleteSource,
                        int skippedCount = 0,
                        std::function<void(bool allSucceeded)> onFinished = {});
    struct RemoteDownloadSeed {
        QString remotePath;
        QString localPath;
        bool isDir = false;
    };
    void runRemoteDownloadPrescan(const QVector<RemoteDownloadSeed> &seeds,
                                  int initialSkipped, bool moveSources = false);
    // Downloads those rows of the remote panel, leaving out the names that
    // this computer cannot store. Without a destination, it asks for one once
    // it has read the rows: see localEntries().
    void downloadRemoteRows(const QModelIndexList &rows,
                            std::optional<QDir> destination,
                            bool moveSources = false);
    std::optional<QDir> chooseDownloadFolder();
    void startLocalUploadDiscovery(
        const QVector<QPair<QString, QString>> &localRemoteRoots,
        bool moveSources);
    void cancelLocalUploadDiscoveries();
    void searchPanel(bool right);
    void rebuildContextMenu(QMenu *menu,
                            const QVector<QAction *> &entries) const;
    void refreshLeftPathNavigation();
    void refreshRightPathNavigation();
    void restoreMainWindowUiState();
    void saveMainWindowUiState() const;
    void saveRightHeaderState() const;
    void restoreRightHeaderState(bool remoteMode);
    // Acts on the start and the end of the work of the queue.
    void followTransferActivity();
    void handleTransferUiUpdate(const QVector<quint64> &upsertIds,
                                const QVector<quint64> &removedIds);
    QString preferredLocalHomePath() const;
    // Where a local panel was when the window closed, if Settings asks to start
    // there.
    QString savedLocalFolder(const char *key) const;
    // `path`, or the closest folder above it that exists.
    QString closestLocalFolder(QString path) const;

    // Whether the protocol can change the server's files. The permissions of
    // a path are left to each operation: probing them with a temporary folder
    // would change the server.
    bool remoteTakesChanges() const;

    bool firstShow_ = true;
    bool restoredWindowGeometry_ = false;
    bool restoredSplitterState_ = false;
    openscpui::HostKeyPromptCoordinator hostKeyPromptCoordinator_;
    openscpui::SessionHealthMonitor sessionHealthMonitor_;
    openscpui::ConnectionStatusCoordinator connectionStatusCoordinator_;
    openscpui::TransferUiController transferUiController_;
    openscpui::FocusTraversalController *focusTraversalController_ = nullptr;

    // User preferences
    bool prefShowHidden_ = false;
    bool prefSingleClick_ = false;
    QString prefOpenBehaviorMode_ = QStringLiteral("ask"); // ask|reveal|open
    bool prefDeleteToTrash_ = true;
    bool prefShowQueueOnEnqueue_ = false;
    TransferConflictPolicy prefExistingFilePolicy_ =
        TransferConflictPolicy::Ask;
    bool prefSkipSystemFiles_ = false;
    bool prefKeepAwake_ = false;
    bool prefAlertWhenFinished_ = false;
    int prefGlobalSpeedKBps_ = 0;
    int prefNoHostVerificationTtlMin_ = 15;
    QMetaObject::Connection leftClickConn_;
    QMetaObject::Connection rightClickConn_;

    // Reentrancy guards and dialog pointers
    bool transferCleanupInProgress_ = false;
    qint64 transferCleanupStartedAtMs_ = 0;
    std::future<void> transferCleanupFuture_;
    QPointer<class QMessageBox> tofuBox_;
    QPointer<class QWidget> siteManager_;
    bool pendingCloseAfterDisconnect_ = false;
    bool sessionNoHostVerification_ = false;
    QString activeSecurityWarning_;
    // The server of the session that ends, and whether it was lost.
    QString disconnectingFrom_;
    bool connectionWasLost_ = false;
    // The status bar.
    openscpui::StatusCell *lastActionCell_ = nullptr;
    openscpui::StatusCell *protocolCell_ = nullptr;
    openscpui::StatusCell *connectionTimeCell_ = nullptr;
    // The panel used last, which has the color of its side.
    bool rightPanelActive_ = false;
    bool rightShowsLocalFolder_ = false;
    bool panelSummaryScheduled_ = false;
    bool askingFreeSpace_ = false;
    // The unfinished transfers, which the Transfers button counts, with the
    // batch of each one.
    QHash<quint64, quint64> activeTransferIds_;
    // Connection progress dialog (non-modal), to avoid blocking TOFU
    QPointer<class QProgressDialog> connectProgress_;
    bool connectProgressDimmed_ = false;
    std::atomic<int> localFsJobsInFlight_{0};
    // Local operations stop at their next entry once this is set, as
    // closing the window asks.
    std::shared_ptr<std::atomic_bool> localFsCanceled_ =
        std::make_shared<std::atomic_bool>(false);
    // Their own threads, so long copies never hold the global pool the
    // connection and the disconnect cleanup run on.
    QThreadPool localFsPool_;
    std::optional<SavedSiteContext> pendingSavedSiteContext_;
    std::optional<SavedSiteContext> activeSavedSiteContext_;
    QPointer<class QProgressDialog> remoteScanProgress_;
    QPointer<class QProgressDialog> syncProgress_;
    QSet<LocalTreeDiscovery *> activeLocalUploadDiscoveries_;
    std::shared_ptr<std::atomic<bool>> remoteScanCancelRequested_;
    std::atomic<bool> remoteScanInProgress_{false};
    // A scan held because too many of its tasks waited goes on once fewer than
    // these do.
    static constexpr int kScanResumesBelow = 1000;
    QTimer *uploadRefreshTimer_ = nullptr;
    QTimer *transferActivityTimer_ = nullptr;
    // Uploads that finished in the visible remote folder since its last
    // update, and whether one of them added a folder, which takes a listing.
    QSet<QString> uploadedRemoteRows_;
    bool uploadRefreshNeedsListing_ = false;
    QSet<quint64> uploadStatJobs_;
    quint64 activeRemoteListJob_ = 0;
    // A refresh asked for while its folder was being listed, to run after it.
    bool remoteRefreshPending_ = false;
    // The remote view had the keyboard focus when a listing disabled it.
    bool remoteViewHadFocus_ = false;
    QString requestedRemotePath_;
    // Shown with no timeout once a folder takes a while to list; a successful
    // listing removes it unless another message has replaced it.
    QString remoteListingMessage_;
    bool activeRemoteListIsRefresh_ = false;
    bool activeRemoteListIsInitial_ = false;
    bool initialRemoteFallbackAttempted_ = false;
};
