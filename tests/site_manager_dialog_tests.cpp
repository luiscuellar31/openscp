#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/connections/TlsKeyTrust.hpp"
#include "logic/navigation/NavigationScope.hpp"
#include "logic/navigation/NavigationStore.hpp"
#include "logic/persistence/SavedSitesPersistence.hpp"
#include "logic/persistence/SiteCredentialRepository.hpp"
#include "widgets/dialogs/ConnectionDialog.hpp"
#include "widgets/dialogs/SiteManagerDialog.hpp"

#include <QApplication>
#include <QFile>
#include <QHash>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QStyleOptionViewItem>
#include <QTimer>

#include <functional>
#include <iostream>
#include <string>
#include <utility>

namespace {

using openscp::testsupport::TemporaryDir;

QHash<QString, openscp::SecureString> &testSecrets() {
    static QHash<QString, openscp::SecureString> secrets;
    return secrets;
}

void clearSavedSites() {
    QSettings().clear();
    testSecrets().clear();
}

SiteEntry savedSiteFixture() {
    SiteEntry site;
    site.siteId = QStringLiteral("site-manager-test-id");
    site.name = QStringLiteral("Test server");
    site.opt.protocol = openscp::Protocol::Sftp;
    site.opt.host = "sftp.example";
    site.opt.port = 22;
    site.opt.username = "alice";
    return site;
}

// Answers the message boxes that open next, in turn, from inside their own
// event loops, and records the text of each one.
void answerNextMessageBoxes(QObject *context,
                            QList<QMessageBox::StandardButton> answers,
                            QStringList &texts) {
    if (answers.isEmpty())
        return;
    QTimer::singleShot(0, context, [context, answers, &texts]() mutable {
        auto *box =
            qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box)
            return;
        texts << box->text();
        const QMessageBox::StandardButton answer = answers.takeFirst();
        answerNextMessageBoxes(context, answers, texts);
        box->done(answer);
    });
}

OPENSCP_TEST(testEmptyStateIsTheInitialCallToAction, test) {
    clearSavedSites();
    SiteManagerDialog dialog;

    auto *content = dialog.findChild<QStackedWidget *>(
        QStringLiteral("siteManagerContent"));
    auto *emptyState =
        dialog.findChild<QWidget *>(QStringLiteral("siteManagerEmptyState"));
    auto *search =
        dialog.findChild<QLineEdit *>(QStringLiteral("siteManagerSearch"));
    auto *title =
        dialog.findChild<QLabel *>(QStringLiteral("siteManagerEmptyTitle"));
    auto *description = dialog.findChild<QLabel *>(
        QStringLiteral("siteManagerEmptyDescription"));
    auto *addButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerEmptyAddButton"));
    auto *footerAddButton =
        dialog.findChild<QPushButton *>(QStringLiteral("siteManagerAddButton"));
    auto *footerEditButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerEditButton"));
    auto *footerDuplicateButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerDuplicateButton"));
    auto *footerDeleteButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerDeleteButton"));
    auto *footerConnectButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerConnectButton"));
    auto *closeButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerCloseButton"));

    test.check(content && emptyState && search && title && description &&
                   addButton && footerAddButton && footerEditButton &&
                   footerDuplicateButton && footerDeleteButton &&
                   footerConnectButton && closeButton,
               "the Site Manager should expose a complete empty state");
    if (!content || !emptyState || !search || !title || !description ||
        !addButton || !footerAddButton || !footerEditButton ||
        !footerDuplicateButton || !footerDeleteButton || !footerConnectButton ||
        !closeButton) {
        return;
    }

    test.check(content->currentWidget() == emptyState,
               "the empty state should replace the list when no sites exist");
    test.check(search->isHidden(),
               "search should be hidden when there are no sites to search");
    test.check(title->text() == QStringLiteral("No saved sites"),
               "the empty state should explain why the list is blank");
    test.check(!description->text().trimmed().isEmpty(),
               "the empty state should explain what adding a site does");
    test.check(addButton->isEnabled() && addButton->isDefault(),
               "adding a site should be the primary empty-state action");
    test.check(description->sizePolicy().hasHeightForWidth(),
               "wrapped empty-state text should reserve its required height");
    test.check(footerAddButton->isHidden() && footerEditButton->isHidden() &&
                   footerDuplicateButton->isHidden() &&
                   footerDeleteButton->isHidden() &&
                   footerConnectButton->isHidden(),
               "site actions should not duplicate or clutter the empty state");
    test.check(!closeButton->isHidden(),
               "Close should remain available in the empty state");
}

OPENSCP_TEST(testReloadSwitchesBetweenEmptyStateAndTable, test) {
    clearSavedSites();
    SiteManagerDialog dialog;

    const auto saveResult =
        SavedSitesPersistence::saveSites({savedSiteFixture()});
    test.check(saveResult.ok,
               std::string("the saved-site fixture should persist: ") +
                   saveResult.error.toStdString());
    if (!saveResult.ok)
        return;

    dialog.reloadFromSettings();
    auto *content = dialog.findChild<QStackedWidget *>(
        QStringLiteral("siteManagerContent"));
    auto *list =
        dialog.findChild<QListView *>(QStringLiteral("savedSitesList"));
    auto *search =
        dialog.findChild<QLineEdit *>(QStringLiteral("siteManagerSearch"));
    auto *footerAddButton =
        dialog.findChild<QPushButton *>(QStringLiteral("siteManagerAddButton"));
    auto *footerEditButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerEditButton"));
    auto *footerDuplicateButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerDuplicateButton"));
    auto *footerDeleteButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerDeleteButton"));
    auto *footerConnectButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerConnectButton"));

    test.check(content && list && search && footerAddButton &&
                   footerEditButton && footerDuplicateButton &&
                   footerDeleteButton && footerConnectButton,
               "the populated Site Manager widgets should be available");
    if (!content || !list || !search || !footerAddButton || !footerEditButton ||
        !footerDuplicateButton || !footerDeleteButton || !footerConnectButton) {
        return;
    }

    test.check(content->currentWidget() == list,
               "the list should replace the empty state after a site appears");
    test.check(!search->isHidden(),
               "search should be restored when saved sites exist");
    test.check(list->model() && list->model()->rowCount() == 1,
               "the restored list should contain the saved site");
    // The table showed protocol, host and user in columns of their own.
    if (list->model() && list->model()->rowCount() == 1) {
        const QModelIndex site = list->model()->index(0, 0);
        test.check(site.data().toString() == QStringLiteral("Test server") &&
                       site.data(Qt::AccessibleDescriptionRole).toString() ==
                           QStringLiteral("alice@sftp.example, SFTP") &&
                       !site.data(Qt::DecorationRole).value<QIcon>().isNull(),
                   "a site's row should show its name, then its server");
        QStyleOptionViewItem option;
        option.initFrom(list);
        test.check(list->itemDelegate()->sizeHint(option, site).height() >=
                       2 * option.fontMetrics.height(),
                   "a site's row should fit its two lines");
    }
    test.check(!footerAddButton->isHidden() && !footerEditButton->isHidden() &&
                   !footerDuplicateButton->isHidden() &&
                   !footerDeleteButton->isHidden() &&
                   !footerConnectButton->isHidden(),
               "site actions should return with the populated list");

    const auto clearResult = SavedSitesPersistence::saveSites({});
    test.check(clearResult.ok, "the saved-site fixture should be removable");
    if (!clearResult.ok)
        return;

    dialog.reloadFromSettings();
    auto *emptyState =
        dialog.findChild<QWidget *>(QStringLiteral("siteManagerEmptyState"));
    test.check(emptyState && content->currentWidget() == emptyState,
               "removing the final site should restore the empty state");
    test.check(search->isHidden(),
               "search should hide again after the final site is removed");
}

OPENSCP_TEST(testChangesKeepSitesSavedElsewhere, test) {
    clearSavedSites();
    const SiteEntry kept = savedSiteFixture();
    SiteEntry removed = savedSiteFixture();
    removed.siteId = QStringLiteral("site-manager-removed-id");
    removed.name = QStringLiteral("Old server");
    test.check(SavedSitesPersistence::saveSites({removed}).ok,
               "the first saved site should persist");
    SiteManagerDialog dialog;
    // Saved while the dialog is open, as a quick connection does.
    test.check(SavedSitesPersistence::saveSites({removed, kept}).ok,
               "a site saved elsewhere should persist");

    auto *list =
        dialog.findChild<QListView *>(QStringLiteral("savedSitesList"));
    auto *deleteButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerDeleteButton"));
    test.check(list && list->model() && deleteButton &&
                   list->model()->rowCount() == 1,
               "the dialog should list the site it loaded");
    if (!list || !list->model() || !deleteButton)
        return;
    list->setCurrentIndex(list->model()->index(0, 0));
    QStringList questions;
    answerNextMessageBoxes(&dialog, {QMessageBox::Yes}, questions);
    deleteButton->click();

    const auto stored = SavedSitesPersistence::loadSites().sites;
    test.check(stored.size() == 1 && stored.front().siteId == kept.siteId,
               "removing a site must keep the sites saved after the dialog "
               "loaded them");
    test.check(list->model()->rowCount() == 1,
               "the dialog should list the stored sites after a change");
}

// Answers the site form and its warnings as they open: `fill` completes the
// form each time it opens, counting from 1. Stops after `limit` forms.
class SiteFormDriver {
    public:
    SiteFormDriver(int limit, std::function<void(ConnectionDialog &, int)> fill)
        : limit_(limit), fill_(std::move(fill)) {
        timer_.setInterval(1);
        QObject::connect(&timer_, &QTimer::timeout, &timer_,
                         [this] { answer(); });
        timer_.start();
    }

    int forms = 0;
    int nameWarnings = 0;

    private:
    void answer() {
        QWidget *modal = QApplication::activeModalWidget();
        if (auto *box = qobject_cast<QMessageBox *>(modal)) {
            // Where Linux has no keyring, others warn about the credentials.
            if (box->text().contains(QStringLiteral("a site named")) ||
                box->text().contains(QStringLiteral("Write a name")))
                ++nameWarnings;
            box->accept();
        } else if (auto *form = qobject_cast<ConnectionDialog *>(modal)) {
            if (++forms > limit_) {
                form->reject();
                return;
            }
            fill_(*form, forms);
            form->accept();
        }
    }

    int limit_;
    std::function<void(ConnectionDialog &, int)> fill_;
    QTimer timer_;
};

OPENSCP_TEST(testARejectedNameKeepsTheForm, test) {
    // The form closed before its name was checked, and all it held was lost.
    clearSavedSites();
    test.check(SavedSitesPersistence::saveSites({savedSiteFixture()}).ok,
               "the fixture should be stored");
    SiteManagerDialog dialog;
    const auto field = [](ConnectionDialog &form, const char *name) {
        return form.findChild<QLineEdit *>(QString::fromLatin1(name));
    };

    QString keptHost;
    {
        SiteFormDriver driver(3, [&](ConnectionDialog &form, int time) {
            if (time == 1) {
                field(form, "connectionSiteName")
                    ->setText(QStringLiteral("test SERVER"));
                field(form, "connectionHost")
                    ->setText(QStringLiteral("second.example"));
                return;
            }
            keptHost = field(form, "connectionHost")->text();
            field(form, "connectionSiteName")
                ->setText(QStringLiteral("Second server"));
        });
        QMetaObject::invokeMethod(&dialog, "onAdd");
        test.check(driver.forms == 2 && driver.nameWarnings == 1,
                   "a repeated name should bring the new site's form back");
    }
    QVector<SiteEntry> sites = SavedSitesPersistence::loadSites().sites;
    test.check(keptHost == QStringLiteral("second.example") &&
                   sites.size() == 2 &&
                   sites.back().name == QStringLiteral("Second server") &&
                   sites.back().opt.host == "second.example",
               "the form should keep what was typed and save it");

    dialog.reloadFromSettings();
    auto *list =
        dialog.findChild<QListView *>(QStringLiteral("savedSitesList"));
    test.check(list && list->model()->rowCount() == 2,
               "both sites should be listed");
    if (!list || list->model()->rowCount() != 2)
        return;
    list->setCurrentIndex(list->model()->index(0, 0)); // "Second server"
    keptHost.clear();
    {
        SiteFormDriver driver(3, [&](ConnectionDialog &form, int time) {
            if (time == 1) {
                field(form, "connectionSiteName")->clear();
                field(form, "connectionHost")
                    ->setText(QStringLiteral("moved.example"));
                return;
            }
            keptHost = field(form, "connectionHost")->text();
            field(form, "connectionSiteName")
                ->setText(QStringLiteral("Moved server"));
        });
        QMetaObject::invokeMethod(&dialog, "onEdit");
        test.check(driver.forms == 2 && driver.nameWarnings == 1,
                   "an empty name should bring the edited site's form back");
    }
    sites = SavedSitesPersistence::loadSites().sites;
    test.check(keptHost == QStringLiteral("moved.example") &&
                   sites.size() == 2 &&
                   sites.back().name == QStringLiteral("Moved server") &&
                   sites.back().opt.host == "moved.example",
               "the edited site should keep what was typed and save it");
}

OPENSCP_TEST(testANewSiteIsNamedAfterItsServer, test) {
    // An empty form was saved as a site named "@", and one without a user as
    // "@host".
    clearSavedSites();
    SiteManagerDialog dialog;
    SiteFormDriver driver(3, [](ConnectionDialog &form, int time) {
        if (time == 2) {
            form.findChild<QLineEdit *>(QStringLiteral("connectionHost"))
                ->setText(QStringLiteral("sftp.example"));
        }
    });
    QMetaObject::invokeMethod(&dialog, "onAdd");
    const QVector<SiteEntry> sites = SavedSitesPersistence::loadSites().sites;
    test.check(driver.nameWarnings == 1 && sites.size() == 1 &&
                   sites.front().name == QStringLiteral("sftp.example"),
               "a site should need a name or a host, and take its host's name");
}

OPENSCP_TEST(testDuplicateKeepsPercentSignsInTheName, test) {
    // The number went in with a second arg(), which replaced the "%1" of the
    // name first: a second copy of "a%1b" was named "a2b copy %2".
    clearSavedSites();
    SiteEntry original = savedSiteFixture();
    original.name = QStringLiteral("a%1b");
    SiteEntry firstCopy = savedSiteFixture();
    firstCopy.siteId = QStringLiteral("site-manager-first-copy-id");
    firstCopy.name = QStringLiteral("a%1b copy");
    test.check(SavedSitesPersistence::saveSites({original, firstCopy}).ok,
               "the sites to duplicate should be saved");
    SiteManagerDialog dialog;
    auto *list =
        dialog.findChild<QListView *>(QStringLiteral("savedSitesList"));
    auto *duplicateButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerDuplicateButton"));
    test.check(list && duplicateButton,
               "the duplicate test needs the list and its button");
    if (!list || !duplicateButton)
        return;
    // Sorted by name, the original comes first.
    list->setCurrentIndex(list->model()->index(0, 0));
    // Duplicating asks whether to copy the credentials.
    QTimer::singleShot(0, &dialog, [] {
        if (auto *box =
                qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
            box->done(QMessageBox::No);
    });
    duplicateButton->click();

    QStringList names;
    for (const SiteEntry &site : SavedSitesPersistence::loadSites().sites)
        names << site.name;
    test.check(names.contains(QStringLiteral("a%1b copy 2")),
               "the second copy should be numbered after the whole name: " +
                   names.join(QStringLiteral(", ")).toStdString());
}

// One click used to delete a site, and its credentials in the keychain when
// that setting is on, without asking.
OPENSCP_TEST(testRemovingASiteAsksFirst, test) {
    clearSavedSites();
    test.check(SavedSitesPersistence::saveSites({savedSiteFixture()}).ok,
               "the site to delete should be saved");
    SiteManagerDialog dialog;
    auto *list =
        dialog.findChild<QListView *>(QStringLiteral("savedSitesList"));
    auto *deleteButton = dialog.findChild<QPushButton *>(
        QStringLiteral("siteManagerDeleteButton"));
    test.check(list && deleteButton,
               "the delete test needs the list and its button");
    if (!list || !deleteButton)
        return;
    list->setCurrentIndex(list->model()->index(0, 0));
    QString question;
    QMessageBox::StandardButton defaultAnswer = QMessageBox::NoButton;
    QTimer::singleShot(0, &dialog, [&question, &defaultAnswer] {
        if (auto *box = qobject_cast<QMessageBox *>(
                QApplication::activeModalWidget())) {
            question = box->text();
            defaultAnswer = box->standardButton(box->defaultButton());
            box->done(defaultAnswer);
        }
    });
    deleteButton->click();
    test.check(question.contains(savedSiteFixture().name),
               "deleting a site should first ask, naming the site");
    test.check(defaultAnswer == QMessageBox::Cancel,
               "keeping the site should be the default answer");
    test.check(SavedSitesPersistence::loadSites().sites.size() == 1,
               "canceling should keep the site");
}

OPENSCP_TEST(testDeletingASiteForgetsWhatWasSavedForIt, test) {
    // The passwords, favorites and history of a deleted site stayed saved,
    // where nothing could use or delete them any more.
    using Location = openscpui::NavigationStore::Location;
    clearSavedSites();
    openscpui::NavigationStore navigation;
    const auto scope = [](const SiteEntry &site) {
        return openscpui::savedSiteNavigationScope(site.siteId);
    };
    const auto site = [](const char *id) {
        SiteEntry entry = savedSiteFixture();
        entry.siteId = QString::fromLatin1(id);
        entry.name = QString::fromLatin1(id);
        entry.opt.protocol = openscp::Protocol::Ftps;
        entry.opt.host = "ftps.example";
        entry.opt.port = 990;
        return entry;
    };
    const QVector<SiteEntry> sites{site("a-first"), site("b-second")};
    test.check(SavedSitesPersistence::saveSites(sites).ok,
               "both sites should be saved");
    for (const SiteEntry &entry : sites) {
        openscp::SessionOptions options = entry.opt;
        options.password = "password";
        options.private_key_passphrase = "passphrase";
        test.check(
            SiteCredentialRepository().saveNew(entry, options).issues.isEmpty(),
            "the passwords of each site should be saved");
        navigation.addRecentRemotePath(scope(entry), QStringLiteral("/seen"));
        navigation.toggleFavorite(Location::Remote, QStringLiteral("/liked"),
                                  scope(entry));
    }
    openscpui::rememberTlsKeyPin(sites.front().opt, "sha256//c2VydmVyLWtleQ==");

    // Tells how many things are still saved for a site.
    const auto kept = [&](const SiteEntry &entry) {
        qsizetype count =
            navigation.recentRemotePaths(scope(entry)).size() +
            navigation.favorites(Location::Remote, scope(entry)).size();
        for (auto secret = testSecrets().keyBegin();
             secret != testSecrets().keyEnd(); ++secret)
            count += secret->contains(entry.siteId) ? 1 : 0;
        return count;
    };
    const auto deleteFirstListedSite = [&test] {
        SiteManagerDialog dialog;
        auto *list =
            dialog.findChild<QListView *>(QStringLiteral("savedSitesList"));
        auto *deleteButton = dialog.findChild<QPushButton *>(
            QStringLiteral("siteManagerDeleteButton"));
        test.check(list && deleteButton, "the dialog should offer to delete");
        if (!list || !deleteButton)
            return;
        list->setCurrentIndex(list->model()->index(0, 0));
        QStringList questions;
        answerNextMessageBoxes(&dialog, {QMessageBox::Yes}, questions);
        deleteButton->click();
        test.check(questions.size() == 1 &&
                       questions.front().contains(
                           QStringLiteral("and its saved passwords")),
                   "the question should say that the passwords go too");
    };

    test.check(kept(sites.front()) == 4 && kept(sites.back()) == 4,
               "each site should start with two passwords, a favorite and a "
               "recent folder");
    deleteFirstListedSite();
    test.check(kept(sites.front()) == 0,
               "nothing should stay saved for a deleted site");
    test.check(kept(sites.back()) == 4,
               "what is saved for another site should stay");
    test.check(openscpui::trustedTlsKeyPin(sites.back().opt).has_value(),
               "the key of a server that another site uses should stay");
    deleteFirstListedSite();
    test.check(kept(sites.back()) == 0 &&
                   !openscpui::trustedTlsKeyPin(sites.back().opt).has_value(),
               "the key of a server should go with the last site that uses it");
}

OPENSCP_TEST(testRemovingASiteOnlyRemovesItsHostKeyWhenAsked, test) {
    clearSavedSites();
    TemporaryDir directory;
    const QString knownHosts =
        directory.filePath(QStringLiteral("known_hosts"));
    const auto writeKnownHosts = [&knownHosts] {
        QFile file(knownHosts);
        return file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
               file.write("sftp.example ssh-ed25519 "
                          "AAAAC3NzaC1lZDI1NTE5AAAAILZlz+tnMZZGpyX4/"
                          "qwU9iIfMHkUqPnwGwGZRuQQ3v1d\n") > 0;
    };
    const auto keyKept = [&knownHosts] {
        QFile file(knownHosts);
        return file.open(QIODevice::ReadOnly) &&
               file.readAll().contains("sftp.example");
    };
    const auto site = [&knownHosts](const char *id,
                                    openscp::Protocol protocol) {
        SiteEntry entry = savedSiteFixture();
        entry.siteId = QString::fromLatin1(id);
        entry.name = QString::fromLatin1(id);
        entry.opt.protocol = protocol;
        entry.opt.known_hosts_path = knownHosts.toStdString();
        return entry;
    };

    // Removes the only listed site, answering the host key question with
    // `answer`, and tells whether it was asked.
    const auto removeOnlySite = [&test](const QVector<SiteEntry> &sites,
                                        QMessageBox::StandardButton answer) {
        test.check(SavedSitesPersistence::saveSites(sites).ok,
                   "the host key sites should be saved");
        SiteManagerDialog dialog;
        auto *list =
            dialog.findChild<QListView *>(QStringLiteral("savedSitesList"));
        auto *deleteButton = dialog.findChild<QPushButton *>(
            QStringLiteral("siteManagerDeleteButton"));
        if (!list || !deleteButton)
            return false;
        list->setCurrentIndex(list->model()->index(0, 0));
        // The deletion is confirmed first; a second question is the key's.
        QStringList questions;
        answerNextMessageBoxes(&dialog, {QMessageBox::Yes, answer}, questions);
        deleteButton->click();
        return questions.size() > 1;
    };

    test.check(writeKnownHosts(), "the known_hosts fixture should be written");
    const SiteEntry first = site("a-first", openscp::Protocol::Sftp);
    const SiteEntry second = site("b-second", openscp::Protocol::Scp);
    test.check(!removeOnlySite({first, second}, QMessageBox::Yes) && keyKept(),
               "a key another saved site uses should stay without asking");
    test.check(!removeOnlySite({site("a-ftp", openscp::Protocol::Ftp)},
                               QMessageBox::Yes) &&
                   keyKept(),
               "removing an FTP site should not touch known_hosts");
    test.check(removeOnlySite({second}, QMessageBox::No) && keyKept(),
               "the key should stay when the user keeps it");
    test.check(removeOnlySite({second}, QMessageBox::Yes) && !keyKept(),
               "the key should go when the user asks for it");
    test.check(!removeOnlySite({second}, QMessageBox::Yes),
               "nothing should be asked once known_hosts lacks the key");
}

} // namespace

// Linked instead of the library's own, so that no test reads or changes the
// passwords of the person who runs them.
SecretStore::PersistResult
SecretStore::setSecret(const QString &key, const openscp::SecureString &value) {
    testSecrets().insert(key, value);
    return {PersistStatus::Stored, {}};
}

SecretStore::LoadResult SecretStore::getSecret(const QString &key) const {
    const auto secret = testSecrets().constFind(key);
    if (secret == testSecrets().cend())
        return {LoadStatus::Missing, {}, {}};
    return {LoadStatus::Loaded, secret.value(), {}};
}

SecretStore::DeleteResult SecretStore::removeSecret(const QString &key) {
    return {testSecrets().remove(key) ? DeleteStatus::Removed
                                      : DeleteStatus::Missing,
            {}};
}

bool SecretStore::insecureFallbackActive() {
    return false;
}

int main(int argc, char **argv) {
    QApplication application(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("OpenSCP-tests"));
    QApplication::setApplicationName(
        QStringLiteral("site-manager-dialog-tests"));

    openscp::testsupport::IsolatedSettings settingsRoot;
    if (!settingsRoot.isValid()) {
        std::cerr << "[FAIL] could not create isolated settings directory\n";
        return 1;
    }

    openscp::test::TestHarness harness("Site Manager dialog");
    const int result = harness.run(argc, argv);
    clearSavedSites();
    return result;
}
