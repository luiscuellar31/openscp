#pragma once

#include <QSettings>
#include <QString>

namespace openscpui {

namespace settingskeys {

inline constexpr char kUpdateAutomaticChecks[] = "Updates/automaticChecks";
inline constexpr char kUpdateLastCheck[] = "Updates/lastCheck";
inline constexpr char kUpdateSkippedVersion[] = "Updates/skippedVersion";

// Stable application-settings schema. Persisted record fields (saved-site
// members, queue JSON and secret identifiers) remain owned by their respective
// serializers; every fixed QSettings path belongs here.
inline constexpr char kSites[] = "sites";
inline constexpr char kSitesFormatVersion[] = "Sites/formatVersion";
inline constexpr char kSitesDeleteSecretsOnRemove[] =
    "Sites/deleteSecretsOnRemove";

inline constexpr char kUiLanguage[] = "UI/language";
inline constexpr char kUiAppIconStyle[] = "UI/appIconStyle";
inline constexpr char kUiShowHidden[] = "UI/showHidden";
inline constexpr char kUiReopenLocalFolders[] = "UI/reopenLocalFolders";
inline constexpr char kUiSingleClick[] = "UI/singleClick";
inline constexpr char kUiOpenBehaviorMode[] = "UI/openBehaviorMode";
// "trash" or "permanent", for what Delete does on this computer.
inline constexpr char kUiLocalDeleteMode[] = "UI/localDeleteMode";
inline constexpr char kUiShowQueueOnEnqueue[] = "UI/showQueueOnEnqueue";
inline constexpr char kUiDefaultDownloadDir[] = "UI/defaultDownloadDir";
inline constexpr char kMainWindowGeometry[] = "UI/mainWindow/geometry";
inline constexpr char kMainWindowSplitterState[] =
    "UI/mainWindow/splitterState";
inline constexpr char kMainWindowLeftFolder[] = "UI/mainWindow/leftFolder";
inline constexpr char kMainWindowRightFolder[] = "UI/mainWindow/rightFolder";
inline constexpr char kMainWindowLeftHeaderState[] =
    "UI/mainWindow/leftHeaderStateV2";
inline constexpr char kMainWindowRightHeaderLocal[] =
    "UI/mainWindow/rightHeaderLocalV2";
inline constexpr char kMainWindowRightHeaderRemote[] =
    "UI/mainWindow/rightHeaderRemoteV2";
inline constexpr char kTransferQueueGeometry[] = "UI/transferQueue/geometry";
inline constexpr char kTransferQueueHeaderState[] =
    "UI/transferQueue/headerStateV5";
inline constexpr char kTransferQueueFilterMode[] =
    "UI/transferQueue/filterMode";
inline constexpr char kTransferQueueAutoClearMode[] =
    "UI/transferQueue/autoClearMode";
inline constexpr char kTransferQueueAutoClearMinutes[] =
    "UI/transferQueue/autoClearMinutes";

inline constexpr char kDefaultProtocol[] = "Protocol/defaultProtocol";
inline constexpr char kDefaultScpTransferMode[] =
    "Protocol/scpTransferModeDefault";

inline constexpr char kDefaultKnownHostsPolicy[] =
    "Security/defaultKnownHostsPolicy";
inline constexpr char kDefaultTransferIntegrityPolicy[] =
    "Security/defaultTransferIntegrityPolicy";
inline constexpr char kFtpsVerifyPeerDefault[] =
    "Security/ftpsVerifyPeerDefault";
inline constexpr char kFtpsCaCertPathDefault[] =
    "Security/ftpsCaCertPathDefault";
inline constexpr char kKnownHostsHashed[] = "Security/knownHostsHashed";
inline constexpr char kFingerprintHex[] = "Security/fpHex";
// Group of TLS public key pins trusted for connections without certificate
// verification, keyed by protocol, host and port.
inline constexpr char kTlsKeyPins[] = "Security/tlsKeyPins";
// Group of the moments until which the warning about an insecure connection
// stays accepted, keyed by risk, host and port.
inline constexpr char kInsecureTransportConfirmations[] =
    "Security/insecureTransportConfirmedUntilUtc";
inline constexpr char kNoHostVerificationTtlMinutes[] =
    "Security/noHostVerificationTtlMin";
inline constexpr int kDefaultNoHostVerificationTtlMinutes = 15;
inline constexpr char kEnableInsecureSecretFallback[] =
    "Security/enableInsecureSecretFallback";

inline constexpr char kTransferMaxConcurrent[] = "Transfer/maxConcurrent";
inline constexpr char kTransferGlobalSpeedKbps[] = "Transfer/globalSpeedKBps";
inline constexpr char kTransferLocalFileDurability[] =
    "Transfer/localFileDurability";
// "ask", "skip", "newer" or "rename", for a file that is already at the
// destination of a transfer.
inline constexpr char kTransferExistingFileMode[] = "Transfer/existingFileMode";
inline constexpr char kTransferSkipSystemFiles[] = "Transfer/skipSystemFiles";
inline constexpr char kTransferKeepAwake[] = "Transfer/keepAwake";
inline constexpr char kTransferAlertWhenFinished[] =
    "Transfer/alertWhenFinished";
inline constexpr char kTransferDefaultQueueAutoClearMode[] =
    "Transfer/defaultQueueAutoClearMode";
inline constexpr char kTransferDefaultQueueAutoClearMinutes[] =
    "Transfer/defaultQueueAutoClearMinutes";

inline constexpr char kSessionHealthIntervalSeconds[] =
    "Network/sessionHealthIntervalSec";

inline constexpr char kStagingRoot[] = "Advanced/stagingRoot";
inline constexpr char kStagingPreparationTimeoutMs[] =
    "Advanced/stagingPrepTimeoutMs";
inline constexpr char kStagingConfirmationItems[] =
    "Advanced/stagingConfirmItems";
inline constexpr int kDefaultStagingConfirmationItems = 100000;
inline constexpr char kStagingConfirmationMiB[] = "Advanced/stagingConfirmMiB";
inline constexpr int kDefaultStagingConfirmationMiB = 100 * 1024;
inline constexpr char kAutoCleanStaging[] = "Advanced/autoCleanStaging";
inline constexpr char kMaximumFolderDepth[] = "Advanced/maxFolderDepth";
inline constexpr char kStagingRetentionDays[] = "Advanced/stagingRetentionDays";

inline constexpr char kTerminalForceInteractiveLogin[] =
    "Terminal/forceInteractiveLogin";
inline constexpr char kTerminalEnableSftpCliFallback[] =
    "Terminal/enableSftpCliFallback";
inline constexpr char kShortcutOpenTransfers[] = "Shortcuts/openTransfers";
inline constexpr char kShortcutOpenHistory[] = "Shortcuts/openHistory";

inline constexpr char kSyncFilterPresets[] = "SyncDialog/filterPresetsV1";
inline constexpr char kRecentLocalPaths[] = "History/recentLocalPaths";
inline constexpr char kRecentServers[] = "History/recentServers";
inline constexpr char kRemoteScopes[] = "History/remoteScopes";
inline constexpr char kRemoteScopeRecentPathsPattern[] =
    "History/remoteScopes/%1/recentPaths";
inline constexpr char kLocalFavorites[] = "Favorites/localPaths";
inline constexpr char kRemoteScopeFavoritesPattern[] =
    "Favorites/remoteScopes/%1/paths";

} // namespace settingskeys

QString defaultStagingRootPath();
QString effectiveStagingRootPath(const QSettings &settings);
// Minutes that a "no host verification" exception lasts, between 1 and 120.
int effectiveNoHostVerificationTtlMinutes(const QSettings &settings);
// They name servers, and do nothing once they expire.
void removeExpiredInsecureTransportConfirmations(QSettings &settings);

struct SettingsSyncResult {
    bool ok = false;
    QString error;
};

class AppSettings final : public QSettings {
    public:
    enum class Store { Application, SecretFallback };

    explicit AppSettings(Store store = Store::Application);
    AppSettings(const QString &organization, const QString &application);
    AppSettings(const QString &fileName, Format format);
    ~AppSettings() override;

    AppSettings(const AppSettings &) = delete;
    AppSettings &operator=(const AppSettings &) = delete;

    [[nodiscard]] SettingsSyncResult syncSecure();
    [[nodiscard]] SettingsSyncResult ensureOwnerOnly() const;
};

} // namespace openscpui
