// Shared persistence helpers for saved sites (QSettings array: "sites").
#include "logic/persistence/SavedSitesPersistence.hpp"

#include "logic/common/AppSettings.hpp"
#include "logic/navigation/RemotePath.hpp"

#include <QSet>
#include <QUuid>
#include <QVariantHash>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>

namespace {

constexpr std::uint16_t kDefaultJumpPort = 22;

constexpr std::array<const char *, 29> kCurrentSiteFields{
    "id",
    "name",
    "initialLocalPath",
    "initialRemotePath",
    "rememberLastPaths",
    "protocol",
    "scpTransferMode",
    "host",
    "port",
    "webdavScheme",
    "user",
    "keyPath",
    "proxyType",
    "proxyHost",
    "proxyPort",
    "proxyUser",
    "jumpHost",
    "jumpPort",
    "jumpUser",
    "jumpKeyPath",
    "knownHosts",
    "khPolicy",
    "integrityPolicy",
    "ftpsVerifyPeer",
    "ftpsMode",
    "ftpsCaCertPath",
    "webdavVerifyPeer",
    "webdavBasePath",
    "webdavCaCertPath",
};

bool hasCurrentSiteFormat(const QSettings &settings) {
    return std::all_of(
        kCurrentSiteFields.cbegin(), kCurrentSiteFields.cend(),
        [&settings](const char *field) { return settings.contains(field); });
}

// Version 1 is the 1.0 format. Stores saved before the version was recorded
// hold complete 1.0 records or records from releases before 1.0.
constexpr int kSitesFormatVersion = 1;

enum class StoredSite { Current, PreRelease, Unsupported };

StoredSite classifyStoredSite(const QSettings &settings, bool versioned) {
    // Records from before 1.0 are no longer migrated. A versioned record that
    // lacks fields takes their defaults instead.
    if (!versioned && !hasCurrentSiteFormat(settings))
        return StoredSite::PreRelease;
    // A protocol this version does not know, such as one a newer version
    // added, must not be read as SFTP.
    const QString protocolName =
        settings.value("protocol", QStringLiteral("sftp"))
            .toString()
            .trimmed()
            .toLower();
    const QString knownName = QString::fromLatin1(openscp::protocolStorageName(
        openscp::protocolFromStorageName(protocolName.toStdString())));
    return protocolName == knownName ? StoredSite::Current
                                     : StoredSite::Unsupported;
}

// Saving keeps unsupported records exactly as stored.
QVector<QVariantHash> unsupportedStoredSites(QSettings &settings) {
    const bool versioned =
        settings.contains(openscpui::settingskeys::kSitesFormatVersion);
    QVector<QVariantHash> records;
    const int siteCount =
        settings.beginReadArray(openscpui::settingskeys::kSites);
    for (int siteIndex = 0; siteIndex < siteCount; ++siteIndex) {
        settings.setArrayIndex(siteIndex);
        if (classifyStoredSite(settings, versioned) != StoredSite::Unsupported)
            continue;
        QVariantHash record;
        for (const QString &key : settings.allKeys())
            record.insert(key, settings.value(key));
        records.push_back(record);
    }
    settings.endArray();
    return records;
}

// Removes the stored array entries but no other key in their group: Windows
// ignores case in setting keys, so the settings under Sites share it.
void removeStoredSites(QSettings &settings) {
    settings.beginGroup(openscpui::settingskeys::kSites);
    const QStringList groups = settings.childGroups();
    for (const QString &group : groups) {
        bool isIndex = false;
        (void)group.toInt(&isIndex);
        if (isIndex)
            settings.remove(group);
    }
    settings.remove(QStringLiteral("size"));
    settings.endGroup();
}

std::uint16_t loadPort(QSettings &settings, const char *key,
                       std::uint16_t fallback, bool allowZero,
                       bool &needsSave) {
    bool converted = false;
    const qulonglong raw =
        settings.value(key, static_cast<unsigned int>(fallback))
            .toULongLong(&converted);
    const bool valid = converted &&
                       raw <= std::numeric_limits<std::uint16_t>::max() &&
                       (allowZero || raw != 0);
    if (!valid) {
        needsSave = true;
        return fallback;
    }
    return static_cast<std::uint16_t>(raw);
}

template <typename Enum>
Enum loadEnum(const QSettings &settings, const char *key, Enum fallback,
              bool (*isValid)(Enum), bool &needsSave) {
    bool converted = false;
    const auto stored = static_cast<Enum>(
        settings.value(key, static_cast<int>(fallback)).toInt(&converted));
    if (converted && isValid(stored))
        return stored;
    needsSave = true;
    return fallback;
}

// The name of a protocol or mode; those parsers ignore its case.
std::string loadName(const QSettings &settings, const char *key,
                     const char *fallback) {
    return settings.value(key, QString::fromLatin1(fallback))
        .toString()
        .trimmed()
        .toStdString();
}

std::optional<std::string> optionalText(const QString &text) {
    if (text.isEmpty())
        return std::nullopt;
    return text.toStdString();
}

QString storedText(const std::optional<std::string> &text) {
    return text ? QString::fromStdString(*text) : QString();
}

QString generatedSiteId(const SavedSitesPersistence::LoadOptions &options) {
    if (options.createNewId) {
        const QString generated = options.createNewId().trimmed();
        if (!generated.isEmpty())
            return generated;
    }
    return SavedSitesPersistence::createSiteId();
}

QString uniqueSiteId(const SavedSitesPersistence::LoadOptions &options,
                     const QSet<QString> &usedIds) {
    // Keep deterministic behavior for custom generators, then fallback to UUID.
    for (int attempt = 0; attempt < 16; ++attempt) {
        const QString candidate = generatedSiteId(options);
        if (!candidate.isEmpty() && !usedIds.contains(candidate))
            return candidate;
    }
    QString candidate = SavedSitesPersistence::createSiteId();
    while (usedIds.contains(candidate))
        candidate = SavedSitesPersistence::createSiteId();
    return candidate;
}

// Everything but the site's ID. The values that need a repair ask for the
// sites to be saved again.
SiteEntry readSite(QSettings &settings, bool &needsSave) {
    SiteEntry site;
    site.name = settings.value("name").toString();
    site.initialLocalPath = settings.value("initialLocalPath").toString();
    const QString initialRemotePath =
        settings.value("initialRemotePath", QStringLiteral("/")).toString();
    site.initialRemotePath = ::normalizeRemotePath(initialRemotePath);
    if (site.initialRemotePath != initialRemotePath)
        needsSave = true;
    site.rememberLastPaths = settings.value("rememberLastPaths").toBool();

    openscp::SessionOptions &opt = site.opt;
    opt.protocol = openscp::protocolFromStorageName(
        loadName(settings, "protocol",
                 openscp::protocolStorageName(openscp::Protocol::Sftp)));
    opt.scp_transfer_mode = openscp::scpTransferModeFromStorageName(loadName(
        settings, "scpTransferMode",
        openscp::scpTransferModeStorageName(openscp::ScpTransferMode::Auto)));
    opt.host = settings.value("host").toString().toStdString();
    opt.port = loadPort(settings, "port",
                        openscp::defaultPortForProtocol(opt.protocol), false,
                        needsSave);
    opt.username = settings.value("user").toString().toStdString();
    opt.private_key_path = optionalText(settings.value("keyPath").toString());

    opt.proxy_type = loadEnum(settings, "proxyType", openscp::ProxyType::None,
                              openscp::isValidProxyType, needsSave);
    opt.proxy_host =
        settings.value("proxyHost").toString().trimmed().toStdString();
    opt.proxy_port = loadPort(
        settings, "proxyPort", openscp::defaultPortForProxyType(opt.proxy_type),
        opt.proxy_type == openscp::ProxyType::None, needsSave);
    if (opt.proxy_type == openscp::ProxyType::None && opt.proxy_port != 0) {
        opt.proxy_port = 0;
        needsSave = true;
    }
    opt.proxy_username =
        optionalText(settings.value("proxyUser").toString().trimmed());

    opt.jump_host =
        optionalText(settings.value("jumpHost").toString().trimmed());
    opt.jump_port =
        loadPort(settings, "jumpPort", kDefaultJumpPort, false, needsSave);
    opt.jump_username =
        optionalText(settings.value("jumpUser").toString().trimmed());
    opt.jump_private_key_path =
        optionalText(settings.value("jumpKeyPath").toString());

    opt.known_hosts_path =
        optionalText(settings.value("knownHosts").toString());
    opt.known_hosts_policy =
        loadEnum(settings, "khPolicy", openscp::KnownHostsPolicy::Strict,
                 openscp::isValidKnownHostsPolicy, needsSave);
    opt.transfer_integrity_policy = loadEnum(
        settings, "integrityPolicy", openscp::TransferIntegrityPolicy::Optional,
        openscp::isValidTransferIntegrityPolicy, needsSave);

    opt.ftps_verify_peer = settings.value("ftpsVerifyPeer", true).toBool();
    opt.ftps_mode = openscp::ftpsModeFromStorageName(
        loadName(settings, "ftpsMode",
                 openscp::ftpsModeStorageName(openscp::FtpsMode::Auto)));
    opt.ftps_ca_cert_path =
        optionalText(settings.value("ftpsCaCertPath").toString().trimmed());

    opt.webdav_scheme = openscp::webDavSchemeFromStorageName(loadName(
        settings, "webdavScheme",
        openscp::webDavSchemeStorageName(openscp::WebDavScheme::Https)));
    opt.webdav_verify_peer = settings.value("webdavVerifyPeer", true).toBool();
    // Stored as text, so that escapes copied from a URL into a site of an
    // earlier version are decoded too.
    opt.webdav_base_path = openscp::webDavBasePathFromText(
        settings.value("webdavBasePath", QStringLiteral("/"))
            .toString()
            .trimmed()
            .toStdString());
    opt.webdav_ca_cert_path =
        optionalText(settings.value("webdavCaCertPath").toString().trimmed());
    if (opt.protocol == openscp::Protocol::WebDav &&
        opt.webdav_scheme == openscp::WebDavScheme::Http) {
        // HTTP mode never uses TLS verification fields.
        opt.webdav_verify_peer = false;
        opt.webdav_ca_cert_path.reset();
    }
    return site;
}

void writeSite(QSettings &settings, const SiteEntry &site) {
    const openscp::SessionOptions &opt = site.opt;
    settings.setValue("id", site.siteId);
    settings.setValue("name", site.name);
    settings.setValue("initialLocalPath", site.initialLocalPath);
    settings.setValue("initialRemotePath",
                      ::normalizeRemotePath(site.initialRemotePath));
    settings.setValue("rememberLastPaths", site.rememberLastPaths);

    settings.setValue(
        "protocol",
        QString::fromLatin1(openscp::protocolStorageName(opt.protocol)));
    settings.setValue("scpTransferMode",
                      QString::fromLatin1(openscp::scpTransferModeStorageName(
                          opt.scp_transfer_mode)));
    settings.setValue("host", QString::fromStdString(opt.host));
    settings.setValue(
        "port",
        static_cast<int>(opt.port != 0
                             ? opt.port
                             : openscp::defaultPortForProtocol(opt.protocol)));
    settings.setValue("user", QString::fromStdString(opt.username));
    settings.setValue("keyPath", storedText(opt.private_key_path));

    const openscp::ProxyType proxyType =
        openscp::normalizeProxyType(opt.proxy_type);
    std::uint16_t proxyPort = 0;
    if (proxyType != openscp::ProxyType::None) {
        proxyPort = opt.proxy_port != 0
                        ? opt.proxy_port
                        : openscp::defaultPortForProxyType(proxyType);
    }
    settings.setValue("proxyType", static_cast<int>(proxyType));
    settings.setValue("proxyHost", QString::fromStdString(opt.proxy_host));
    settings.setValue("proxyPort", static_cast<int>(proxyPort));
    settings.setValue("proxyUser", storedText(opt.proxy_username));

    settings.setValue("jumpHost", storedText(opt.jump_host));
    settings.setValue("jumpPort",
                      static_cast<int>(opt.jump_port != 0 ? opt.jump_port
                                                          : kDefaultJumpPort));
    settings.setValue("jumpUser", storedText(opt.jump_username));
    settings.setValue("jumpKeyPath", storedText(opt.jump_private_key_path));

    settings.setValue("knownHosts", storedText(opt.known_hosts_path));
    settings.setValue("khPolicy",
                      static_cast<int>(openscp::normalizeKnownHostsPolicy(
                          opt.known_hosts_policy)));
    settings.setValue(
        "integrityPolicy",
        static_cast<int>(openscp::normalizeTransferIntegrityPolicy(
            opt.transfer_integrity_policy)));

    settings.setValue("ftpsVerifyPeer", opt.ftps_verify_peer);
    settings.setValue(
        "ftpsMode",
        QString::fromLatin1(openscp::ftpsModeStorageName(opt.ftps_mode)));
    settings.setValue("ftpsCaCertPath", storedText(opt.ftps_ca_cert_path));

    settings.setValue("webdavScheme",
                      QString::fromLatin1(
                          openscp::webDavSchemeStorageName(opt.webdav_scheme)));
    settings.setValue("webdavVerifyPeer", opt.webdav_verify_peer);
    settings.setValue(
        "webdavBasePath",
        QString::fromStdString(openscp::webDavBasePathToText(
            openscp::normalizeWebDavBasePath(opt.webdav_base_path))));
    settings.setValue("webdavCaCertPath", storedText(opt.webdav_ca_cert_path));
}

} // namespace

QString SavedSitesPersistence::createSiteId() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

SavedSitesPersistence::LoadResult
SavedSitesPersistence::loadSites(const LoadOptions &options) {
    LoadResult result;

    openscpui::AppSettings settings;
    const bool versioned =
        settings.contains(openscpui::settingskeys::kSitesFormatVersion);
    const int siteCount =
        settings.beginReadArray(openscpui::settingskeys::kSites);
    QSet<QString> usedIds;
    for (int siteIndex = 0; siteIndex < siteCount; ++siteIndex) {
        settings.setArrayIndex(siteIndex);
        const StoredSite stored = classifyStoredSite(settings, versioned);
        if (stored == StoredSite::PreRelease) {
            result.needsSave = true;
            continue;
        }
        if (stored == StoredSite::Unsupported) {
            // Hidden but kept; no loaded site may take its ID.
            usedIds.insert(settings.value("id").toString().trimmed());
            continue;
        }
        // Repair missing/duplicate IDs on read to keep each site addressable.
        QString siteId = settings.value("id").toString().trimmed();
        if (siteId.isEmpty() || usedIds.contains(siteId)) {
            siteId = uniqueSiteId(options, usedIds);
            result.needsSave = true;
        }
        usedIds.insert(siteId);

        SiteEntry site = readSite(settings, result.needsSave);
        site.siteId = siteId;
        if (options.trimSiteNames)
            site.name = site.name.trimmed();
        result.sites.push_back(site);
    }
    settings.endArray();

    return result;
}

SavedSitesPersistence::SaveResult
SavedSitesPersistence::saveSites(const QVector<SiteEntry> &sites) {
    openscpui::AppSettings settings;
    const QVector<QVariantHash> unsupported = unsupportedStoredSites(settings);
    removeStoredSites(settings);
    settings.beginWriteArray(openscpui::settingskeys::kSites);
    for (int siteIndex = 0; siteIndex < sites.size(); ++siteIndex) {
        settings.setArrayIndex(siteIndex);
        writeSite(settings, sites[siteIndex]);
    }
    for (int recordIndex = 0; recordIndex < unsupported.size(); ++recordIndex) {
        settings.setArrayIndex(static_cast<int>(sites.size()) + recordIndex);
        const QVariantHash &record = unsupported[recordIndex];
        for (auto field = record.cbegin(); field != record.cend(); ++field)
            settings.setValue(field.key(), field.value());
    }
    settings.endArray();
    settings.setValue(openscpui::settingskeys::kSitesFormatVersion,
                      kSitesFormatVersion);
    // A SaveResult can only be trustworthy after QSettings has flushed its
    // backend.
    const auto result = settings.syncSecure();
    return {result.ok, result.error};
}
