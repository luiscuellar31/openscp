// The favorites and history dialogs: what they list and what they ask for.
#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "openscp/SessionOptions.hpp"
#include "widgets/navigation/PlacesDialogs.hpp"

#include <QApplication>
#include <QDir>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTabWidget>
#include <QTimer>

namespace {

using openscp::testsupport::TemporaryDir;
using openscpui::FavoritesDialog;
using openscpui::HistoryDialog;
using openscpui::NavigationStore;
using openscpui::PlacesDialog;
using Location = NavigationStore::Location;
using Place = PlacesDialog::Place;

const QString kScope = QStringLiteral("server-a");

struct Fixture {
    TemporaryDir directory;
    NavigationStore store = NavigationStore::forIniFile(
        directory.filePath(QStringLiteral("navigation.ini")));
    // Absolute on every platform, as the store keeps local folders.
    QString first = QDir(directory.path()).filePath(QStringLiteral("first"));
    QString second = QDir(directory.path()).filePath(QStringLiteral("second"));
};

QPushButton *button(const PlacesDialog &dialog, const QString &text) {
    for (QPushButton *candidate : dialog.findChildren<QPushButton *>()) {
        if (candidate->text() == text)
            return candidate;
    }
    return nullptr;
}

QListWidget *openTab(const PlacesDialog &dialog, Place place) {
    auto *tabs = dialog.findChild<QTabWidget *>();
    tabs->setCurrentIndex(static_cast<int>(place));
    return qobject_cast<QListWidget *>(tabs->currentWidget());
}

// What the dialog asked to open last.
struct Request {
    explicit Request(const PlacesDialog &dialog) {
        QObject::connect(
            &dialog, &PlacesDialog::openRequested, &dialog,
            [this](Place requested, const QString &requestedValue) {
                place = requested;
                value = requestedValue;
            });
    }
    Place place = Place::Server;
    QString value;
};

OPENSCP_TEST(testFavoritesOpenAndRemoveTheHighlightedPlace, test) {
    Fixture fixture;
    fixture.store.toggleFavorite(Location::Local, fixture.second);
    fixture.store.toggleFavorite(Location::Local, fixture.first);
    fixture.store.toggleFavorite(Location::Remote, QStringLiteral("/team"),
                                 kScope);
    FavoritesDialog dialog(fixture.store, kScope);
    Request request(dialog);
    int changes = 0;
    QObject::connect(&dialog, &PlacesDialog::favoritesChanged, &dialog,
                     [&changes] { ++changes; });
    QPushButton *open = button(dialog, QStringLiteral("Open selected"));
    QPushButton *remove =
        button(dialog, QStringLiteral("Remove from favorites"));
    test.check(open && remove, "the favorites should have their buttons");
    if (!open || !remove)
        return;

    // The buttons used to act on a row that nothing highlighted.
    QListWidget *local = openTab(dialog, Place::LocalFolder);
    test.check(local->count() == 2 && local->item(0)->isSelected(),
               "the first favorite should be highlighted");
    open->click();
    test.check(request.place == Place::LocalFolder &&
                   request.value == fixture.first,
               "opening should ask for the highlighted folder");
    remove->click();
    test.check(!fixture.store.isFavorite(Location::Local, fixture.first) &&
                   fixture.store.isFavorite(Location::Local, fixture.second) &&
                   changes == 1,
               "removing should take out only the highlighted favorite");
    remove->click();
    test.check(local->count() == 1 && !remove->isEnabled() &&
                   fixture.store.isFavorite(Location::Local, fixture.second),
               "a double click should not remove another favorite");
    local->setCurrentRow(0, QItemSelectionModel::NoUpdate);
    test.check(!remove->isEnabled(),
               "a row that is not highlighted should not be removed");
    local->setCurrentRow(0);
    test.check(remove->isEnabled(), "a chosen one should");

    QListWidget *remote = openTab(dialog, Place::RemoteFolder);
    emit remote->itemDoubleClicked(remote->item(0));
    test.check(request.place == Place::RemoteFolder &&
                   request.value == QStringLiteral("/team"),
               "a double click should ask for the remote folder");
}

OPENSCP_TEST(testRemoteFavoritesNeedASession, test) {
    Fixture fixture;
    fixture.store.toggleFavorite(Location::Local, fixture.first);
    FavoritesDialog dialog(fixture.store, QString());
    const QListWidget *remote = openTab(dialog, Place::RemoteFolder);
    bool anyEnabled = false;
    for (const char *text :
         {"Open selected", "Remove from favorites", "Clear favorites"}) {
        const QPushButton *action = button(dialog, QLatin1String(text));
        anyEnabled = anyEnabled || !action || action->isEnabled();
    }
    test.check(remote->count() == 1 &&
                   remote->item(0)->flags() == Qt::NoItemFlags && !anyEnabled,
               "without a session the tab should only say that it needs one");
}

OPENSCP_TEST(testHistoryKeepsFoldersAndClearsEverything, test) {
    Fixture fixture;
    fixture.store.addRecentLocalPath(fixture.first);
    fixture.store.addRecentRemotePath(kScope, QStringLiteral("/logs"));
    openscp::SessionOptions server;
    server.host = "files.example";
    fixture.store.addRecentServer(server);
    HistoryDialog dialog(fixture.store, kScope);
    Request request(dialog);
    QPushButton *open = button(dialog, QStringLiteral("Open selected"));
    QPushButton *favorite = button(dialog, QStringLiteral("Add to favorites"));
    QPushButton *clear = button(dialog, QStringLiteral("Clear history"));
    test.check(open && favorite && clear,
               "the history should have its buttons");
    if (!open || !favorite || !clear)
        return;

    openTab(dialog, Place::RemoteFolder);
    favorite->click();
    test.check(fixture.store.isFavorite(Location::Remote,
                                        QStringLiteral("/logs"), kScope) &&
                   favorite->text() == QStringLiteral("Remove from favorites"),
               "a recent folder should become a favorite");

    openTab(dialog, Place::Server);
    test.check(open->isEnabled() && !favorite->isEnabled(),
               "a server can be opened but is not a favorite");
    open->click();
    openscp::SessionOptions asked;
    test.check(request.place == Place::Server &&
                   NavigationStore::decodeRecentServer(request.value, &asked) &&
                   asked.host == "files.example",
               "opening should ask for the recent server");

    QTimer::singleShot(0, &dialog, [] {
        auto *question =
            qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (question)
            question->button(QMessageBox::Yes)->click();
    });
    clear->click();
    test.check(fixture.store.recentLocalPaths().isEmpty() &&
                   fixture.store.recentServers().isEmpty() &&
                   !open->isEnabled() && !clear->isEnabled(),
               "clearing should leave nothing to open");
}

} // namespace

int main(int argc, char **argv) {
    openscp::test::TestHarness harness("places dialogs");
    return harness.runWithApplication<QApplication>(argc, argv);
}
