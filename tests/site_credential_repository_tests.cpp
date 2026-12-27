#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/persistence/SiteCredentialRepository.hpp"

#ifdef Q_OS_WIN
#include "logic/common/AppSettings.hpp"
#endif

#include <QCoreApplication>
#include <QHash>
#include <QUuid>

#include <memory>

namespace {

// Secrets reach the store as SecureString, which wipes its memory; a QString
// overload would invite passwords kept in strings that nothing wipes.
template <typename Value>
constexpr bool storesSecretsFrom =
    requires(SecretStore store, const QString &key, const Value &value) {
        store.setSecret(key, value);
    };
static_assert(storesSecretsFrom<openscp::SecureString>);
static_assert(!storesSecretsFrom<QString>,
              "secrets should never reach the store as a QString");

struct FakeSecretBackend {
    QHash<QString, openscp::SecureString> values;
    SecretStore::PersistStatus saveStatus = SecretStore::PersistStatus::Stored;
    SecretStore::LoadStatus missingLoadStatus =
        SecretStore::LoadStatus::Missing;
    SecretStore::LoadStatus loadStatus = SecretStore::LoadStatus::Loaded;
    SecretStore::DeleteStatus deleteStatus = SecretStore::DeleteStatus::Removed;

    SiteCredentialRepository::Backend interface() {
        return {
            [this](const QString &key, const openscp::SecureString &value) {
                if (saveStatus == SecretStore::PersistStatus::Stored)
                    values.insert(key, value);
                return SecretStore::PersistResult{saveStatus, {}};
            },
            [this](const QString &key) -> SecretStore::LoadResult {
                if (loadStatus != SecretStore::LoadStatus::Loaded) {
                    return {loadStatus,
                            {},
                            QStringLiteral("simulated load failure")};
                }
                const auto iterator = values.constFind(key);
                if (iterator == values.cend()) {
                    return {missingLoadStatus,
                            {},
                            missingLoadStatus ==
                                    SecretStore::LoadStatus::Missing
                                ? QString()
                                : QStringLiteral("simulated load failure")};
                }
                return {SecretStore::LoadStatus::Loaded, iterator.value(), {}};
            },
            [this](const QString &key) -> SecretStore::DeleteResult {
                if (deleteStatus != SecretStore::DeleteStatus::Removed) {
                    return {deleteStatus,
                            QStringLiteral("simulated delete failure")};
                }
                const bool existed = values.remove(key);
                return {existed ? SecretStore::DeleteStatus::Removed
                                : SecretStore::DeleteStatus::Missing,
                        {}};
            },
        };
    }
};

SiteEntry site(QString id = QStringLiteral("site-1"),
               QString name = QStringLiteral("Example")) {
    SiteEntry entry;
    entry.siteId = std::move(id);
    entry.name = std::move(name);
    entry.opt.proxy_type = openscp::ProxyType::Socks5;
    return entry;
}

OPENSCP_TEST(testSaveLoadAndRemoval, test) {
    FakeSecretBackend backend;
    SiteCredentialRepository repository(backend.interface());
    const SiteEntry entry = site();

    openscp::SessionOptions options = entry.opt;
    options.password = "password";
    options.private_key_passphrase = "passphrase";
    options.proxy_password = "proxy";
    const auto saved = repository.save(entry, options);
    test.check(saved.anyCredentialHandled && saved.issues.isEmpty(),
               "all configured credentials should be saved");
    test.check(backend.values.size() == 3,
               "each credential should use an independent key");

    SiteCredentialRepository::clearCredentialFields(options);
    const auto loaded = repository.load(entry, options);
    test.check(loaded.anyCredentialHandled && options.password == "password" &&
                   options.private_key_passphrase == "passphrase" &&
                   options.proxy_password == "proxy",
               "saved credentials should round-trip into session options");

    SiteCredentialRepository::clearCredentialFields(options);
    const auto removed = repository.save(entry, options);
    Q_UNUSED(removed);
    test.check(backend.values.isEmpty(),
               "saving absent credentials should remove stale values");
}

OPENSCP_TEST(testSaveKeepsCredentialsThatCouldNotBeRead, test) {
    FakeSecretBackend backend;
    SiteCredentialRepository repository(backend.interface());
    const SiteEntry entry = site();

    openscp::SessionOptions options = entry.opt;
    options.password = "password";
    options.private_key_passphrase = "passphrase";
    options.proxy_password = "proxy";
    const auto saved = repository.save(entry, options);
    test.check(saved.issues.isEmpty(), "credentials should be stored first");

    backend.loadStatus = SecretStore::LoadStatus::PermissionDenied;
    openscp::SessionOptions edited = entry.opt;
    const auto loaded = repository.load(entry, edited);
    test.check(loaded.issueKinds().size() == 3 && !edited.password,
               "unreadable credentials should be reported and left empty");

    backend.loadStatus = SecretStore::LoadStatus::Loaded;
    edited.private_key_passphrase = "new passphrase";
    const auto resaved = repository.save(entry, edited, loaded.issueKinds());
    const auto stored = [&](SiteCredentialKind kind) {
        return backend.values.value(
            SiteCredentialRepository::stableKey(entry, kind));
    };
    test.check(resaved.issues.isEmpty() &&
                   stored(SiteCredentialKind::Password) == "password" &&
                   stored(SiteCredentialKind::ProxyPassword) == "proxy",
               "saving should keep credentials that could not be read");
    test.check(stored(SiteCredentialKind::KeyPassphrase) == "new passphrase",
               "a value typed for an unreadable credential should replace it");
}

OPENSCP_TEST(testANewSiteHasNoCredentialsToRemove, test) {
    // Without a keyring, as Linux may be, adding a site that needs no password
    // warned that its three credentials could not be saved.
    FakeSecretBackend backend;
    backend.deleteStatus = SecretStore::DeleteStatus::BackendError;
    SiteCredentialRepository repository(backend.interface());
    const SiteEntry entry = site();
    openscp::SessionOptions options = entry.opt;
    test.check(repository.saveNew(entry, options).issues.isEmpty(),
               "a new site without credentials should have none to report");

    options.password = "password";
    test.check(repository.saveNew(entry, options).issues.isEmpty() &&
                   repository.copy(entry, site(QStringLiteral("site-2")))
                       .issues.isEmpty() &&
                   backend.values.size() == 2,
               "a new site and its duplicate should only save what they have");
}

OPENSCP_TEST(testStableCredentialCopy, test) {
    FakeSecretBackend backend;
    SiteCredentialRepository repository(backend.interface());
    const SiteEntry source =
        site(QStringLiteral("source-id"), QStringLiteral("Source"));

    openscp::SessionOptions options = source.opt;
    options.password = "source-password";
    const auto saved = repository.save(source, options);
    test.check(saved.issues.isEmpty(),
               "source credentials should be stored by stable site ID");

    SiteEntry target =
        site(QStringLiteral("target-id"), QStringLiteral("Duplicate"));
    const auto copied = repository.copy(source, target);
    const auto targetKey = SiteCredentialRepository::stableKey(
        target, SiteCredentialKind::Password);
    const auto iterator = backend.values.constFind(targetKey);
    test.check(copied.issues.isEmpty() && iterator != backend.values.cend() &&
                   iterator.value() == "source-password",
               "copy should duplicate credentials under the target identity");
}

OPENSCP_TEST(testFailureReporting, test) {
    FakeSecretBackend backend;
    backend.saveStatus = SecretStore::PersistStatus::PermissionDenied;
    SiteCredentialRepository repository(backend.interface());
    SiteEntry entry = site();
    openscp::SessionOptions options = entry.opt;
    options.password = "secret";

    const auto result = repository.save(entry, options);
    test.check(!result.anyCredentialHandled && result.issues.size() == 1,
               "backend failures should be returned structurally");
    test.check(result.issueMessages() ==
                   QStringList{QStringLiteral(
                       "Password: the secure storage did not allow it")},
               "backend failures should have a user-facing description");
}

OPENSCP_TEST(testLoadAndDeleteFailureReporting, test) {
    FakeSecretBackend backend;
    SiteCredentialRepository repository(backend.interface());
    SiteEntry entry = site();
    openscp::SessionOptions options = entry.opt;

    backend.missingLoadStatus = SecretStore::LoadStatus::PermissionDenied;
    const auto loaded = repository.load(entry, options);
    test.check(loaded.issues.size() == 3,
               "credential read failures should be distinguishable from "
               "missing values");

    backend.missingLoadStatus = SecretStore::LoadStatus::Missing;
    backend.deleteStatus = SecretStore::DeleteStatus::PermissionDenied;
    const auto removed = repository.removeAll(entry);
    test.check(removed.issues.size() == 3,
               "stable credential cleanup failures should be reported");
}

#ifdef Q_OS_WIN
OPENSCP_TEST(testWindowsDpapiSecretRoundTrip, test) {
    SecretStore store;
    const QString key = QStringLiteral("test/dpapi/%1")
                            .arg(QUuid::createUuid().toString(QUuid::Id128));
    const openscp::SecureString value("s3cret-\u2713-\u00f1");

    const auto stored = store.setSecret(key, value);
    test.check(stored.isStored(),
               "Windows DPAPI should store a per-user encrypted secret");
    openscpui::AppSettings rawSettings(
        openscpui::AppSettings::Store::SecretFallback);
    const QByteArray rawValue = rawSettings.value(key).toByteArray();
    test.check(rawValue.startsWith("dpapi-v1:") &&
                   !rawValue.contains(value.data()),
               "Windows settings should contain only versioned ciphertext");
    const auto restored = store.getSecret(key);
    test.check(restored.isLoaded() && restored.value == value,
               "Windows DPAPI should decrypt the original UTF-8 secret");
    test.check(!SecretStore::insecureFallbackActive(),
               "Windows DPAPI must not be reported as an insecure fallback");

    const auto removed = store.removeSecret(key);
    test.check(removed.isRemovedOrMissing() &&
                   store.getSecret(key).status ==
                       SecretStore::LoadStatus::Missing,
               "removing a Windows DPAPI secret should be persistent");
}
#endif

} // namespace

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("OpenSCP-tests"));
    QCoreApplication::setApplicationName(
        QStringLiteral("site-credential-repository-tests"));
    // The Windows DPAPI secrets live in settings, which must not be the
    // user's own.
    openscp::testsupport::IsolatedSettings settingsRoot;
    if (!settingsRoot.isValid()) {
        std::cerr << "[FAIL] could not create isolated settings directory\n";
        return 1;
    }
    openscp::test::TestHarness harness("site credential repository");
    return harness.run(argc, argv);
}
