// How the main window is laid out: the bar over its files, its two panels, with
// what each one has around them, and the status bar.
#include "app/MainWindow.hpp"
#include "logic/common/MainWindowSharedUtils.hpp"
#include "logic/common/RowSelection.hpp"
#include "logic/common/TimeUtils.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/connections/SessionController.hpp"
#include "logic/navigation/NavigationStore.hpp"
#include "logic/persistence/SavedSitesPersistence.hpp"
#include "logic/remote/RemoteModel.hpp"
#include "widgets/common/AppStyle.hpp"
#include "widgets/common/Appearance.hpp"
#include "widgets/common/HeaderColumnMenu.hpp"
#include "widgets/common/PaletteIcon.hpp"
#include "widgets/common/StatusCell.hpp"
#include "widgets/common/ToolbarKeyboardNavigation.hpp"
#include "widgets/files/DragAwareTreeView.hpp"
#include "widgets/files/FileIcons.hpp"
#include "widgets/files/PanelHeader.hpp"
#include "widgets/navigation/PathNavigationBar.hpp"
#include "widgets/navigation/SavedSiteList.hpp"
#include "widgets/transfers/TransferStrip.hpp"

#include <QApplication>
#include <QCursor>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStorageInfo>
#include <QThreadPool>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <utility>

namespace {

// The local files, with the sizes, icons and titles of the remote panel, and
// no size for a folder.
class LocalFileModel final : public QFileSystemModel {
    public:
    explicit LocalFileModel(QObject *parent) : QFileSystemModel(parent) {
        // The model does not own it, and its threads use it until the end.
        static openscpui::LocalFileIcons icons;
        setIconProvider(&icons);
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (index.column() == 1 && role == Qt::DisplayRole) {
            if (isDir(index))
                return {};
            return formatByteSize(static_cast<quint64>(size(index)));
        }
        // Qt's own asks the system how to write each date, slow on macOS.
        if (index.column() == 3 &&
            (role == Qt::DisplayRole || role == openscpui::kShortDateRole)) {
            const QDateTime modified = lastModified(index);
            if (!modified.isValid())
                return QString();
            return role == Qt::DisplayRole
                       ? openscpui::localShortTime(modified)
                       : openscpui::localShortDate(modified);
        }
        return QFileSystemModel::data(index, role);
    }

    QVariant headerData(int section, Qt::Orientation orientation,
                        int role) const override {
        // Qt's own titles are at the top, the first one after an empty icon.
        if (role == Qt::DecorationRole)
            return {};
        if (role == Qt::TextAlignmentRole)
            return static_cast<int>(
                (section == 1 ? Qt::AlignTrailing : Qt::AlignLeading) |
                Qt::AlignVCenter);
        if (section == 3 && role == Qt::DisplayRole)
            return RemoteModel::tr("Modified");
        return QFileSystemModel::headerData(section, orientation, role);
    }
};

QFileSystemModel *createLocalModel(QObject *parent) {
    auto *model = new LocalFileModel(parent);
    model->setFilter(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::AllDirs);
    // On Windows a shortcut would otherwise show the name of the entry it
    // leads to, and one to a folder would be dragged as that folder.
    model->setResolveSymlinks(false);
    return model;
}

DragAwareTreeView *createPanelView(QFileSystemModel *model,
                                   const QString &folder,
                                   MainWindow *dropHandler) {
    auto *view = new DragAwareTreeView(dropHandler);
    view->setModel(model);
    view->setExpandsOnDoubleClick(false);
    // A folder opens in place of the listing, as a remote one must, rather
    // than unfolding under it.
    view->setRootIsDecorated(false);
    view->setItemsExpandable(false);
    view->setRootIndex(model->setRootPath(folder));
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setAllColumnsShowFocus(true);
    // Every row is one line. Otherwise each listing makes the view measure
    // all of its rows, which stalls big folders where it scrolls by pixel, as
    // on macOS.
    view->setUniformRowHeights(true);
    view->setSortingEnabled(true);
    view->sortByColumn(0, Qt::AscendingOrder);
    openscpui::enableHeaderColumnMenu(view->header());
    openscpui::keepSelectionWhenSorted(*view, *model);

    view->setProperty(openscpui::kPanelListProperty, true);
    view->setFrameShape(QFrame::NoFrame);
    view->setAlternatingRowColors(true);
    view->setIconSize(QSize(16, 16));
    view->header()->setHighlightSections(false);

    view->setDragEnabled(true);
    view->setAcceptDrops(true);
    view->setDragDropMode(QAbstractItemView::DragDrop);
    view->setDefaultDropAction(Qt::CopyAction);
    view->viewport()->setAcceptDrops(true);
    view->viewport()->installEventFilter(dropHandler);
    return view;
}

QToolBar *createPanelToolbar(const QString &title, QWidget *parent) {
    auto *bar = new QToolBar(title, parent);
    bar->setIconSize(QSize(16, 16));
    bar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    bar->setMinimumHeight(36);
    return bar;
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

QIcon statusIcon(const char *name) {
    return openscpui::paletteIcon(QStringLiteral(":/assets/icons/status-%1.svg")
                                      .arg(QLatin1String(name)));
}

QIcon resultIcon(openscpui::ActionResult result) {
    switch (result) {
    case openscpui::ActionResult::Failed:
        return statusIcon("error");
    case openscpui::ActionResult::Warning:
        return statusIcon("warning");
    case openscpui::ActionResult::Canceled:
        return statusIcon("canceled");
    case openscpui::ActionResult::Done:
        break;
    }
    return statusIcon("completed");
}

} // namespace

void MainWindow::initializePanels(const QString &leftFolder,
                                  const QString &rightFolder) {
    leftModel_ = createLocalModel(this);
    rightLocalModel_ = createLocalModel(this);
    leftView_ = createPanelView(leftModel_, leftFolder, this);
    rightView_ = createPanelView(rightLocalModel_, rightFolder, this);
    leftView_->setObjectName(QStringLiteral("leftFileView"));
    rightView_->setObjectName(QStringLiteral("rightFileView"));
    leftView_->setAccessibleName(tr("Local panel - left"));
    rightView_->setAccessibleName(tr("Local panel - right"));
    applyDefaultPanelColumns(leftView_, false);
    applyDefaultPanelColumns(rightView_, false);

    // Each path among the buttons that act on it. It allows direct navigation
    // through its folders; manual entry lives in a dedicated dialog.
    leftPaneBar_ = createPanelToolbar(QStringLiteral("LeftBar"), this);
    rightPaneBar_ = createPanelToolbar(QStringLiteral("RightBar"), this);
    leftPaneBar_->setObjectName(QStringLiteral("leftPaneToolbar"));
    rightPaneBar_->setObjectName(QStringLiteral("rightPaneToolbar"));
    leftPath_ = new openscpui::PathNavigationBar(openscpui::PathFlavor::Local,
                                                 leftFolder, leftPaneBar_);
    rightPath_ = new openscpui::PathNavigationBar(openscpui::PathFlavor::Local,
                                                  rightFolder, rightPaneBar_);
    leftPath_->setObjectName(QStringLiteral("leftPathNavigationBar"));
    rightPath_->setObjectName(QStringLiteral("rightPathNavigationBar"));
    createLeftPanelActions();
    createRightPanelActions();
    createPanelShortcuts();

    // - index 0: standard file tree view (local/SFTP)
    // - index 1: SCP transfer-only panel (no remote listing)
    // - index 2: the saved sites
    rightContentStack_ = new QStackedWidget(this);
    rightContentStack_->addWidget(rightView_);
    rightContentStack_->addWidget(createScpTransferPanel());
    rightContentStack_->addWidget(createSavedSiteList());

    mainSplitter_ = new QSplitter(this);
    mainSplitter_->setHandleWidth(1);
    leftHeader_ = new openscpui::PanelHeader(this);
    rightHeader_ = new openscpui::PanelHeader(this);
    leftFooter_ = openscpui::createPanelFooter(this);
    rightFooter_ = openscpui::createPanelFooter(this);
    leftHeader_->setObjectName(QStringLiteral("leftPanelHeader"));
    rightHeader_->setObjectName(QStringLiteral("rightPanelHeader"));
    leftFooter_->setObjectName(QStringLiteral("leftPanelSummary"));
    rightFooter_->setObjectName(QStringLiteral("rightPanelSummary"));
    showSitesButton_ = rightHeader_->addButton(tr("Connect to a server"));
    showSitesButton_->setObjectName(QStringLiteral("showSavedSitesButton"));
    connect(showSitesButton_, &QToolButton::clicked, this,
            [this] { showRightLocalFolder(false); });
    securityWarning_ = new openscpui::PanelWarning(this);
    securityWarning_->setObjectName(QStringLiteral("securityWarning"));
    addPanel({leftHeader_, leftPaneBar_, leftView_, leftFooter_});
    addPanel({rightHeader_, securityWarning_, rightPaneBar_, rightContentStack_,
              rightFooter_});
    auto *body = new QWidget(this);
    auto *column = new QVBoxLayout(body);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    column->addWidget(mainSplitter_, 1);
    setCentralWidget(body);
    // Only out of the window's own bars does a toolbar have a menu for the
    // buttons that do not fit, which the keyboard has to reach as well.
    openscpui::configureToolbarKeyboardNavigation(leftPaneBar_);
    openscpui::configureToolbarKeyboardNavigation(rightPaneBar_);

    leftHeader_->setPlace(false, tr("This computer"));
    leftHeader_->setActive(true);
    updateRightPanel();
    updateFreeSpace();
    // Other programs also take up and free the disk.
    connect(qApp, &QApplication::applicationStateChanged, this,
            [this](Qt::ApplicationState state) {
                if (state == Qt::ApplicationActive)
                    updateFreeSpace();
            });
    followPanelModel(leftModel_);
    followPanelModel(rightLocalModel_);
    connect(qApp, &QApplication::focusChanged, this,
            [this](QWidget *, QWidget *now) {
                if (mainSplitter_->widget(0)->isAncestorOf(now))
                    setActivePanel(false);
                else if (!showsSavedSites() &&
                         mainSplitter_->widget(1)->isAncestorOf(now))
                    setActivePanel(true);
            });
}

void MainWindow::addPanel(const QList<QWidget *> &parts) {
    auto *panel = new QWidget(mainSplitter_);
    auto *column = new QVBoxLayout(panel);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    for (QWidget *part : parts)
        column->addWidget(part);
    mainSplitter_->addWidget(panel);
}

QWidget *MainWindow::createScpTransferPanel() {
    scpTransferPanel_ = new QWidget(this);
    auto *scpLay = new QVBoxLayout(scpTransferPanel_);
    scpLay->setContentsMargins(12, 12, 12, 12);
    scpLay->setSpacing(8);
    auto *hint =
        new QLabel(tr("With this protocol the server does not show its "
                      "files.\nUploads go to the folder written above.\nTo "
                      "download a file you have to write its path."),
                   scpTransferPanel_);
    hint->setWordWrap(true);
    scpQuickUploadBtn_ =
        new QPushButton(tr("Upload files…"), scpTransferPanel_);
    scpQuickDownloadBtn_ =
        new QPushButton(tr("Download a file…"), scpTransferPanel_);
    scpQuickUploadBtn_->setObjectName(QStringLiteral("scpQuickUploadButton"));
    scpQuickDownloadBtn_->setObjectName(
        QStringLiteral("scpQuickDownloadButton"));
    scpLay->addWidget(hint);
    scpLay->addWidget(scpQuickUploadBtn_);
    scpLay->addWidget(scpQuickDownloadBtn_);
    scpLay->addStretch(1);
    connect(scpQuickUploadBtn_, &QPushButton::clicked, this,
            &MainWindow::uploadViaDialog);
    connect(scpQuickDownloadBtn_, &QPushButton::clicked, this,
            &MainWindow::downloadRightToLeft);
    return scpTransferPanel_;
}

// The commands that both panels have, for the files of the one in use.
void MainWindow::initializeFileToolbar() {
    addToolBarBreak();
    fileToolbar_ = addToolBar("Files");
    fileToolbar_->setObjectName(QStringLiteral("fileToolbar"));
    fileToolbar_->setMovable(false);
    fileToolbar_->setIconSize(QSize(16, 16));
    fileToolbar_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);

    fileToolbarPlace_ = new QLabel(fileToolbar_);
    fileToolbarPlace_->setObjectName(QStringLiteral("fileToolbarPlace"));
    fileToolbarPlace_->setFont(openscpui::smallFont());
    // In line with what the panels have at their edge.
    fileToolbarPlace_->setContentsMargins(
        openscpui::kEdge - fileToolbar_->layout()->contentsMargins().left(), 0,
        4, 0);
    // With room for the longest, the buttons stay put from panel to panel.
    for (const QString &place :
         {tr("On this computer"), tr("On the server"), tr("In the left panel"),
          tr("In the right panel")}) {
        fileToolbarPlace_->setText(place);
        fileToolbarPlace_->setMinimumWidth(
            qMax(fileToolbarPlace_->minimumWidth(),
                 fileToolbarPlace_->sizeHint().width()));
    }
    fileToolbar_->addWidget(fileToolbarPlace_);
    fileToolbar_->addSeparator();

    const auto add = [this](QAction *left, QAction *right) {
        const QString key = left->shortcut().toString(QKeySequence::NativeText);
        QAction *shown = fileToolbar_->addAction(
            left->icon(), left->text() + QLatin1Char('\t') + key, this,
            [this, left, right] {
                (rightPanelActive_ ? right : left)->trigger();
            });
        shown->setToolTip(QStringLiteral("%1 (%2)").arg(left->text(), key));
        fileToolbar_->widgetForAction(shown)->setAccessibleName(left->text());
        fileCommands_.append({shown, left, right});
    };
    add(actNewDirLeft_, actNewDirRight_);
    add(actNewFileLeft_, actNewFileRight_);
    add(actRenameLeft_, actRenameRight_);
    fileToolbar_->addSeparator();
    add(actDelete_, actDeleteRight_);
    openscpui::configureToolbarKeyboardNavigation(fileToolbar_);
}

void MainWindow::refreshToolbars() {
    actConnect_->setVisible(!rightIsRemote_);
    actDisconnect_->setVisible(rightIsRemote_);
    // A button that cannot be used says what it waits for.
    const auto explain = [this](QAction *action, const QString &use,
                                const QString &missing) {
        action->setToolTip(!rightIsRemote_ ? tr("Connect to a server first")
                           : action->isEnabled() ? use
                                                 : missing);
    };
    explain(actUpload_, tr("Upload the selection to the server (F5)"),
            tr("Select on the left what you want to upload"));
    explain(actDownload_,
            isScpTransferMode() ? tr("Download a file by its path")
                                : tr("Download the selection (F5)"),
            tr("Select on the right what you want to download"));
    explain(actSync_, tr("Compare and synchronize the current folders"),
            tr("This protocol cannot synchronize folders"));

    QString place = tr("On this computer");
    if (rightIsRemote_ && rightPanelActive_)
        place = tr("On the server");
    else if (rightShowsLocalFolder_ && !rightIsRemote_)
        place = rightPanelActive_ ? tr("In the right panel")
                                  : tr("In the left panel");
    fileToolbarPlace_->setText(place);
    for (const FileCommand &command : std::as_const(fileCommands_)) {
        command.shown->setEnabled(
            (rightPanelActive_ ? command.right : command.left)->isEnabled());
        fileToolbar_->widgetForAction(command.shown)
            ->setAccessibleDescription(place);
    }
}

openscpui::SavedSiteList *MainWindow::createSavedSiteList() {
    using openscpui::SavedSiteList;
    savedSites_ = new SavedSiteList(this);
    connect(savedSites_, &SavedSiteList::siteChosen, this,
            &MainWindow::connectToSavedSite);
    connect(savedSites_, &SavedSiteList::otherServerRequested, this,
            &MainWindow::connectRemote);
    connect(savedSites_, &SavedSiteList::manageRequested, this,
            [this] { actSites_->trigger(); });
    connect(savedSites_, &SavedSiteList::localFolderRequested, this,
            [this] { showRightLocalFolder(true); });
    return savedSites_;
}

QAction *MainWindow::createPanelAction(const QString &text, const char *icon,
                                       void (MainWindow::*run)(),
                                       QTreeView *view,
                                       const QKeySequence &shortcut) {
    auto *action = new QAction(
        openscpui::paletteIcon(
            QStringLiteral(":/assets/icons/%1.svg").arg(QLatin1String(icon))),
        text, this);
    // iconText() leaves out the "&" that marks a menu's access key.
    action->setToolTip(action->iconText());
    if (run)
        connect(action, &QAction::triggered, this, run);
    if (view) {
        action->setShortcut(shortcut);
        action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        view->addAction(action);
    }
    return action;
}

void MainWindow::createLeftPanelActions() {
    connect(leftPath_, &openscpui::PathNavigationBar::pathRequested, this,
            &MainWindow::setLeftRoot);
    connect(leftPath_, &openscpui::PathNavigationBar::openDialogRequested, this,
            [this] { showOpenPathDialog(false); });
    // A star at the end of the path field, as in a browser; for the
    // keyboard, the panel's menu has it too.
    actFavoriteToggleLeft_ = createPanelAction(
        tr("Add this folder to favorites"), "action-favorite-inactive");
    connect(actFavoriteToggleLeft_, &QAction::triggered, this,
            [this] { toggleCurrentFavorite(false); });
    actFavoriteToggleLeft_->setObjectName(
        QStringLiteral("leftFavoriteToggleAction"));
    leftPath_->addTrailingAction(actFavoriteToggleLeft_);

    actUpLeft_ =
        createPanelAction(tr("Up"), "action-go-up", &MainWindow::goUpLeft);
    actHomeLeft_ = createPanelAction(tr("Home"), "action-go-home",
                                     &MainWindow::goHomeLeft);
    actSearchLeft_ = createPanelAction(tr("Find files"), "action-search-item");
    connect(actSearchLeft_, &QAction::triggered, this,
            [this] { searchPanel(false); });
    QAction *refresh = createPanelAction(tr("Refresh"), "action-refresh",
                                         &MainWindow::refreshLeftPanel);
    leftPaneBar_->addActions({actUpLeft_, actHomeLeft_});
    leftPaneBar_->addWidget(leftPath_);
    leftPaneBar_->addActions({actSearchLeft_, refresh});
    addPanelMenuButton(leftPaneBar_, leftView_,
                       &MainWindow::showLeftContextMenu)
        ->setObjectName(QStringLiteral("leftPanelMenuAction"));

    actChooseLeft_ =
        createPanelAction(tr("Open &left folder"), "action-open-folder",
                          &MainWindow::chooseLeftDir);
    // File operations are in the panel's menu, which "More actions" opens.
    actCopyF5_ =
        createPanelAction(tr("Copy to right panel"), "action-copy",
                          &MainWindow::copyLeftToRight, leftView_, Qt::Key_F5);
    actMoveF6_ =
        createPanelAction(tr("Move to right panel"), "action-move-to-right",
                          &MainWindow::moveLeftToRight, leftView_, Qt::Key_F6);
    actDelete_ = createPanelAction(tr("Delete"), "action-delete",
                                   &MainWindow::deleteFromLeft, leftView_,
                                   Qt::Key_Delete);
    actNewDirLeft_ =
        createPanelAction(tr("New folder"), "action-new-folder",
                          &MainWindow::newDirLeft, leftView_, Qt::Key_F9);
    actNewFileLeft_ =
        createPanelAction(tr("New file"), "action-new-file",
                          &MainWindow::newFileLeft, leftView_, Qt::Key_F10);
    actRenameLeft_ = createPanelAction(tr("Rename"), "action-rename",
                                       &MainWindow::renameLeftSelected,
                                       leftView_, Qt::Key_F2);
}

void MainWindow::createRightPanelActions() {
    connect(rightPath_, &openscpui::PathNavigationBar::pathRequested, this,
            [this](const QString &path) {
                if (rightIsRemote_)
                    setRightRemoteRoot(path);
                else
                    openRightFolder(path);
            });
    connect(rightPath_, &openscpui::PathNavigationBar::openDialogRequested,
            this, [this] { showOpenPathDialog(true); });
    actFavoriteToggleRight_ = createPanelAction(
        tr("Add this folder to favorites"), "action-favorite-inactive");
    connect(actFavoriteToggleRight_, &QAction::triggered, this,
            [this] { toggleCurrentFavorite(true); });
    actFavoriteToggleRight_->setObjectName(
        QStringLiteral("rightFavoriteToggleAction"));
    rightPath_->addTrailingAction(actFavoriteToggleRight_);

    actUpRight_ =
        createPanelAction(tr("Up"), "action-go-up", &MainWindow::goUpRight);
    actHomeRight_ = createPanelAction(tr("Home"), "action-go-home",
                                      &MainWindow::goHomeRight);
    actSearchRight_ = createPanelAction(tr("Find files"), "action-search-item");
    connect(actSearchRight_, &QAction::triggered, this,
            [this] { searchPanel(true); });
    actRefreshRight_ = createPanelAction(tr("Refresh"), "action-refresh",
                                         &MainWindow::refreshRightPanel);
    rightPaneBar_->addActions({actUpRight_, actHomeRight_});
    rightPaneBar_->addWidget(rightPath_);
    rightPaneBar_->addActions({actSearchRight_, actRefreshRight_});
    addPanelMenuButton(rightPaneBar_, rightView_,
                       &MainWindow::showRightContextMenu)
        ->setObjectName(QStringLiteral("rightPanelMenuAction"));

    actChooseRight_ =
        createPanelAction(tr("Open &right folder"), "action-open-folder",
                          &MainWindow::chooseRightDir);
    actDownloadF7_ = createPanelAction(tr("Download"), "action-download",
                                       &MainWindow::downloadRightToLeft);
    // Remote only, as is F7 below.
    actUploadRight_ =
        createPanelAction(tr("Upload…"), "action-upload",
                          &MainWindow::uploadViaDialog, rightView_, Qt::Key_F8);
    actOpenTerminalRight_ =
        createPanelAction(tr("Open in terminal"), "action-open-terminal",
                          &MainWindow::openRightRemoteTerminal);
    // F5 and F6 copy and move the right panel's selection to the left.
    actCopyRight_ =
        createPanelAction(tr("Copy to left panel"), "action-copy",
                          &MainWindow::copyRightToLeft, rightView_, Qt::Key_F5);
    actMoveRight_ =
        createPanelAction(tr("Move to left panel"), "action-move-to-left",
                          &MainWindow::moveRightToLeft, rightView_, Qt::Key_F6);
    actDeleteRight_ = createPanelAction(tr("Delete"), "action-delete",
                                        &MainWindow::deleteRightSelected,
                                        rightView_, Qt::Key_Delete);
    actNewDirRight_ =
        createPanelAction(tr("New folder"), "action-new-folder",
                          &MainWindow::newDirRight, rightView_, Qt::Key_F9);
    actNewFileRight_ =
        createPanelAction(tr("New file"), "action-new-file",
                          &MainWindow::newFileRight, rightView_, Qt::Key_F10);
    actRenameRight_ = createPanelAction(tr("Rename"), "action-rename",
                                        &MainWindow::renameRightSelected,
                                        rightView_, Qt::Key_F2);

    auto *scF7 = new QShortcut(QKeySequence(Qt::Key_F7), rightView_);
    scF7->setContext(Qt::WidgetWithChildrenShortcut);
    connect(scF7, &QShortcut::activated, this, [this] {
        if (!rightIsRemote_)
            return;
        if (openscpui::selectedRows(*rightView_).isEmpty()) {
            statusBar()->showMessage(
                tr("Select on the right what you want to download"), 2000);
            return;
        }
        downloadRightToLeft();
    });
}

// Those that act on the panel in use, wherever the focus is.
void MainWindow::createPanelShortcuts() {
    const auto add = [this](const auto &keys, auto run) {
        auto *shortcut = new QShortcut(keys, this);
        shortcut->setContext(Qt::WindowShortcut);
        connect(shortcut, &QShortcut::activated, this, run);
    };
    add(QKeySequence::Find, [this] { searchPanel(rightPanelActive_); });
    const auto openPath = [this] {
        (rightPanelActive_ ? rightPath_ : leftPath_)->requestOpenDialog();
    };
    add(QKeySequence::Open, openPath);
    add(QKeySequence(QStringLiteral("Ctrl+L")), openPath);
#ifdef Q_OS_MACOS
    add(QKeySequence(QStringLiteral("Meta+L")), openPath);
#endif
}

// The panel's context menu, from the button at the far end of its bar.
QAction *
MainWindow::addPanelMenuButton(QToolBar *bar, QTreeView *view,
                               void (MainWindow::*showMenu)(const QPoint &)) {
    QAction *action = createPanelAction(tr("More actions"), "action-more");
    bar->addAction(action);
    connect(action, &QAction::triggered, this,
            [this, bar, action, view, showMenu] {
                // Under the button, or at the pointer when the button is in
                // the toolbar's overflow.
                QWidget *button = bar->widgetForAction(action);
                const QPoint below =
                    button && button->isVisible()
                        ? button->mapToGlobal(QPoint(0, button->height()))
                        : QCursor::pos();
                (this->*showMenu)(view->viewport()->mapFromGlobal(below));
            });
    return action;
}

void MainWindow::setActivePanel(bool right) {
    if (rightPanelActive_ == right)
        return;
    rightPanelActive_ = right;
    leftHeader_->setActive(!right);
    rightHeader_->setActive(right);
    refreshToolbars();
}

QString MainWindow::connectedAccount() const {
    const auto &options = sessionController_->options();
    return options ? openscpui::NavigationStore::describeAccount(
                         QString::fromStdString(options->username).trimmed(),
                         QString::fromStdString(options->host).trimmed(),
                         options->port, options->protocol)
                   : QString();
}

QString MainWindow::connectedServerName() const {
    const QString site = activeSavedSiteContext_
                             ? activeSavedSiteContext_->siteName.trimmed()
                             : QString();
    return site.isEmpty() ? connectedAccount() : site;
}

bool MainWindow::showsSavedSites() const {
    return !rightIsRemote_ && !rightShowsLocalFolder_;
}

// Shows in the right panel what its state asks for.
void MainWindow::updateRightPanel() {
    const bool sites = showsSavedSites();
    QWidget *content = rightView_;
    if (sites)
        content = savedSites_;
    else if (isScpTransferMode())
        content = scpTransferPanel_;
    rightContentStack_->setCurrentWidget(content);
    rightPaneBar_->setVisible(!sites);
    rightFooter_->setVisible(!sites);
    showSitesButton_->setVisible(!rightIsRemote_ && !sites);
    if (sites) {
        // The commands act on files, so on the panel that has them.
        setActivePanel(false);
        refreshSavedSites();
        rightHeader_->setPlace(true, tr("Saved sites"));
    } else if (rightIsRemote_) {
        const QString name = connectedServerName();
        const QString account = connectedAccount();
        rightHeader_->setPlace(true, name,
                               name == account ? QString() : account);
    } else {
        rightHeader_->setPlace(false, tr("This computer"));
    }
}

void MainWindow::showRightLocalFolder(bool show) {
    if (rightIsRemote_ || rightShowsLocalFolder_ == show)
        return;
    rightShowsLocalFolder_ = show;
    updateRightPanel();
    refreshActionStates();
    (show ? static_cast<QWidget *>(rightView_) : savedSites_)
        ->setFocus(Qt::OtherFocusReason);
}

void MainWindow::refreshSavedSites() {
    savedSites_->setSites(SavedSitesPersistence::loadSites().sites);
}

// Where downloads go. The disk is asked in the background, as one on the
// network can take long to answer.
void MainWindow::updateFreeSpace() {
    // One that never answers would otherwise hold a thread for each question.
    // What is shown may be of another disk by now.
    if (std::exchange(askingFreeSpace_, true)) {
        leftHeader_->setPlace(false, tr("This computer"), {});
        return;
    }
    // Closing the window waits for the global pool, and deleting this one
    // would wait for a disk that may never answer.
    static auto *disks = new QThreadPool;
    disks->start([self = QPointer<MainWindow>(this),
                  folder = leftPath_->path()] {
        const qint64 bytes = QStorageInfo(folder).bytesAvailable();
        QMetaObject::invokeMethod(
            qApp,
            [self, folder, bytes] {
                if (!self)
                    return;
                self->askingFreeSpace_ = false;
                if (folder != self->leftPath_->path()) {
                    self->updateFreeSpace();
                    return;
                }
                QString space;
                if (bytes >= 0)
                    space = tr("%1 free").arg(
                        formatByteSize(static_cast<quint64>(bytes)));
                self->leftHeader_->setPlace(false, tr("This computer"), space);
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::initializeStatusBar() {
    statusBar()->setSizeGripEnabled(false);
    lastActionCell_ = new openscpui::StatusCell(false, this);
    protocolCell_ = new openscpui::StatusCell(true, this);
    connectionTimeCell_ = new openscpui::StatusCell(true, this);
    lastActionCell_->setObjectName(QStringLiteral("lastActionCell"));
    protocolCell_->setObjectName(QStringLiteral("protocolCell"));
    connectionTimeCell_->setObjectName(QStringLiteral("connectionTimeCell"));
    // Permanent, or a message would hide it and be written in another place
    // and another type.
    statusBar()->addPermanentWidget(lastActionCell_, 1);
    connect(statusBar(), &QStatusBar::messageChanged, lastActionCell_,
            &openscpui::StatusCell::cover);
    statusBar()->addPermanentWidget(protocolCell_);
    statusBar()->addPermanentWidget(connectionTimeCell_);

    connectionStatusCoordinator_.setRenderCallback(
        [this](
            const openscpui::ConnectionStatusCoordinator::Snapshot &snapshot) {
            protocolCell_->setVisible(snapshot.connected);
            if (!snapshot.connected) {
                connectionTimeCell_->reserve({});
                connectionTimeCell_->setContent({}, tr("Not connected"));
                return;
            }
            const bool secure = activeSecurityWarning_.isEmpty();
            protocolCell_->setContent(
                statusIcon(secure ? "secure" : "warning"),
                secure ? snapshot.connectionType
                       : tr("%1, not secure").arg(snapshot.connectionType),
                {}, activeSecurityWarning_);
            const QString text = tr("Connected %1");
            connectionTimeCell_->reserve(text.arg(formatConnectionElapsed(0)));
            connectionTimeCell_->setContent(
                {}, text.arg(formatConnectionElapsed(snapshot.elapsedSeconds)));
        });
    resetConnectionSessionIndicators();
}

// It goes under both panels, as the transfers are from one to the other.
void MainWindow::createTransferStrip() {
    using openscpui::TransferStrip;
    transferStrip_ = new TransferStrip(transferMgr_, this);
    transferStrip_->setObjectName(QStringLiteral("transferStrip"));
    connect(transferStrip_, &TransferStrip::queueRequested, this,
            &MainWindow::showTransferQueue);
    connect(transferStrip_, &TransferStrip::failureShown, lastActionCell_,
            &openscpui::StatusCell::setBlank);
    connect(transferStrip_, &TransferStrip::focusLost, this, [this] {
        (rightPanelActive_ ? rightView_ : leftView_)->setFocus();
    });
    centralWidget()->layout()->addWidget(transferStrip_);
}

void MainWindow::reportAction(const openscpui::ActionReport &report) {
    // What said that it was under way is no longer true.
    statusBar()->clearMessage();
    lastActionCell_->setBlank(false);
    // A failure says why in sight, and not only to who points at it.
    const bool explained = report.needsAttention() && !report.detail.isEmpty();
    lastActionCell_->setContent(
        resultIcon(report.result),
        explained
            ? report.text + QStringLiteral(". ") + report.detail.simplified()
            : report.text,
        QLocale().toString(QTime::currentTime(), QLocale::ShortFormat),
        explained ? QString() : report.detail);
}

void MainWindow::followPanelModel(QAbstractItemModel *model) {
    const auto schedule = [this] { schedulePanelSummary(); };
    connect(model, &QAbstractItemModel::rowsInserted, this, schedule);
    connect(model, &QAbstractItemModel::rowsRemoved, this, schedule);
    connect(model, &QAbstractItemModel::modelReset, this, schedule);
}

// Changes that come together, such as rows selected one at a time or a
// folder listed in parts, count once.
void MainWindow::schedulePanelSummary() {
    if (std::exchange(panelSummaryScheduled_, true))
        return;
    QTimer::singleShot(0, this, [this] {
        panelSummaryScheduled_ = false;
        reopenLostLocalFolders();
        leftFooter_->setText(panelSummary(*leftView_));
        // SCP cannot list what the server has.
        rightFooter_->setText(isScpTransferMode() ? QString()
                                                  : panelSummary(*rightView_));
    });
}

// Counts what a panel holds, as file managers do.
QString MainWindow::panelSummary(const QTreeView &view) const {
    const auto *local = qobject_cast<const QFileSystemModel *>(view.model());
    const auto *remote = qobject_cast<const RemoteModel *>(view.model());
    if ((!local && !remote) || (remote && remote->isLoading()))
        return {};
    const QModelIndexList selected = openscpui::selectedRows(view);
    quint64 bytes = 0;
    bool hasFiles = false;
    for (const QModelIndex &row : selected) {
        if (local && !local->isDir(row)) {
            bytes += static_cast<quint64>(local->size(row));
            hasFiles = true;
        } else if (remote && !remote->isDir(row) && remote->hasSize(row)) {
            bytes += remote->sizeAt(row);
            hasFiles = true;
        }
    }
    QStringList parts{
        tr("%n items", nullptr,
           pluralCount(view.model()->rowCount(view.rootIndex())))};
    if (!selected.isEmpty()) {
        QString selection =
            tr("%n selected", nullptr, pluralCount(selected.size()));
        if (hasFiles)
            selection += QStringLiteral(" (%1)").arg(formatByteSize(bytes));
        parts << selection;
    }
    return parts.join(QStringLiteral(", "));
}

// Both panels start with Name, Size and Modified, which fit side by side. Kind,
// which the icon tells, and the remote Permissions wait in the header's menu.
void MainWindow::applyDefaultPanelColumns(QTreeView *view, bool remote) {
    QHeaderView *header = view ? view->header() : nullptr;
    if (!header)
        return;
    for (int column = 0; column < header->count(); ++column) {
        header->setSectionHidden(column, false);
        header->moveSection(header->visualIndex(column), column);
    }
    if (header->count() < 4)
        return;
    const int dateColumn = remote ? 2 : 3;
    header->moveSection(header->visualIndex(dateColumn), 2);
    header->setSectionHidden(remote ? 3 : 2, true);
    // As wide as the longest that each one usually has, and its margins.
    const auto widthFor = [view](const QString &longest) {
        return view->fontMetrics().horizontalAdvance(longest) + 16;
    };
    header->resizeSection(1, widthFor(formatByteSize(1023)));
    if (auto *files = qobject_cast<DragAwareTreeView *>(view)) {
        const QDateTime longest(QDate(2028, 12, 28), QTime(22, 58));
        const QString title =
            header->model()->headerData(dateColumn, Qt::Horizontal).toString();
        const int arrow = header->style()->pixelMetric(
            QStyle::PM_HeaderMarkSize, nullptr, header);
        files->setDateColumn(dateColumn,
                             widthFor(openscpui::localShortTime(longest)),
                             qMax(widthFor(openscpui::localShortDate(longest)),
                                  widthFor(title) + arrow));
    }
}
