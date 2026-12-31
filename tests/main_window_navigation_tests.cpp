#include "PlatformTestSupport.hpp"
#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "TestTrash.hpp"
#include "app/MainWindow.hpp"
#include "logic/common/AppSettings.hpp"
#include "logic/common/KeepAwake.hpp"
#include "logic/common/MainWindowSharedUtils.hpp"
#include "logic/common/RowSelection.hpp"
#include "logic/common/StagingStore.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/connections/SessionController.hpp"
#include "logic/persistence/SavedSitesPersistence.hpp"
#include "logic/remote/RemoteModel.hpp"
#include "logic/remote/RemoteOperationController.hpp"
#include "logic/transfers/TransferManager.hpp"
#include "mock/MockSftpClient.hpp"
#include "widgets/common/AppStyle.hpp"
#include "widgets/common/HeaderColumnMenu.hpp"
#include "widgets/common/StatusCell.hpp"
#include "widgets/common/ToolbarKeyboardNavigation.hpp"
#include "widgets/dialogs/AuthenticationInput.hpp"
#include "widgets/dialogs/TransferQueueDialog.hpp"
#include "widgets/files/DragAwareTreeView.hpp"
#include "widgets/files/FileIcons.hpp"
#include "widgets/navigation/PathNavigationBar.hpp"
#include "widgets/navigation/SavedSiteList.hpp"
#include "widgets/transfers/TransferStrip.hpp"

#include <QAbstractAnimation>
#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPointer>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSet>
#include <QSplitter>
#include <QSplitterHandle>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTextDocument>
#include <QThreadPool>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>

#include <chrono>
#include <functional>
#include <future>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <stop_token>
#include <thread>

namespace {

QString settingsRootPath;
using openscp::testsupport::flushUiEvents;
using openscp::testsupport::TemporaryDir;
using openscp::testsupport::TestTrash;

void configureMainWindowSettings(const QString &runtimeRoot) {
    openscpui::AppSettings settings;
    settings.clear();
    settings.setValue(openscpui::settingskeys::kUiDefaultDownloadDir,
                      QDir(runtimeRoot).filePath(QStringLiteral("downloads")));
    settings.setValue(openscpui::settingskeys::kStagingRoot,
                      QDir(runtimeRoot).filePath(QStringLiteral("staging")));
    settings.sync();
}

void chooseToDeletePermanently() {
    openscpui::AppSettings().setValue(
        openscpui::settingskeys::kUiLocalDeleteMode,
        QStringLiteral("permanent"));
}

void sendTab(QWidget *target, bool forward = true) {
    const Qt::Key key = forward ? Qt::Key_Tab : Qt::Key_Backtab;
    const Qt::KeyboardModifiers modifiers =
        forward ? Qt::NoModifier : Qt::ShiftModifier;
    QKeyEvent press(QEvent::KeyPress, key, modifiers);
    QApplication::sendEvent(target, &press);
    QKeyEvent release(QEvent::KeyRelease, key, modifiers);
    QApplication::sendEvent(target, &release);
    flushUiEvents();
}

// Takes the files that the window would hand to the system to open.
class OpenedFiles final : public QObject {
    Q_OBJECT

    public:
    OpenedFiles() {
        QDesktopServices::setUrlHandler(QStringLiteral("file"), this, "open");
    }
    ~OpenedFiles() override {
        QDesktopServices::unsetUrlHandler(QStringLiteral("file"));
    }
    int count = 0;

    public slots:
    void open(const QUrl &) { ++count; }
};

void appendAvailable(QList<QWidget *> &target,
                     const QList<QWidget *> &candidates) {
    for (QWidget *candidate : candidates) {
        if (candidate && candidate->isVisible() && candidate->isEnabled() &&
            (candidate->focusPolicy() & Qt::TabFocus)) {
            target.push_back(candidate);
        }
    }
}

struct MainWindowFocusParts {
    QToolBar *mainToolbar = nullptr;
    QToolBar *leftToolbar = nullptr;
    QToolBar *rightToolbar = nullptr;
    QAction *connectAction = nullptr;
    openscpui::PathNavigationBar *leftPath = nullptr;
    openscpui::PathNavigationBar *rightPath = nullptr;
    DragAwareTreeView *leftView = nullptr;
    DragAwareTreeView *rightView = nullptr;
    QPushButton *scpUpload = nullptr;
    QPushButton *scpDownload = nullptr;
    // The commands for the files of the panel in use.
    QToolBar *fileToolbar = nullptr;
    // The saved sites, in place of the files of the right panel.
    QToolButton *showSites = nullptr;
    openscpui::SavedSiteList *sites = nullptr;
    QTreeWidget *siteList = nullptr;
};

// All that a question says before its buttons.
QString wordsOf(const QMessageBox &box) {
    return box.text() + u'\n' + box.informativeText();
}

openscpui::StatusCell *lastActionCell(const MainWindow &window) {
    return static_cast<openscpui::StatusCell *>(
        window.findChild<QWidget *>(QStringLiteral("lastActionCell")));
}

// What the status bar says that was done last.
QString lastAction(const MainWindow &window) {
    return lastActionCell(window)->findChild<QLabel *>()->text();
}

MainWindowFocusParts focusParts(MainWindow &window) {
    return {
        window.findChild<QToolBar *>(QStringLiteral("mainToolbar")),
        window.findChild<QToolBar *>(QStringLiteral("leftPaneToolbar")),
        window.findChild<QToolBar *>(QStringLiteral("rightPaneToolbar")),
        window.findChild<QAction *>(QStringLiteral("connectAction")),
        window.findChild<openscpui::PathNavigationBar *>(
            QStringLiteral("leftPathNavigationBar")),
        window.findChild<openscpui::PathNavigationBar *>(
            QStringLiteral("rightPathNavigationBar")),
        window.findChild<DragAwareTreeView *>(QStringLiteral("leftFileView")),
        window.findChild<DragAwareTreeView *>(QStringLiteral("rightFileView")),
        window.findChild<QPushButton *>(QStringLiteral("scpQuickUploadButton")),
        window.findChild<QPushButton *>(
            QStringLiteral("scpQuickDownloadButton")),
        window.findChild<QToolBar *>(QStringLiteral("fileToolbar")),
        window.findChild<QToolButton *>(QStringLiteral("showSavedSitesButton")),
        window.findChild<openscpui::SavedSiteList *>(),
        window.findChild<QTreeWidget *>(QStringLiteral("panelSiteList"))};
}

// Puts a folder of this computer in the right panel.
void showLocalFolderOnTheRight(const MainWindow &window) {
    window.findChild<QAction *>(QStringLiteral("openLocalFolderAction"))
        ->trigger();
    flushUiEvents();
}

QList<QWidget *> expectedFocusOrder(const MainWindowFocusParts &parts) {
    QList<QWidget *> order;
    appendAvailable(order,
                    openscpui::toolbarKeyboardFocusWidgets(parts.mainToolbar));
    appendAvailable(order,
                    openscpui::toolbarKeyboardFocusWidgets(parts.fileToolbar));
    appendAvailable(order,
                    openscpui::toolbarKeyboardFocusWidgets(parts.leftToolbar));
    appendAvailable(order, {parts.leftView, parts.showSites});
    appendAvailable(order,
                    openscpui::toolbarKeyboardFocusWidgets(parts.rightToolbar));
    appendAvailable(order,
                    {parts.rightView, parts.scpUpload, parts.scpDownload});
    appendAvailable(order, parts.sites->keyboardFocusWidgets());
    return order;
}

bool hasAllFocusParts(const MainWindowFocusParts &parts) {
    return parts.mainToolbar && parts.leftToolbar && parts.rightToolbar &&
           parts.connectAction && parts.leftPath && parts.rightPath &&
           parts.leftView && parts.rightView && parts.scpUpload &&
           parts.scpDownload && parts.fileToolbar && parts.showSites &&
           parts.sites && parts.siteList;
}

// Opens `folder` in a panel, which starts in the real home folder. A test that
// changes files through the panel ends when this is false.
bool openFolder(TestContext &test, openscpui::PathNavigationBar *path,
                const QString &folder) {
    path->pathRequested(folder);
    const bool opened = path->path() == folder;
    test.check(opened, "the panel should open the folder of the test");
    return opened;
}

// On macOS, which scrolls by pixel, a 50 000-entry listing froze the window
// for over a second while the view measured each of its rows.
OPENSCP_TEST(testFilePanelsGiveEveryRowOneHeight, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.leftView && parts.rightView &&
                   parts.leftView->uniformRowHeights() &&
                   parts.rightView->uniformRowHeights(),
               "both file panels should give every row the same height");
    test.check(parts.leftView && parts.rightView &&
                   !parts.leftView->accessibleName().isEmpty() &&
                   !parts.rightView->accessibleName().isEmpty() &&
                   parts.leftView->accessibleName() !=
                       parts.rightView->accessibleName(),
               "a screen reader should tell one file panel from the other");
}

// The toolbar had a separator between every button, About beside Settings,
// and Upload and Download in the right panel's toolbar.
OPENSCP_TEST(testMainToolbarGroupsItsActions, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.mainToolbar && parts.rightToolbar,
               "the window should have its toolbars");
    if (!parts.mainToolbar || !parts.rightToolbar)
        return;
    QStringList items;
    for (QAction *action : parts.mainToolbar->actions()) {
        if (action->isSeparator())
            items << QStringLiteral("|");
        else if (parts.mainToolbar->widgetForAction(action) &&
                 !qobject_cast<QToolButton *>(
                     parts.mainToolbar->widgetForAction(action)))
            items << QStringLiteral("~");
        else
            items << action->iconText();
    }
    const QStringList expected{
        QStringLiteral("Connect"),   QStringLiteral("Disconnect"),
        QStringLiteral("|"),         QStringLiteral("Upload"),
        QStringLiteral("Download"),  QStringLiteral("Sync"),
        QStringLiteral("|"),         QStringLiteral("Transfers"),
        QStringLiteral("~"),         QStringLiteral("History"),
        QStringLiteral("Favorites"), QStringLiteral("Settings")};
    test.check(items == expected,
               "the main toolbar should group its actions: " +
                   items.join(QStringLiteral(", ")).toStdString());
    for (QAction *action : parts.rightToolbar->actions()) {
        test.check(action->iconText() != QStringLiteral("Upload") &&
                       action->iconText() != QStringLiteral("Download"),
                   "the right panel's toolbar should leave Upload and "
                   "Download to the main one");
    }
    const auto visible = [&items, &parts](const char *name) {
        return parts.mainToolbar->actions()
            .at(items.indexOf(QLatin1String(name)))
            ->isVisible();
    };
    test.check(visible("Connect") && !visible("Disconnect"),
               "only what can be done with the connection should be there");
}

OPENSCP_TEST(testMovingFilesWaitsForAServer, test) {
    TemporaryDir temporary;
    configureMainWindowSettings(settingsRootPath);
    test.check(QDir(temporary.path()).mkdir(QStringLiteral("album")),
               "the left panel needs something to upload");
    MainWindow window;
    const MainWindowFocusParts parts = focusParts(window);
    const auto *upload =
        window.findChild<QAction *>(QStringLiteral("uploadAction"));
    const auto *download =
        window.findChild<QAction *>(QStringLiteral("downloadAction"));
    test.check(upload && download, "the bar should move files both ways");
    if (!upload || !download ||
        !openFolder(test, parts.leftPath, temporary.path()))
        return;
    showLocalFolderOnTheRight(window);
    test.check(openscp::testsupport::waitUntil([&] {
                   parts.leftView->selectAll();
                   return parts.leftView->selectionModel()->hasSelection();
               }),
               "the folder should be selected");
    test.check(!upload->isEnabled() && !download->isEnabled(),
               "between two local folders there is nothing to upload");
    test.check(upload->toolTip() ==
                       QStringLiteral("Connect to a server first") &&
                   download->toolTip() == upload->toolTip(),
               "a button that waits should say what for: " +
                   upload->toolTip().toStdString());
}

// Those commands were only in a menu, and nothing told whose files they took.
OPENSCP_TEST(testTheFileBarActsOnThePanelInUse, test) {
    TemporaryDir temporary;
    configureMainWindowSettings(settingsRootPath);
    const QDir base(temporary.path());
    test.check(base.mkpath(QStringLiteral("left/album")) &&
                   base.mkpath(QStringLiteral("right")),
               "the panels need their folders");
    MainWindow window;
    window.show();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(hasAllFocusParts(parts), "the window should have its bars");
    if (!hasAllFocusParts(parts) ||
        !openFolder(test, parts.leftPath,
                    base.filePath(QStringLiteral("left"))))
        return;
    const auto *place =
        window.findChild<QLabel *>(QStringLiteral("fileToolbarPlace"));
    const auto command = [&parts](const char *name) -> QAction * {
        for (QAction *action : parts.fileToolbar->actions()) {
            if (action->text().startsWith(QLatin1String(name)))
                return action;
        }
        return nullptr;
    };
    const QAction *rename = command("Rename");
    QAction *newFolder = command("New folder");
    test.check(place && rename && newFolder && command("New file") &&
                   command("Delete"),
               "the bar should have its commands");
    if (!place || !rename || !newFolder)
        return;
    test.check(rename->text() == QStringLiteral("Rename\tF2"),
               "each command should show its key");
    test.check(place->text() == QStringLiteral("On this computer") &&
                   newFolder->isEnabled() && !rename->isEnabled(),
               "without a selection there is nothing to rename");
    test.check(openscp::testsupport::waitUntil([&] {
                   parts.leftView->selectAll();
                   return rename->isEnabled();
               }),
               "what is selected can be renamed");

    showLocalFolderOnTheRight(window);
    test.check(place->text() == QStringLiteral("In the right panel") &&
                   !rename->isEnabled(),
               "the commands should follow the panel in use: " +
                   place->text().toStdString());
    if (!openFolder(test, parts.rightPath,
                    base.filePath(QStringLiteral("right"))))
        return;
    parts.leftView->setFocus();
    flushUiEvents();
    const QWidget *button = parts.fileToolbar->widgetForAction(
        parts.fileToolbar->actions().constLast());
    test.check(place->text() == QStringLiteral("In the left panel") &&
                   rename->isEnabled(),
               "and go back with it to the other one");
    test.check(button->accessibleName() == QStringLiteral("Delete") &&
                   button->accessibleDescription() == place->text(),
               "a screen reader should tell the command and its panel apart: " +
                   button->accessibleName().toStdString());
    parts.rightView->setFocus();
    flushUiEvents();
    QTimer::singleShot(0, &window, [] {
        if (auto *prompt = qobject_cast<QInputDialog *>(
                QApplication::activeModalWidget())) {
            prompt->setTextValue(QStringLiteral("photos"));
            prompt->accept();
        }
    });
    newFolder->trigger();
    test.check(QFileInfo(base.filePath(QStringLiteral("right/photos"))).isDir(),
               "the folder should be made in the panel in use");
}

// Each button was as wide as its own word, so the bar looked uneven.
OPENSCP_TEST(testMainToolbarButtonsShareOneWidth, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.mainToolbar, "the window should have its main toolbar");
    if (!parts.mainToolbar)
        return;
    QSet<int> widths;
    for (QAction *action : parts.mainToolbar->actions()) {
        const auto *button = qobject_cast<QToolButton *>(
            parts.mainToolbar->widgetForAction(action));
        if (!button)
            continue;
        widths << button->minimumWidth();
        test.check(button->sizeHint().width() <= button->minimumWidth(),
                   "no button should need more than the others: " +
                       button->text().toStdString());
    }
    test.check(widths.size() == 1, "every button should have the same width");
}

// The Transfers button gave no sign of the work still in the queue.
OPENSCP_TEST(testTransfersButtonCountsUnfinishedTransfers, test) {
    TemporaryDir temporary;
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    const MainWindowFocusParts parts = focusParts(window);
    auto *manager = window.findChild<TransferManager *>();
    QAction *transfers = nullptr;
    for (QAction *action : window.findChildren<QAction *>()) {
        if (action->shortcut() == QKeySequence(Qt::Key_F12))
            transfers = action;
    }
    auto *button = parts.mainToolbar && transfers
                       ? qobject_cast<QToolButton *>(
                             parts.mainToolbar->widgetForAction(transfers))
                       : nullptr;
    test.check(manager && button, "the window should have its queue");
    if (!manager || !button)
        return;
    test.check(button->toolTip() == QStringLiteral("Transfers"),
               "an empty queue should leave the button as it was");
    const QImage plain = button->icon().pixmap(32, 32).toImage();

    // Paused, the download waits without trying to connect.
    manager->pauseAll();
    const quint64 taskId = manager->enqueueDownload(
        QStringLiteral("/remote/report.txt"),
        temporary.filePath(QStringLiteral("report.txt")));
    test.check(openscp::testsupport::waitUntil(
                   [&] {
                       return button->toolTip() ==
                              QStringLiteral("Transfers (1)");
                   },
                   std::chrono::milliseconds(3000)),
               "the button should count the unfinished transfer: " +
                   button->toolTip().toStdString());
    test.check(button->accessibleName() == QStringLiteral("Transfers (1)") &&
                   button->icon().pixmap(32, 32).toImage() != plain,
               "the number should be seen on the icon, and read aloud");
    test.check(button->text() == QStringLiteral("Transfers"),
               "the number should not make the words longer");
    manager->removeTasks({taskId});
    test.check(
        openscp::testsupport::waitUntil(
            [&] { return button->toolTip() == QStringLiteral("Transfers"); },
            std::chrono::milliseconds(3000)),
        "the count should go once the transfer is removed: " +
            button->toolTip().toStdString());
    test.check(button->icon().pixmap(32, 32).toImage() == plain,
               "without a count the icon should be as it was");
    manager->resumeAll();
}

OPENSCP_TEST(testSavingSettingsKeepsTheSpeedLimitOfTheQueue, test) {
    configureMainWindowSettings(settingsRootPath);
    openscpui::AppSettings settings;
    settings.setValue(openscpui::settingskeys::kTransferGlobalSpeedKbps, 800);
    MainWindow window;
    const auto *manager = window.findChild<TransferManager *>();
    test.check(manager && manager->globalSpeedLimitKBps() == 800,
               "the queue should start with the limit in Settings");
    if (!manager)
        return;
    const auto applySettings = [&window, &test] {
        bool applied = false;
        QTimer::singleShot(0, &window, [&applied] {
            QWidget *dialog = QApplication::activeModalWidget();
            applied = QMetaObject::invokeMethod(dialog, "settingsApplied");
            dialog->close();
        });
        QMetaObject::invokeMethod(&window, "showSettingsDialog");
        test.check(applied, "the Settings window should apply its changes");
    };
    window.findChild<TransferManager *>()->setGlobalSpeedLimitKBps(300);
    settings.setValue(openscpui::settingskeys::kUiShowHidden, true);
    applySettings();
    test.check(manager->globalSpeedLimitKBps() == 300,
               "saving another setting should keep the limit of the queue");
    settings.setValue(openscpui::settingskeys::kTransferGlobalSpeedKbps, 500);
    applySettings();
    test.check(manager->globalSpeedLimitKBps() == 500,
               "a new limit in Settings should reach the queue");
}

// The local panel showed Kind, often a MIME type, sizes with two decimals,
// "--" for a folder and arrows to unfold one, none of which the remote panel
// shows.
OPENSCP_TEST(testLocalPanelShowsWhatTheRemoteOneShows, test) {
    TemporaryDir temporary;
    const QDir root(temporary.path());
    QFile file(root.filePath(QStringLiteral("report.txt")));
    test.check(root.mkdir(QStringLiteral("assets")) &&
                   file.open(QIODevice::WriteOnly) &&
                   file.write(QByteArray(4321, 'x')) == 4321,
               "the panel needs a file and a folder");
    file.close();
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    const MainWindowFocusParts parts = focusParts(window);
    auto *model =
        parts.leftView
            ? qobject_cast<QFileSystemModel *>(parts.leftView->model())
            : nullptr;
    test.check(parts.leftPath && model, "the window should have its panel");
    if (!parts.leftPath || !model)
        return;
    parts.leftPath->pathRequested(root.path());
    const QModelIndex report = model->index(file.fileName(), 1);
    const QModelIndex assets =
        model->index(root.filePath(QStringLiteral("assets")), 1);
    test.check(openscp::testsupport::waitUntil(
                   [&] { return !report.data().toString().isEmpty(); },
                   std::chrono::milliseconds(5000)),
               "the panel should list its folder");
    test.check(report.data().toString() == formatByteSize(4321) &&
                   assets.data().toString().isEmpty(),
               "sizes should read as the remote panel's: " +
                   report.data().toString().toStdString());

    const auto picture = [](const QIcon &icon) {
        return icon.pixmap(QSize(16, 16)).toImage();
    };
    test.check(picture(report.siblingAtColumn(0)
                           .data(Qt::DecorationRole)
                           .value<QIcon>()) ==
                   picture(openscpui::fileIcon(QStringLiteral("report.txt"),
                                               false, false)),
               "a file should show the icon it has in the remote panel");

    QHeaderView *header = parts.leftView->header();
    test.check(header->isSectionHidden(2) &&
                   header->visualIndex(3) < header->visualIndex(2),
               "Kind should start hidden, after Modified");
    test.check(model->headerData(3, Qt::Horizontal).toString() ==
                   QStringLiteral("Modified"),
               "the date should have the title it has in the remote panel");
    test.check(!parts.leftView->rootIsDecorated() &&
                   !parts.leftView->itemsExpandable(),
               "a folder should open rather than unfold");
    QMenu *menu = openscpui::headerColumnMenu(header, &window);
    const QList<QAction *> columns = menu->actions();
    test.check(columns.size() == 3 && columns.last()->isCheckable() &&
                   !columns.last()->isChecked(),
               "the header's menu should offer each column but Name");
    if (columns.size() == 3)
        columns.last()->trigger();
    test.check(!header->isSectionHidden(2),
               "the menu should show the hidden column");
    delete menu;
}

// The panels' toolbars carried Copy, Move, Delete, Rename, New file and New
// folder, and the right one Open in terminal, which pushed its last buttons
// behind its overflow.
OPENSCP_TEST(testPanelToolbarsKeepToNavigation, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.leftToolbar && parts.rightToolbar,
               "both panels should have their toolbars");
    if (!parts.leftToolbar || !parts.rightToolbar)
        return;
    const QList<QKeySequence> fileKeys{
        QKeySequence(Qt::Key_F2),  QKeySequence(Qt::Key_F5),
        QKeySequence(Qt::Key_F6),  QKeySequence(Qt::Key_F9),
        QKeySequence(Qt::Key_F10), QKeySequence(Qt::Key_Delete)};
    for (QToolBar *bar : {parts.leftToolbar, parts.rightToolbar}) {
        for (QAction *action : bar->actions()) {
            test.check(!fileKeys.contains(action->shortcut()),
                       "a panel's toolbar should leave file operations to "
                       "its menu: " +
                           action->iconText().toStdString());
        }
    }

    auto *menuAction =
        window.findChild<QAction *>(QStringLiteral("leftPanelMenuAction"));
    test.check(menuAction && parts.leftToolbar->actions().contains(menuAction),
               "the left panel's toolbar should end with its menu");
    if (!menuAction)
        return;
    menuAction->trigger();
    flushUiEvents();
    QMenu *menu = nullptr;
    for (QMenu *candidate : window.findChildren<QMenu *>()) {
        if (candidate->isVisible())
            menu = candidate;
    }
    QStringList entries;
    if (menu) {
        for (QAction *action : menu->actions())
            entries << action->iconText();
        menu->close();
    }
    test.check(entries.contains(QStringLiteral("New file")) &&
                   entries.contains(QStringLiteral("New folder")),
               "the button should open the panel's menu: " +
                   entries.join(QStringLiteral(", ")).toStdString());
}

// The menu made its own Copy and Move, which showed no key and stayed enabled
// with SCP, where F6 does not move.
OPENSCP_TEST(testPanelMenuSharesTheCommandsOfTheKeys, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    auto *menuAction =
        window.findChild<QAction *>(QStringLiteral("leftPanelMenuAction"));
    auto *files =
        parts.leftView
            ? qobject_cast<QFileSystemModel *>(parts.leftView->model())
            : nullptr;
    TemporaryDir folder;
    const QString entry = folder.filePath(QStringLiteral("entry"));
    test.check(menuAction && files && QDir().mkpath(entry),
               "the menu needs an entry of the panel");
    if (!menuAction || !files)
        return;
    parts.leftPath->pathRequested(folder.path());
    test.check(
        openscp::testsupport::waitUntil(
            [&] { return files->rowCount(parts.leftView->rootIndex()) == 1; },
            std::chrono::milliseconds(5000)),
        "the panel should list its folder");
    parts.leftView->selectionModel()->select(files->index(entry),
                                             QItemSelectionModel::Select |
                                                 QItemSelectionModel::Rows);
    menuAction->trigger();
    flushUiEvents();
    QList<QAction *> entries;
    for (QMenu *menu : window.findChildren<QMenu *>()) {
        if (menu->isVisible()) {
            entries = menu->actions();
            menu->close();
        }
    }
    for (QAction *action : parts.leftView->actions()) {
        test.check(entries.contains(action),
                   "the menu should offer the command of each key: " +
                       action->text().toStdString());
    }
}

// The favorite star was a toolbar button beside Search.
OPENSCP_TEST(testFavoriteStarSitsInThePathField, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    const auto sitsInField = [&](openscpui::PathNavigationBar *path,
                                 QToolBar *toolbar, const QString &name) {
        auto *star = window.findChild<QAction *>(name);
        auto *field =
            path ? path->findChild<QLineEdit *>(QStringLiteral("pathDisplay"))
                 : nullptr;
        return star && field && toolbar && field->actions().contains(star) &&
               !toolbar->actions().contains(star);
    };
    test.check(sitsInField(parts.leftPath, parts.leftToolbar,
                           QStringLiteral("leftFavoriteToggleAction")) &&
                   sitsInField(parts.rightPath, parts.rightToolbar,
                               QStringLiteral("rightFavoriteToggleAction")),
               "each panel's star should sit in its path field");

    // Tab does not reach a button in a field, so the menu offers it too.
    auto *menuAction =
        window.findChild<QAction *>(QStringLiteral("leftPanelMenuAction"));
    auto *star =
        window.findChild<QAction *>(QStringLiteral("leftFavoriteToggleAction"));
    if (!menuAction || !star)
        return;
    menuAction->trigger();
    flushUiEvents();
    bool offered = false;
    for (QMenu *menu : window.findChildren<QMenu *>()) {
        if (menu->isVisible()) {
            offered = menu->actions().contains(star);
            menu->close();
        }
    }
    test.check(offered, "the panel's menu should offer the star too");
}

// The window opened with two local panels and the Site Manager over them.
OPENSCP_TEST(testTheRightPanelStartsWithTheSavedSites, test) {
    configureMainWindowSettings(settingsRootPath);
    SiteEntry staging;
    staging.siteId = QStringLiteral("site-staging");
    staging.name = QStringLiteral("Staging");
    staging.opt.host = "staging.example";
    staging.opt.username = "deploy";
    // It is refused before anything is sent to the network.
    staging.opt.proxy_type = openscp::ProxyType::Socks5;
    staging.opt.proxy_host = "proxy.example";
    staging.opt.proxy_port = 1080;
    staging.opt.jump_host = "jump.example";
    SiteEntry lab;
    lab.siteId = QStringLiteral("site-lab");
    lab.name = QStringLiteral("R&D lab");
    lab.opt.protocol = openscp::Protocol::Ftps;
    lab.opt.host = "lab.example";
    lab.opt.port = 2121;
    test.check(
        static_cast<bool>(SavedSitesPersistence::saveSites({staging, lab})),
        "the panel needs saved sites");

    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(hasAllFocusParts(parts), "the window should have its panels");
    if (!hasAllFocusParts(parts))
        return;
    test.check(parts.siteList->isVisible() && !parts.rightView->isVisible() &&
                   !parts.rightToolbar->isVisible(),
               "the saved sites should take the place of the files");
    QStringList rows;
    for (int row = 0; row < parts.siteList->topLevelItemCount(); ++row) {
        const QTreeWidgetItem *site = parts.siteList->topLevelItem(row);
        rows << QStringLiteral("%1, %2, %3")
                    .arg(site->text(0), site->text(1), site->text(2));
    }
    test.check(rows == QStringList{QStringLiteral("R&D lab, lab.example:2121, "
                                                  "FTPS"),
                                   QStringLiteral("Staging, "
                                                  "deploy@staging.example, "
                                                  "SFTP")},
               "each site should be there with its server: " +
                   rows.join(QStringLiteral("; ")).toStdString());

    // A computer without a keyring says so first.
    QString alerts;
    QTimer answers;
    QObject::connect(&answers, &QTimer::timeout, &window, [&alerts] {
        if (auto *alert = qobject_cast<QMessageBox *>(
                QApplication::activeModalWidget())) {
            alerts += alert->text();
            alert->close();
        }
    });
    answers.start(0);
    emit parts.siteList->itemClicked(parts.siteList->topLevelItem(1), 0);
    answers.stop();
    test.check(alerts.contains(QStringLiteral("jump host")),
               "a click on a site should connect to it: " +
                   alerts.toStdString());
}

OPENSCP_TEST(testTheRightPanelCanHaveALocalFolder, test) {
    TemporaryDir temporary;
    configureMainWindowSettings(settingsRootPath);
    test.check(QDir(temporary.path()).mkdir(QStringLiteral("album")),
               "the left panel needs something to copy");
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(hasAllFocusParts(parts), "the window should have its panels");
    if (!hasAllFocusParts(parts))
        return;
    const auto shownCopy = [&]() -> QAction * {
        for (QAction *action : parts.leftView->actions()) {
            if (action->shortcut() == QKeySequence(Qt::Key_F5))
                return action;
        }
        return nullptr;
    };
    const QAction *copy = shownCopy();
    if (!openFolder(test, parts.leftPath, temporary.path()) || !copy)
        return;
    test.check(openscp::testsupport::waitUntil([&] {
                   parts.leftView->selectAll();
                   return parts.leftView->selectionModel()->hasSelection();
               }),
               "the folder should be selected");
    test.check(!copy->isEnabled(), "the saved sites take no copies");

    showLocalFolderOnTheRight(window);
    test.check(!parts.sites->isVisible() && parts.rightView->isVisible() &&
                   parts.rightToolbar->isVisible() && copy->isEnabled(),
               "a local folder should be there to work with");
    test.check(QApplication::focusWidget() == parts.rightView,
               "the keyboard should go on in it");

    parts.showSites->click();
    flushUiEvents();
    test.check(parts.sites->isVisible() && !parts.rightView->isVisible() &&
                   !parts.rightToolbar->isVisible() && !copy->isEnabled(),
               "the saved sites should come back");
}

OPENSCP_TEST(testTheSavedSitesWaitWhileConnecting, test) {
    configureMainWindowSettings(settingsRootPath);
    SiteEntry site;
    site.siteId = QStringLiteral("site-staging");
    site.name = QStringLiteral("Staging");
    site.opt.host = "staging.example";
    test.check(static_cast<bool>(SavedSitesPersistence::saveSites({site})),
               "the panel needs a saved site");
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(hasAllFocusParts(parts), "the window should have its panels");
    if (!hasAllFocusParts(parts))
        return;
    parts.siteList->setFocus(Qt::MouseFocusReason);
    parts.connectAction->setEnabled(false);
    flushUiEvents();
    test.check(!parts.siteList->isEnabled() && !window.focusWidget(),
               "no other site can be chosen, and no button takes the focus");
    parts.connectAction->setEnabled(true);
    flushUiEvents();
    test.check(parts.siteList->isEnabled() && parts.siteList->hasFocus(),
               "after a failure, the site should be a key away again");
}

OPENSCP_TEST(testDismissingTheOpenQuestionOpensNothing, test) {
    // Esc used to count as "Open file", also for a file just downloaded.
    configureMainWindowSettings(settingsRootPath);
    TemporaryDir folder;
    QFile program(folder.filePath(QStringLiteral("setup.exe")));
    test.check(program.open(QIODevice::WriteOnly), "the file should be there");
    program.close();
    OpenedFiles opened;
    MainWindow window;
    const auto parts = focusParts(window);
    const auto *files =
        qobject_cast<const QFileSystemModel *>(parts.leftView->model());
    test.check(files != nullptr, "the left panel should list local files");
    if (!files)
        return;
    const auto answer = [&](const std::function<void(QMessageBox *)> &press) {
        bool asked = false;
        QTimer::singleShot(0, &window, [&] {
            auto *question =
                qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            asked = question != nullptr;
            if (question)
                press(question);
        });
        emit parts.leftView->activated(files->index(program.fileName()));
        return asked;
    };
    test.check(answer([](QMessageBox *question) {
                   QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape,
                                    Qt::NoModifier);
                   QApplication::sendEvent(question, &escape);
               }) &&
                   opened.count == 0,
               "Esc should leave the file alone");
    test.check(answer([](QMessageBox *question) {
                   for (QAbstractButton *button : question->buttons()) {
                       if (button->text() == QStringLiteral("Open file"))
                           button->click();
                   }
               }) &&
                   opened.count == 1,
               "\"Open file\" should still open it");
}

// It said "OpenSCP — local/local (click Connect for remote)".
OPENSCP_TEST(testDisconnectedWindowIsTitledOpenSCP, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    test.check(window.windowTitle() == QStringLiteral("OpenSCP"),
               "a window without a connection should only say OpenSCP: " +
                   window.windowTitle().toStdString());
}

OPENSCP_TEST(testUpdateMenuIsManualByDefault, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    auto *manual =
        window.findChild<QAction *>(QStringLiteral("checkForUpdatesAction"));
    auto *automatic =
        window.findChild<QAction *>(QStringLiteral("automaticUpdatesAction"));
    test.check(manual && automatic && automatic->isCheckable() &&
                   !automatic->isChecked(),
               "update checks expose an explicit manual action and default to "
               "no automatic requests");
    openscpui::AppSettings().setValue(
        openscpui::settingskeys::kUpdateAutomaticChecks, true);
    MainWindow restored;
    automatic =
        restored.findChild<QAction *>(QStringLiteral("automaticUpdatesAction"));
    test.check(automatic && automatic->isChecked(),
               "restore the user's update-check preference");
    automatic->setChecked(false);
    test.check(
        !openscpui::AppSettings()
             .value(openscpui::settingskeys::kUpdateAutomaticChecks)
             .toBool(),
        "turning off checks persists without requiring a network request");
}

#ifdef Q_OS_WIN
OPENSCP_TEST(testWindowsMenuBarHasNoApplicationMenu, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    auto *check =
        window.findChild<QAction *>(QStringLiteral("checkForUpdatesAction"));
    auto *automatic =
        window.findChild<QAction *>(QStringLiteral("automaticUpdatesAction"));
    QStringList visibleMenus;
    QMenu *updatesMenu = nullptr;
    for (QAction *menuAction : window.menuBar()->actions()) {
        QMenu *menu = menuAction->menu();
        if (!menu || !menuAction->isVisible())
            continue;
        visibleMenus.push_back(menu->title());
        if (menu->actions().contains(check) &&
            menu->actions().contains(automatic))
            updatesMenu = menu;
    }
    test.check(visibleMenus == QStringList{QStringLiteral("&File"),
                                           QStringLiteral("&Help")},
               "Windows should show File and Help, without an OpenSCP menu");
    test.check(updatesMenu && updatesMenu->title() == QStringLiteral("&Help"),
               "the update actions should move to Help on Windows");
}
#endif

OPENSCP_TEST(testMenusHaveDistinctAccessKeys, test) {
#ifdef Q_OS_MACOS
    test.skip("macOS menus have no access keys");
#else
    // Alt+F did not open File, and no menu item had a letter of its own.
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    QList<QKeySequence> menuKeys;
    for (QAction *menuAction : window.menuBar()->actions()) {
        QMenu *menu = menuAction->menu();
        if (!menu || !menuAction->isVisible())
            continue;
        const QKeySequence menuKey = QKeySequence::mnemonic(menu->title());
        test.check(!menuKey.isEmpty() && !menuKeys.contains(menuKey),
                   "the menu " + menu->title().toStdString() +
                       " should have an access key of its own");
        menuKeys.push_back(menuKey);
        QList<QKeySequence> itemKeys;
        for (QAction *action : menu->actions()) {
            if (action->isSeparator() || !action->isVisible())
                continue;
            const QKeySequence itemKey = QKeySequence::mnemonic(action->text());
            test.check(!itemKey.isEmpty() && !itemKeys.contains(itemKey),
                       "the item " + action->text().toStdString() + " of " +
                           menu->title().toStdString() +
                           " should have an access key of its own");
            test.check(!action->toolTip().contains(QLatin1Char('&')),
                       "the tooltip of " + action->text().toStdString() +
                           " should not show the access key marker");
            itemKeys.push_back(itemKey);
        }
    }
#endif
}

OPENSCP_TEST(testSettingsAndQuitHaveShortcutsOnEveryPlatform, test) {
    // Qt has no standard shortcut for either on Windows.
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    auto *settings =
        window.findChild<QAction *>(QStringLiteral("settingsAction"));
    auto *quit = window.findChild<QAction *>(QStringLiteral("quitAction"));
    test.check(settings && !settings->shortcut().isEmpty(),
               "Settings should have a keyboard shortcut");
    // Alone, it left most keyboards without one.
    test.check(settings &&
                   settings->shortcut() != QKeySequence(Qt::Key_Settings),
               "its menu should not show the Settings key");
    test.check(quit && !quit->shortcut().isEmpty(),
               "Quit should have a keyboard shortcut");
}

OPENSCP_TEST(testCloseCancelsAuthenticationBeforeUiDispatch, test) {
    auto window = std::make_unique<MainWindow>();
    openscpui::SessionController *session = nullptr;
    for (QObject *child : window->children()) {
        if (auto *controller =
                dynamic_cast<openscpui::SessionController *>(child))
            session = controller;
    }
    test.check(session != nullptr,
               "main window should own its session controller");
    if (!session)
        return;
    auto canceled = std::make_shared<std::atomic<bool>>(false);
    test.check(session->beginConnection(canceled),
               "shutdown fixture should begin a connection");
    const auto token = session->connectionStopToken();
    std::promise<bool> result;
    auto finished = result.get_future();
    QThreadPool::globalInstance()->start(
        [parent = window.get(), token, &result] {
            QString answer;
            result.set_value(openscpui::requestAuthenticationInput(
                parent, token, QStringLiteral("Authentication"),
                QStringLiteral("OTP"), QLineEdit::Password, answer));
        });
    test.check(finished.wait_for(std::chrono::milliseconds(100)) ==
                   std::future_status::timeout,
               "authentication should wait while the UI does not dispatch its "
               "queued prompt");
    window.reset(); // Cancels and joins the actual pool without pumping UI
                    // events.
    test.check(
        finished.wait_for(std::chrono::milliseconds(500)) ==
                std::future_status::ready &&
            !finished.get() && canceled->load(),
        "window destruction must cancel authentication and join its worker");
    flushUiEvents();
}

OPENSCP_TEST(testMainWindowSplitterPreservesAnEvenPanelResize, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.resize(900, 560);
    window.show();
    flushUiEvents();

    auto *splitter = window.centralWidget()->findChild<QSplitter *>();
    test.check(splitter && splitter->count() == 2,
               "the main window should expose its two-panel splitter");
    if (!splitter || splitter->count() != 2)
        return;

    const QList<int> initialSizes = splitter->sizes();
    test.check(qAbs(initialSizes[0] - initialSizes[1]) <= 2,
               "the default file panels should start with an even split");

#ifdef Q_OS_MACOS
    // Only macOS hides idle scroll bars.
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.leftView && parts.rightView,
               "the splitter regression should use both file panels");
    if (!parts.leftView || !parts.rightView)
        return;
    showLocalFolderOnTheRight(window);

    const bool scrollBarsHidden = openscp::testsupport::waitUntil(
        [&parts] {
            return parts.leftView->verticalScrollBarPolicy() ==
                       Qt::ScrollBarAlwaysOff &&
                   parts.rightView->verticalScrollBarPolicy() ==
                       Qt::ScrollBarAlwaysOff;
        },
        std::chrono::milliseconds(3000));
    test.check(scrollBarsHidden,
               "the file-panel scrollbars should auto-hide in the main window");

    const QList<int> sizesAfterScrollBarsHide = splitter->sizes();
    test.check(
        qAbs(sizesAfterScrollBarsHide[0] - sizesAfterScrollBarsHide[1]) <= 2,
        "auto-hiding scrollbars should not change the panel split");
#endif

    QSplitterHandle *handle = splitter->handle(1);
    // A thin line that can be grabbed from a little beside it.
    test.check(handle && handle->width() >= 5 &&
                   handle->cursor().shape() == Qt::SplitHCursor,
               "the panel divider should provide a usable resize-cursor area");

    window.resize(1300, 760);
    flushUiEvents();
    const QList<int> resizedSizes = splitter->sizes();
    test.check(
        qAbs(resizedSizes[0] - resizedSizes[1]) <= 2,
        "an even panel split should remain even when the window resizes");
}

OPENSCP_TEST(testMainWindowPreservesAnExplicitPanelSplit, test) {
    configureMainWindowSettings(settingsRootPath);
    QList<int> expectedSizes;
    {
        MainWindow window;
        window.resize(1000, 600);
        window.show();
        flushUiEvents();

        auto *splitter = window.centralWidget()->findChild<QSplitter *>();
        test.check(
            splitter && splitter->count() == 2,
            "the custom-layout fixture should expose the panel splitter");
        if (!splitter || splitter->count() != 2)
            return;

        splitter->setSizes({350, 650});
        flushUiEvents();
        expectedSizes = splitter->sizes();
        window.close();
        flushUiEvents();
    }

    MainWindow restoredWindow;
    restoredWindow.show();
    flushUiEvents();
    auto *restoredSplitter =
        restoredWindow.centralWidget()->findChild<QSplitter *>();
    test.check(restoredSplitter && restoredSplitter->count() == 2,
               "the restored window should expose the panel splitter");
    if (!restoredSplitter || restoredSplitter->count() != 2)
        return;

    const QList<int> restoredSizes = restoredSplitter->sizes();
    const double expectedRatio = static_cast<double>(expectedSizes[0]) /
                                 (expectedSizes[0] + expectedSizes[1]);
    const double restoredRatio = static_cast<double>(restoredSizes[0]) /
                                 (restoredSizes[0] + restoredSizes[1]);
    test.check(qAbs(restoredRatio - expectedRatio) < 0.01,
               "an explicitly adjusted panel split should remain persisted");
}

OPENSCP_TEST(testMainToolbarCannotBeLost, test) {
    // A right click on the toolbar offered to hide it, and nothing in the
    // application could show it again.
    configureMainWindowSettings(settingsRootPath);
    const auto mainToolbar = [](const MainWindow &window) {
        for (auto *toolbar : window.findChildren<QToolBar *>())
            if (window.toolBarArea(toolbar) == Qt::TopToolBarArea)
                return toolbar;
        return static_cast<QToolBar *>(nullptr);
    };
    {
        MainWindow window;
        window.show();
        flushUiEvents();
        QToolBar *toolbar = mainToolbar(window);
        test.check(toolbar, "the window should have its main toolbar");
        if (!toolbar)
            return;
        const QPoint center = toolbar->rect().center();
        QContextMenuEvent rightClick(QContextMenuEvent::Mouse, center,
                                     toolbar->mapToGlobal(center));
        QApplication::sendEvent(toolbar, &rightClick);
        test.check(!QApplication::activePopupWidget(),
                   "a right click should not offer to hide the toolbar");
        if (QWidget *popup = QApplication::activePopupWidget())
            popup->close();
        // As earlier versions left it.
        toolbar->hide();
        window.close();
        flushUiEvents();
    }
    MainWindow restored;
    restored.show();
    flushUiEvents();
    const QToolBar *toolbar = mainToolbar(restored);
    test.check(toolbar && toolbar->isVisible(),
               "a toolbar hidden by an earlier version should come back");
}

OPENSCP_TEST(testMainWindowTraversesItsCompleteVisibleFocusOrder, test) {
    configureMainWindowSettings(settingsRootPath);
    SiteEntry site;
    site.siteId = QStringLiteral("site-staging");
    site.name = QStringLiteral("Staging");
    site.opt.host = "staging.example";
    test.check(static_cast<bool>(SavedSitesPersistence::saveSites({site})),
               "the right panel needs a saved site");
    MainWindow window;
    window.resize(760, 520);
    window.show();
    flushUiEvents();

    const MainWindowFocusParts parts = focusParts(window);
    test.check(hasAllFocusParts(parts),
               "the production MainWindow should expose its focus landmarks");
    if (!hasAllFocusParts(parts))
        return;

    const auto traverse = [&](const QList<QWidget *> &expected) {
        QWidget *receiver = QApplication::focusWidget();
        if (!receiver || receiver->window() != &window)
            receiver = &window;
        for (QWidget *expectedWidget : expected) {
            sendTab(receiver);
            test.check(QApplication::focusWidget() == expectedWidget,
                       "Tab should follow the complete MainWindow focus order");
            receiver = expectedWidget;
        }
        sendTab(receiver);
        test.check(QApplication::focusWidget() == expected.first(),
                   "the complete MainWindow focus order should wrap once");
    };
    const QList<QWidget *> withSites = expectedFocusOrder(parts);
    test.check(withSites.contains(parts.siteList) &&
                   !withSites.contains(parts.rightView),
               "the saved sites should be in the focus order");
    if (withSites.isEmpty())
        return;
    traverse(withSites);

    showLocalFolderOnTheRight(window);
    // Narrow enough that the buttons after the path do not fit.
    parts.rightToolbar->setMaximumWidth(160);
    flushUiEvents();
    QToolButton *overflow =
        openscpui::toolbarPopupExtensionButton(parts.rightToolbar);
    test.check(overflow && overflow->isVisible(),
               "the real focus order should include a dynamic overflow");

    const QList<QWidget *> expected = expectedFocusOrder(parts);
    QWidget *connectButton =
        parts.mainToolbar->widgetForAction(parts.connectAction);
    test.check(!expected.isEmpty() && expected.first() == connectButton &&
                   expected.contains(parts.leftPath->focusProxy()) &&
                   expected.contains(parts.leftView) &&
                   expected.contains(parts.showSites) &&
                   expected.contains(parts.rightPath->focusProxy()) &&
                   expected.contains(parts.rightView) &&
                   expected.contains(overflow),
               "the focus sequence should cover Connect, both panels and "
               "overflow controls");
    if (expected.isEmpty())
        return;
    // From the last one, as the traversal of a window that just opened does.
    expected.last()->setFocus();
    traverse(expected);
}

OPENSCP_TEST(testForeignStagingDropCopiesWithoutDeleting, test) {
    TemporaryDir temporary;
    configureMainWindowSettings(settingsRootPath);
    // Another application can start a drag with OpenSCP's staging type; its
    // folder is copied like any other, never deleted afterwards.
    const QString batch =
        QDir(QDir(settingsRootPath).filePath(QStringLiteral("staging")))
            .filePath(openscpui::newStagingBatchName());
    const QString payload = QDir(batch).filePath(QStringLiteral("payload.txt"));
    const QString destination =
        QDir(temporary.path()).filePath(QStringLiteral("destination"));
    QFile payloadFile(payload);
    const bool created = QDir().mkpath(batch) && QDir().mkpath(destination) &&
                         payloadFile.open(QIODevice::WriteOnly) &&
                         payloadFile.write("data") == 4;
    test.check(created, "the staging drop fixture should be created");
    if (!created)
        return;
    payloadFile.close();

    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.leftPath && parts.leftView,
               "the staging drop needs the local panel");
    if (!parts.leftPath || !parts.leftView)
        return;
    if (!openFolder(test, parts.leftPath, destination))
        return;
    flushUiEvents();

    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(payload)});
    mime.setData(QByteArrayLiteral("application/x-openscp-staging-batch"),
                 batch.toUtf8());
    QDropEvent drop(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton,
                    Qt::NoModifier);
    // QApplication delivers a drop only to the target of a drag in progress,
    // so the panel's filter gets it directly, as a real drop would reach it.
    static_cast<QObject &>(window).eventFilter(parts.leftView->viewport(),
                                               &drop);

    const QString copied =
        QDir(destination).filePath(QStringLiteral("payload.txt"));
    test.check(openscp::testsupport::waitUntil(
                   [&] { return QFileInfo::exists(copied); },
                   std::chrono::milliseconds(5000)),
               "the dropped file should be copied");
    QThreadPool::globalInstance()->waitForDone(5000);
    test.check(!openscp::testsupport::waitUntil(
                   [&] { return !QFileInfo::exists(batch); },
                   std::chrono::milliseconds(1500)),
               "a staging folder from a foreign drag should not be deleted");
}

OPENSCP_TEST(testLocalDropsAskBeforeReplacingWhatIsThere, test) {
    TemporaryDir temporary;
    configureMainWindowSettings(settingsRootPath);
    const QDir root(temporary.path());
    const auto write = [](const QString &path, const QByteArray &data) {
        QFile file(path);
        return QDir().mkpath(QFileInfo(path).absolutePath()) &&
               file.open(QIODevice::WriteOnly) &&
               file.write(data) == data.size();
    };
    const auto read = [](const QString &path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };
    const QString leftReport = root.filePath(QStringLiteral("left/report.txt"));
    const QString leftOnly =
        root.filePath(QStringLiteral("left/src/local-only.txt"));
    const QString rightReport =
        root.filePath(QStringLiteral("right/report.txt"));
    const bool created =
        write(root.filePath(QStringLiteral("source/report.txt")), "dropped") &&
        write(root.filePath(QStringLiteral("source/src/other.txt")), "other") &&
        write(leftReport, "left edit") && write(leftOnly, "kept") &&
        write(rightReport, "right edit");
    test.check(created, "the local drop fixture should be created");
    if (!created)
        return;

    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.leftPath && parts.rightPath && parts.leftView &&
                   parts.rightView,
               "the local drop needs both local panels");
    if (!parts.leftPath || !parts.rightPath || !parts.leftView ||
        !parts.rightView)
        return;
    if (!openFolder(test, parts.leftPath,
                    root.filePath(QStringLiteral("left"))) ||
        !openFolder(test, parts.rightPath,
                    root.filePath(QStringLiteral("right"))))
        return;
    flushUiEvents();

    // Answers every prompt with `answer` and keeps its text and its buttons.
    QStringList prompts;
    QStringList offered;
    QMessageBox::StandardButton answer = QMessageBox::No;
    QTimer answerer;
    answerer.setInterval(10);
    QObject::connect(&answerer, &QTimer::timeout, &window, [&] {
        if (auto *box = qobject_cast<QMessageBox *>(
                QApplication::activeModalWidget())) {
            prompts.push_back(wordsOf(*box));
            offered.clear();
            for (const QAbstractButton *button : box->buttons())
                offered.push_back(button->text());
            offered.sort();
            box->done(answer);
        }
    });
    answerer.start();
    const auto drop = [&](DragAwareTreeView *view, const QStringList &paths) {
        QList<QUrl> urls;
        for (const QString &path : paths)
            urls.push_back(QUrl::fromLocalFile(path));
        QMimeData mime;
        mime.setUrls(urls);
        QDropEvent event(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton,
                         Qt::NoModifier);
        static_cast<QObject &>(window).eventFilter(view->viewport(), &event);
    };
    // macOS ends the path of a dropped folder with "/". Its name was then
    // empty, and it replaced the folder that the panel shows.
    const QStringList dropped{
        root.filePath(QStringLiteral("source/report.txt")),
        root.filePath(QStringLiteral("source/src/"))};

    drop(parts.leftView, dropped);
    test.check(
        openscp::testsupport::waitUntil([&] { return prompts.size() == 2; },
                                        std::chrono::milliseconds(3000)),
        "a drop on the left panel should ask about each entry there");
    test.check(prompts.size() == 2 &&
                   !prompts[0].contains(QStringLiteral("deletes")) &&
                   prompts[1].contains(QStringLiteral("“src”")) &&
                   prompts[1].contains(QStringLiteral("deletes")),
               "the prompt for a folder should say that replacing it "
               "deletes what only it holds");
    test.check(offered == QStringList({QStringLiteral("Overwrite"),
                                       QStringLiteral("Overwrite all"),
                                       QStringLiteral("Skip"),
                                       QStringLiteral("Skip all")}),
               "the buttons should say what they do: " +
                   offered.join(QStringLiteral(", ")).toStdString());
    // With every entry declined, the result shows at once; a copy that went
    // ahead anyway would run later, after the files were read here.
    const auto declinedResult = [&](int skipped) {
        return openscp::testsupport::waitUntil(
            [&] {
                return lastAction(window) ==
                       QStringLiteral("Skipped %1 items").arg(skipped);
            },
            std::chrono::milliseconds(3000));
    };
    test.check(declinedResult(2) && read(leftReport) == "left edit" &&
                   QFileInfo::exists(leftOnly),
               "declining should leave the left panel's entries alone");

    prompts.clear();
    drop(parts.rightView, {root.filePath(QStringLiteral("source/report.txt"))});
    test.check(
        openscp::testsupport::waitUntil([&] { return prompts.size() == 1; },
                                        std::chrono::milliseconds(3000)) &&
            declinedResult(1) && read(rightReport) == "right edit",
        "a drop on the local right panel should ask too");
    test.check(offered == QStringList({QStringLiteral("Overwrite"),
                                       QStringLiteral("Skip")}),
               "one file should not offer to answer for all of them: " +
                   offered.join(QStringLiteral(", ")).toStdString());

    prompts.clear();
    answer = QMessageBox::YesToAll;
    drop(parts.leftView, dropped);
    test.check(openscp::testsupport::waitUntil(
                   [&] {
                       return read(leftReport) == "dropped" &&
                              QFileInfo::exists(root.filePath(
                                  QStringLiteral("left/src/other.txt")));
                   },
                   std::chrono::milliseconds(5000)) &&
                   prompts.size() == 2 && !QFileInfo::exists(leftOnly),
               "accepting for all the files should still ask about the folder");

    // Neither was there to ask about when the drop began.
    prompts.clear();
    const QString twin = root.filePath(QStringLiteral("left/twin.txt"));
    const QStringList twins{root.filePath(QStringLiteral("one/twin.txt")),
                            root.filePath(QStringLiteral("two/twin.txt"))};
    test.check(write(twins[0], "first") && write(twins[1], "second"),
               "two folders should have a file with the same name");
    const auto onlyFirstCopied = [&] {
        return openscp::testsupport::waitUntil([&] {
                   return lastAction(window).startsWith(QStringLiteral(
                       "Copied 1 items, 1 failed. There is already something "
                       "with that name."));
               }) &&
               read(twin) == "first";
    };
    drop(parts.leftView, twins);
    test.check(onlyFirstCopied() && prompts.isEmpty(),
               "the second file should not replace the first");

    // The first replaces what is there now, but the second still does not.
    lastActionCell(window)->setContent({}, {});
    test.check(write(twin, "older"), "the target should exist this time");
    drop(parts.leftView, twins);
    test.check(onlyFirstCopied() && prompts.size() == 1,
               "agreeing to replace a file should cover one copy");

    // These two have one target only on a disk that ignores case. The second
    // file replaced the first there on Linux.
    lastActionCell(window)->setContent({}, {});
    const QString upper = root.filePath(QStringLiteral("one/TWIN.txt"));
    test.check(write(upper, "upper"), "the case of a name should change");
    drop(parts.leftView, {upper, twins[1]});
    test.check(
        openscp::testsupport::waitUntil([&] {
            return lastAction(window).startsWith(QStringLiteral("Copied"));
        }) &&
            read(root.filePath(QStringLiteral("left/TWIN.txt"))) == "upper",
        "a file should not replace one that differs in case");
}

OPENSCP_TEST(testPanelsRefuseDragsWithoutLocalFiles, test) {
    // Text, a web link or an Outlook attachment has no path to copy; dropped
    // on the left panel, it downloaded what the remote panel had selected.
    TemporaryDir temporary;
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.leftView && parts.rightView, "the drag needs both panels");
    if (!parts.leftView || !parts.rightView)
        return;

    const auto accepted = [&](DragAwareTreeView *view, const QMimeData &mime,
                              QEvent::Type type) {
        if (type == QEvent::DragEnter) {
            QDragEnterEvent event(QPoint(10, 10), Qt::CopyAction, &mime,
                                  Qt::LeftButton, Qt::NoModifier);
            static_cast<QObject &>(window).eventFilter(view->viewport(),
                                                       &event);
            return event.isAccepted();
        }
        QDropEvent event(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton,
                         Qt::NoModifier, type);
        static_cast<QObject &>(window).eventFilter(view->viewport(), &event);
        return event.isAccepted();
    };
    QMimeData text;
    text.setText(QStringLiteral("selected words"));
    QMimeData link;
    link.setUrls({QUrl(QStringLiteral("https://example.com/report.pdf"))});
    QMimeData attachment;
    attachment.setData(
        QStringLiteral(
            "application/x-qt-windows-mime;value=\"FileGroupDescriptorW\""),
        QByteArray(4, '\0'));
    QMimeData files;
    files.setUrls({QUrl::fromLocalFile(temporary.path())});

    for (DragAwareTreeView *view : {parts.leftView, parts.rightView}) {
        for (const QMimeData *mime : {&text, &link, &attachment}) {
            test.check(!accepted(view, *mime, QEvent::DragEnter) &&
                           !accepted(view, *mime, QEvent::Drop),
                       "a panel should refuse a drag without local files");
        }
        test.check(accepted(view, files, QEvent::DragEnter),
                   "a panel should take local files");
    }
    accepted(parts.leftView, attachment, QEvent::DragEnter);
    test.check(window.statusBar()->currentMessage().contains(
                   QStringLiteral("e-mail attachments")),
               "a dragged attachment should say why it cannot be dropped");
}

// Nothing told which panel the commands act on.
OPENSCP_TEST(testThePanelInUseHasTheColorOfItsSide, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    auto *left = window.findChild<QWidget *>(QStringLiteral("leftPanelHeader"));
    auto *right =
        window.findChild<QWidget *>(QStringLiteral("rightPanelHeader"));
    test.check(left && right && hasAllFocusParts(parts),
               "each panel should have its header");
    if (!left || !right || !hasAllFocusParts(parts))
        return;
    const auto band = [](QWidget *header) {
        return header->grab().toImage().pixelColor(2, 2);
    };
    const QColor inUse = band(left);
    const QColor idle = band(right);
    test.check(inUse != idle, "the panel in use should stand out");
    parts.sites->setFocus();
    flushUiEvents();
    test.check(band(left) == inUse && band(right) == idle,
               "the saved sites have no files for the commands to act on");
    showLocalFolderOnTheRight(window);
    parts.leftView->setFocus();
    // The path is part of its panel as well.
    parts.rightPath->setFocus();
    flushUiEvents();
    test.check(band(right) == inUse && band(left) == idle,
               "the color should follow the focus to the other panel");
    parts.mainToolbar->widgetForAction(parts.connectAction)->setFocus();
    flushUiEvents();
    test.check(band(right) == inUse,
               "the panel used last should keep it while the focus is out");
}

OPENSCP_TEST(testTheLocalPanelSaysTheRoomLeft, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    const auto *header =
        window.findChild<QWidget *>(QStringLiteral("leftPanelHeader"));
    test.check(header != nullptr, "the left panel should have its header");
    if (!header)
        return;
    QLabel *space = header->findChildren<QLabel *>().constLast();
    const auto saysIt = [space] {
        return openscp::testsupport::waitUntil(
            [space] { return space->text().endsWith(QStringLiteral(" free")); },
            std::chrono::milliseconds(5000));
    };
    test.check(saysIt(), "the header should say what is free on the disk: " +
                             space->text().toStdString());

    // Closing the window waits for the global pool, so a network disk that
    // does not answer must not hold a thread of it.
    QThreadPool &pool = *QThreadPool::globalInstance();
    const int threads = pool.maxThreadCount();
    QSemaphore answered;
    pool.waitForDone();
    pool.setMaxThreadCount(1);
    pool.start([&answered] { answered.acquire(); });
    space->clear();
    emit qApp->applicationStateChanged(Qt::ApplicationActive);
    test.check(saysIt(), "the disk should be asked outside of the global pool");
    // Until the disk of a folder answers, what was said may be of another one.
    emit qApp->applicationStateChanged(Qt::ApplicationActive);
    emit qApp->applicationStateChanged(Qt::ApplicationActive);
    test.check(space->text().isEmpty(),
               "what is free on another disk should not stay: " +
                   space->text().toStdString());
    test.check(saysIt(), "and once it answers it should be told");
    answered.release();
    pool.setMaxThreadCount(threads);
}

// The status bar said "Ready", and "Left: …" or "Right: …" after each
// navigation, instead of what the panels hold.
OPENSCP_TEST(testEachPanelCountsWhatItHolds, test) {
    TemporaryDir temporary;
    const QDir root(temporary.path());
    const auto write = [&](const QString &name, int size) {
        QFile file(root.filePath(name));
        return file.open(QIODevice::WriteOnly) &&
               file.write(QByteArray(size, 'x')) == size;
    };
    test.check(root.mkdir(QStringLiteral("assets")) &&
                   write(QStringLiteral("a.txt"), 3) &&
                   write(QStringLiteral("b.txt"), 5),
               "the panel needs its entries");
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    auto *summary =
        window.findChild<QLabel *>(QStringLiteral("leftPanelSummary"));
    auto *other =
        window.findChild<QLabel *>(QStringLiteral("rightPanelSummary"));
    auto *model =
        parts.leftView
            ? qobject_cast<QFileSystemModel *>(parts.leftView->model())
            : nullptr;
    test.check(summary && other && parts.leftPath && parts.rightPath && model,
               "each panel should have its summary");
    if (!summary || !other || !parts.leftPath || !parts.rightPath || !model)
        return;
    parts.leftPath->pathRequested(root.path());
    const auto shows = [&](const QString &expected) {
        return openscp::testsupport::waitUntil(
            [&] { return summary->text() == expected; },
            std::chrono::milliseconds(5000));
    };
    test.check(shows(QStringLiteral("3 items")),
               "the folder's entries should be counted: " +
                   summary->text().toStdString());

    QItemSelectionModel *selection = parts.leftView->selectionModel();
    const auto select = [&](const QString &name) {
        selection->select(model->index(root.filePath(name)),
                          QItemSelectionModel::Select |
                              QItemSelectionModel::Rows);
    };
    select(QStringLiteral("a.txt"));
    select(QStringLiteral("b.txt"));
    test.check(
        shows(
            QStringLiteral("3 items, 2 selected (%1)").arg(formatByteSize(8))),
        "selected files should be counted with their size: " +
            summary->text().toStdString());
    selection->clearSelection();
    select(QStringLiteral("assets"));
    test.check(shows(QStringLiteral("3 items, 1 selected")),
               "a folder alone should have no size: " +
                   summary->text().toStdString());
    select(QStringLiteral("b.txt"));
    test.check(
        shows(
            QStringLiteral("3 items, 2 selected (%1)").arg(formatByteSize(5))),
        "rows selected apart should be counted together: " +
            summary->text().toStdString());

    window.statusBar()->showMessage(QStringLiteral("Copied: 1"), 60000);
    parts.rightPath->pathRequested(root.filePath(QStringLiteral("assets")));
    test.check(openscp::testsupport::waitUntil(
                   [&] { return other->text() == QStringLiteral("0 items"); },
                   std::chrono::milliseconds(5000)),
               "the other panel should count its own: " +
                   other->text().toStdString());
    test.check(summary->isVisible() &&
                   summary->text().startsWith(QStringLiteral("3 items, 2")),
               "neither the other panel nor a message should replace it");
}

// How an action ended was gone in a few seconds, and nothing told when it was.
OPENSCP_TEST(testTheStatusBarKeepsWhatWasDoneLast, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const auto *protocol =
        window.findChild<QWidget *>(QStringLiteral("protocolCell"));
    const auto *connection =
        window.findChild<QWidget *>(QStringLiteral("connectionTimeCell"));
    test.check(protocol && !protocol->isVisible() && connection &&
                   connection->isVisible() &&
                   connection->findChild<QLabel *>()->text() ==
                       QStringLiteral("Not connected"),
               "without a connection it should only say so");

    window.resetMainWindowLayoutToDefaults();
    const QString restored = QStringLiteral("Restored the window layout");
    const QLabel *when = lastActionCell(window)->findChildren<QLabel *>().at(1);
    test.check(lastAction(window) == restored && when->isVisible() &&
                   !when->text().isEmpty(),
               "it should say what was done and when: " +
                   lastAction(window).toStdString());
    const QString message =
        QStringLiteral("Select on the right what you want to download");
    window.statusBar()->showMessage(message, 60000);
    test.check(lastAction(window) == message && !when->isVisible(),
               "a message of the moment should be read in its place");
    window.statusBar()->clearMessage();
    test.check(lastAction(window) == restored && when->isVisible(),
               "what was done last should be back after the message");
}

// A failed transfer was told twice, once above the other.
OPENSCP_TEST(testAFailedTransferIsToldInOnePlace, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    auto *strip = window.findChild<openscpui::TransferStrip *>();
    test.check(strip && !strip->isVisible(),
               "without transfers the panels should have the whole window");
    if (!strip)
        return;
    window.resetMainWindowLayoutToDefaults();
    const QString before = lastAction(window);
    const openscpui::ActionReport failure{
        QStringLiteral("Could not upload report.txt"),
        openscpui::ActionResult::Failed, QStringLiteral("permission denied")};
    strip->setOutcome(failure);
    test.check(strip->isVisible() && lastAction(window).isEmpty(),
               "the status bar should leave it to the notice");
    const MainWindowFocusParts parts = focusParts(window);
    QWidget *connectButton =
        parts.mainToolbar->widgetForAction(parts.connectAction);
    connectButton->setFocus();
    QWidget *dismiss = strip->keyboardFocusWidgets().constLast();
    sendTab(connectButton, false);
    test.check(QApplication::focusWidget() == dismiss,
               "the keyboard should reach the notice after everything else");
    static_cast<QToolButton *>(dismiss)->click();
    test.check(!strip->isVisible() && lastAction(window) == before &&
                   QApplication::focusWidget() == parts.leftView,
               "once dismissed, the panel in use should have the focus");

    strip->setOutcome(failure);
    strip->findChild<QPushButton *>()->click();
    const auto *queue = window.findChild<TransferQueueDialog *>();
    test.check(queue && queue->isVisible(),
               "the notice should lead to the transfers");
    test.check(!strip->isVisible() && lastAction(window) == before,
               "and be over once they are in view: " +
                   lastAction(window).toStdString());
}

OPENSCP_TEST(testLocalCopyResultStaysInTheStatusBar, test) {
    // Refreshing the panels after a copy, move or deletion showed "Left: …"
    // and "Right: …" over its result, failures included.
    TemporaryDir temporary;
    configureMainWindowSettings(settingsRootPath);
    const QDir root(temporary.path());
    const QString source = root.filePath(QStringLiteral("report.txt"));
    QFile file(source);
    const bool created =
        QDir().mkpath(root.filePath(QStringLiteral("left"))) &&
        QDir().mkpath(root.filePath(QStringLiteral("right"))) &&
        file.open(QIODevice::WriteOnly) && file.write("data") == 4;
    test.check(created, "the copy needs a file and the folders of the panels");
    if (!created)
        return;
    file.close();

    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.leftPath && parts.rightPath && parts.rightView,
               "the copy needs both local panels");
    if (!parts.leftPath || !parts.rightPath || !parts.rightView)
        return;
    if (!openFolder(test, parts.leftPath,
                    root.filePath(QStringLiteral("left"))) ||
        !openFolder(test, parts.rightPath,
                    root.filePath(QStringLiteral("right"))))
        return;
    flushUiEvents();

    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(source)});
    QDropEvent drop(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton,
                    Qt::NoModifier);
    static_cast<QObject &>(window).eventFilter(parts.rightView->viewport(),
                                               &drop);
    const auto copied = [&] {
        return lastAction(window) == QStringLiteral("Copied report.txt");
    };
    test.check(openscp::testsupport::waitUntil(copied,
                                               std::chrono::milliseconds(5000)),
               "the copy should finish");
    flushUiEvents();
    test.check(copied() && window.statusBar()->currentMessage().isEmpty(),
               "the copy's result should stay in the status bar: " +
                   lastAction(window).toStdString());
}

OPENSCP_TEST(testALocalCopyCanBeCanceledFromItsProgress, test) {
    // A long local copy showed no progress, and only closing the window
    // could stop it.
    TemporaryDir temporary;
    configureMainWindowSettings(settingsRootPath);
    const QDir root(temporary.path());
    const QString right = root.filePath(QStringLiteral("right"));
    const QString source = root.filePath(QStringLiteral("tree"));
    const bool created = QDir().mkpath(root.filePath(QStringLiteral("left"))) &&
                         QDir().mkpath(right) && QDir().mkpath(source);
    test.check(created, "the copy needs its folders");
    if (!created)
        return;
    // Enough files that the copy is still running when it is canceled.
    for (int index = 0; index < 2000; ++index) {
        QFile file(
            QDir(source).filePath(QStringLiteral("file-%1.txt").arg(index)));
        if (!file.open(QIODevice::WriteOnly) || file.write("data") != 4) {
            test.check(false, "the copy needs its files");
            return;
        }
    }

    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.leftPath && parts.rightPath && parts.rightView,
               "the copy needs both local panels");
    if (!parts.leftPath || !parts.rightPath || !parts.rightView)
        return;
    if (!openFolder(test, parts.leftPath,
                    root.filePath(QStringLiteral("left"))) ||
        !openFolder(test, parts.rightPath, right))
        return;
    flushUiEvents();

    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(source)});
    QDropEvent drop(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton,
                    Qt::NoModifier);
    static_cast<QObject &>(window).eventFilter(parts.rightView->viewport(),
                                               &drop);
    // The copy starts once the drop is over.
    QProgressDialog *progress = nullptr;
    (void)openscp::testsupport::waitUntil(
        [&] {
            progress = window.findChild<QProgressDialog *>(
                QStringLiteral("localOperationProgress"));
            return progress != nullptr;
        },
        std::chrono::milliseconds(3000));
    // The progress and its button go when the copy ends.
    const QPointer<QPushButton> cancel =
        progress ? progress->findChild<QPushButton *>() : nullptr;
    test.check(cancel != nullptr, "a local copy should show its progress");
    if (!cancel)
        return;
    test.check(!progress->windowTitle().isEmpty() && !cancel->isDefault() &&
                   !cancel->autoDefault(),
               "the progress should have a title, and Enter should not "
               "cancel the copy");
    const auto *label = progress->findChild<QLabel *>();
    test.check(label && label->textFormat() == Qt::PlainText,
               "the progress should show the names of the files as text");
    // Canceled once it has staged some files, the copy stops in the middle
    // of its entry.
    const auto copying = [&right] {
        const QFileInfoList staged = QDir(right).entryInfoList(
            {QStringLiteral(".openscp-stage-*")},
            QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
        return !staged.isEmpty() &&
               !QDir(staged.front().filePath()).isEmpty(QDir::Files);
    };
    const bool started = openscp::testsupport::waitUntil(
        copying, std::chrono::milliseconds(5000));
    test.check(started && cancel, "the copy should start staging its files");
    if (!cancel)
        return;
    cancel->click();
    test.check(openscp::testsupport::waitUntil(
                   [&] {
                       return lastAction(window) ==
                              QStringLiteral("Canceled before finishing");
                   },
                   std::chrono::milliseconds(10000)),
               "the result should say that the copy was canceled, not that it "
               "failed: " +
                   lastAction(window).toStdString());
    test.check(
        QDir(right)
            .entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot)
            .isEmpty(),
        "a canceled copy should leave nothing at its destination");
}

OPENSCP_TEST(testKeptStagingFolderShowsAsItIsNamed, test) {
    // The message is rich text for its link, so a staging folder named with
    // "&" or "<" lost characters or turned into markup.
    QMainWindow window;
    auto *view = new DragAwareTreeView(&window);
    window.setCentralWidget(view);
    const QString folder =
        QDir::tempPath() + QStringLiteral("/R&D <b>kept</b>");
    view->showKeepMessage(folder);
    QString shown;
    for (const QLabel *label : window.findChildren<QLabel *>()) {
        QTextDocument document;
        document.setHtml(label->text());
        if (document.toPlainText().contains(QStringLiteral("R&D")))
            shown = document.toPlainText();
    }
    test.check(shown.contains(folder),
               "the message should show the folder as it is named: " +
                   shown.toStdString());
}

// Exposes the drag that a mouse gesture would start.
class DraggableView final : public DragAwareTreeView {
    public:
    using DragAwareTreeView::startDrag;
};

// Downloads half of a file and then waits to be told to stop.
class HalfwayDownloadClient final : public openscp::MockSftpClient {
    public:
    bool isConnected() const override { return true; }
    bool stat(const std::string &, openscp::FileInfo &info,
              std::string &err) override {
        info.size = 100;
        info.has_size = true;
        err.clear();
        return true;
    }
    bool get(const std::string &, const std::string &, std::string &err,
             std::function<void(std::size_t, std::size_t)> progress,
             std::function<bool()> shouldCancel, bool) override {
        progress(50, 100);
        while (!shouldCancel())
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        err = "Canceled";
        return false;
    }
};

// A computer that stayed awake afterwards would drain its battery.
OPENSCP_TEST(testTheComputerStaysAwakeOnlyDuringTransfers, test) {
    static int awake;
    const auto original = std::exchange(
        openscpui::keepComputerAwake, [](bool keep) { awake = keep ? 1 : 0; });
    TemporaryDir temporary;
    for (const bool wanted : {false, true}) {
        awake = -1;
        configureMainWindowSettings(settingsRootPath);
        openscpui::AppSettings().setValue(
            openscpui::settingskeys::kTransferKeepAwake, wanted);
        MainWindow window;
        auto *transfers = window.findChild<TransferManager *>();
        transfers->setSessionIdentity(QStringLiteral("server"));
        transfers->setConnectionFactory(
            [](std::stop_token,
               std::string &) -> std::unique_ptr<openscp::RemoteClient> {
                return std::make_unique<HalfwayDownloadClient>();
            });
        const quint64 taskId = transfers->enqueueDownload(
            QStringLiteral("/large.bin"),
            temporary.filePath(QStringLiteral("large.bin")));
        test.check(openscp::testsupport::waitUntil(
                       [wanted] { return awake == (wanted ? 1 : 0); }),
                   wanted ? "a transfer should keep the computer awake"
                          : "without the option it should not");
        transfers->cancelTask(taskId);
        test.check(openscp::testsupport::waitUntil([] { return awake == 0; }),
                   "the computer should be free to sleep afterwards");
    }
    openscpui::keepComputerAwake = original;
    configureMainWindowSettings(settingsRootPath);
}

OPENSCP_TEST(testADragBeingPreparedShowsItsProgressAndCanBeGivenUp, test) {
    // The bar stayed at 0 % until the drag started, and disconnecting left the
    // drag waiting for a connection, to start once there was one again.
    configureMainWindowSettings(settingsRootPath);
    RemoteOperationController operations;
    operations.installSession(std::make_unique<HalfwayDownloadClient>());
    TransferManager transfers;
    transfers.setSessionIdentity(QStringLiteral("server"));
    transfers.setConnectionFactory(
        [](std::stop_token,
           std::string &) -> std::unique_ptr<openscp::RemoteClient> {
            return std::make_unique<HalfwayDownloadClient>();
        });
    RemoteModel model;
    openscp::FileInfo file;
    file.name = "large.bin";
    file.size = 100;
    file.has_size = true;
    model.setEntries(QStringLiteral("/"), {file});
    QMainWindow window;
    auto *view = new DraggableView;
    window.setCentralWidget(view);
    view->setModel(&model);
    view->setTransferManager(&transfers);
    view->setRemoteOperationController(&operations);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    window.show();
    flushUiEvents();

    view->selectAll();
    view->startDrag(Qt::CopyAction);
    const auto *bar = view->findChild<QProgressBar *>();
    test.check(bar && openscp::testsupport::waitUntil(
                          [bar] { return bar->value() == 50; }),
               "the bar should follow the file being prepared: " +
                   std::to_string(bar ? bar->value() : -1) + " %");

    view->cancelDragPreparation();
    test.check(bar && !bar->isVisible(),
               "a drag given up should leave the panel free");
    test.check(openscp::testsupport::waitUntil([&transfers] {
                   const auto tasks = transfers.tasksSnapshot();
                   return tasks.size() == 1 &&
                          tasks.first().status ==
                              TransferTask::Status::Canceled;
               }),
               "a drag given up should cancel its downloads");
    window.statusBar()->clearMessage();
    view->startDrag(Qt::CopyAction);
    test.check(window.statusBar()->currentMessage().isEmpty() && bar &&
                   bar->isVisible(),
               "another drag should be possible after giving one up");
    view->cancelDragPreparation();
}

OPENSCP_TEST(testDragOutSaysWhatItLeftOut, test) {
#ifndef _WIN32
    test.skip("only Windows refuses remote names such as CON and a:b");
#else
    // Dragging a remote CON or a:b to Explorer showed "Preparing files…" for
    // an instant and then nothing, and from a folder it left them out
    // without a word.
    configureMainWindowSettings(settingsRootPath);
    QMainWindow window;
    auto *view = new DraggableView;
    window.setCentralWidget(view);
    RemoteModel model;
    openscp::FileInfo reserved;
    reserved.name = "CON";
    openscp::FileInfo colon;
    colon.name = "a:b.txt";
    model.setEntries(QStringLiteral("/"), {reserved, colon});
    auto client = std::make_unique<openscp::MockSftpClient>();
    openscp::SessionOptions options;
    options.host = "localhost";
    options.username = "tester";
    std::string error;
    test.check(client->connect(options, error), "the mock should connect");
    RemoteOperationController operations;
    operations.installSession(std::move(client));
    TransferManager transfers;
    view->setModel(&model);
    view->setTransferManager(&transfers);
    view->setRemoteOperationController(&operations);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    window.show();
    flushUiEvents();

    view->selectAll();
    view->startDrag(Qt::CopyAction);
    flushUiEvents();
    const QString message = window.statusBar()->currentMessage();
    test.check(message.contains(QStringLiteral("Nothing to drag")) &&
                   message.contains(
                       QStringLiteral("Left out: 2 items with invalid names")),
               "a drag that leaves out every name should say so: " +
                   message.toStdString());
#endif
}

OPENSCP_TEST(testDragOutNumbersNamesWithPercentSigns, test) {
#ifndef _WIN32
    test.skip("here only Windows makes names that differ in case meet");
#else
    // The staged copy of a second a%1b.pdf was named "A1B (.pdf)%3": each
    // arg() replaced the lowest marker left, also one inside the name.
    configureMainWindowSettings(settingsRootPath);
    QMainWindow window;
    auto *view = new DraggableView;
    window.setCentralWidget(view);
    RemoteModel model;
    openscp::FileInfo lower;
    lower.name = "a%1b.pdf";
    openscp::FileInfo upper;
    upper.name = "A%1B.pdf";
    model.setEntries(QStringLiteral("/"), {lower, upper});
    auto client = std::make_unique<openscp::MockSftpClient>();
    openscp::SessionOptions options;
    options.host = "localhost";
    options.username = "tester";
    std::string error;
    test.check(client->connect(options, error), "the mock should connect");
    RemoteOperationController operations;
    operations.installSession(std::move(client));
    QStringList stagedNames;
    TransferManager transfers;
    QObject::connect(&transfers, &TransferManager::tasksAdded, &transfers,
                     [&transfers, &stagedNames](const QVector<quint64> &ids) {
                         for (const TransferTask &task :
                              transfers.tasksSnapshot(ids)) {
                             stagedNames << QFileInfo(task.dst).fileName();
                         }
                     });
    view->setModel(&model);
    view->setTransferManager(&transfers);
    view->setRemoteOperationController(&operations);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    window.show();
    flushUiEvents();

    view->selectAll();
    view->startDrag(Qt::CopyAction);
    test.check(openscp::testsupport::waitUntil(
                   [&stagedNames] { return stagedNames.size() == 2; }),
               "both files should be staged");
    test.check(
        stagedNames.contains(QStringLiteral("a%1b.pdf"), Qt::CaseInsensitive) &&
            stagedNames.contains(QStringLiteral("a%1b (1).pdf"),
                                 Qt::CaseInsensitive),
        "the second file should be numbered as it is named: " +
            stagedNames.join(QStringLiteral(", ")).toStdString());
#endif
}

// Asks to delete the selection of the left panel, and says Yes only when the
// question has both texts, so that a failure deletes nothing else.
QString askToDeleteFromLeft(MainWindow &window, const QString &what,
                            const QString &path) {
    QString question;
    QTimer::singleShot(0, &window, [&] {
        auto *box =
            qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box)
            return;
        question = wordsOf(*box);
        const bool expected =
            question.contains(what) &&
            question.endsWith(u'\n' + QDir::toNativeSeparators(path));
        box->done(expected ? QMessageBox::Yes : QMessageBox::No);
    });
    QMetaObject::invokeMethod(&window, "deleteFromLeft");
    return question;
}

// Whether a local panel lists the folder that its path names.
bool showsItsFolder(const openscpui::PathNavigationBar *path,
                    const QTreeView *view) {
    const auto *files = qobject_cast<const QFileSystemModel *>(view->model());
    return files && files->filePath(view->rootIndex()) == path->path();
}

OPENSCP_TEST(testLocalDeleteGoesToTheTrash, test) {
    TemporaryDir temporary;
    const QDir base(temporary.path());
    const QDir panel(base.filePath(QStringLiteral("panel")));
    const QDir trash(base.filePath(QStringLiteral("trash")));
    const auto resetTrash = qScopeGuard([] { TestTrash::reset(); });
    TestTrash::reset(trash.path());
    bool created =
        panel.mkpath(QStringLiteral(".")) && trash.mkpath(QStringLiteral("."));
    for (const char *name : {"one", "two", "three"}) {
        QFile file(panel.filePath(QString::fromLatin1(name)));
        created = created && file.open(QIODevice::WriteOnly);
    }
    test.check(created, "the deletion needs its files");
    if (!created)
        return;
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    if (!openFolder(test, parts.leftPath, panel.path()))
        return;
    const auto *model =
        qobject_cast<QFileSystemModel *>(parts.leftView->model());
    const auto deleteFiles = [&](std::initializer_list<const char *> names) {
        const bool listed = openscp::testsupport::waitUntil([&] {
            return std::all_of(
                names.begin(), names.end(), [&](const char *name) {
                    return model->index(panel.filePath(name)).isValid();
                });
        });
        test.check(listed, "the files to delete should be listed");
        parts.leftView->selectionModel()->clear();
        for (const char *name : names) {
            parts.leftView->selectionModel()->select(
                model->index(panel.filePath(name)),
                QItemSelectionModel::Select | QItemSelectionModel::Rows);
        }
        QMetaObject::invokeMethod(&window, "deleteFromLeft");
    };

    // Says Yes only to a question about the files of the test.
    QStringList questions;
    int yesLeft = 0;
    QTimer answerer;
    answerer.setInterval(10);
    QObject::connect(&answerer, &QTimer::timeout, &window, [&] {
        auto *box =
            qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box)
            return;
        questions.push_back(wordsOf(*box));
        const bool ours =
            questions.back().contains(QDir::toNativeSeparators(panel.path()));
        box->done(ours && yesLeft-- > 0 ? QMessageBox::Yes : QMessageBox::No);
    });
    answerer.start();
    const auto result = [&](const char *text) {
        return openscp::testsupport::waitUntil(
            [&] { return lastAction(window) == QString::fromLatin1(text); });
    };

    yesLeft = 1;
    deleteFiles({"one"});
    test.check(result("Moved one to the Trash") &&
                   !panel.exists(QStringLiteral("one")) &&
                   trash.exists(QStringLiteral("one")),
               "a deleted file should be in the Trash");
    test.check(questions.size() == 1 &&
                   questions[0].contains(QStringLiteral("to the Trash?")) &&
                   questions[0].endsWith(
                       QDir::toNativeSeparators(panel.filePath("one"))),
               "the question should name the file and where it goes: " +
                   questions.join(u'|').toStdString());

    // Canceling while an entry fails to go asks nothing else.
    moveToSystemTrash = [](const QString &path) {
        QMetaObject::invokeMethod(
            qApp,
            [] {
                for (QWidget *widget : QApplication::topLevelWidgets()) {
                    if (qobject_cast<QProgressDialog *>(widget))
                        widget->findChild<QPushButton *>()->click();
                }
            },
            Qt::BlockingQueuedConnection);
        return TestTrash::take(path);
    };
    TestTrash::reset();
    questions.clear();
    yesLeft = 1;
    deleteFiles({"two"});
    test.check(result("Canceled before finishing"),
               "the canceled deletion should say so: " +
                   lastAction(window).toStdString());
    flushUiEvents();
    test.check(questions.size() == 1 && panel.exists(QStringLiteral("two")),
               "a canceled deletion should not ask to delete for good: " +
                   questions.join(u'|').toStdString());
    moveToSystemTrash = &TestTrash::take;

    // Without a Trash, as on many network disks, nothing goes for good before
    // a second question.
    TestTrash::reset();
    questions.clear();
    yesLeft = 1;
    deleteFiles({"two", "three"});
    test.check(
        openscp::testsupport::waitUntil([&] { return questions.size() == 2; }),
        "what the Trash does not take should be asked about again");
    test.check(questions.size() == 2 &&
                   questions[1].contains(QStringLiteral("Permanently")) &&
                   questions[1].contains(
                       QDir::toNativeSeparators(panel.filePath("two"))) &&
                   questions[1].contains(
                       QDir::toNativeSeparators(panel.filePath("three"))),
               "that question should name each file: " +
                   questions.join(u'|').toStdString());
    flushUiEvents();
    test.check(panel.exists(QStringLiteral("two")) &&
                   panel.exists(QStringLiteral("three")),
               "a No should leave what the Trash did not take");

    yesLeft = 2;
    deleteFiles({"two", "three"});
    test.check(result("Deleted 2 items") && panel.isEmpty(),
               "a second Yes should delete what the Trash did not take");
}

OPENSCP_TEST(testLocalDeleteRunsOffTheUiThread, test) {
    TemporaryDir temporary;
    configureMainWindowSettings(settingsRootPath);
    chooseToDeletePermanently();
    const QDir base(temporary.path());
    const QString panel = base.filePath(QStringLiteral("panel"));
    const QString victim = QDir(panel).filePath(QStringLiteral("victim"));
    const QString outside = base.filePath(QStringLiteral("outside"));
    const QString link = QDir(panel).filePath(QStringLiteral("link"));
    QFile inner(QDir(victim).filePath(QStringLiteral("inner.txt")));
    QFile kept(QDir(outside).filePath(QStringLiteral("kept.txt")));
    test.check(QDir().mkpath(victim) && QDir().mkpath(outside) &&
                   inner.open(QIODevice::WriteOnly) &&
                   kept.open(QIODevice::WriteOnly) &&
                   openscp::testsupport::createLocalLink(outside, link),
               "the delete fixture should be created");
    inner.close();
    kept.close();

    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.leftPath && parts.leftView,
               "the delete test needs the local panel");
    if (!parts.leftPath || !parts.leftView)
        return;
    if (!openFolder(test, parts.leftPath, panel) ||
        !openFolder(test, parts.rightPath, victim))
        return;
    auto *model = qobject_cast<QFileSystemModel *>(parts.leftView->model());
    const bool listed =
        model && openscp::testsupport::waitUntil(
                     [&] {
                         return model->index(victim).isValid() &&
                                model->index(link).isValid();
                     },
                     std::chrono::milliseconds(3000));
    test.check(listed, "the entries to delete should be listed");
    if (!listed)
        return;
    const auto askToDelete = [&] {
        return askToDeleteFromLeft(window, QStringLiteral("2 items"), panel);
    };
    parts.leftView->selectionModel()->select(
        model->index(victim),
        QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QString question = askToDelete();
    test.check(question.contains(QDir::toNativeSeparators(victim)),
               "the question should name the only item: " +
                   question.toStdString());
    parts.leftView->selectionModel()->select(model->index(link),
                                             QItemSelectionModel::Select |
                                                 QItemSelectionModel::Rows);
    question = askToDelete();
    test.check(question.contains(QDir::toNativeSeparators(panel)),
               "the question should count the items and name their folder: " +
                   question.toStdString());
    test.check(openscp::testsupport::waitUntil(
                   [&] {
                       return !QFileInfo::exists(victim) &&
                              !QFileInfo::exists(link) &&
                              !QFileInfo(link).isSymLink();
                   },
                   std::chrono::milliseconds(5000)),
               "the selected folder and link should be deleted");
    test.check(QFileInfo::exists(QDir(outside).filePath("kept.txt")),
               "deleting a link should keep its target's contents");
    test.check(openscp::testsupport::waitUntil([&] {
                   return parts.rightPath->path() == panel &&
                          showsItsFolder(parts.rightPath, parts.rightView);
               }),
               "the panel that showed the folder should open the one above");
}

OPENSCP_TEST(testALocalDeleteCanBeCanceledFromItsProgress, test) {
    TemporaryDir temporary;
    const QString panel = QDir(temporary.path()).filePath("panel");
    const QString tree = QDir(panel).filePath("tree");
    bool created = QDir().mkpath(tree);
    for (int index = 0; created && index < 500; ++index) {
        QFile file(QDir(tree).filePath(QString::number(index)));
        created = file.open(QIODevice::WriteOnly);
    }
    test.check(created, "the deletion needs its files");
    if (!created)
        return;
    configureMainWindowSettings(settingsRootPath);
    chooseToDeletePermanently();
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    if (!openFolder(test, parts.leftPath, panel))
        return;
    auto *model = qobject_cast<QFileSystemModel *>(parts.leftView->model());
    const bool listed = openscp::testsupport::waitUntil(
        [&] { return model->index(tree).isValid(); });
    test.check(listed, "the folder to delete should be listed");
    if (!listed)
        return;
    parts.leftView->selectionModel()->select(
        model->index(tree),
        QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    askToDeleteFromLeft(window, QStringLiteral("this item"), tree);
    auto *progress = window.findChild<QProgressDialog *>(
        QStringLiteral("localOperationProgress"));
    auto *cancel = progress ? progress->findChild<QPushButton *>() : nullptr;
    test.check(cancel != nullptr, "a local deletion should show its progress");
    if (!cancel)
        return;
    cancel->click();
    const QString canceled = QStringLiteral("Canceled before finishing");
    const QString deleted =
        QStringLiteral("Deleted %1").arg(QFileInfo(tree).fileName());
    test.check(openscp::testsupport::waitUntil([&] {
                   return lastAction(window) == canceled ||
                          lastAction(window) == deleted;
               }),
               "the deletion should stop: " + lastAction(window).toStdString());
    const bool some = !QDir(tree).isEmpty();
    test.check((lastAction(window) == canceled) == some,
               "the result should say that the deletion was canceled: " +
                   lastAction(window).toStdString());
}

// Windows does not let a test choose the home folder.
#ifndef Q_OS_WIN
OPENSCP_TEST(testLocalCommandsKeepToTheEntriesTheyAskedAbout, test) {
    // The rows were turned into paths only after the answer, and by then they
    // could be other entries, which were deleted or moved instead.
    TemporaryDir temporary;
    const QDir base(temporary.path());
    // The window lists the home folder too. Were this to fail, it must not
    // reach the real one.
    const QByteArray home = qgetenv("HOME");
    qputenv("HOME", QFile::encodeName(base.path()));
    const auto restoreHome = qScopeGuard([&] { qputenv("HOME", home); });
    const auto writeFiles = [](const QDir &folder, const QString &prefix,
                               int count) {
        for (int i = 0; i < count; ++i) {
            QFile file(folder.filePath(prefix + QString::number(i)));
            if (!file.open(QIODevice::WriteOnly))
                return false;
        }
        return true;
    };
    const QString chosen = QStringLiteral("chosen");
    // Before the window lists the home folder: a listing without them that
    // arrived later would take them out of the panels.
    for (const char *name : {"deleteFromLeft", "moveLeftToRight",
                             "deleteRightSelected", "moveRightToLeft"}) {
        const QString folder = base.filePath(QString::fromLatin1(name));
        const bool created = QDir().mkpath(folder) &&
                             QDir().mkpath(folder + QStringLiteral("-other")) &&
                             writeFiles(QDir(folder), chosen, 5);
        test.check(created, std::string(name) + " needs its files");
        if (!created)
            return;
    }
    configureMainWindowSettings(settingsRootPath);
    chooseToDeletePermanently();
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    struct Command {
        const char *slot;
        openscpui::PathNavigationBar *path;
        openscpui::PathNavigationBar *otherPath;
        DragAwareTreeView *view;
    };
    for (const Command &command :
         {Command{"deleteFromLeft", parts.leftPath, parts.rightPath,
                  parts.leftView},
          Command{"moveLeftToRight", parts.leftPath, parts.rightPath,
                  parts.leftView},
          Command{"deleteRightSelected", parts.rightPath, parts.leftPath,
                  parts.rightView},
          Command{"moveRightToLeft", parts.rightPath, parts.leftPath,
                  parts.rightView}}) {
        const std::string name = command.slot;
        const QDir folder(base.filePath(QString::fromLatin1(command.slot)));
        const QDir other(folder.path() + QStringLiteral("-other"));
        command.otherPath->pathRequested(other.path());
        command.path->pathRequested(folder.path());
        const auto lists = [&](int count) {
            const auto *files =
                qobject_cast<QFileSystemModel *>(command.view->model());
            const QModelIndex root = command.view->rootIndex();
            return files && files->filePath(root) == folder.path() &&
                   files->rowCount(root) == count;
        };
        // A panel that lost its folder shows the root of the disk, and the
        // command would delete or move everything in it.
        const bool listed =
            openscp::testsupport::waitUntil([&] { return lists(5); });
        test.check(listed, name + " should list its files");
        if (!listed)
            return;
        command.view->selectAll();

        // Another program replaces the files while the question is open.
        QTimer::singleShot(0, &window, [&] {
            for (int i = 0; i < 5; ++i)
                QFile::remove(folder.filePath(chosen + QString::number(i)));
            const bool replaced =
                writeFiles(folder, QStringLiteral("later"), 40) &&
                openscp::testsupport::waitUntil([&] { return lists(40); });
            test.check(replaced, name + " should list the new files");
            if (auto *box = qobject_cast<QMessageBox *>(
                    QApplication::activeModalWidget())) {
                const QString question = wordsOf(*box);
                const bool here =
                    (question + u'\n')
                        .contains(QDir::toNativeSeparators(folder.path()) +
                                  u'\n');
                test.check(here, name + " should name the folder: " +
                                     question.toStdString());
                box->done(replaced && here ? QMessageBox::Yes
                                           : QMessageBox::No);
            }
        });
        lastActionCell(window)->setContent({}, {});
        QMetaObject::invokeMethod(&window, command.slot);
        // Deleting what is already gone is no failure.
        test.check(openscp::testsupport::waitUntil([&] {
                       const QString ended = lastAction(window);
                       return ended == QStringLiteral("Deleted 5 items") ||
                              ended.startsWith(
                                  QStringLiteral("Could not move 5 items. "));
                   }),
                   name + " should end: " + lastAction(window).toStdString());
        test.check(folder.entryList(QDir::Files).size() == 40 &&
                       other.entryList(QDir::Files).isEmpty(),
                   name + " should leave the files it did not ask about");
    }
}
#endif

// The click that opens a folder also selects it, and it stayed selected out of
// view: "Delete" inside a folder deleted that whole folder. No answer is ever
// Yes here, so not even a failure can delete anything.
OPENSCP_TEST(testCommandsTakeOnlyTheFolderInView, test) {
    TemporaryDir temporary;
    const QDir base(temporary.path());
    const QString listed = base.filePath(QStringLiteral("listed"));
    const QString opened = QDir(listed).filePath(QStringLiteral("opened"));
    const QString other = base.filePath(QStringLiteral("other"));
    QFile inside(QDir(opened).filePath(QStringLiteral("inside.txt")));
    const bool created = QDir().mkpath(opened) && QDir().mkpath(other) &&
                         inside.open(QIODevice::WriteOnly);
    test.check(created, "the panels need their folders");
    if (!created)
        return;
    inside.close();

    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    struct Panel {
        openscpui::PathNavigationBar *path;
        openscpui::PathNavigationBar *otherPath;
        DragAwareTreeView *view;
        std::initializer_list<const char *> commands;
    };
    for (const Panel &panel :
         {Panel{parts.leftPath,
                parts.rightPath,
                parts.leftView,
                {"deleteFromLeft", "renameLeftSelected", "copyLeftToRight",
                 "moveLeftToRight"}},
          Panel{parts.rightPath,
                parts.leftPath,
                parts.rightView,
                {"deleteRightSelected", "renameRightSelected",
                 "copyRightToLeft", "moveRightToLeft"}}}) {
        panel.otherPath->pathRequested(other);
        panel.path->pathRequested(listed);
        const auto *files =
            qobject_cast<QFileSystemModel *>(panel.view->model());
        const QModelIndex row = files->index(opened);
        panel.view->selectionModel()->setCurrentIndex(
            row,
            QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        panel.view->activated(row);
        test.check(panel.path->path() == opened &&
                       !panel.view->selectionModel()->hasSelection(),
                   "opening a folder should leave nothing selected");

        for (const char *command : panel.commands) {
            bool asked = false;
            QTimer::singleShot(0, &window, [&asked] {
                if (auto *box = qobject_cast<QDialog *>(
                        QApplication::activeModalWidget())) {
                    const auto *message = qobject_cast<QMessageBox *>(box);
                    asked = !message ||
                            message->standardButtons() != QMessageBox::Ok;
                    box->reject();
                }
            });
            QMetaObject::invokeMethod(&window, command);
            flushUiEvents();
            test.check(!asked,
                       std::string(command) + " should find nothing selected");
        }
    }
    test.check(inside.exists() && QDir(other).isEmpty(),
               "nothing should have been touched");
}

// A selected block kept only its two ends when Qt sorted the panel, as it also
// does after each new file, and everything between them became selected.
OPENSCP_TEST(testSortingAPanelKeepsTheFilesChosen, test) {
    TemporaryDir temporary;
    const auto create = [](const QDir &folder, const char *name, int size) {
        QFile file(folder.filePath(QString::fromLatin1(name)));
        return file.open(QIODevice::WriteOnly) &&
               file.write(QByteArray(size, 'x')) == size;
    };

    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    for (const bool right : {false, true}) {
        const QDir folder(QDir(temporary.path())
                              .filePath(right ? QStringLiteral("right")
                                              : QStringLiteral("left")));
        // By size they are b e a f d c.
        test.check(folder.mkpath(QStringLiteral(".")) &&
                       create(folder, "a", 300) && create(folder, "b", 100) &&
                       create(folder, "c", 600) && create(folder, "d", 500) &&
                       create(folder, "e", 200) && create(folder, "f", 400),
                   "the panel needs its files");
        auto *view = right ? parts.rightView : parts.leftView;
        const auto *files = qobject_cast<QFileSystemModel *>(view->model());
        const auto shown = [&] {
            QString names;
            for (int row = 0; row < files->rowCount(view->rootIndex()); ++row)
                names +=
                    files->fileName(files->index(row, 0, view->rootIndex())) +
                    u' ';
            return names;
        };
        const auto keepsChosen = [&] {
            QStringList names;
            for (const QModelIndex &row : openscpui::selectedRows(*view))
                names.append(files->fileName(row));
            names.sort();
            return names.join(u' ') == QStringLiteral("b c d");
        };
        const auto fileAt = [&](const char *name) {
            return files->index(folder.filePath(QString::fromLatin1(name)));
        };

        (right ? parts.rightPath : parts.leftPath)
            ->pathRequested(folder.path());
        test.check(openscp::testsupport::waitUntil([&] {
                       return shown() == QStringLiteral("a b c d e f ") &&
                              files->size(fileAt("c")) == 600;
                   }),
                   "the panel should list its files");
        view->selectionModel()->select(QItemSelection(fileAt("b"), fileAt("d")),
                                       QItemSelectionModel::ClearAndSelect |
                                           QItemSelectionModel::Rows);
        test.check(keepsChosen(), "the three files should be selected");

        test.check(create(folder, "bb", 1) &&
                       openscp::testsupport::waitUntil([&] {
                           return shown() == QStringLiteral("a b bb c d e f ");
                       }),
                   "the new file should take its place among them");
        test.check(keepsChosen(), "a new file should not become selected");
        view->sortByColumn(1, Qt::AscendingOrder);
        test.check(shown().endsWith(QStringLiteral("a f d c ")),
                   "the panel should sort its files by size");
        test.check(keepsChosen(), "sorting should not select other files");
    }
}

// A new file with the name of a link emptied the file that the link leads to.
OPENSCP_TEST(testANewFileReplacesALinkAndNotItsTarget, test) {
    TemporaryDir temporary;
    const QDir base(temporary.path());
    const QString panel = base.filePath(QStringLiteral("panel"));
    const QString link = QDir(panel).filePath(QStringLiteral("notes.txt"));
    QFile target(base.filePath(QStringLiteral("target.txt")));
    const bool created = QDir().mkpath(panel) &&
                         target.open(QIODevice::WriteOnly) &&
                         target.write("kept") == 4;
    test.check(created, "the new file needs a folder");
    if (!created)
        return;
    target.close();
    if (!openscp::testsupport::createLocalLink(target.fileName(), link)) {
        test.skip("this system does not let a test link to a file");
        return;
    }

    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    if (!openFolder(test, focusParts(window).leftPath, panel))
        return;
    QString question;
    QTimer answers;
    QObject::connect(&answers, &QTimer::timeout, &window, [&] {
        QWidget *dialog = QApplication::activeModalWidget();
        if (auto *prompt = qobject_cast<QInputDialog *>(dialog)) {
            prompt->setTextValue(QFileInfo(link).fileName());
            prompt->accept();
        } else if (auto *box = qobject_cast<QMessageBox *>(dialog)) {
            question = box->text();
            box->done(question.contains(QDir::toNativeSeparators(link))
                          ? QMessageBox::Yes
                          : QMessageBox::No);
        }
    });
    answers.start(5);
    QMetaObject::invokeMethod(&window, "newFileLeft");
    answers.stop();
    test.check(question.contains(QDir::toNativeSeparators(link)),
               "the question should name the whole path: " +
                   question.toStdString());
    const QFileInfo made(link);
    test.check(!made.isSymLink() && made.isFile() && made.size() == 0,
               "the new file should take the place of the link");
    test.check(target.open(QIODevice::ReadOnly) && target.readAll() == "kept",
               "the file that the link led to should be kept");
}

// Qt keeps the folder it had when it remembers that the new one did not exist,
// as behind a link to a disk connected later. The panel then listed one folder
// under the path of another.
OPENSCP_TEST(testAPanelListsTheFolderItsPathNames, test) {
    TemporaryDir temporary;
    const QDir base(temporary.path());
    const QString disk = base.filePath(QStringLiteral("disk"));
    const QString other = base.filePath(QStringLiteral("other"));
    const QString links = base.filePath(QStringLiteral("links"));
    const QString link = QDir(links).filePath(QStringLiteral("link"));
    const bool created = QDir().mkpath(disk) && QDir().mkpath(other) &&
                         QDir().mkpath(links) &&
                         openscp::testsupport::createLocalLink(disk, link);
    test.check(created, "the panels need their folders");
    if (!created)
        return;

    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    for (const bool right : {false, true}) {
        auto *path = right ? parts.rightPath : parts.leftPath;
        auto *view = right ? parts.rightView : parts.leftView;
        test.check(QDir().rmdir(disk), "the disk should go away");
        path->pathRequested(links);
        // Qt reads a folder in another thread, and tells nothing of the link.
        openscp::testsupport::waitUntil([] { return false; },
                                        std::chrono::milliseconds(300));
        path->pathRequested(other);
        test.check(QDir().mkpath(disk), "the disk should come back");
        path->pathRequested(link);
        test.check(path->path() != other && showsItsFolder(path, view),
                   "the panel should list what its path names");
        test.check(openscp::testsupport::waitUntil([&] {
                       path->pathRequested(link);
                       return path->path() == link &&
                              showsItsFolder(path, view);
                   }),
                   "the folder behind the link should open");
        path->pathRequested(other);
    }
}

// In a network folder the system does not tell of what another computer
// changes, and nothing but leaving the folder listed it again.
OPENSCP_TEST(testRefreshListsALocalFolderAgain, test) {
    TemporaryDir temporary;
    configureMainWindowSettings(settingsRootPath);
    const QDir base(temporary.path());
    const QString chosen = QStringLiteral("chosen");
    test.check(base.mkdir(chosen), "the panels need an entry");
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    for (const bool right : {false, true}) {
        auto *view = right ? parts.rightView : parts.leftView;
        auto *bar = right ? parts.rightToolbar : parts.leftToolbar;
        auto *model = qobject_cast<QFileSystemModel *>(view->model());
        model->setOption(QFileSystemModel::DontWatchForChanges);
        if (!openFolder(test, right ? parts.rightPath : parts.leftPath,
                        base.path()))
            return;
        const auto lists = [&](const QString &name) {
            const QModelIndex folder = view->rootIndex();
            for (int row = 0; row < model->rowCount(folder); ++row) {
                if (model->index(row, 0, folder).data().toString() == name)
                    return true;
            }
            return false;
        };
        test.check(
            openscp::testsupport::waitUntil([&] { return lists(chosen); }),
            "the panel should list its folder");
        view->setCurrentIndex(model->index(base.filePath(chosen)));

        const QString added = right ? QStringLiteral("b") : QStringLiteral("a");
        test.check(base.mkdir(added), "another program should add an entry");
        QAction *refresh = nullptr;
        for (QAction *action : bar->actions()) {
            if (action->text() == QStringLiteral("Refresh"))
                refresh = action;
        }
        test.check(refresh && refresh->isEnabled(),
                   "a local panel should have its refresh");
        if (!refresh)
            return;
        refresh->trigger();
        test.check(
            openscp::testsupport::waitUntil([&] { return lists(added); }),
            "a refresh should list the folder again");
        test.check(view->currentIndex() ==
                           model->index(base.filePath(chosen)) &&
                       view->selectionModel()->isRowSelected(
                           view->currentIndex().row(), view->rootIndex()),
                   "a refresh should keep what was chosen");
        test.check(base.rmdir(added), "another program should remove it");
        refresh->trigger();
        test.check(
            openscp::testsupport::waitUntil([&] { return !lists(added); }),
            "a refresh should drop what is gone");
    }
}

// Qt forgets the folder of a panel when it is missing from a list of the one
// above it, and the panel then showed the whole disk: "Select all" took "/".
OPENSCP_TEST(testPanelsOpenAgainTheFolderQtForgets, test) {
    TemporaryDir temporary;
    const QDir base(temporary.path());
    const QString shown = base.filePath(QStringLiteral("shown"));
    const QString away = base.filePath(QStringLiteral("away"));
    const bool created = QDir().mkpath(shown + QStringLiteral("/inside"));
    test.check(created, "the panels need a folder");
    if (!created)
        return;

    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    for (const bool right : {false, true}) {
        auto *path = right ? parts.rightPath : parts.leftPath;
        auto *view = right ? parts.rightView : parts.leftView;
        auto *files = qobject_cast<QFileSystemModel *>(view->model());
        const auto shows = [&](const QString &folder, int rows) {
            return path->path() == folder &&
                   files->filePath(view->rootIndex()) == folder &&
                   files->rowCount(view->rootIndex()) == rows;
        };
        // The folder is away while the one above is read, and back as soon
        // as the panel loses it when `returns`.
        for (const bool returns : {true, false}) {
            path->pathRequested(shown);
            test.check(openscp::testsupport::waitUntil(
                           [&] { return shows(shown, 1); }),
                       "the panel should list its folder");
            bool lost = false;
            const auto watch = QObject::connect(
                files, &QAbstractItemModel::rowsRemoved, view, [&] {
                    if (view->rootIndex().isValid())
                        return;
                    lost = true;
                    if (returns)
                        QDir().rename(away, shown);
                });
            QDir().rename(shown, away);
            files->setRootPath(base.path());
            test.check(openscp::testsupport::waitUntil([&] { return lost; }),
                       "Qt should forget the folder");
            QObject::disconnect(watch);
            test.check(
                openscp::testsupport::waitUntil([&] {
                    return returns ? shows(shown, 1) : shows(base.path(), 1);
                }),
                returns ? "the panel should open its folder again"
                        : "without it, the panel should open the one above");
            QDir().rename(away, shown);
        }
    }
}

OPENSCP_TEST(testPanelsCanStartWhereTheyWereClosed, test) {
    TemporaryDir temporary;
    const QDir base(QFileInfo(temporary.path()).canonicalFilePath());
    // Qt finds no folder inside a hidden one that it listed without them.
    const QString left = base.filePath(QStringLiteral(".hidden/left"));
    const QString right = base.filePath(QStringLiteral("right"));
    const bool created =
        QDir().mkpath(left + QStringLiteral("/inside")) && QDir().mkpath(right);
    test.check(created, "the panels need their folders");
    if (!created)
        return;
    const auto shows = [](const openscpui::PathNavigationBar *path,
                          const DragAwareTreeView *view,
                          const QString &folder) {
        const auto *files = qobject_cast<QFileSystemModel *>(view->model());
        return path->path() == folder &&
               files->filePath(view->rootIndex()) == folder;
    };
    for (const bool reopen : {false, true}) {
        configureMainWindowSettings(settingsRootPath);
        openscpui::AppSettings().setValue(
            openscpui::settingskeys::kUiReopenLocalFolders, reopen);
        QString home;
        {
            MainWindow window;
            const MainWindowFocusParts parts = focusParts(window);
            home = parts.leftPath->path();
            parts.leftPath->pathRequested(left);
            parts.rightPath->pathRequested(right);
            window.show();
            window.close();
        }
        // A folder that went away gives the one above it.
        const bool gone = QDir().rmdir(right);
        MainWindow window;
        window.show();
        flushUiEvents();
        const MainWindowFocusParts parts = focusParts(window);
        test.check(
            gone &&
                shows(parts.leftPath, parts.leftView, reopen ? left : home) &&
                shows(parts.rightPath, parts.rightView,
                      reopen ? base.path() : home),
            reopen ? "the panels should start where they were closed"
                   : "the panels should start in the home folder");
        test.check(parts.sites->isVisible() != reopen,
                   "only a folder from the last time should take the place of "
                   "the saved sites");
        QDir().mkpath(right);
    }
    {
        MainWindow window;
        window.show();
        focusParts(window).showSites->click();
        window.close();
    }
    {
        MainWindow window;
        window.show();
        test.check(
            focusParts(window).sites->isVisible(),
            "a window closed with the saved sites should open with them");
    }
    configureMainWindowSettings(settingsRootPath);
}

OPENSCP_TEST(testLocalRenameValidatesNamesInBothPanes, test) {
    TemporaryDir temporary;

    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.leftPath && parts.rightPath && parts.leftView &&
                   parts.rightView,
               "local rename needs both file panels");
    if (!parts.leftPath || !parts.rightPath || !parts.leftView ||
        !parts.rightView)
        return;

    const auto checkPane = [&](openscpui::PathNavigationBar *pathBar,
                               DragAwareTreeView *view, const char *renameSlot,
                               const QString &folderName) {
        const QString folder = QDir(temporary.path()).filePath(folderName);
        const bool folderCreated = QDir().mkpath(folder);
        test.check(folderCreated, "create local rename fixture folder");
        if (!folderCreated)
            return;
        const QString sourcePath = QDir(folder).filePath("source.txt");
        QFile source(sourcePath);
        const bool sourceCreated = source.open(QIODevice::WriteOnly);
        test.check(sourceCreated, "create local rename fixture file");
        if (!sourceCreated)
            return;
        source.close();

        if (!openFolder(test, pathBar, folder))
            return;
        auto *model = qobject_cast<QFileSystemModel *>(view->model());
        QString keptName;
        const auto renameSelected = [&](const QString &selectedPath,
                                        const QString &newName,
                                        QMessageBox::Icon &alertIcon,
                                        bool acceptInput) {
            const bool selectedVisible =
                model &&
                openscp::testsupport::waitUntil(
                    [&] { return model->index(selectedPath).isValid(); },
                    std::chrono::milliseconds(3000));
            test.check(selectedVisible,
                       "local file should appear in the panel");
            if (!selectedVisible)
                return false;
            view->selectionModel()->select(model->index(selectedPath),
                                           QItemSelectionModel::ClearAndSelect |
                                               QItemSelectionModel::Rows);

            QTimer::singleShot(0, &window, [&] {
                auto *prompt = qobject_cast<QInputDialog *>(
                    QApplication::activeModalWidget());
                if (!prompt)
                    return;
                if (!acceptInput) {
                    prompt->reject();
                    return;
                }
                prompt->setTextValue(newName);
                QTimer::singleShot(0, &window, [&] {
                    auto *alert = qobject_cast<QMessageBox *>(
                        QApplication::activeModalWidget());
                    if (!alert)
                        return;
                    alertIcon = alert->icon();
                    // A name that is not valid is asked for again.
                    QTimer::singleShot(0, &window, [&] {
                        auto *again = qobject_cast<QInputDialog *>(
                            QApplication::activeModalWidget());
                        if (again) {
                            keptName = again->textValue();
                            again->reject();
                        }
                    });
                    alert->accept();
                });
                prompt->accept();
            });
            const bool invoked = QMetaObject::invokeMethod(
                &window, renameSlot, Qt::DirectConnection);
            flushUiEvents();
            return invoked;
        };

        QMessageBox::Icon alertIcon = QMessageBox::NoIcon;
        const QString escapedName = "../escaped-" + folderName + ".txt";
        const bool invoked =
            renameSelected(sourcePath, escapedName, alertIcon, true);
        const QString escapedPath =
            QDir(temporary.path()).filePath("escaped-" + folderName + ".txt");
        test.check(invoked && alertIcon == QMessageBox::Warning &&
                       QFile::exists(sourcePath) && !QFile::exists(escapedPath),
                   "local rename should reject parent traversal before moving "
                   "a selected file");
        test.check(keptName == escapedName,
                   "the name to correct should not have to be written again: " +
                       keptName.toStdString());

        alertIcon = QMessageBox::NoIcon;
        const bool canceled =
            renameSelected(sourcePath, "unused.txt", alertIcon, false);
        test.check(canceled && alertIcon == QMessageBox::NoIcon &&
                       QFile::exists(sourcePath),
                   "canceling local rename should leave the file in place");

        alertIcon = QMessageBox::NoIcon;
        const QString renamedPath = QDir(folder).filePath("renamed.txt");
        const bool validInvoked =
            renameSelected(sourcePath, "renamed.txt", alertIcon, true);
        test.check(validInvoked && alertIcon == QMessageBox::NoIcon &&
                       QFile::exists(renamedPath) && !QFile::exists(sourcePath),
                   "local rename should still accept a valid name");

        const QString occupiedPath = QDir(folder).filePath("occupied.txt");
        QFile occupied(occupiedPath);
        const bool occupiedCreated = occupied.open(QIODevice::WriteOnly);
        test.check(occupiedCreated, "create existing local rename target");
        if (!occupiedCreated)
            return;
        occupied.write("existing");
        occupied.close();
        alertIcon = QMessageBox::NoIcon;
        const bool occupiedInvoked =
            renameSelected(renamedPath, "occupied.txt", alertIcon, true);
        test.check(occupiedInvoked && alertIcon == QMessageBox::Critical &&
                       QFile::exists(renamedPath) &&
                       occupied.open(QIODevice::ReadOnly) &&
                       occupied.readAll() == "existing",
                   "local rename should keep an existing target unchanged");
        occupied.close();
    };

    checkPane(parts.leftPath, parts.leftView, "renameLeftSelected", "left");
    checkPane(parts.rightPath, parts.rightView, "renameRightSelected", "right");
}

// "New folder" said that it had created one that was already there, and the
// other failures gave no reason.
OPENSCP_TEST(testALocalNameThatFailsSaysWhy, test) {
    TemporaryDir temporary;
    configureMainWindowSettings(settingsRootPath);
    const QDir base(temporary.path());
    const QString notes = base.filePath(QStringLiteral("notes.txt"));
    QFile file(notes);
    const bool created = base.mkpath(QStringLiteral("photos")) &&
                         file.open(QIODevice::WriteOnly) &&
                         file.write("kept") == 4;
    test.check(created, "the panel needs a folder and a file");
    if (!created)
        return;
    file.close();

    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    if (!openFolder(test, parts.leftPath, base.path()))
        return;
    const auto *model =
        qobject_cast<QFileSystemModel *>(parts.leftView->model());
    test.check(openscp::testsupport::waitUntil(
                   [&] { return model->index(notes).isValid(); },
                   std::chrono::milliseconds(3000)),
               "the panel should list the file");

    const auto fails = [&](const char *command, const QString &name,
                           const QString &action, const QString &reason) {
        QString alert;
        QTimer answers;
        QObject::connect(&answers, &QTimer::timeout, &window, [&] {
            QWidget *dialog = QApplication::activeModalWidget();
            if (auto *prompt = qobject_cast<QInputDialog *>(dialog)) {
                prompt->setTextValue(name);
                prompt->accept();
            } else if (auto *box = qobject_cast<QMessageBox *>(dialog)) {
                alert = wordsOf(*box);
                box->accept();
            }
        });
        answers.start(5);
        QMetaObject::invokeMethod(&window, command);
        answers.stop();
        test.check(
            alert == action + u'\n' + reason &&
                lastAction(window) == action + QStringLiteral(". ") + reason,
            std::string(command) + " said: " + alert.toStdString() +
                ", and the status bar: " + lastAction(window).toStdString());
    };

    const QString taken =
        QStringLiteral("There is already something with that name.");
    fails("newDirLeft", QStringLiteral("photos"),
          QStringLiteral("Could not create the folder photos"), taken);
    parts.leftView->selectionModel()->select(
        model->index(notes),
        QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    fails("renameLeftSelected", QStringLiteral("photos"),
          QStringLiteral("Could not rename notes.txt"), taken);
    test.check(file.open(QIODevice::ReadOnly) && file.readAll() == "kept",
               "the file should stay as it was");
#ifndef Q_OS_WIN
    const QFileDevice::Permissions before = QFile::permissions(base.path());
    QFile::setPermissions(base.path(),
                          QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    // Nothing keeps root from writing in a folder.
    if (!QFileInfo(base.path()).isWritable()) {
        const QString denied =
            QStringLiteral("You do not have permission on this computer.");
        fails("newDirLeft", QStringLiteral("music"),
              QStringLiteral("Could not create the folder music"), denied);
        fails("newFileLeft", QStringLiteral("list.txt"),
              QStringLiteral("Could not create the file list.txt"), denied);
        fails("renameLeftSelected", QStringLiteral("list.txt"),
              QStringLiteral("Could not rename notes.txt"), denied);
    }
    QFile::setPermissions(base.path(), before);
#endif
}

#ifdef Q_OS_WIN
OPENSCP_TEST(testWindowsShortcutsShowAsThemselvesAndOpenTheirFolder, test) {
    TemporaryDir temporary;
    const QDir root(temporary.path());
    const QString panel = root.filePath(QStringLiteral("panel"));
    const QString target = root.filePath(QStringLiteral("target"));
    const QString shortcut = panel + QStringLiteral("/target.lnk");
    test.check(root.mkpath(QStringLiteral("panel")) &&
                   root.mkpath(QStringLiteral("target")) &&
                   QFile::link(target, shortcut),
               "the shortcut fixture should be created");

    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.show();
    flushUiEvents();
    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.leftPath && parts.leftView,
               "the left panel should have its path bar and view");
    if (!parts.leftPath || !parts.leftView)
        return;
    parts.leftPath->pathRequested(panel);
    auto *model = qobject_cast<QFileSystemModel *>(parts.leftView->model());
    const bool visible =
        model && openscp::testsupport::waitUntil(
                     [&] { return model->index(shortcut).isValid(); },
                     std::chrono::milliseconds(3000));
    test.check(visible, "the shortcut should appear in the panel");
    if (!visible)
        return;

    // Resolved, a shortcut took the name of the entry it leads to, and one
    // to a folder was dragged as that folder.
    const QModelIndex index = model->index(shortcut);
    test.check(!model->resolveSymlinks() &&
                   index.data().toString() == QStringLiteral("target.lnk") &&
                   model->filePath(index) == shortcut,
               "a shortcut should show and drag as itself");
    // As in Explorer, opening a shortcut to a folder shows that folder.
    emit parts.leftView->activated(index);
    flushUiEvents();
    test.check(QDir::cleanPath(parts.leftPath->path()) ==
                   QDir::cleanPath(target),
               "opening a folder shortcut should show its folder: " +
                   parts.leftPath->path().toStdString());
}
#endif

OPENSCP_TEST(testPointerInteractionCancelsInitialConnectOverride, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.resize(900, 560);
    window.show();
    flushUiEvents();

    const MainWindowFocusParts parts = focusParts(window);
    test.check(hasAllFocusParts(parts),
               "the production MainWindow should expose its focus landmarks");
    if (!hasAllFocusParts(parts))
        return;

    const QPointF localPosition(4.0, 4.0);
    const QPointF globalPosition =
        parts.leftView->viewport()->mapToGlobal(localPosition.toPoint());
    QMouseEvent mousePress(QEvent::MouseButtonPress, localPosition,
                           globalPosition, Qt::LeftButton, Qt::LeftButton,
                           Qt::NoModifier);
    QApplication::sendEvent(parts.leftView->viewport(), &mousePress);
    parts.leftView->setFocus(Qt::MouseFocusReason);
    flushUiEvents();
    test.check(QApplication::focusWidget() == parts.leftView,
               "the simulated pointer interaction should focus the left panel");

    QList<QWidget *> rightPanelOrder;
    appendAvailable(rightPanelOrder, parts.sites->keyboardFocusWidgets());
    test.check(!rightPanelOrder.isEmpty(),
               "the right panel should have an available focus target");
    if (rightPanelOrder.isEmpty())
        return;

    sendTab(parts.leftView);
    QWidget *connectButton =
        parts.mainToolbar->widgetForAction(parts.connectAction);
    test.check(QApplication::focusWidget() == rightPanelOrder.first() &&
                   QApplication::focusWidget() != connectButton,
               "Tab after a pointer interaction should continue from the "
               "panel instead of restarting at Connect");
}

OPENSCP_TEST(testSettingsCloseRestoresPointerFocusWithoutOutline, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.resize(900, 560);
    window.show();
    flushUiEvents();

    const MainWindowFocusParts parts = focusParts(window);
    test.check(parts.leftView != nullptr,
               "the settings focus regression needs the left panel");
    if (!parts.leftView)
        return;

    const QPointF localPosition(4.0, 4.0);
    const QPointF globalPosition =
        parts.leftView->viewport()->mapToGlobal(localPosition.toPoint());
    QMouseEvent panelPress(QEvent::MouseButtonPress, localPosition,
                           globalPosition, Qt::LeftButton, Qt::LeftButton,
                           Qt::NoModifier);
    QApplication::sendEvent(parts.leftView->viewport(), &panelPress);
    parts.leftView->setFocus(Qt::MouseFocusReason);

    bool foundSettingsDialog = false;
    QTimer::singleShot(0, &window, [&foundSettingsDialog] {
        auto *dialog =
            qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        auto *closeButton = dialog->findChild<QPushButton *>(
            QStringLiteral("settingsCloseButton"));
        if (!closeButton)
            return;
        foundSettingsDialog = true;
        const QPointF buttonPosition = closeButton->rect().center();
        const QPointF buttonGlobalPosition =
            closeButton->mapToGlobal(buttonPosition.toPoint());
        QMouseEvent closePress(QEvent::MouseButtonPress, buttonPosition,
                               buttonGlobalPosition, Qt::LeftButton,
                               Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(closeButton, &closePress);
        closeButton->click();
    });

    const bool invoked = QMetaObject::invokeMethod(
        &window, "showSettingsDialog", Qt::DirectConnection);
    flushUiEvents();

    test.check(invoked && foundSettingsDialog,
               "the production Settings dialog should open and close");
    test.check(window.focusWidget() == parts.leftView,
               "closing Settings should restore the previous focus target");
    test.check(!parts.leftView->property("keyboardFocusVisible").toBool(),
               "closing Settings with the pointer should not add a keyboard "
               "focus outline");
}

OPENSCP_TEST(testTransferQueueUsesSupportedModelessWindowLifecycle, test) {
    configureMainWindowSettings(settingsRootPath);
    MainWindow window;
    window.resize(900, 560);
    window.show();
    flushUiEvents();

    QAction *transfersAction = nullptr;
    for (QAction *action : window.findChildren<QAction *>()) {
        if (action->shortcut() == QKeySequence(Qt::Key_F12)) {
            transfersAction = action;
            break;
        }
    }
    test.check(transfersAction != nullptr,
               "the transfer queue action should be available");
    if (!transfersAction)
        return;

    transfersAction->trigger();
    auto *dialog = window.findChild<TransferQueueDialog *>();
    test.check(dialog && dialog->isVisible() && !dialog->isModal(),
               "the transfer queue should open as a modeless window");
    if (!dialog)
        return;

    const auto hasRunningTransition = [dialog] {
        for (QAbstractAnimation *animation :
             dialog->findChildren<QAbstractAnimation *>()) {
            if (animation->state() == QAbstractAnimation::Running)
                return true;
        }
        return false;
    };
    const QString platformName = QGuiApplication::platformName();
    const bool transitionsSupported =
        platformName != QStringLiteral("offscreen") &&
        platformName != QStringLiteral("minimal");
    // Sampled before pumping events: see the close control below.
    test.check(hasRunningTransition() == transitionsSupported,
               "the transfer queue should animate only on supported window "
               "systems");
    flushUiEvents();
    const bool openingFinished = openscp::testsupport::waitUntil(
        [dialog, &hasRunningTransition, transitionsSupported] {
            return dialog->isVisible() &&
                   (!transitionsSupported ||
                    qFuzzyCompare(dialog->windowOpacity(), 1.0)) &&
                   !hasRunningTransition();
        },
        std::chrono::milliseconds(1000));
    test.check(openingFinished,
               "the transfer queue opening should reach its resting state");
    const QRect restingGeometry = dialog->geometry();

    dialog->reject();
    // Sampled before pumping events, for the reason spelled out at the close
    // control below: the transition starts synchronously, and once the loop
    // runs a loaded machine can finish it before the check reads the state.
    const bool rejectStartedTransition =
        dialog->isVisible() && hasRunningTransition();
    const bool rejectClosedOutright =
        !dialog->isVisible() && !hasRunningTransition();
    flushUiEvents();
    test.check(transitionsSupported ? rejectStartedTransition
                                    : rejectClosedOutright,
               "rejecting the transfer queue should use the supported close "
               "path");
    const bool closingFinished = openscp::testsupport::waitUntil(
        [dialog] { return !dialog->isVisible(); },
        std::chrono::milliseconds(1000));
    test.check(closingFinished,
               "closing should eventually hide the transfer queue");
    test.check(dialog->geometry() == restingGeometry,
               "closing should restore the transfer queue geometry");
    test.check(!transitionsSupported ||
                   qFuzzyCompare(dialog->windowOpacity(), 1.0),
               "closing should restore the transfer queue opacity");

    transfersAction->trigger();
    const bool reopened = openscp::testsupport::waitUntil(
        [dialog, transitionsSupported] {
            return dialog->isVisible() &&
                   (!transitionsSupported ||
                    qFuzzyCompare(dialog->windowOpacity(), 1.0));
        },
        std::chrono::milliseconds(1000));
    test.check(window.findChild<TransferQueueDialog *>() == dialog && reopened,
               "reopening should reuse the animated queue");

    // What a click on its close button ends in; close() never waits.
    dialog->reject();
    // The transition starts synchronously inside reject(), so sample it before
    // pumping events: once the loop runs, a loaded machine can finish the
    // animation before the check and the evidence is gone.
    const bool closeWasAnimated = dialog->isVisible() && hasRunningTransition();
    flushUiEvents();
    if (transitionsSupported) {
        test.check(closeWasAnimated,
                   "the window close control should use the closing animation");
        transfersAction->trigger();
        const bool closeWasReversed = openscp::testsupport::waitUntil(
            [dialog, &hasRunningTransition] {
                return dialog->isVisible() &&
                       qFuzzyCompare(dialog->windowOpacity(), 1.0) &&
                       !hasRunningTransition();
            },
            std::chrono::milliseconds(1000));
        test.check(
            closeWasReversed,
            "reopening during close should safely reverse the transition");
    } else {
        test.check(!dialog->isVisible() && !hasRunningTransition(),
                   "unsupported window systems should close immediately");
        transfersAction->trigger();
        flushUiEvents();
        test.check(dialog->isVisible() && !hasRunningTransition(),
                   "unsupported window systems should reopen immediately");
    }

    dialog->close();
    const bool nativeCloseFinished = openscp::testsupport::waitUntil(
        [dialog] { return !dialog->isVisible(); },
        std::chrono::milliseconds(1000));
    test.check(nativeCloseFinished,
               "the window close control should eventually hide the queue");
}

} // namespace

int main(int argc, char **argv) {
    moveToSystemTrash = &TestTrash::take;
    // Opening a saved site must not ask the real keyring of a Linux session.
    qputenv("DBUS_SESSION_BUS_ADDRESS", "disabled:");
    QApplication application(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("OpenSCP-tests"));
    QApplication::setApplicationName(
        QStringLiteral("main-window-navigation-tests"));
    QApplication::setStyle(openscpui::createAppStyle());
    QStandardPaths::setTestModeEnabled(true);

    openscp::testsupport::IsolatedSettings isolatedSettings;
    if (!isolatedSettings.isValid()) {
        std::cerr << "[FAIL] could not create isolated settings directory\n";
        return 1;
    }
    settingsRootPath = isolatedSettings.path();
    // Test mode keeps its own data folder, which is the test's to remove. A run
    // that did not end leaves its transfer queue there.
    const QString dataFolder =
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    (void)removeLocalEntry(dataFolder);
    openscp::test::TestHarness harness("MainWindow navigation");
    const int result = harness.run(argc, argv);
    openscp::testsupport::drainThreadPool();
    (void)removeLocalEntry(dataFolder);
    return result;
}

#include "main_window_navigation_tests.moc"
