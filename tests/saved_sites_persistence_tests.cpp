#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/common/AppSettings.hpp"
#include "logic/persistence/SavedSitesPersistence.hpp"

#include <QCoreApplication>
#include <QFileInfo>
#include <QMap>
#include <QSettings>

#include <iostream>
#include <string>

namespace {

void writeIncompletePreReleaseSites() {
    QSettings settings;
    settings.clear();
    settings.beginWriteArray(QStringLiteral("sites"));

    settings.setArrayIndex(0);
    settings.setValue(QStringLiteral("name"), QStringLiteral("Beta FTPS"));
    settings.setValue(QStringLiteral("protocol"), QStringLiteral("ftps"));
    settings.setValue(QStringLiteral("host"), QStringLiteral("ftp.example"));
    settings.setValue(QStringLiteral("port"), 21);
    settings.setValue(QStringLiteral("user"), QStringLiteral("alice"));
    settings.setValue(QStringLiteral("password"), QStringLiteral("obsolete"));

    settings.setArrayIndex(1);
    settings.setValue(QStringLiteral("name"), QStringLiteral("Beta DAV"));
    settings.setValue(QStringLiteral("protocol"), QStringLiteral("webdav"));
    settings.setValue(QStringLiteral("host"), QStringLiteral("dav.example"));
    settings.setValue(QStringLiteral("port"), 443);
    settings.setValue(QStringLiteral("user"), QStringLiteral("bob"));

    settings.endArray();
    settings.sync();
}

OPENSCP_TEST(testIncompletePreReleaseSitesAreDiscarded, test) {
    writeIncompletePreReleaseSites();
    const auto loaded = SavedSitesPersistence::loadSites();

    test.check(loaded.needsSave,
               "incomplete pre-release sites should request removal");
    test.check(loaded.sites.isEmpty(),
               "pre-release site formats must not be migrated into 1.0");

    const auto saveResult = SavedSitesPersistence::saveSites(loaded.sites);
    test.check(saveResult.ok,
               "discarded pre-release sites should be removable");
    QSettings settings;
    test.check(settings.beginReadArray(QStringLiteral("sites")) == 0,
               "rewriting must remove obsolete site data and plaintext");
    settings.endArray();
}

OPENSCP_TEST(testMissingFieldsTakeDefaults, test) {
    SiteEntry site;
    site.siteId = QStringLiteral("partial-site");
    site.name = QStringLiteral("Partial site");
    site.opt.protocol = openscp::Protocol::Ftps;
    site.opt.host = "ftp.example";
    site.opt.ftps_mode = openscp::FtpsMode::ImplicitTls;
    test.check(SavedSitesPersistence::saveSites({site}).ok,
               "partial-site fixture should use the current format");
    QSettings settings;
    settings.beginWriteArray(QStringLiteral("sites"));
    settings.setArrayIndex(0);
    settings.remove(QStringLiteral("ftpsMode"));
    settings.remove(QStringLiteral("webdavBasePath"));
    settings.endArray();
    settings.sync();

    const auto loaded = SavedSitesPersistence::loadSites();
    test.check(loaded.sites.size() == 1 &&
                   loaded.sites.front().siteId == site.siteId &&
                   loaded.sites.front().opt.host == "ftp.example" &&
                   loaded.sites.front().opt.ftps_mode ==
                       openscp::FtpsMode::Auto,
               "a saved site that lacks fields should load with defaults");
    test.check(!loaded.needsSave,
               "missing fields alone should not rewrite the saved sites");
}

OPENSCP_TEST(testUnknownProtocolSitesAreKeptUnchanged, test) {
    SiteEntry known;
    known.siteId = QStringLiteral("known-site");
    known.name = QStringLiteral("Known");
    SiteEntry future = known;
    future.siteId = QStringLiteral("future-site");
    future.name = QStringLiteral("Future");
    test.check(SavedSitesPersistence::saveSites({known, future}).ok,
               "unknown-protocol fixture should use the current format");
    QSettings settings;
    settings.beginWriteArray(QStringLiteral("sites"));
    settings.setArrayIndex(1);
    settings.setValue(QStringLiteral("protocol"), QStringLiteral("s3"));
    settings.setValue(QStringLiteral("bucket"), QStringLiteral("archive"));
    settings.endArray();
    settings.sync();

    const auto loaded = SavedSitesPersistence::loadSites();
    test.check(!loaded.needsSave && loaded.sites.size() == 1 &&
                   loaded.sites.front().siteId == known.siteId,
               "a site with an unknown protocol should not load as SFTP");

    SiteEntry renamed = loaded.sites.value(0, known);
    renamed.name = QStringLiteral("Renamed");
    test.check(SavedSitesPersistence::saveSites({renamed}).ok,
               "saving the known site should succeed");
    QSettings raw;
    const int storedCount = raw.beginReadArray(QStringLiteral("sites"));
    bool futureKept = false;
    for (int siteIndex = 0; siteIndex < storedCount; ++siteIndex) {
        raw.setArrayIndex(siteIndex);
        if (raw.value(QStringLiteral("id")).toString() != future.siteId)
            continue;
        futureKept =
            raw.value(QStringLiteral("protocol")).toString() == "s3" &&
            raw.value(QStringLiteral("bucket")).toString() == "archive" &&
            raw.value(QStringLiteral("name")).toString() == future.name;
    }
    raw.endArray();
    test.check(storedCount == 2 && futureKept,
               "saving should keep a site with an unknown protocol unchanged");
}

OPENSCP_TEST(testSavingSitesKeepsOtherKeysInTheirGroup, test) {
    // Windows ignores case in setting keys, so "Sites/deleteSecretsOnRemove"
    // lives in the same group as the "sites" array there.
    QSettings().clear();
    SiteEntry first;
    first.siteId = QStringLiteral("group-first");
    first.name = QStringLiteral("First");
    SiteEntry second = first;
    second.siteId = QStringLiteral("group-second");
    second.name = QStringLiteral("Second");
    test.check(SavedSitesPersistence::saveSites({first, second}).ok,
               "two sites should be saved first");
    {
        QSettings settings;
        settings.setValue(QStringLiteral("sites/deleteSecretsOnRemove"), true);
        settings.sync();
    }

    test.check(SavedSitesPersistence::saveSites({first}).ok,
               "saving fewer sites should succeed");
    QSettings raw;
    test.check(
        raw.value(QStringLiteral("sites/deleteSecretsOnRemove")).toBool(),
        "saving sites should keep the other settings in their group");
    raw.beginGroup(QStringLiteral("sites"));
    test.check(raw.childGroups() == QStringList{QStringLiteral("1")},
               "saving sites should remove the entries it no longer has");
    raw.endGroup();
    test.check(SavedSitesPersistence::loadSites().sites.size() == 1,
               "the remaining site should load");
}

OPENSCP_TEST(testWebDavBasePathKeepsItsPercentSigns, test) {
    // Saving decoded the base path once more, so a folder named "a%20b"
    // came back as "a b".
    SiteEntry site;
    site.siteId = QStringLiteral("percent-site-id");
    site.name = QStringLiteral("Shared DAV");
    site.opt.protocol = openscp::Protocol::WebDav;
    site.opt.host = "dav.example";
    site.opt.username = "deploy";
    site.opt.webdav_base_path = "/shared/a%20b";
    test.check(SavedSitesPersistence::saveSites({site}).ok,
               "the site should be saved");
    auto loaded = SavedSitesPersistence::loadSites();
    test.check(loaded.sites.size() == 1 &&
                   loaded.sites.front().opt.webdav_base_path == "/shared/a%20b",
               "a folder named with a percent escape should survive saving");

    // A site of an earlier version holds the escapes copied from a URL.
    {
        QSettings raw;
        raw.beginReadArray(QStringLiteral("sites"));
        raw.setArrayIndex(0);
        const QString group = raw.group();
        raw.endArray();
        raw.setValue(group + QStringLiteral("/webdavBasePath"),
                     QStringLiteral("/files/john%40example.com"));
    }
    loaded = SavedSitesPersistence::loadSites();
    test.check(loaded.sites.size() == 1 &&
                   loaded.sites.front().opt.webdav_base_path ==
                       "/files/john@example.com",
               "a saved base path copied from a URL should be decoded");
}

OPENSCP_TEST(testRoundTrip, test) {
    SiteEntry site;
    site.siteId = QStringLiteral("stable-site-id");
    site.name = QStringLiteral("Production DAV");
    site.opt.protocol = openscp::Protocol::WebDav;
    site.opt.host = "dav.example";
    site.opt.port = 8443;
    site.opt.username = "deploy";
    site.opt.webdav_base_path = "/teams/alpha";
    site.opt.password = "must-not-be-persisted";
    site.opt.private_key_passphrase = "must-not-be-persisted";
    site.opt.proxy_password = "must-not-be-persisted";
    site.initialLocalPath = QStringLiteral("/tmp/project");
    site.initialRemotePath = QStringLiteral("/releases/current");
    site.rememberLastPaths = true;

    const auto saveResult = SavedSitesPersistence::saveSites({site});
    test.check(saveResult.ok,
               std::string("saved sites should report persistence success: ") +
                   saveResult.error.toStdString());
#ifdef Q_OS_UNIX
    openscpui::AppSettings applicationSettings;
    const auto permissions =
        QFileInfo(applicationSettings.fileName()).permissions();
    constexpr QFileDevice::Permissions nonOwnerPermissions =
        QFileDevice::ReadGroup | QFileDevice::WriteGroup |
        QFileDevice::ExeGroup | QFileDevice::ReadOther |
        QFileDevice::WriteOther | QFileDevice::ExeOther;
    test.check((permissions & nonOwnerPermissions) == 0,
               "saved-site settings should use owner-only permissions");
#endif
    const auto loaded = SavedSitesPersistence::loadSites();
    test.check(!loaded.needsSave,
               "current saved sites should not require a normalized rewrite");
    test.check(loaded.sites.size() == 1,
               "a saved site should round-trip exactly once");
    if (loaded.sites.size() != 1)
        return;

    const SiteEntry &restored = loaded.sites.front();
    test.check(restored.siteId == site.siteId && restored.name == site.name,
               "site identity should survive persistence");
    test.check(restored.initialLocalPath == site.initialLocalPath &&
                   restored.initialRemotePath == site.initialRemotePath &&
                   restored.rememberLastPaths,
               "initial and remembered paths should survive persistence");
    test.check(restored.opt.webdav_base_path == "/teams/alpha",
               "WebDAV base path should survive persistence");
    test.check(!restored.opt.password && !restored.opt.private_key_passphrase &&
                   !restored.opt.proxy_password,
               "saved-site metadata must never round-trip credentials through "
               "QSettings");

    QSettings raw;
    raw.beginReadArray(QStringLiteral("sites"));
    raw.setArrayIndex(0);
    test.check(!raw.contains(QStringLiteral("password")) &&
                   !raw.contains(QStringLiteral("keyPass")) &&
                   !raw.contains(QStringLiteral("proxyPass")),
               "saved-site writes must not create plaintext credential keys");
    raw.endArray();
}

// Every version since 1.0 reads and writes these keys and values, so a site
// saved by one of them must stay readable. testRoundTrip does not notice when
// both directions change together.
OPENSCP_TEST(testStoredFormatStaysTheSame, test) {
    SiteEntry site;
    site.siteId = QStringLiteral("stored-site");
    site.name = QStringLiteral("Every field");
    site.initialLocalPath = QStringLiteral("/tmp/local");
    site.initialRemotePath = QStringLiteral("/srv/remote");
    site.rememberLastPaths = true;
    site.opt.protocol = openscp::Protocol::Scp;
    site.opt.scp_transfer_mode = openscp::ScpTransferMode::ScpOnly;
    site.opt.host = "ssh.example";
    site.opt.port = 2222;
    site.opt.username = "deploy";
    site.opt.private_key_path = "/keys/site";
    site.opt.proxy_type = openscp::ProxyType::Socks5;
    site.opt.proxy_host = "proxy.example";
    site.opt.proxy_port = 1081;
    site.opt.proxy_username = "proxy-user";
    site.opt.jump_host = "jump.example";
    site.opt.jump_port = 2200;
    site.opt.jump_username = "jump-user";
    site.opt.jump_private_key_path = "/keys/jump";
    site.opt.known_hosts_path = "/keys/known_hosts";
    site.opt.known_hosts_policy = openscp::KnownHostsPolicy::AcceptNew;
    site.opt.transfer_integrity_policy =
        openscp::TransferIntegrityPolicy::Required;
    site.opt.ftps_mode = openscp::FtpsMode::ImplicitTls;
    site.opt.ftps_verify_peer = false;
    site.opt.ftps_ca_cert_path = "/ca/ftps.pem";
    site.opt.webdav_scheme = openscp::WebDavScheme::Http;
    site.opt.webdav_base_path = "/team files";
    site.opt.webdav_verify_peer = false;
    site.opt.webdav_ca_cert_path = "/ca/webdav.pem";
    test.check(SavedSitesPersistence::saveSites({site}).ok,
               "a site with every field should be saved");

    const QMap<QString, QString> expected{
        {QStringLiteral("id"), QStringLiteral("stored-site")},
        {QStringLiteral("name"), QStringLiteral("Every field")},
        {QStringLiteral("initialLocalPath"), QStringLiteral("/tmp/local")},
        {QStringLiteral("initialRemotePath"), QStringLiteral("/srv/remote")},
        {QStringLiteral("rememberLastPaths"), QStringLiteral("true")},
        {QStringLiteral("protocol"), QStringLiteral("scp")},
        {QStringLiteral("scpTransferMode"), QStringLiteral("scp-only")},
        {QStringLiteral("host"), QStringLiteral("ssh.example")},
        {QStringLiteral("port"), QStringLiteral("2222")},
        {QStringLiteral("webdavScheme"), QStringLiteral("http")},
        {QStringLiteral("user"), QStringLiteral("deploy")},
        {QStringLiteral("keyPath"), QStringLiteral("/keys/site")},
        {QStringLiteral("proxyType"), QStringLiteral("1")},
        {QStringLiteral("proxyHost"), QStringLiteral("proxy.example")},
        {QStringLiteral("proxyPort"), QStringLiteral("1081")},
        {QStringLiteral("proxyUser"), QStringLiteral("proxy-user")},
        {QStringLiteral("jumpHost"), QStringLiteral("jump.example")},
        {QStringLiteral("jumpPort"), QStringLiteral("2200")},
        {QStringLiteral("jumpUser"), QStringLiteral("jump-user")},
        {QStringLiteral("jumpKeyPath"), QStringLiteral("/keys/jump")},
        {QStringLiteral("knownHosts"), QStringLiteral("/keys/known_hosts")},
        {QStringLiteral("khPolicy"), QStringLiteral("1")},
        {QStringLiteral("integrityPolicy"), QStringLiteral("2")},
        {QStringLiteral("ftpsVerifyPeer"), QStringLiteral("false")},
        {QStringLiteral("ftpsMode"), QStringLiteral("implicit")},
        {QStringLiteral("ftpsCaCertPath"), QStringLiteral("/ca/ftps.pem")},
        {QStringLiteral("webdavVerifyPeer"), QStringLiteral("false")},
        {QStringLiteral("webdavBasePath"), QStringLiteral("/team files")},
        {QStringLiteral("webdavCaCertPath"), QStringLiteral("/ca/webdav.pem")},
    };
    QMap<QString, QString> stored;
    QSettings raw;
    raw.beginReadArray(QStringLiteral("sites"));
    raw.setArrayIndex(0);
    for (const QString &key : raw.allKeys())
        stored.insert(key, raw.value(key).toString());
    raw.endArray();
    for (auto field = expected.cbegin(); field != expected.cend(); ++field) {
        test.check(stored.value(field.key()) == field.value(),
                   "the stored " + field.key().toStdString() + " is \"" +
                       stored.value(field.key()).toStdString() + '"');
    }
    test.check(stored.size() == expected.size(),
               "a site should be stored in its known keys only");

    const auto loaded = SavedSitesPersistence::loadSites();
    test.check(loaded.sites.size() == 1 && !loaded.needsSave,
               "the stored site should be read as it is");
    if (loaded.sites.size() != 1)
        return;
    const auto &read = loaded.sites.front().opt;
    test.check(read.protocol == site.opt.protocol &&
                   read.scp_transfer_mode == site.opt.scp_transfer_mode &&
                   read.host == site.opt.host && read.port == site.opt.port &&
                   read.username == site.opt.username &&
                   read.private_key_path == site.opt.private_key_path,
               "the server and its key should be read back");
    test.check(read.proxy_type == site.opt.proxy_type &&
                   read.proxy_host == site.opt.proxy_host &&
                   read.proxy_port == site.opt.proxy_port &&
                   read.proxy_username == site.opt.proxy_username,
               "the proxy should be read back");
    test.check(read.jump_host == site.opt.jump_host &&
                   read.jump_port == site.opt.jump_port &&
                   read.jump_username == site.opt.jump_username &&
                   read.jump_private_key_path == site.opt.jump_private_key_path,
               "the jump host should be read back");
    test.check(read.known_hosts_path == site.opt.known_hosts_path &&
                   read.known_hosts_policy == site.opt.known_hosts_policy &&
                   read.transfer_integrity_policy ==
                       site.opt.transfer_integrity_policy,
               "the host key and integrity rules should be read back");
    test.check(read.ftps_mode == site.opt.ftps_mode &&
                   read.ftps_verify_peer == site.opt.ftps_verify_peer &&
                   read.ftps_ca_cert_path == site.opt.ftps_ca_cert_path,
               "the FTPS options should be read back");
    test.check(read.webdav_scheme == site.opt.webdav_scheme &&
                   read.webdav_base_path == site.opt.webdav_base_path &&
                   read.webdav_verify_peer == site.opt.webdav_verify_peer &&
                   read.webdav_ca_cert_path == site.opt.webdav_ca_cert_path,
               "the WebDAV options should be read back");
}

OPENSCP_TEST(testDuplicateIdsAreRepaired, test) {
    SiteEntry first;
    first.siteId = QStringLiteral("duplicate-id");
    first.name = QStringLiteral("Site 0");
    SiteEntry second = first;
    second.name = QStringLiteral("Site 1");
    test.check(SavedSitesPersistence::saveSites({first, second}).ok,
               "duplicate-ID fixture should use the current format");

    int generated = 0;
    const auto loaded = SavedSitesPersistence::loadSites(
        {.trimSiteNames = false, .createNewId = [&generated] {
             return QStringLiteral("replacement-%1").arg(++generated);
         }});
    test.check(loaded.needsSave,
               "duplicate saved-site IDs should request a rewrite");
    test.check(loaded.sites.size() == 2 &&
                   loaded.sites[0].siteId == QStringLiteral("duplicate-id") &&
                   loaded.sites[1].siteId == QStringLiteral("replacement-1"),
               "the first stable ID should survive and later duplicates should "
               "receive new identities");
}

OPENSCP_TEST(testInitialRemotePathNormalization, test) {
    SiteEntry site;
    site.siteId = QStringLiteral("path-site");
    site.name = QStringLiteral("Path site");
    test.check(SavedSitesPersistence::saveSites({site}).ok,
               "path fixture should use the current format");
    QSettings settings;
    settings.beginWriteArray(QStringLiteral("sites"));
    settings.setArrayIndex(0);
    settings.setValue(QStringLiteral("initialRemotePath"),
                      QStringLiteral("//projects/./alpha/tmp/../release/"));
    settings.endArray();
    settings.sync();

    const auto loaded = SavedSitesPersistence::loadSites();
    test.check(loaded.sites.size() == 1,
               "path normalization fixture should load one site");
    if (loaded.sites.size() == 1) {
        test.check(
            loaded.sites.front().initialRemotePath ==
                QStringLiteral("/projects/alpha/release"),
            "initial remote paths should collapse duplicate separators and dot "
            "segments");
    }
    test.check(loaded.needsSave,
               "non-canonical initial remote paths should request a rewrite");

    if (loaded.sites.isEmpty())
        return;
    SiteEntry normalizedSite = loaded.sites.front();
    normalizedSite.initialRemotePath = QStringLiteral("/../../safe/../root");
    const auto saveResult = SavedSitesPersistence::saveSites({normalizedSite});
    test.check(saveResult.ok,
               std::string("normalized paths should save successfully: ") +
                   saveResult.error.toStdString());
    const auto restored = SavedSitesPersistence::loadSites();
    test.check(restored.sites.size() == 1 &&
                   restored.sites.front().initialRemotePath ==
                       QStringLiteral("/root"),
               "saved initial paths should remain confined to the remote root");
}

OPENSCP_TEST(testCorruptSecurityAndPortValuesAreRepaired, test) {
    SiteEntry site;
    site.siteId = QStringLiteral("corrupt-site");
    site.name = QStringLiteral("Corrupt site");
    test.check(SavedSitesPersistence::saveSites({site}).ok,
               "corruption fixture should use the current format");
    QSettings settings;
    settings.beginWriteArray(QStringLiteral("sites"));
    settings.setArrayIndex(0);
    settings.setValue(QStringLiteral("port"), -1);
    settings.setValue(QStringLiteral("proxyType"), 999);
    settings.setValue(QStringLiteral("proxyPort"), 70000);
    settings.setValue(QStringLiteral("jumpPort"), QStringLiteral("invalid"));
    settings.setValue(QStringLiteral("khPolicy"), 999);
    settings.setValue(QStringLiteral("integrityPolicy"), -9);
    settings.endArray();
    settings.sync();

    const auto loaded = SavedSitesPersistence::loadSites();
    test.check(loaded.needsSave,
               "corrupt persisted values should request a repaired rewrite");
    test.check(loaded.sites.size() == 1,
               "a repairable site should remain available");
    if (loaded.sites.size() != 1)
        return;

    const auto &options = loaded.sites.front().opt;
    test.check(options.port == 22 && options.jump_port == 22,
               "invalid endpoint ports should use protocol-safe defaults");
    test.check(options.proxy_type == openscp::ProxyType::None &&
                   options.proxy_port == 0,
               "an invalid proxy configuration should normalize to disabled");
    test.check(options.known_hosts_policy == openscp::KnownHostsPolicy::Strict,
               "corrupt host verification must normalize to Strict");
    test.check(options.transfer_integrity_policy ==
                   openscp::TransferIntegrityPolicy::Optional,
               "corrupt integrity policy should use its documented default");

    // Text reads as 0, which turned the integrity checks off.
    settings.beginWriteArray(QStringLiteral("sites"));
    settings.setArrayIndex(0);
    settings.setValue(QStringLiteral("integrityPolicy"),
                      QStringLiteral("invalid"));
    settings.endArray();
    settings.sync();
    const auto unreadable = SavedSitesPersistence::loadSites();
    test.check(unreadable.needsSave && unreadable.sites.size() == 1 &&
                   unreadable.sites.front().opt.transfer_integrity_policy ==
                       openscp::TransferIntegrityPolicy::Optional,
               "an unreadable integrity policy should use the default too");
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("OpenSCP-tests"));
    QCoreApplication::setApplicationName(
        QStringLiteral("saved-sites-persistence-tests"));

    openscp::testsupport::IsolatedSettings settingsRoot;
    if (!settingsRoot.isValid()) {
        std::cerr << "[FAIL] could not create isolated settings directory\n";
        return 1;
    }
    openscp::test::TestHarness harness("saved-sites persistence");
    const int result = harness.run(argc, argv);
    QSettings().clear();
    return result;
}
