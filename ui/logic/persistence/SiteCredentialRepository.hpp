// Centralized saved-site credential storage.
#pragma once

#include "logic/persistence/SecretStore.hpp"
#include "logic/persistence/SiteEntry.hpp"

#include <QStringList>
#include <QVector>

#include <functional>
#include <optional>

enum class SiteCredentialKind {
    Password,
    KeyPassphrase,
    ProxyPassword,
};

struct SiteCredentialIssue {
    SiteCredentialKind kind = SiteCredentialKind::Password;
    SecretStore::PersistResult result;
};

struct SiteCredentialOperationResult {
    bool anyCredentialHandled = false;
    QVector<SiteCredentialIssue> issues;

    [[nodiscard]] QStringList issueMessages() const;
    [[nodiscard]] QVector<SiteCredentialKind> issueKinds() const;
};

class SiteCredentialRepository {
    public:
    struct Backend {
        std::function<SecretStore::PersistResult(const QString &,
                                                 const openscp::SecureString &)>
            store;
        std::function<SecretStore::LoadResult(const QString &)> load;
        std::function<SecretStore::DeleteResult(const QString &)> remove;
    };

    explicit SiteCredentialRepository(Backend backend = systemBackend());

    // Empty credentials remove the stored value, except the kinds in
    // `keepWhenEmpty`, such as those whose stored value could not be read.
    [[nodiscard]] SiteCredentialOperationResult
    save(const SiteEntry &site, const openscp::SessionOptions &options,
         const QVector<SiteCredentialKind> &keepWhenEmpty = {});
    // For a site just created, which has nothing stored to remove. Trying to
    // would fail where the keyring of Linux does not answer.
    [[nodiscard]] SiteCredentialOperationResult
    saveNew(const SiteEntry &site, const openscp::SessionOptions &options);
    [[nodiscard]] SiteCredentialOperationResult
    load(const SiteEntry &site, openscp::SessionOptions &options);
    // `target` is a site just created.
    [[nodiscard]] SiteCredentialOperationResult copy(const SiteEntry &source,
                                                     const SiteEntry &target);

    [[nodiscard]] SiteCredentialOperationResult
    removeAll(const SiteEntry &site);

    [[nodiscard]] static QString stableKey(const SiteEntry &site,
                                           SiteCredentialKind kind);
    [[nodiscard]] static QString itemName(SiteCredentialKind kind);
    [[nodiscard]] static QString itemLabel(SiteCredentialKind kind);
    [[nodiscard]] static QString statusLabel(SecretStore::PersistStatus status);
    static void clearCredentialFields(openscp::SessionOptions &options);
    [[nodiscard]] static Backend systemBackend();

    private:
    [[nodiscard]] std::optional<openscp::SecureString>
    readValue(const SiteEntry &site, SiteCredentialKind kind,
              SiteCredentialOperationResult &result);
    [[nodiscard]] SecretStore::PersistResult
    storeValue(const SiteEntry &site, SiteCredentialKind kind,
               const openscp::SecureString &value);
    Backend backend_;
};
