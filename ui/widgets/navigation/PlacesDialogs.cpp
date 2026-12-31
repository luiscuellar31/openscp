// The dialogs that list the user's favorite and recent places.
#include "widgets/navigation/PlacesDialogs.hpp"

#include "logic/common/UiAlerts.hpp"
#include "openscp/SessionOptions.hpp"
#include "widgets/common/PaletteIcon.hpp"
#include "widgets/common/TwoLineItemDelegate.hpp"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QListWidget>
#include <QPushButton>
#include <QTabWidget>
#include <QTextDocument>
#include <QVBoxLayout>

namespace openscpui {

PlacesDialog::PlacesDialog(NavigationStore &store, const QString &remoteScope,
                           QWidget *parent)
    : QDialog(parent), store_(store), remoteScope_(remoteScope),
      tabs_(new QTabWidget(this)) {
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(16);
    layout->addWidget(tabs_, 1);
}

void PlacesDialog::addTab(const QString &title) {
    auto *list = new QListWidget(tabs_);
#ifndef Q_OS_MACOS
    // The tabs already have an edge around it.
    list->setFrameShape(QFrame::NoFrame);
#endif
    list->setItemDelegate(new TwoLineItemDelegate(list));
    list->setIconSize(QSize(32, 32));
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    list->setAlternatingRowColors(true);
    list->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    tabs_->addTab(list, title);
}

void PlacesDialog::addButtons(const QString &favoriteText,
                              const QString &clearText) {
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    openButton_ = buttons->addButton(tr("Open"), QDialogButtonBox::ActionRole);
    favoriteButton_ =
        buttons->addButton(favoriteText, QDialogButtonBox::ActionRole);
    clearButton_ = buttons->addButton(clearText, QDialogButtonBox::ActionRole);
    layout()->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(openButton_, &QPushButton::clicked, this,
            &PlacesDialog::openSelected);
    connect(tabs_, &QTabWidget::currentChanged, this,
            [this] { updateActions(); });
    for (int tab = 0; tab < tabs_->count(); ++tab) {
        const QListWidget *places = list(static_cast<Place>(tab));
        connect(places, &QListWidget::itemDoubleClicked, this,
                &PlacesDialog::openSelected);
        connect(places, &QListWidget::itemSelectionChanged, this,
                [this] { updateActions(); });
    }
}

void PlacesDialog::showFolders(Place place, const QStringList &paths,
                               const QString &emptyText) {
    QListWidget *folders = list(place);
    folders->clear();
    const bool remote = place == Place::RemoteFolder;
    const QIcon icon = paletteIcon(
        remote ? QStringLiteral(":/assets/icons/action-open-folder-remote.svg")
               : QStringLiteral(":/assets/icons/folder.svg"));
    for (const QString &stored : paths) {
        const QString path = remote
                                 ? NavigationStore::normalizeRemotePath(stored)
                                 : NavigationStore::normalizeLocalPath(stored);
        if (path.isEmpty())
            continue;
        const QString shown = remote ? path : QDir::toNativeSeparators(path);
        // A root has no name of its own.
        const QString name = QFileInfo(path).fileName();
        addPlace(folders, icon, name.isEmpty() ? shown : name, shown, path);
    }
    finishList(folders, emptyText);
}

void PlacesDialog::addPlace(QListWidget *list, const QIcon &icon,
                            const QString &name, const QString &detail,
                            const QString &value) {
    // The name tells places apart; the detail goes in gray under it.
    auto *item = new QListWidgetItem(icon, name, list);
    item->setData(Qt::AccessibleDescriptionRole, detail);
    // A remote folder name could otherwise be read as markup.
    item->setToolTip(Qt::convertFromPlainText(detail, Qt::WhiteSpacePre));
    item->setData(Qt::UserRole, value);
}

void PlacesDialog::finishList(QListWidget *list, const QString &emptyText) {
    if (list->count() > 0) {
        list->setCurrentRow(0);
        return;
    }
    auto *item = new QListWidgetItem(emptyText, list);
    item->setFlags(Qt::NoItemFlags);
}

QListWidget *PlacesDialog::list(Place place) const {
    return static_cast<QListWidget *>(tabs_->widget(static_cast<int>(place)));
}

bool PlacesDialog::hasPlaces(Place place) const {
    // Without places, the list holds only the text that says so.
    const QListWidgetItem *first = list(place)->item(0);
    return first && !first->data(Qt::UserRole).toString().isEmpty();
}

PlacesDialog::Place PlacesDialog::currentPlace() const {
    return static_cast<Place>(tabs_->currentIndex());
}

NavigationStore::Location PlacesDialog::currentLocation() const {
    return currentPlace() == Place::RemoteFolder
               ? NavigationStore::Location::Remote
               : NavigationStore::Location::Local;
}

QString PlacesDialog::selectedValue() const {
    // Not the current item: reaching the list with the keyboard gives it one
    // without highlighting it.
    const auto chosen = list(currentPlace())->selectedItems();
    return chosen.isEmpty() ? QString()
                            : chosen.first()->data(Qt::UserRole).toString();
}

void PlacesDialog::openSelected() {
    const QString value = selectedValue();
    if (!value.isEmpty())
        emit openRequested(currentPlace(), value);
}

FavoritesDialog::FavoritesDialog(NavigationStore &store,
                                 const QString &remoteScope, QWidget *parent)
    : PlacesDialog(store, remoteScope, parent) {
    setObjectName(QStringLiteral("favoritesDialog"));
    setWindowTitle(tr("Favorites"));
    resize(640, 420);
    setMinimumSize(520, 340);
    addTab(tr("This computer"));
    addTab(tr("Server"));
    addButtons(tr("Remove from favorites"), tr("Remove all"));
    connect(favoriteButton_, &QPushButton::clicked, this,
            &FavoritesDialog::removeSelected);
    connect(clearButton_, &QPushButton::clicked, this,
            &FavoritesDialog::clearCurrentTab);
    populate();
}

void FavoritesDialog::populate() {
    const QString noFavorites =
        tr("No favorites yet. Add one with the star of the path bar.");
    showFolders(Place::LocalFolder,
                store_.favorites(NavigationStore::Location::Local),
                noFavorites);
    showFolders(
        Place::RemoteFolder,
        store_.favorites(NavigationStore::Location::Remote, remoteScope_),
        remoteScope_.isEmpty() ? tr("Connect to a server to see its favorites")
                               : noFavorites);
    updateActions();
}

void FavoritesDialog::updateActions() {
    const bool selected = !selectedValue().isEmpty();
    openButton_->setEnabled(selected);
    favoriteButton_->setEnabled(selected);
    clearButton_->setEnabled(hasPlaces(currentPlace()));
}

void FavoritesDialog::removeSelected() {
    const QString path = selectedValue();
    // Toggling one that is gone from the store would add it back.
    if (store_.isFavorite(currentLocation(), path, remoteScope_)) {
        store_.toggleFavorite(currentLocation(), path, remoteScope_);
        emit favoritesChanged();
        emit statusMessage(tr("Favorite removed"), 2500);
    }
    populate();
    // Nothing stays chosen, so a double click on the button removes only one.
    QListWidget *favorites = list(currentPlace());
    favorites->setFocus();
    favorites->setCurrentRow(-1);
}

void FavoritesDialog::clearCurrentTab() {
    if (!UiAlerts::confirm(this, QMessageBox::NoIcon, windowTitle(),
                           tr("Remove all the favorites in this list?"),
                           tr("Remove all"))) {
        return;
    }
    store_.clearFavorites(currentLocation(), remoteScope_);
    emit favoritesChanged();
    populate();
}

HistoryDialog::HistoryDialog(NavigationStore &store, const QString &remoteScope,
                             QWidget *parent)
    : PlacesDialog(store, remoteScope, parent) {
    setObjectName(QStringLiteral("historyDialog"));
    setWindowTitle(tr("History"));
    resize(720, 460);
    setMinimumSize(560, 360);
    addTab(tr("Folders of this computer"));
    addTab(tr("Folders of the server"));
    addTab(tr("Servers"));
    addButtons(tr("Add to favorites"), tr("Clear history"));
    connect(favoriteButton_, &QPushButton::clicked, this,
            &HistoryDialog::toggleSelectedFavorite);
    connect(clearButton_, &QPushButton::clicked, this,
            &HistoryDialog::clearHistory);
    populate();
}

void HistoryDialog::populate() {
    const QString noHistory = tr("Nothing here yet");
    showFolders(Place::LocalFolder, store_.recentLocalPaths(), noHistory);
    showFolders(Place::RemoteFolder, store_.recentRemotePaths(remoteScope_),
                remoteScope_.isEmpty()
                    ? tr("Connect to a server to see its recent folders")
                    : noHistory);

    QListWidget *servers = list(Place::Server);
    servers->clear();
    const QIcon icon = paletteIcon(
        QStringLiteral(":/assets/icons/action-open-saved-sites.svg"));
    for (const QString &encoded : store_.recentServers()) {
        openscp::SessionOptions server;
        QString label;
        if (NavigationStore::decodeRecentServer(encoded, &server, &label))
            addPlace(servers, icon, QString::fromStdString(server.host), label,
                     encoded);
    }
    finishList(servers, noHistory);
    updateActions();
}

void HistoryDialog::updateActions() {
    const QString value = selectedValue();
    openButton_->setEnabled(!value.isEmpty());
    const bool folder = !value.isEmpty() && currentPlace() != Place::Server;
    favoriteButton_->setEnabled(folder);
    favoriteButton_->setText(
        folder && store_.isFavorite(currentLocation(), value, remoteScope_)
            ? tr("Remove from favorites")
            : tr("Add to favorites"));
    clearButton_->setEnabled(hasPlaces(Place::LocalFolder) ||
                             hasPlaces(Place::RemoteFolder) ||
                             hasPlaces(Place::Server));
}

void HistoryDialog::toggleSelectedFavorite() {
    const bool added =
        store_.toggleFavorite(currentLocation(), selectedValue(), remoteScope_);
    emit favoritesChanged();
    emit statusMessage(added ? tr("Favorite added") : tr("Favorite removed"),
                       2500);
    updateActions();
}

void HistoryDialog::clearHistory() {
    if (!UiAlerts::confirm(
            this, QMessageBox::NoIcon, tr("Clear history"),
            tr("Clear the whole history of folders and servers?"),
            tr("Clear history"))) {
        return;
    }
    store_.clearAllHistory();
    emit statusMessage(tr("History cleared"), 3000);
    populate();
}

} // namespace openscpui
