// Settings dialog: language, hidden files, click mode, and startup behavior.
#pragma once
#include <QDialog>
#include <QVariant>
#include <QVariantMap>
#include <QVector>

#include <functional>
#include <initializer_list>

class QComboBox;
class QPushButton;
class QCheckBox;
class QResizeEvent;
class QShowEvent;
class QFontMetrics;
class QKeySequenceEdit;
class QLabel;
class QSettings;

class SettingsDialog : public QDialog {
    Q_OBJECT
    public:
    explicit SettingsDialog(QWidget *parent = nullptr);

    signals:
    void settingsApplied();

    protected:
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;

    private slots:
    void onApply(); // save without closing; disable until further changes
    void updateApplyFromControls(); // enable Apply if any option differs from
                                    // persisted

    private:
    struct PageBuildContext {
        class QListWidget *sectionList = nullptr;
        class QStackedWidget *pages = nullptr;
    };

    struct SettingBinding {
        QString bindingKey;
        std::function<QVariant(const QSettings &)> readPersisted;
        std::function<QVariant()> readCurrent;
        std::function<void(const QVariant &)> applyToControl;
        std::function<void(QSettings &, const QVariant &)> writePersisted;
    };

    QVector<SettingBinding> buildSettingBindings() const;
    QVariantMap
    readPersistedSnapshot(const QSettings &settings,
                          const QVector<SettingBinding> &bindings) const;
    QVariantMap
    readCurrentSnapshot(const QVector<SettingBinding> &bindings) const;
    void applySnapshotToControls(const QVariantMap &snapshot,
                                 const QVector<SettingBinding> &bindings);
    void writeSnapshot(QSettings &settings,
                       const QVariantMap &persistedSnapshot,
                       const QVariantMap &snapshot,
                       const QVector<SettingBinding> &bindings) const;

    void setupSectionList(class QListWidget *sectionList) const;
    void recalcSectionListWidth(class QListWidget *sectionList) const;
    QWidget *createFormPage(const PageBuildContext &ctx, const QString &title,
                            const QString &iconName);
    class QFormLayout *addSection(QWidget *page, const QString &title) const;
    void setFieldWidth(QWidget *field) const;
    void setCompactFieldWidth(QWidget *field, int minWidth) const;
    void setPathFieldWidth(QWidget *field) const;
    void configureInlineAction(QPushButton *button) const;
    void normalizeFormAxes();
    void addLabeledRow(class QFormLayout *target, QWidget *parent,
                       const QString &labelText, QWidget *field,
                       QWidget *buddy = nullptr);
    void addFormNote(class QFormLayout *target, QWidget *parent,
                     const QString &text) const;
    void addTrackedCheckRows(
        class QFormLayout *target, QWidget *parent,
        std::initializer_list<QPair<QCheckBox **, QString>> rows);
    QComboBox *addComboRow(class QFormLayout *target, QWidget *parent,
                           const QString &labelText);
    class QSpinBox *addSpinRow(class QFormLayout *target, QWidget *parent,
                               const QString &labelText, int minValue,
                               int maxValue, int defaultValue,
                               const QString &suffix = QString(),
                               int minWidth = 100, int step = 1,
                               const QString &toolTip = QString());
    void addBrowsePathRow(class QFormLayout *target, QWidget *parent,
                          const QString &labelText, const QString &dialogTitle,
                          bool pickFile, class QLineEdit *&editOut,
                          QPushButton *&browseButtonOut,
                          const QString &placeholder = QString(),
                          const QString &restorePath = QString(),
                          const QString &restoreText = QString(),
                          QPushButton **restoreButtonOut = nullptr);
    void buildGeneralPage(const PageBuildContext &ctx);
    void buildShortcutsPage(const PageBuildContext &ctx);
    void buildTransfersPage(const PageBuildContext &ctx);
    void buildSitesPage(const PageBuildContext &ctx);
    void buildSecurityPage(const PageBuildContext &ctx);
    void buildNetworkPage(const PageBuildContext &ctx);
    void buildStagingPage(const PageBuildContext &ctx);
    void setupSectionNavigation(const PageBuildContext &ctx);
    void buildBottomButtons(class QVBoxLayout *root);
    void loadPersistedSettings();
    void updateQueueAutoClearDefaultsUi();
    void connectDirtyTracking();
    void connectInsecureFallbackGuard();

    static QString wrapTextToWidth(const QString &text,
                                   const QFontMetrics &fontMetrics,
                                   int maxWidth);
    void refreshWrappedCheckTexts();
    void trackWrappedCheck(QCheckBox *checkBox);

    QComboBox *langCombo_ = nullptr;        // es/en/fr/pt
    QComboBox *appIconStyle_ = nullptr;     // application icon style
    QCheckBox *showHidden_ = nullptr;       // show hidden files
    QComboBox *clickMode_ = nullptr;        // single click vs double click
    QComboBox *openBehaviorMode_ = nullptr; // ask/reveal/open downloaded files
    QComboBox *localDeleteMode_ = nullptr;  // to the Trash or for good
    QCheckBox *reopenLocalFolders_ = nullptr; // start where it was closed
    QKeySequenceEdit *queueShortcutEdit_ =
        nullptr; // shortcut to open transfer queue
    QKeySequenceEdit *historyShortcutEdit_ =
        nullptr; // shortcut to open history menu
    QCheckBox *showQueueOnEnqueue_ =
        nullptr; // auto-open transfer queue after enqueue
    class QLineEdit *defaultDownloadDirEdit_ =
        nullptr; // default local download directory
    class QPushButton *defaultDownloadBrowseBtn_ = nullptr;
    class QPushButton *resetMainLayoutBtn_ = nullptr;
    QComboBox *defaultProtocol_ =
        nullptr; // default protocol in connect/site dialogs
    QComboBox *scpModeDefault_ = nullptr;  // default SCP transfer mode
    QCheckBox *showConnOnStart_ = nullptr; // open Site Manager at startup
    QCheckBox *showConnOnDisconnect_ =
        nullptr; // open Site Manager on disconnect
    QCheckBox *deleteSecretsOnRemove_ =
        nullptr; // when deleting a site, also delete its stored credentials
                 // (off by default)
    QCheckBox *knownHostsHashed_ =
        nullptr; // save hostnames hashed in known_hosts (recommended)
    QCheckBox *fpHex_ =
        nullptr; // show fingerprints in HEX colon format (visual only)
    QCheckBox *terminalForceInteractiveLogin_ =
        nullptr; // force password/kbd-interactive login in "Open in terminal"
    QCheckBox *terminalEnableSftpCliFallback_ =
        nullptr; // allow SSH terminal command to fallback to SFTP CLI
    QCheckBox *ftpsVerifyPeerDefault_ =
        nullptr; // default FTPS peer/host certificate verification
    class QLineEdit *ftpsCaCertPathDefaultEdit_ =
        nullptr; // default FTPS CA bundle path (optional)
    class QPushButton *ftpsCaCertPathDefaultBrowseBtn_ = nullptr;
    QComboBox *defaultKnownHostsPolicy_ =
        nullptr; // default policy for new connections/sites
    QComboBox *defaultIntegrityPolicy_ =
        nullptr; // default integrity policy for new connections/sites
    class QSpinBox *noHostVerifyTtlMinSpin_ =
        nullptr; // temporary "no host verification" ttl in minutes
    QCheckBox *insecureFallback_ =
        nullptr; // allow insecure secret fallback (not recommended)
    class QSpinBox *maxConcurrentSpin_ = nullptr; // transfer worker concurrency
    class QSpinBox *globalSpeedDefaultSpin_ =
        nullptr; // default global speed limit KB/s (0 = unlimited)
    QComboBox *existingFileMode_ = nullptr; // ask/skip/newer/rename
    QCheckBox *keepAwake_ = nullptr;
    QCheckBox *alertWhenFinished_ = nullptr;
    QCheckBox *skipSystemFiles_ = nullptr; // .DS_Store and the like
    QComboBox *localFileDurability_ =
        nullptr; // durability used when publishing downloaded files
    QComboBox *queueAutoClearModeDefault_ =
        nullptr; // default auto-clear mode for the transfer queue
    class QSpinBox *queueAutoClearMinutesDefaultSpin_ =
        nullptr; // default auto-clear delay in minutes
    class QLineEdit *stagingRootEdit_ = nullptr; // staging folder path
    class QPushButton *stagingBrowseBtn_ = nullptr;
    QPushButton *stagingRestoreDefaultBtn_ = nullptr;
    QCheckBox *autoCleanStaging_ =
        nullptr; // Auto-clean staging after successful drag-out
    class QSpinBox *stagingRetentionDaysSpin_ =
        nullptr; // startup cleanup retention for old staging batches
    class QSpinBox *stagingPrepTimeoutMsSpin_ =
        nullptr; // timeout before "wait/cancel" prompt
    class QSpinBox *stagingConfirmItemsSpin_ =
        nullptr; // threshold for "large batch" confirmation
    class QSpinBox *stagingConfirmMiBSpin_ =
        nullptr; // threshold in MiB for "large batch" confirmation
    class QSpinBox *maxDepthSpin_ = nullptr; // Advanced/maxFolderDepth
    class QSpinBox *sessionHealthIntervalSecSpin_ =
        nullptr; // remote session health probe interval
    QPushButton *applyBtn_ =
        nullptr; // Apply button (enabled only when modified)
    QPushButton *closeBtn_ = nullptr;    // Close button (never primary/default)
    QVector<QCheckBox *> wrappedChecks_; // checkboxes with auto text wrapping
    QVector<QLabel *> formLabels_;       // shared form-label alignment axis
    QVector<QWidget *> checkRows_; // label-less rows kept on the field axis
};
