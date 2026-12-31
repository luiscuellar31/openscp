#include "logic/navigation/NavigationStore.hpp"

#include "logic/navigation/RemotePath.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <utility>

namespace openscpui {

namespace {

constexpr int kMaximumRecentEntries = 20;

// Windows and macOS volumes usually ignore case in names; Linux ones do not,
// so there ~/Docs and ~/docs are two favorites.
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
constexpr Qt::CaseSensitivity kLocalPathCase = Qt::CaseInsensitive;
#else
constexpr Qt::CaseSensitivity kLocalPathCase = Qt::CaseSensitive;
#endif

} // namespace

namespace {

QString runningScope(const QString &explicitName, const QString &running) {
    if (!explicitName.isEmpty())
        return explicitName;
    return running.isEmpty() ? QStringLiteral("OpenSCP") : running;
}

} // namespace

NavigationStore::NavigationStore(QString organization, QString application)
    : organization_(
          runningScope(organization, QCoreApplication::organizationName())),
      application_(
          runningScope(application, QCoreApplication::applicationName())) {
}

NavigationStore::NavigationStore(QString settingsFile,
                                 AppSettings::Format format)
    : settingsFile_(std::move(settingsFile)), settingsFormat_(format) {
}

NavigationStore NavigationStore::forIniFile(const QString &filePath) {
    return NavigationStore(filePath, AppSettings::IniFormat);
}

QString NavigationStore::normalizeLocalPath(const QString &path) {
    QString normalized = QDir::fromNativeSeparators(path);
    if (normalized.isEmpty())
        return {};
    normalized = QDir::cleanPath(normalized);
    if (!QFileInfo(normalized).isAbsolute())
        normalized = QDir::current().absoluteFilePath(normalized);
    return QDir(normalized).absolutePath();
}

QString NavigationStore::normalizeRemotePath(const QString &path) {
    return ::normalizeRemotePath(path);
}

QString
NavigationStore::encodeRecentServer(const openscp::SessionOptions &session) {
    QUrlQuery query;
    query.addQueryItem(
        QStringLiteral("protocol"),
        QString::fromLatin1(openscp::protocolStorageName(session.protocol)));
    query.addQueryItem(
        QStringLiteral("host"),
        QString::fromStdString(session.host).trimmed().toLower());
    query.addQueryItem(QStringLiteral("port"), QString::number(session.port));
    query.addQueryItem(QStringLiteral("user"),
                       QString::fromStdString(session.username).trimmed());

    if (session.protocol == openscp::Protocol::Ftps) {
        query.addQueryItem(QStringLiteral("ftpsMode"),
                           QString::fromLatin1(openscp::ftpsModeStorageName(
                               openscp::normalizeFtpsMode(session.ftps_mode))));
    }
    if (session.protocol == openscp::Protocol::WebDav) {
        query.addQueryItem(
            QStringLiteral("webdavScheme"),
            QString::fromLatin1(openscp::webDavSchemeStorageName(
                openscp::normalizeWebDavScheme(session.webdav_scheme))));
        query.addQueryItem(
            QStringLiteral("webdavBasePath"),
            QString::fromStdString(openscp::webDavBasePathToText(
                openscp::normalizeWebDavBasePath(session.webdav_base_path))));
    }
    return query.toString(QUrl::FullyEncoded);
}

bool NavigationStore::decodeRecentServer(const QString &encoded,
                                         openscp::SessionOptions *session,
                                         QString *label) {
    const QUrlQuery query(encoded);
    if (!query.hasQueryItem(QStringLiteral("protocol")) ||
        !query.hasQueryItem(QStringLiteral("host")) ||
        !query.hasQueryItem(QStringLiteral("port")) ||
        !query.hasQueryItem(QStringLiteral("user"))) {
        return false;
    }
    const QString host =
        query.queryItemValue(QStringLiteral("host")).trimmed().toLower();
    if (host.isEmpty())
        return false;

    const QString protocolName =
        query.queryItemValue(QStringLiteral("protocol")).trimmed().toLower();
    const openscp::Protocol protocol =
        openscp::protocolFromStorageName(protocolName.toStdString());
    if (protocolName !=
        QString::fromLatin1(openscp::protocolStorageName(protocol))) {
        return false;
    }
    openscp::FtpsMode ftpsMode = openscp::FtpsMode::Auto;
    if (protocol == openscp::Protocol::Ftps) {
        if (!query.hasQueryItem(QStringLiteral("ftpsMode")))
            return false;
        const QString modeName =
            query.queryItemValue(QStringLiteral("ftpsMode"))
                .trimmed()
                .toLower();
        ftpsMode = openscp::ftpsModeFromStorageName(modeName.toStdString());
        if (modeName !=
            QString::fromLatin1(openscp::ftpsModeStorageName(ftpsMode))) {
            return false;
        }
    }
    openscp::WebDavScheme webDavScheme = openscp::WebDavScheme::Https;
    if (protocol == openscp::Protocol::WebDav) {
        if (!query.hasQueryItem(QStringLiteral("webdavScheme")) ||
            !query.hasQueryItem(QStringLiteral("webdavBasePath"))) {
            return false;
        }
        const QString schemeName =
            query.queryItemValue(QStringLiteral("webdavScheme"))
                .trimmed()
                .toLower();
        webDavScheme =
            openscp::webDavSchemeFromStorageName(schemeName.toStdString());
        if (schemeName != QString::fromLatin1(
                              openscp::webDavSchemeStorageName(webDavScheme))) {
            return false;
        }
    }
    bool validPort = false;
    int port = query.queryItemValue(QStringLiteral("port"))
                   .trimmed()
                   .toInt(&validPort);
    if (!validPort || port <= 0 || port > 65535)
        return false;
    const QString user = query.queryItemValue(QStringLiteral("user")).trimmed();

    if (session) {
        openscp::SessionOptions decoded;
        decoded.protocol = protocol;
        decoded.host = host.toStdString();
        decoded.port = static_cast<std::uint16_t>(port);
        decoded.username = user.toStdString();
        if (protocol == openscp::Protocol::Ftps)
            decoded.ftps_mode = ftpsMode;
        if (protocol == openscp::Protocol::WebDav) {
            decoded.webdav_scheme = webDavScheme;
            if (decoded.webdav_scheme == openscp::WebDavScheme::Http) {
                decoded.webdav_verify_peer = false;
                decoded.webdav_ca_cert_path.reset();
            }
            decoded.webdav_base_path = openscp::webDavBasePathFromText(
                query.queryItemValue(QStringLiteral("webdavBasePath"))
                    .trimmed()
                    .toStdString());
        }
        *session = std::move(decoded);
    }

    if (label) {
        *label = describeServer(user, host, static_cast<std::uint16_t>(port),
                                protocol);
    }
    return true;
}

QString NavigationStore::describeAccount(const QString &user,
                                         const QString &host,
                                         std::uint16_t port,
                                         openscp::Protocol protocol) {
    QString endpoint = host;
    if (port != openscp::defaultPortForProtocol(protocol))
        endpoint += QStringLiteral(":%1").arg(port);
    return user.isEmpty() ? endpoint
                          : QStringLiteral("%1@%2").arg(user, endpoint);
}

QString NavigationStore::describeServer(const QString &user,
                                        const QString &host, std::uint16_t port,
                                        openscp::Protocol protocol) {
    return QStringLiteral("%1, %2").arg(
        describeAccount(user, host, port, protocol),
        QString::fromLatin1(openscp::protocolDisplayName(protocol)));
}

void NavigationStore::addRecentLocalPath(const QString &path) {
    const QString normalized = normalizeLocalPath(path);
    if (normalized.isEmpty())
        return;
    auto settings = createSettings();
    QStringList values =
        settings->value(settingskeys::kRecentLocalPaths).toStringList();
    prependRecent(values, normalized);
    settings->setValue(settingskeys::kRecentLocalPaths, values);
    finishSave(*settings);
}

void NavigationStore::addRecentRemotePath(const QString &scope,
                                          const QString &path) {
    const QString key = historyKeyForScope(scope);
    const QString normalized = normalizeRemotePath(path);
    if (key.isEmpty() || normalized.isEmpty())
        return;
    auto settings = createSettings();
    QStringList values = settings->value(key).toStringList();
    prependRecent(values, normalized);
    settings->setValue(key, values);
    finishSave(*settings);
}

void NavigationStore::addRecentServer(const openscp::SessionOptions &session) {
    if (QString::fromStdString(session.host).trimmed().isEmpty())
        return;
    const QString encoded = encodeRecentServer(session);
    auto settings = createSettings();
    QStringList values =
        settings->value(settingskeys::kRecentServers).toStringList();
    prependRecent(values, encoded);
    settings->setValue(settingskeys::kRecentServers, values);
    finishSave(*settings);
}

QStringList NavigationStore::recentLocalPaths() const {
    return createSettings()
        ->value(settingskeys::kRecentLocalPaths)
        .toStringList();
}

QStringList NavigationStore::recentRemotePaths(const QString &scope) const {
    const QString key = historyKeyForScope(scope);
    return key.isEmpty() ? QStringList()
                         : createSettings()->value(key).toStringList();
}

QStringList NavigationStore::recentServers() const {
    return createSettings()->value(settingskeys::kRecentServers).toStringList();
}

QStringList NavigationStore::favorites(Location location,
                                       const QString &remoteScope) const {
    const QString key = favoritesKey(location, remoteScope);
    return key.isEmpty() ? QStringList()
                         : createSettings()->value(key).toStringList();
}

Qt::CaseSensitivity NavigationStore::pathCaseSensitivity(Location location) {
    return location == Location::Local ? kLocalPathCase : Qt::CaseSensitive;
}

bool NavigationStore::isFavorite(Location location, const QString &path,
                                 const QString &remoteScope) const {
    const QString normalized = location == Location::Local
                                   ? normalizeLocalPath(path)
                                   : normalizeRemotePath(path);
    if (normalized.isEmpty())
        return false;
    const Qt::CaseSensitivity sensitivity = pathCaseSensitivity(location);
    const QStringList values = favorites(location, remoteScope);
    return std::any_of(values.cbegin(), values.cend(),
                       [&](const QString &value) {
                           return value.compare(normalized, sensitivity) == 0;
                       });
}

bool NavigationStore::toggleFavorite(Location location, const QString &path,
                                     const QString &remoteScope) {
    const QString key = favoritesKey(location, remoteScope);
    const QString normalized = location == Location::Local
                                   ? normalizeLocalPath(path)
                                   : normalizeRemotePath(path);
    if (key.isEmpty() || normalized.isEmpty())
        return false;

    auto settings = createSettings();
    QStringList values = settings->value(key).toStringList();
    const Qt::CaseSensitivity sensitivity = pathCaseSensitivity(location);
    bool removed = false;
    values.removeIf([&](const QString &value) {
        const bool matches = value.compare(normalized, sensitivity) == 0;
        removed = removed || matches;
        return matches;
    });
    if (!removed)
        values.prepend(normalized);
    settings->setValue(key, values);
    finishSave(*settings);
    return !removed;
}

void NavigationStore::clearFavorites(Location location,
                                     const QString &remoteScope) {
    const QString key = favoritesKey(location, remoteScope);
    if (key.isEmpty())
        return;
    auto settings = createSettings();
    settings->remove(key);
    finishSave(*settings);
}

void NavigationStore::forgetRemoteScope(const QString &remoteScope) {
    const QString historyKey = historyKeyForScope(remoteScope);
    if (historyKey.isEmpty())
        return;
    auto settings = createSettings();
    settings->remove(historyKey);
    settings->remove(favoritesKey(Location::Remote, remoteScope));
    finishSave(*settings);
}

void NavigationStore::clearAllHistory() {
    auto settings = createSettings();
    settings->remove(settingskeys::kRecentLocalPaths);
    settings->remove(
        QString::fromLatin1(openscpui::settingskeys::kRemoteScopes));
    settings->remove(settingskeys::kRecentServers);
    finishSave(*settings);
}

void NavigationStore::setSaveFailureHandler(
    std::function<void(const QString &)> handler) {
    onSaveFailure_ = std::move(handler);
}

void NavigationStore::finishSave(AppSettings &settings) {
    const SettingsSyncResult result = settings.syncSecure();
    if (result.ok) {
        saveFailureReported_ = false;
        return;
    }
    if (saveFailureReported_ || !onSaveFailure_)
        return;
    saveFailureReported_ = true;
    onSaveFailure_(result.error);
}

std::unique_ptr<AppSettings> NavigationStore::createSettings() const {
    if (!settingsFile_.isEmpty()) {
        return std::make_unique<AppSettings>(settingsFile_, settingsFormat_);
    }
    return std::make_unique<AppSettings>(organization_, application_);
}

QString NavigationStore::historyKeyForScope(const QString &scope) {
    const QString normalized = scope.trimmed();
    return normalized.isEmpty()
               ? QString()
               : QString::fromLatin1(
                     openscpui::settingskeys::kRemoteScopeRecentPathsPattern)
                     .arg(normalized);
}

QString NavigationStore::favoritesKey(Location location,
                                      const QString &remoteScope) {
    if (location == Location::Local)
        return QString::fromLatin1(settingskeys::kLocalFavorites);
    const QString normalized = remoteScope.trimmed();
    return normalized.isEmpty()
               ? QString()
               : QString::fromLatin1(
                     openscpui::settingskeys::kRemoteScopeFavoritesPattern)
                     .arg(normalized);
}

void NavigationStore::prependRecent(QStringList &values, const QString &value) {
    values.removeAll(value);
    values.prepend(value);
    while (values.size() > kMaximumRecentEntries)
        values.removeLast();
}

} // namespace openscpui
