// Implementation of OpenSCP settings dialog.
#include "widgets/dialogs/SettingsDialog.hpp"

#include "logic/common/AppSettings.hpp"
#include "logic/common/UiAlerts.hpp"
#include "openscp/Protocol.hpp"
#include "widgets/common/AppIcon.hpp"
#include "widgets/common/AppStyle.hpp"
#include "widgets/common/Appearance.hpp"
#include "widgets/common/PaletteIcon.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFontMetrics>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QShowEvent>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleOptionFrame>
#include <QTimer>
#include <QVBoxLayout>

#include <utility>

namespace {

QString defaultDownloadDirPath() {
    QString downloadPath =
        QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (downloadPath.isEmpty())
        downloadPath = QDir::homePath() + "/Downloads";
    return downloadPath;
}

constexpr int kQueueAutoClearOff = 0;
constexpr int kQueueAutoClearCompleted = 1;
constexpr int kQueueAutoClearFailedCanceled = 2;
constexpr int kQueueAutoClearFinished = 3;
constexpr int kFieldMinWidth = 280;
constexpr int kFieldMaxWidth = 520;
constexpr int kPathFieldMinWidth = 120;
constexpr int kCompactFieldMaxWidth = 180;
constexpr int kFormLabelMinWidth = 150;
constexpr int kFormLabelMaxWidth = 190;
constexpr int kFormSpacing = 10;

using ComboItem = QPair<QString, QVariant>;

class ElidedPathLineEdit final : public QLineEdit {
    public:
    explicit ElidedPathLineEdit(QWidget *parent = nullptr) : QLineEdit(parent) {
        setProperty("settingsElidesPath", true);
        connect(this, &QLineEdit::textChanged, this,
                [this](const QString &path) {
                    setToolTip(path);
                    if (!hasFocus()) {
                        setCursorPosition(0);
                        deselect();
                    }
                    update();
                });
    }

    protected:
    void paintEvent(QPaintEvent *event) override {
        if (hasFocus() || text().isEmpty()) {
            QLineEdit::paintEvent(event);
            return;
        }

        QStyleOptionFrame option;
        initStyleOption(&option);
        QPainter painter(this);
        style()->drawPrimitive(QStyle::PE_PanelLineEdit, &option, &painter,
                               this);

        QRect contentsRect =
            style()->subElementRect(QStyle::SE_LineEditContents, &option, this);
        contentsRect = contentsRect.marginsRemoved(textMargins());
        const QFontMetrics metrics = fontMetrics();
        const int textHeight =
            qMax(metrics.boundingRect(text()).height(), metrics.height());
        QRect textRect(contentsRect.x() + 2,
                       contentsRect.y() +
                           (contentsRect.height() - textHeight + 1) / 2,
                       contentsRect.width() - 4, textHeight);
        const QString visibleText =
            metrics.elidedText(text(), Qt::ElideMiddle, textRect.width());
        const QPalette::ColorGroup group =
            !isEnabled()
                ? QPalette::Disabled
                : (isActiveWindow() ? QPalette::Active : QPalette::Inactive);
        painter.setPen(palette().color(group, QPalette::Text));
        painter.setFont(font());
        painter.setClipRect(textRect);
        const int textAlignment = static_cast<int>(
            QStyle::visualAlignment(layoutDirection(), alignment()).toInt());
        painter.drawText(textRect, textAlignment, visibleText);
    }

    void focusInEvent(QFocusEvent *event) override {
        QLineEdit::focusInEvent(event);
        update();
    }

    void focusOutEvent(QFocusEvent *event) override {
        QLineEdit::focusOutEvent(event);
        setCursorPosition(0);
        deselect();
        update();
    }
};

void addComboItems(QComboBox *combo, std::initializer_list<ComboItem> items) {
    if (!combo)
        return;
    for (const auto &item : items)
        combo->addItem(item.first, item.second);
}

void removeSettingsKeys(QSettings *settings,
                        std::initializer_list<const char *> keys) {
    if (!settings)
        return;
    for (const char *key : keys)
        settings->remove(QString::fromLatin1(key));
}

QString noVerificationPolicyText(int minutes) {
    return SettingsDialog::tr(
               "No verification (double confirmation, expires in %1 min)")
        .arg(minutes);
}

} // namespace

QVector<SettingsDialog::SettingBinding>
SettingsDialog::buildSettingBindings() const {
    // Build a single source of truth for settings I/O and control sync.
    QVector<SettingBinding> bindings;
    bindings.reserve(48);

    using StringNormalizer = std::function<QString(const QString &)>;
    using IntNormalizer = std::function<int(int)>;

    // Factory helpers keep each binding consistent (read current/apply/write).
    auto makeBoolCheckBinding = [](const QString &key, bool defaultValue,
                                   QCheckBox *check) {
        return SettingBinding{
            key,
            [key, defaultValue](const QSettings &settings) {
                return settings.value(key, defaultValue).toBool();
            },
            [check, defaultValue] {
                return check ? QVariant(check->isChecked())
                             : QVariant(defaultValue);
            },
            [check](const QVariant &value) {
                if (check)
                    check->setChecked(value.toBool());
            },
            [key](QSettings &settings, const QVariant &value) {
                settings.setValue(key, value.toBool());
            },
        };
    };

    auto makeSpinBinding = [](const QString &key, int defaultValue,
                              QSpinBox *spin, int minValue = 1,
                              int maxValue = 0) {
        return SettingBinding{
            key,
            [key, defaultValue, minValue, maxValue](const QSettings &settings) {
                int value = settings.value(key, defaultValue).toInt();
                if (minValue <= maxValue)
                    value = qBound(minValue, value, maxValue);
                return value;
            },
            [spin, defaultValue] {
                return spin ? QVariant(spin->value()) : QVariant(defaultValue);
            },
            [spin](const QVariant &value) {
                if (spin)
                    spin->setValue(value.toInt());
            },
            [key](QSettings &settings, const QVariant &value) {
                settings.setValue(key, value.toInt());
            },
        };
    };

    auto makeLineEditBinding = [](const QString &key,
                                  const QString &defaultValue, QLineEdit *edit,
                                  const StringNormalizer &normalize = {},
                                  bool removeWhenDefault = false) {
        const QString normalizedDefault =
            normalize ? normalize(defaultValue) : defaultValue;
        return SettingBinding{
            key,
            [key, normalizedDefault, normalize](const QSettings &settings) {
                QString value =
                    settings.value(key, normalizedDefault).toString();
                return normalize ? normalize(value) : value;
            },
            [edit, normalizedDefault, normalize] {
                QString value = edit ? edit->text() : normalizedDefault;
                return normalize ? normalize(value) : value;
            },
            [edit](const QVariant &value) {
                if (edit)
                    edit->setText(value.toString());
            },
            [key, normalizedDefault, removeWhenDefault](QSettings &settings,
                                                        const QVariant &value) {
                if (removeWhenDefault &&
                    value.toString() == normalizedDefault) {
                    settings.remove(key);
                } else {
                    settings.setValue(key, value);
                }
            },
        };
    };

    auto makeShortcutBinding = [](const QString &key,
                                  const QString &defaultValue,
                                  QKeySequenceEdit *editor) {
        return SettingBinding{
            key,
            [key, defaultValue](const QSettings &settings) {
                return settings.value(key, defaultValue).toString().trimmed();
            },
            [editor, defaultValue] {
                return editor ? editor->keySequence()
                                    .toString(QKeySequence::PortableText)
                                    .trimmed()
                              : defaultValue;
            },
            [editor](const QVariant &value) {
                if (editor) {
                    editor->setKeySequence(QKeySequence::fromString(
                        value.toString(), QKeySequence::PortableText));
                }
            },
            [key](QSettings &settings, const QVariant &value) {
                settings.setValue(key, value.toString());
            },
        };
    };

    auto makeIntComboBinding = [](const QString &key, int defaultValue,
                                  QComboBox *combo,
                                  const IntNormalizer &normalize = {}) {
        return SettingBinding{
            key,
            [key, defaultValue, combo, normalize](const QSettings &settings) {
                int value = settings.value(key, defaultValue).toInt();
                if (normalize)
                    value = normalize(value);
                if (combo && combo->findData(value) < 0)
                    value = defaultValue;
                return value;
            },
            [combo, defaultValue] {
                return combo ? QVariant(combo->currentData().toInt())
                             : QVariant(defaultValue);
            },
            [combo, defaultValue](const QVariant &value) {
                if (!combo)
                    return;
                int index = combo->findData(value.toInt());
                if (index < 0)
                    index = combo->findData(defaultValue);
                if (index >= 0)
                    combo->setCurrentIndex(index);
            },
            [key](QSettings &settings, const QVariant &value) {
                settings.setValue(key, value.toInt());
            },
        };
    };

    auto makeStringComboBinding = [](const QString &key,
                                     const QString &defaultValue,
                                     QComboBox *combo,
                                     const StringNormalizer &normalize = {}) {
        return SettingBinding{
            key,
            [key, defaultValue, combo, normalize](const QSettings &settings) {
                QString value = settings.value(key, defaultValue).toString();
                if (normalize)
                    value = normalize(value);
                if (combo && combo->findData(value) < 0)
                    value = defaultValue;
                return value;
            },
            [combo, defaultValue] {
                return combo ? QVariant(combo->currentData().toString())
                             : QVariant(defaultValue);
            },
            [combo, defaultValue](const QVariant &value) {
                if (!combo)
                    return;
                int index = combo->findData(value.toString());
                if (index < 0)
                    index = combo->findData(defaultValue);
                if (index >= 0)
                    combo->setCurrentIndex(index);
            },
            [key](QSettings &settings, const QVariant &value) {
                settings.setValue(key, value.toString());
            },
        };
    };

    auto addBool = [&](const char *key, bool defaultValue, QCheckBox *check) {
        bindings.push_back(makeBoolCheckBinding(QString::fromLatin1(key),
                                                defaultValue, check));
    };
    auto addSpin = [&](const char *key, int defaultValue, QSpinBox *spin,
                       int minValue = 1, int maxValue = 0) {
        bindings.push_back(makeSpinBinding(
            QString::fromLatin1(key), defaultValue, spin, minValue, maxValue));
    };
    auto addLineEdit = [&](const char *key, const QString &defaultValue,
                           QLineEdit *edit,
                           const StringNormalizer &normalize = {},
                           bool removeWhenDefault = false) {
        bindings.push_back(makeLineEditBinding(QString::fromLatin1(key),
                                               defaultValue, edit, normalize,
                                               removeWhenDefault));
    };
    auto addShortcut = [&](const char *key, const QString &defaultValue,
                           QKeySequenceEdit *editor) {
        bindings.push_back(makeShortcutBinding(QString::fromLatin1(key),
                                               defaultValue, editor));
    };
    auto addIntCombo = [&](const char *key, int defaultValue, QComboBox *combo,
                           const IntNormalizer &normalize = {}) {
        bindings.push_back(makeIntComboBinding(QString::fromLatin1(key),
                                               defaultValue, combo, normalize));
    };
    auto addStringCombo = [&](const char *key, const QString &defaultValue,
                              QComboBox *combo,
                              const StringNormalizer &normalize = {}) {
        bindings.push_back(makeStringComboBinding(
            QString::fromLatin1(key), defaultValue, combo, normalize));
    };

    struct BoolBindingSpec {
        const char *key;
        bool defaultValue;
        QCheckBox *check;
    };
    const BoolBindingSpec generalBoolBindings[] = {
        {openscpui::settingskeys::kUiShowHidden, false, showHidden_},
        {openscpui::settingskeys::kUiReopenLocalFolders, false,
         reopenLocalFolders_},
        {openscpui::settingskeys::kUiShowConnectionOnStart, true,
         showConnOnStart_},
        {openscpui::settingskeys::kUiOpenSiteManagerOnDisconnect, true,
         showConnOnDisconnect_},
    };

    addStringCombo(openscpui::settingskeys::kUiLanguage, QStringLiteral("en"),
                   langCombo_);
    addStringCombo(openscpui::settingskeys::kUiAppIconStyle,
                   openscpui::appIconStyleKey(openscpui::defaultAppIconStyle()),
                   appIconStyle_);
    for (const BoolBindingSpec &spec : generalBoolBindings)
        addBool(spec.key, spec.defaultValue, spec.check);

    addBool(openscpui::settingskeys::kUiSingleClick, false, nullptr);
    bindings.back().readCurrent = [this] {
        return clickMode_ && clickMode_->currentData().toInt() == 1;
    };
    bindings.back().applyToControl = [this](const QVariant &value) {
        if (clickMode_)
            clickMode_->setCurrentIndex(value.toBool() ? 1 : 0);
    };

    bindings.push_back({
        QString::fromLatin1(openscpui::settingskeys::kUiOpenBehaviorMode),
        [](const QSettings &settings) {
            QString mode =
                settings
                    .value(openscpui::settingskeys::kUiOpenBehaviorMode,
                           QStringLiteral("ask"))
                    .toString()
                    .trimmed()
                    .toLower();
            return mode;
        },
        [this] {
            return openBehaviorMode_
                       ? openBehaviorMode_->currentData().toString()
                       : QStringLiteral("ask");
        },
        [this](const QVariant &value) {
            if (!openBehaviorMode_)
                return;
            int modeIdx = openBehaviorMode_->findData(value.toString());
            if (modeIdx < 0)
                modeIdx = openBehaviorMode_->findData(QStringLiteral("ask"));
            if (modeIdx >= 0)
                openBehaviorMode_->setCurrentIndex(modeIdx);
        },
        [](QSettings &settings, const QVariant &value) {
            settings.setValue(openscpui::settingskeys::kUiOpenBehaviorMode,
                              value.toString());
        },
    });

    addStringCombo(openscpui::settingskeys::kUiLocalDeleteMode,
                   QStringLiteral("trash"), localDeleteMode_);
    addBool(openscpui::settingskeys::kUiShowQueueOnEnqueue, true,
            showQueueOnEnqueue_);
    addShortcut(openscpui::settingskeys::kShortcutOpenTransfers,
                QStringLiteral("F12"), queueShortcutEdit_);
    addShortcut(openscpui::settingskeys::kShortcutOpenHistory,
                QStringLiteral("Ctrl+Shift+H"), historyShortcutEdit_);
    addLineEdit(openscpui::settingskeys::kUiDefaultDownloadDir,
                defaultDownloadDirPath(), defaultDownloadDirEdit_,
                [](const QString &raw) {
                    QString path = raw.trimmed();
                    if (path.isEmpty())
                        path = defaultDownloadDirPath();
                    return QDir::cleanPath(path);
                });
    addBool(openscpui::settingskeys::kSitesDeleteSecretsOnRemove, false,
            deleteSecretsOnRemove_);

    bindings.push_back({
        QString::fromLatin1(openscpui::settingskeys::kDefaultProtocol),
        [](const QSettings &settings) {
            const auto protocol = openscp::protocolFromStorageName(
                settings
                    .value(openscpui::settingskeys::kDefaultProtocol,
                           QString::fromLatin1(openscp::protocolStorageName(
                               openscp::Protocol::Sftp)))
                    .toString()
                    .trimmed()
                    .toLower()
                    .toStdString());
            return static_cast<int>(protocol);
        },
        [this] {
            return defaultProtocol_ ? defaultProtocol_->currentData().toInt()
                                    : static_cast<int>(openscp::Protocol::Sftp);
        },
        [this](const QVariant &value) {
            if (!defaultProtocol_)
                return;
            const int index = defaultProtocol_->findData(value.toInt());
            if (index >= 0)
                defaultProtocol_->setCurrentIndex(index);
        },
        [](QSettings &settings, const QVariant &value) {
            const auto protocol = static_cast<openscp::Protocol>(value.toInt());
            settings.setValue(
                openscpui::settingskeys::kDefaultProtocol,
                QString::fromLatin1(openscp::protocolStorageName(protocol)));
        },
    });
    bindings.push_back({
        QString::fromLatin1(openscpui::settingskeys::kDefaultScpTransferMode),
        [](const QSettings &settings) {
            const auto mode = openscp::scpTransferModeFromStorageName(
                settings
                    .value(
                        openscpui::settingskeys::kDefaultScpTransferMode,
                        QString::fromLatin1(openscp::scpTransferModeStorageName(
                            openscp::ScpTransferMode::Auto)))
                    .toString()
                    .trimmed()
                    .toLower()
                    .toStdString());
            return static_cast<int>(mode);
        },
        [this] {
            return scpModeDefault_
                       ? scpModeDefault_->currentData().toInt()
                       : static_cast<int>(openscp::ScpTransferMode::Auto);
        },
        [this](const QVariant &value) {
            if (!scpModeDefault_)
                return;
            const int index = scpModeDefault_->findData(value.toInt());
            if (index >= 0)
                scpModeDefault_->setCurrentIndex(index);
        },
        [](QSettings &settings, const QVariant &value) {
            const auto mode =
                static_cast<openscp::ScpTransferMode>(value.toInt());
            settings.setValue(
                openscpui::settingskeys::kDefaultScpTransferMode,
                QString::fromLatin1(openscp::scpTransferModeStorageName(mode)));
        },
    });

    const int strictKhPolicy =
        static_cast<int>(openscp::KnownHostsPolicy::Strict);
    const int optionalIntegrity =
        static_cast<int>(openscp::TransferIntegrityPolicy::Optional);
    addIntCombo(openscpui::settingskeys::kDefaultKnownHostsPolicy,
                strictKhPolicy, defaultKnownHostsPolicy_, [](int value) {
                    const int acceptNew =
                        static_cast<int>(openscp::KnownHostsPolicy::AcceptNew);
                    const int off =
                        static_cast<int>(openscp::KnownHostsPolicy::Off);
                    return (value == strictKhPolicy || value == acceptNew ||
                            value == off)
                               ? value
                               : strictKhPolicy;
                });
    addIntCombo(openscpui::settingskeys::kDefaultTransferIntegrityPolicy,
                optionalIntegrity, defaultIntegrityPolicy_, [](int value) {
                    const int required = static_cast<int>(
                        openscp::TransferIntegrityPolicy::Required);
                    const int off =
                        static_cast<int>(openscp::TransferIntegrityPolicy::Off);
                    return (value == optionalIntegrity || value == required ||
                            value == off)
                               ? value
                               : optionalIntegrity;
                });

    const BoolBindingSpec securityBoolBindings[] = {
        {openscpui::settingskeys::kFtpsVerifyPeerDefault, true,
         ftpsVerifyPeerDefault_},
        {openscpui::settingskeys::kKnownHostsHashed, true, knownHostsHashed_},
        {openscpui::settingskeys::kFingerprintHex, false, fpHex_},
        {openscpui::settingskeys::kTerminalForceInteractiveLogin, false,
         terminalForceInteractiveLogin_},
        {openscpui::settingskeys::kTerminalEnableSftpCliFallback, true,
         terminalEnableSftpCliFallback_},
    };
    for (const BoolBindingSpec &spec : securityBoolBindings)
        addBool(spec.key, spec.defaultValue, spec.check);

    addLineEdit(openscpui::settingskeys::kFtpsCaCertPathDefault, QString(),
                ftpsCaCertPathDefaultEdit_,
                [](const QString &raw) { return raw.trimmed(); });
    addSpin(openscpui::settingskeys::kNoHostVerificationTtlMinutes,
            openscpui::settingskeys::kDefaultNoHostVerificationTtlMinutes,
            noHostVerifyTtlMinSpin_);

#if !defined(__APPLE__) && !defined(Q_OS_MAC) && !defined(Q_OS_MACOS) &&       \
    !defined(Q_OS_WIN) && !defined(HAVE_LIBSECRET) &&                          \
    !defined(OPENSCP_BUILD_SECURE_ONLY)
    addBool(openscpui::settingskeys::kEnableInsecureSecretFallback, false,
            insecureFallback_);
#endif

    struct SpinBindingSpec {
        const char *key;
        int defaultValue;
        QSpinBox *spin;
    };
    const SpinBindingSpec plainSpinBindings[] = {
        {openscpui::settingskeys::kTransferMaxConcurrent, 2,
         maxConcurrentSpin_},
        {openscpui::settingskeys::kTransferGlobalSpeedKbps, 0,
         globalSpeedDefaultSpin_},
        {openscpui::settingskeys::kStagingPreparationTimeoutMs, 2000,
         stagingPrepTimeoutMsSpin_},
        {openscpui::settingskeys::kStagingConfirmationItems,
         openscpui::settingskeys::kDefaultStagingConfirmationItems,
         stagingConfirmItemsSpin_},
        {openscpui::settingskeys::kStagingConfirmationMiB,
         openscpui::settingskeys::kDefaultStagingConfirmationMiB,
         stagingConfirmMiBSpin_},
        {openscpui::settingskeys::kMaximumFolderDepth, 32, maxDepthSpin_},
    };
    for (const SpinBindingSpec &spec : plainSpinBindings)
        addSpin(spec.key, spec.defaultValue, spec.spin);

    addStringCombo(openscpui::settingskeys::kTransferExistingFileMode,
                   QStringLiteral("ask"), existingFileMode_);
    addBool(openscpui::settingskeys::kTransferSkipSystemFiles, false,
            skipSystemFiles_);
    addBool(openscpui::settingskeys::kTransferKeepAwake, false, keepAwake_);
    addBool(openscpui::settingskeys::kTransferAlertWhenFinished, false,
            alertWhenFinished_);

    const int maximumDurability =
        static_cast<int>(openscp::LocalFileDurability::FileAndDirectory);
    addIntCombo(openscpui::settingskeys::kTransferLocalFileDurability,
                maximumDurability, localFileDurability_, [](int value) {
                    return static_cast<int>(
                        openscp::localFileDurabilityFromStorageValue(value));
                });

    addIntCombo(openscpui::settingskeys::kTransferDefaultQueueAutoClearMode,
                kQueueAutoClearOff, queueAutoClearModeDefault_, [](int value) {
                    return qBound(kQueueAutoClearOff, value,
                                  kQueueAutoClearFinished);
                });

    struct BoundedSpinBindingSpec {
        const char *key;
        int defaultValue;
        QSpinBox *spin;
        int minValue;
        int maxValue;
    };
    const BoundedSpinBindingSpec boundedSpinBindings[] = {
        {openscpui::settingskeys::kTransferDefaultQueueAutoClearMinutes, 15,
         queueAutoClearMinutesDefaultSpin_, 1, 1440},
        {openscpui::settingskeys::kSessionHealthIntervalSeconds, 600,
         sessionHealthIntervalSecSpin_, 60, 86400},
        {openscpui::settingskeys::kStagingRetentionDays, 7,
         stagingRetentionDaysSpin_, 1, 365},
    };
    for (const BoundedSpinBindingSpec &spec : boundedSpinBindings) {
        addSpin(spec.key, spec.defaultValue, spec.spin, spec.minValue,
                spec.maxValue);
    }

    addLineEdit(openscpui::settingskeys::kStagingRoot,
                openscpui::defaultStagingRootPath(), stagingRootEdit_,
                StringNormalizer{}, true);
    addBool(openscpui::settingskeys::kAutoCleanStaging, true,
            autoCleanStaging_);

    return bindings;
}

QVariantMap SettingsDialog::readPersistedSnapshot(
    const QSettings &settings, const QVector<SettingBinding> &bindings) const {
    QVariantMap snapshot;
    for (const auto &binding : bindings) {
        if (!binding.readPersisted)
            continue;
        snapshot.insert(binding.bindingKey, binding.readPersisted(settings));
    }
    return snapshot;
}

QVariantMap SettingsDialog::readCurrentSnapshot(
    const QVector<SettingBinding> &bindings) const {
    QVariantMap snapshot;
    for (const auto &binding : bindings) {
        if (!binding.readCurrent)
            continue;
        snapshot.insert(binding.bindingKey, binding.readCurrent());
    }
    return snapshot;
}

void SettingsDialog::applySnapshotToControls(
    const QVariantMap &snapshot, const QVector<SettingBinding> &bindings) {
    for (const auto &binding : bindings) {
        if (!binding.applyToControl)
            continue;
        binding.applyToControl(snapshot.value(binding.bindingKey));
    }
}

void SettingsDialog::writeSnapshot(
    QSettings &settings, const QVariantMap &persistedSnapshot,
    const QVariantMap &snapshot,
    const QVector<SettingBinding> &bindings) const {
    for (const auto &binding : bindings) {
        // An unchanged value is not written, so a setting the user never
        // chose keeps following the application's default.
        if (!binding.writePersisted ||
            snapshot.value(binding.bindingKey) ==
                persistedSnapshot.value(binding.bindingKey))
            continue;
        binding.writePersisted(settings, snapshot.value(binding.bindingKey));
    }
}

QString SettingsDialog::wrapTextToWidth(const QString &text,
                                        const QFontMetrics &fontMetrics,
                                        int maxWidth) {
    if (text.isEmpty() || maxWidth <= 0)
        return text;

    const QStringList paragraphs = text.split('\n', Qt::KeepEmptyParts);
    QStringList wrappedParagraphs;
    wrappedParagraphs.reserve(paragraphs.size());

    for (const QString &paragraph : paragraphs) {
        if (paragraph.trimmed().isEmpty()) {
            wrappedParagraphs << QString();
            continue;
        }
        const QStringList words = paragraph.split(' ', Qt::SkipEmptyParts);
        QStringList lines;
        QString current;
        for (const QString &word : words) {
            const QString candidate =
                current.isEmpty() ? word
                                  : (current + QStringLiteral(" ") + word);
            if (current.isEmpty() ||
                fontMetrics.horizontalAdvance(candidate) <= maxWidth) {
                current = candidate;
                continue;
            }
            lines << current;
            current = word;
        }
        if (!current.isEmpty())
            lines << current;
        wrappedParagraphs << lines.join('\n');
    }
    return wrappedParagraphs.join('\n');
}

void SettingsDialog::trackWrappedCheck(QCheckBox *checkBox) {
    if (!checkBox)
        return;
    checkBox->setProperty("rawText", checkBox->text());
    // Wrapped text is measured from the granted width, so the check must not
    // push the page wider with the size hint of its longest line.
    checkBox->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    wrappedChecks_.push_back(checkBox);
}

void SettingsDialog::refreshWrappedCheckTexts() {
    QVector<QWidget *> resettledPages;
    for (QCheckBox *checkBox : wrappedChecks_) {
        if (!checkBox || !checkBox->isVisible())
            continue;
        const QString raw = checkBox->property("rawText").toString();
        if (raw.isEmpty())
            continue;

        int widgetWidth = checkBox->width();
        if (widgetWidth <= 0)
            widgetWidth = checkBox->contentsRect().width();
        if (widgetWidth <= 0) {
            int viewportWidth = 0;
            for (QWidget *ancestorWidget = checkBox->parentWidget();
                 ancestorWidget;
                 ancestorWidget = ancestorWidget->parentWidget()) {
                if (auto *scrollArea =
                        qobject_cast<QScrollArea *>(ancestorWidget)) {
                    viewportWidth = scrollArea->viewport()
                                        ? scrollArea->viewport()->width()
                                        : scrollArea->width();
                    break;
                }
            }
            widgetWidth = viewportWidth > 0 ? viewportWidth : width();
        }

        const int indicatorW = checkBox->style()->pixelMetric(
            QStyle::PM_IndicatorWidth, nullptr, checkBox);
        const int indicatorH = checkBox->style()->pixelMetric(
            QStyle::PM_IndicatorHeight, nullptr, checkBox);
        const int spacingW = checkBox->style()->pixelMetric(
            QStyle::PM_CheckBoxLabelSpacing, nullptr, checkBox);
        const int textWidth =
            qMax(100, widgetWidth - indicatorW - spacingW - 10);
        const QString wrapped =
            wrapTextToWidth(raw, QFontMetrics(checkBox->font()), textWidth);
        bool reflowed = false;
        if (checkBox->text() != wrapped) {
            checkBox->setText(wrapped);
            checkBox->updateGeometry();
            reflowed = true;
        }
        const int lineCount = static_cast<int>(wrapped.count('\n') + 1);
        const int textHeight =
            lineCount * QFontMetrics(checkBox->font()).lineSpacing();
        const int minHeight = qMax(indicatorH, textHeight) + 6;
        if (checkBox->minimumHeight() != minHeight) {
            checkBox->setMinimumHeight(minHeight);
            reflowed = true;
        }
        if (!reflowed)
            continue;
        for (QWidget *ancestorWidget = checkBox->parentWidget(); ancestorWidget;
             ancestorWidget = ancestorWidget->parentWidget()) {
            if (!ancestorWidget->property("settingsFormPage").toBool())
                continue;
            if (!resettledPages.contains(ancestorWidget))
                resettledPages.push_back(ancestorWidget);
            break;
        }
    }

    // Qt would propagate the new heights one nesting level per event loop
    // pass, so a page switched into view would be painted once at its stale
    // size. Drop the cached sizes and lay the page out now instead.
    for (QWidget *page : std::as_const(resettledPages)) {
        for (QLayout *nestedLayout : page->findChildren<QLayout *>())
            nestedLayout->invalidate();
        QLayout *pageLayout = page->layout();
        if (!pageLayout)
            continue;
        pageLayout->invalidate();
        pageLayout->activate();
    }
}

void SettingsDialog::setupSectionList(QListWidget *sectionList) const {
    if (!sectionList)
        return;
    sectionList->setSelectionMode(QAbstractItemView::SingleSelection);
    sectionList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sectionList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    sectionList->setFixedWidth(150);
    sectionList->setFrameShape(QFrame::NoFrame);
    sectionList->viewport()->setAutoFillBackground(false);
    sectionList->setIconSize(QSize(16, 16));
    sectionList->setProperty(openscpui::kSectionListProperty, true);
}

void SettingsDialog::recalcSectionListWidth(QListWidget *sectionList) const {
    if (!sectionList)
        return;
    const QFontMetrics fm(sectionList->font());
    int maxTextWidth = 0;
    for (int rowIndex = 0; rowIndex < sectionList->count(); ++rowIndex) {
        if (auto *item = sectionList->item(rowIndex))
            maxTextWidth =
                qMax(maxTextWidth, fm.horizontalAdvance(item->text()));
    }
    const int width = qBound(150, maxTextWidth + 48, 260);
    sectionList->setFixedWidth(width);
}

QWidget *SettingsDialog::createFormPage(const PageBuildContext &ctx,
                                        const QString &title,
                                        const QString &iconName) {
    auto *scroll = new QScrollArea(ctx.pages);
    scroll->setProperty("settingsPageScroll", true);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *page = new QWidget(scroll);
    page->setProperty("settingsFormPage", true);
    auto *pageLay = new QVBoxLayout(page);
    pageLay->setContentsMargins(12, 12, 12, 12);
    pageLay->setSpacing(kFormSpacing * 2);
    pageLay->addStretch(1);

    scroll->setWidget(page);
    if (ctx.pages)
        ctx.pages->addWidget(scroll);
    if (ctx.sectionList) {
        const QString icon = QStringLiteral(":/assets/icons/%1.svg");
        new QListWidgetItem(openscpui::paletteIcon(icon.arg(iconName)), title,
                            ctx.sectionList);
    }
    recalcSectionListWidth(ctx.sectionList);

    return page;
}

QFormLayout *SettingsDialog::addSection(QWidget *page,
                                        const QString &title) const {
    auto *pageLayout =
        page ? qobject_cast<QVBoxLayout *>(page->layout()) : nullptr;
    if (!pageLayout)
        return nullptr;

    auto *section = new QWidget(page);
    section->setProperty("settingsSection", true);
    auto *sectionLayout = new QVBoxLayout(section);
    sectionLayout->setContentsMargins(0, 0, 0, 0);
    sectionLayout->setSpacing(kFormSpacing);

    auto *heading = new QLabel(title, section);
    QFont headingFont = heading->font();
    headingFont.setBold(true);
    heading->setFont(headingFont);
    heading->setProperty("settingsSectionHeading", true);
    heading->setContentsMargins(0, 0, 0, 2);
    sectionLayout->addWidget(heading);

    auto *form = new QFormLayout();
    form->setProperty("settingsFormLayout", true);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form->setHorizontalSpacing(kFormSpacing);
    form->setVerticalSpacing(kFormSpacing);
    const int indent = qMax(0, page->style()->pixelMetric(
                                   QStyle::PM_LayoutLeftMargin, nullptr, page));
    form->setContentsMargins(indent, 0, 0, 0);
    form->setProperty("settingsSectionIndent", indent);
    sectionLayout->addLayout(form);

    pageLayout->insertWidget(qMax(0, pageLayout->count() - 1), section);
    return form;
}

void SettingsDialog::setFieldWidth(QWidget *field) const {
    if (!field)
        return;
    field->setMinimumWidth(kFieldMinWidth);
    field->setMaximumWidth(kFieldMaxWidth);
    field->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    field->setProperty("settingsFieldRole", QStringLiteral("standard"));
}

void SettingsDialog::setCompactFieldWidth(QWidget *field, int minWidth) const {
    if (!field)
        return;
    field->setMinimumWidth(minWidth);
    field->setMaximumWidth(kCompactFieldMaxWidth);
    field->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    field->setProperty("settingsFieldRole", QStringLiteral("compact"));
}

void SettingsDialog::setPathFieldWidth(QWidget *field) const {
    if (!field)
        return;
    field->setMinimumWidth(kPathFieldMinWidth);
    field->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    field->setProperty("settingsFieldRole", QStringLiteral("path"));
}

void SettingsDialog::configureInlineAction(QPushButton *button) const {
    if (!button)
        return;
    button->setProperty("settingsInlineAction", true);
    button->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    button->setAutoDefault(false);
    button->setDefault(false);
}

void SettingsDialog::normalizeFormAxes() {
    int sharedWidth = kFormLabelMinWidth;
    for (const QLabel *label : std::as_const(formLabels_)) {
        if (!label)
            continue;
        sharedWidth =
            qMax(sharedWidth,
                 QFontMetrics(label->font()).horizontalAdvance(label->text()));
    }
    sharedWidth = qBound(kFormLabelMinWidth, sharedWidth, kFormLabelMaxWidth);

    for (QLabel *label : std::as_const(formLabels_)) {
        if (!label)
            continue;
        label->setFixedWidth(sharedWidth);
    }

    for (const QFormLayout *form : findChildren<QFormLayout *>())
        openscpui::centerRowLabels(*form);

    // Rows without a label (checks) start where the labelled fields do.
    const int fieldAxisIndent = sharedWidth + kFormSpacing;
    for (QWidget *checkRow : std::as_const(checkRows_)) {
        if (!checkRow)
            continue;
        if (auto *rowLayout = qobject_cast<QHBoxLayout *>(checkRow->layout()))
            rowLayout->setContentsMargins(fieldAxisIndent, 0, 0, 0);
    }
}

void SettingsDialog::addLabeledRow(QFormLayout *target, QWidget *parent,
                                   const QString &labelText, QWidget *field,
                                   QWidget *buddy) {
    auto *label = new QLabel(labelText, parent);
    label->setWordWrap(true);
    label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    label->setProperty("settingsFormLabel", true);
    label->setBuddy(buddy ? buddy : field);
    formLabels_.push_back(label);
    target->addRow(label, field);
}

void SettingsDialog::addFormNote(QFormLayout *target, QWidget *parent,
                                 const QString &text) const {
    auto *note = new QLabel(text, parent);
    note->setWordWrap(true);
    note->setProperty("settingsFormNote", true);

    // A note describes the whole section, so it shares the heading axis
    // instead of being indented into the form grid.
    auto *sectionLayout = qobject_cast<QVBoxLayout *>(target->parent());
    for (int index = 0; sectionLayout && index < sectionLayout->count();
         ++index) {
        if (sectionLayout->itemAt(index)->layout() != target)
            continue;
        sectionLayout->insertWidget(index, note);
        return;
    }
    target->addRow(note);
}

void SettingsDialog::addTrackedCheckRows(
    QFormLayout *target, QWidget *parent,
    std::initializer_list<QPair<QCheckBox **, QString>> rows) {
    for (const auto &row : rows) {
        if (!row.first)
            continue;
        auto *check = new QCheckBox(row.second, parent);
        trackWrappedCheck(check);
        auto *checkRow = new QWidget(parent);
        checkRow->setProperty("settingsCheckRow", true);
        checkRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        auto *checkRowLayout = new QHBoxLayout(checkRow);
        checkRowLayout->setContentsMargins(0, 0, 0, 0);
        checkRowLayout->setSpacing(0);
        checkRowLayout->addWidget(check, 1);
        checkRows_.push_back(checkRow);
        target->addRow(checkRow);
        *row.first = check;
    }
}

QComboBox *SettingsDialog::addComboRow(QFormLayout *target, QWidget *parent,
                                       const QString &labelText) {
    auto *combo = new QComboBox(parent);
    setFieldWidth(combo);
    addLabeledRow(target, parent, labelText, combo);
    return combo;
}

QSpinBox *SettingsDialog::addSpinRow(QFormLayout *target, QWidget *parent,
                                     const QString &labelText, int minValue,
                                     int maxValue, int defaultValue,
                                     const QString &suffix, int minWidth,
                                     int step, const QString &toolTip) {
    auto *spin = new QSpinBox(parent);
    spin->setRange(minValue, maxValue);
    spin->setValue(defaultValue);
    if (!suffix.isEmpty())
        spin->setSuffix(suffix);
    if (step > 1)
        spin->setSingleStep(step);
    if (!toolTip.isEmpty())
        spin->setToolTip(toolTip);
    setCompactFieldWidth(spin, minWidth);
    addLabeledRow(target, parent, labelText, spin);
    return spin;
}

void SettingsDialog::addBrowsePathRow(
    QFormLayout *target, QWidget *parent, const QString &labelText,
    const QString &dialogTitle, bool pickFile, QLineEdit *&editOut,
    QPushButton *&browseButtonOut, const QString &placeholder,
    const QString &restorePath, const QString &restoreText,
    QPushButton **restoreButtonOut) {
    auto *rowWidget = new QWidget(parent);
    rowWidget->setProperty("settingsPathRow", true);
    rowWidget->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    auto *row = new QHBoxLayout(rowWidget);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(6);

    auto *edit = new ElidedPathLineEdit(rowWidget);
    setPathFieldWidth(edit);
    edit->setAccessibleName(labelText);
    edit->setAccessibleDescription(dialogTitle);
    if (!placeholder.isEmpty())
        edit->setPlaceholderText(placeholder);

    auto *browseButton = new QPushButton(tr("Choose…"), rowWidget);
    configureInlineAction(browseButton);
    row->addWidget(edit, 1);
    row->addWidget(browseButton);

    if (restoreButtonOut) {
        auto *restoreButton = new QPushButton(tr("Restore default"), rowWidget);
        configureInlineAction(restoreButton);
        restoreButton->setToolTip(restoreText);
        restoreButton->setAccessibleName(restoreText);
        restoreButton->setAccessibleDescription(
            tr("Set this path to %1")
                .arg(QDir::toNativeSeparators(restorePath)));
        row->addWidget(restoreButton);

        const auto updateRestoreState = [edit, restoreButton, restorePath] {
            restoreButton->setEnabled(QDir::cleanPath(edit->text()) !=
                                      QDir::cleanPath(restorePath));
        };
        connect(
            edit, &QLineEdit::textChanged, restoreButton,
            [updateRestoreState](const QString &) { updateRestoreState(); });
        connect(restoreButton, &QPushButton::clicked, edit,
                [edit, restorePath] { edit->setText(restorePath); });
        updateRestoreState();
        *restoreButtonOut = restoreButton;
    }
    addLabeledRow(target, parent, labelText, rowWidget, edit);

    connect(browseButton, &QPushButton::clicked, this,
            [this, edit, dialogTitle, pickFile] {
                const QString currentPath = edit ? edit->text() : QString();
                const QString basePath =
                    currentPath.isEmpty() ? QDir::homePath() : currentPath;
                const QString pickedPath =
                    pickFile ? QFileDialog::getOpenFileName(this, dialogTitle,
                                                            basePath)
                             : QFileDialog::getExistingDirectory(
                                   this, dialogTitle, basePath);
                if (!pickedPath.isEmpty() && edit)
                    edit->setText(pickedPath);
            });

    editOut = edit;
    browseButtonOut = browseButton;
}

void SettingsDialog::buildGeneralPage(const PageBuildContext &ctx) {
    QWidget *generalPage = createFormPage(
        ctx, tr("General"), QStringLiteral("action-open-settings"));
    QFormLayout *behaviorForm = addSection(generalPage, tr("Behavior"));
    langCombo_ = addComboRow(behaviorForm, generalPage, tr("Language:"));
    addComboItems(langCombo_, {{tr("Spanish"), QStringLiteral("es")},
                               {tr("English"), QStringLiteral("en")},
                               {tr("French"), QStringLiteral("fr")},
                               {tr("German"), QStringLiteral("de")},
                               {tr("Portuguese"), QStringLiteral("pt")}});
    clickMode_ = addComboRow(behaviorForm, generalPage, tr("Open with:"));
    addComboItems(clickMode_,
                  {{tr("Double click"), 2}, {tr("Single click"), 1}});
    openBehaviorMode_ =
        addComboRow(behaviorForm, generalPage, tr("On file open:"));
    addComboItems(openBehaviorMode_,
                  {{tr("Always ask"), QStringLiteral("ask")},
                   {tr("Show folder"), QStringLiteral("reveal")},
                   {tr("Open file"), QStringLiteral("open")}});
    localDeleteMode_ =
        addComboRow(behaviorForm, generalPage, tr("On local delete:"));
    localDeleteMode_->setObjectName(QStringLiteral("settingsLocalDeleteMode"));
    localDeleteMode_->setToolTip(
        tr("For the files of this computer. Servers have no Trash, so deleting "
           "there is always permanent."));
    addComboItems(localDeleteMode_,
                  {{tr("Move to the Trash"), QStringLiteral("trash")},
                   {tr("Delete permanently"), QStringLiteral("permanent")}});
    addTrackedCheckRows(
        behaviorForm, generalPage,
        {{&showHidden_, tr("Show hidden files")},
         {&reopenLocalFolders_, tr("Open the last used folders on startup")},
         {&showConnOnStart_, tr("Open Site Manager on startup")},
         {&showConnOnDisconnect_, tr("Open Site Manager on disconnect")},
         {&showQueueOnEnqueue_, tr("Open queue when enqueuing transfers")}});
    reopenLocalFolders_->setObjectName(
        QStringLiteral("settingsReopenLocalFolders"));
    reopenLocalFolders_->setToolTip(
        tr("In the panels of this computer. Otherwise they start in your home "
           "folder."));
    QFormLayout *filesForm = addSection(generalPage, tr("Files and window"));
    addBrowsePathRow(filesForm, generalPage, tr("Download folder:"),
                     tr("Select download folder"), false,
                     defaultDownloadDirEdit_, defaultDownloadBrowseBtn_);

    resetMainLayoutBtn_ =
        new QPushButton(tr("Restore default sizes"), generalPage);
    configureInlineAction(resetMainLayoutBtn_);
    resetMainLayoutBtn_->setObjectName(
        QStringLiteral("settingsRestoreDefaultLayout"));
    auto *resetMainLayoutRow = new QWidget(generalPage);
    resetMainLayoutRow->setSizePolicy(QSizePolicy::Expanding,
                                      QSizePolicy::Fixed);
    auto *resetMainLayoutLayout = new QHBoxLayout(resetMainLayoutRow);
    resetMainLayoutLayout->setContentsMargins(0, 0, 0, 0);
    resetMainLayoutLayout->setSpacing(0);
    resetMainLayoutLayout->addWidget(resetMainLayoutBtn_);
    resetMainLayoutLayout->addStretch(1);
    addLabeledRow(filesForm, generalPage, tr("Window layout:"),
                  resetMainLayoutRow, resetMainLayoutBtn_);
    connect(resetMainLayoutBtn_, &QPushButton::clicked, this, [this] {
        const auto ret = UiAlerts::question(
            this, tr("Restore layout"),
            tr("Restore the main window layout and column sizes to their "
               "defaults?"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ret != QMessageBox::Yes)
            return;

        openscpui::AppSettings settings;
        removeSettingsKeys(
            &settings, {openscpui::settingskeys::kMainWindowGeometry,
                        openscpui::settingskeys::kMainWindowState,
                        openscpui::settingskeys::kMainWindowSplitterState,
                        openscpui::settingskeys::kMainWindowLeftHeaderState,
                        openscpui::settingskeys::kMainWindowRightHeaderLocal,
                        openscpui::settingskeys::kMainWindowRightHeaderRemote});
        settings.sync();
        bool appliedNow = false;
        if (QWidget *parentWindow = parentWidget()) {
            appliedNow = QMetaObject::invokeMethod(
                parentWindow, "resetMainWindowLayoutToDefaults",
                Qt::DirectConnection);
        }
        UiAlerts::information(
            this, tr("Restore layout"),
            appliedNow ? tr("Default layout restored.")
                       : tr("Default layout will be used the next time the app "
                            "starts."));
    });

    QFormLayout *appearanceForm = addSection(generalPage, tr("Appearance"));
    addFormNote(appearanceForm, generalPage,
                tr("The icon changes while OpenSCP runs; file managers and app "
                   "launchers keep the installed one."));
    appIconStyle_ =
        addComboRow(appearanceForm, generalPage, tr("Application icon:"));
    using openscpui::AppIconStyle;
    addComboItems(
        appIconStyle_,
        {{tr("Standard"), openscpui::appIconStyleKey(AppIconStyle::Standard)},
         {tr("macOS, light"),
          openscpui::appIconStyleKey(AppIconStyle::MacosLight)},
         {tr("macOS, dark"),
          openscpui::appIconStyleKey(AppIconStyle::MacosDark)}});
}

void SettingsDialog::buildShortcutsPage(const PageBuildContext &ctx) {
    QWidget *shortcutsPage = createFormPage(
        ctx, tr("Shortcuts"), QStringLiteral("settings-keyboard"));
    QFormLayout *shortcutsForm =
        addSection(shortcutsPage, tr("Keyboard shortcuts"));
    addFormNote(
        shortcutsForm, shortcutsPage,
        tr("Select an action and press the new key combination directly in the "
           "field."));
    queueShortcutEdit_ = new QKeySequenceEdit(shortcutsPage);
    setFieldWidth(queueShortcutEdit_);
    addLabeledRow(shortcutsForm, shortcutsPage, tr("Transfers shortcut:"),
                  queueShortcutEdit_);
    historyShortcutEdit_ = new QKeySequenceEdit(shortcutsPage);
    setFieldWidth(historyShortcutEdit_);
    addLabeledRow(shortcutsForm, shortcutsPage, tr("History shortcut:"),
                  historyShortcutEdit_);
}

void SettingsDialog::buildTransfersPage(const PageBuildContext &ctx) {
    QWidget *transfersPage = createFormPage(
        ctx, tr("Transfers"), QStringLiteral("action-open-transfer-queue"));
    QFormLayout *behaviorForm = addSection(transfersPage, tr("Behavior"));
    existingFileMode_ = addComboRow(behaviorForm, transfersPage,
                                    tr("When a file already exists:"));
    existingFileMode_->setObjectName(
        QStringLiteral("settingsExistingFileMode"));
    existingFileMode_->setToolTip(
        tr("For transfers between this computer and a server. A move leaves "
           "in place the files that it skips.\nUploads with SCP only cannot "
           "look first, so they replace the file."));
    addComboItems(existingFileMode_,
                  {{tr("Always ask"), QStringLiteral("ask")},
                   {tr("Skip"), QStringLiteral("skip")},
                   {tr("Copy if newer"), QStringLiteral("newer")},
                   {tr("Keep both"), QStringLiteral("rename")}});
    existingFileMode_->setItemData(
        2,
        tr("Replaces the file when the other one is newer, and skips it "
           "otherwise. OpenSCP asks when the server does not tell the date."),
        Qt::ToolTipRole);
    existingFileMode_->setItemData(
        3, tr("Adds a number to the name of the new file."), Qt::ToolTipRole);
    addTrackedCheckRows(
        behaviorForm, transfersPage,
        {{&skipSystemFiles_, tr("Leave out .DS_Store, Thumbs.db and "
                                "desktop.ini when uploading folders")},
         {&keepAwake_,
          tr("Keep the computer awake while files are transferred")},
         {&alertWhenFinished_,
          tr("Call attention when the transfers finish")}});
    skipSystemFiles_->setObjectName(QStringLiteral("settingsSkipSystemFiles"));
    skipSystemFiles_->setToolTip(
        tr("Finder and Explorer keep these files in the folders they show. "
           "Moving a folder takes them along."));
    keepAwake_->setObjectName(QStringLiteral("settingsKeepAwake"));
    keepAwake_->setToolTip(
        tr("The screen may still turn off, and you can still put the computer "
           "to sleep."));
    alertWhenFinished_->setObjectName(
        QStringLiteral("settingsAlertWhenFinished"));
    alertWhenFinished_->setToolTip(
        tr("While you use another application, the icon of OpenSCP stands out "
           "in the Dock or the taskbar."));
    QFormLayout *concurrencyForm =
        addSection(transfersPage, tr("Concurrency and speed"));
    maxConcurrentSpin_ = addSpinRow(
        concurrencyForm, transfersPage, tr("Parallel tasks:"), 1, 8, 2,
        QString(), 90, 1, tr("Maximum number of concurrent transfers."));
    globalSpeedDefaultSpin_ = addSpinRow(
        concurrencyForm, transfersPage, tr("Default global limit:"), 0,
        1'000'000, 0, tr(" KB/s"), 120, 1, tr("0 = no global speed limit."));
    localFileDurability_ = new QComboBox(transfersPage);
    localFileDurability_->setObjectName(
        QStringLiteral("settingsLocalFileDurability"));
    setFieldWidth(localFileDurability_);
    addComboItems(
        localFileDurability_,
        {{tr("Maximum (file and folder)"),
          static_cast<int>(openscp::LocalFileDurability::FileAndDirectory)},
         {tr("File only"),
          static_cast<int>(openscp::LocalFileDurability::File)},
         {tr("Fast (operating-system buffers)"),
          static_cast<int>(openscp::LocalFileDurability::Buffered)}});
    localFileDurability_->setItemData(
        0,
        tr("Synchronizes each downloaded file and its parent folder. This "
           "best protects completed downloads against sudden power loss."),
        Qt::ToolTipRole);
    localFileDurability_->setItemData(
        1, tr("Synchronizes each downloaded file but not its parent folder."),
        Qt::ToolTipRole);
    localFileDurability_->setItemData(
        2,
        tr("Relies on operating-system writeback. Faster for many small "
           "files, but recent downloads can be lost after sudden power loss."),
        Qt::ToolTipRole);
    addLabeledRow(concurrencyForm, transfersPage, tr("Download durability:"),
                  localFileDurability_);
    QFormLayout *cleanupForm =
        addSection(transfersPage, tr("Automatic cleanup"));
    queueAutoClearModeDefault_ = new QComboBox(transfersPage);
    setFieldWidth(queueAutoClearModeDefault_);
    addComboItems(queueAutoClearModeDefault_,
                  {{tr("Off"), kQueueAutoClearOff},
                   {tr("Completed"), kQueueAutoClearCompleted},
                   {tr("Failed/Canceled"), kQueueAutoClearFailedCanceled},
                   {tr("All finished"), kQueueAutoClearFinished}});
    addLabeledRow(cleanupForm, transfersPage, tr("Queue auto-clear default:"),
                  queueAutoClearModeDefault_);
    queueAutoClearMinutesDefaultSpin_ =
        addSpinRow(cleanupForm, transfersPage, tr("Queue auto-clear after:"), 1,
                   1440, 15, tr(" min"));
    connect(queueAutoClearModeDefault_, &QComboBox::currentIndexChanged, this,
            [this](int) {
                updateQueueAutoClearDefaultsUi();
                updateApplyFromControls();
            });
}

void SettingsDialog::buildSitesPage(const PageBuildContext &ctx) {
    QWidget *sitesPage =
        createFormPage(ctx, tr("Sites"), QStringLiteral("place-server"));
    QFormLayout *sitesForm = addSection(sitesPage, tr("Connection defaults"));
    defaultProtocol_ = new QComboBox(sitesPage);
    setFieldWidth(defaultProtocol_);
    addComboItems(
        defaultProtocol_,
        {{tr("SFTP"), static_cast<int>(openscp::Protocol::Sftp)},
         {tr("SCP"), static_cast<int>(openscp::Protocol::Scp)},
         {tr("FTP"), static_cast<int>(openscp::Protocol::Ftp)},
         {tr("FTPS"), static_cast<int>(openscp::Protocol::Ftps)},
         {tr("WebDAV"), static_cast<int>(openscp::Protocol::WebDav)}});
    addLabeledRow(sitesForm, sitesPage, tr("Default protocol:"),
                  defaultProtocol_);
    scpModeDefault_ = new QComboBox(sitesPage);
    setFieldWidth(scpModeDefault_);
    addComboItems(scpModeDefault_,
                  {{tr("Automatic (safe SFTP uploads)"),
                    static_cast<int>(openscp::ScpTransferMode::Auto)},
                   {tr("SCP only (uploads are non-atomic)"),
                    static_cast<int>(openscp::ScpTransferMode::ScpOnly)}});
    scpModeDefault_->setItemData(
        0,
        tr("Uploads use a temporary remote file and atomic rename through "
           "SFTP."),
        Qt::ToolTipRole);
    scpModeDefault_->setItemData(
        1,
        tr("Classic SCP writes directly to the final remote path and "
           "replaces a file of the same name without asking. A canceled or "
           "failed upload may leave a partial destination."),
        Qt::ToolTipRole);
    addLabeledRow(sitesForm, sitesPage, tr("Default SCP mode:"),
                  scpModeDefault_);
    addTrackedCheckRows(
        sitesForm, sitesPage,
        {{&deleteSecretsOnRemove_,
          tr("When deleting a site, also remove its stored credentials.")}});
}

void SettingsDialog::buildSecurityPage(const PageBuildContext &ctx) {
    QWidget *securityPage = createFormPage(ctx, tr("Security"),
                                           QStringLiteral("settings-security"));
    QFormLayout *policiesForm =
        addSection(securityPage, tr("Connection policies"));
    defaultKnownHostsPolicy_ = new QComboBox(securityPage);
    setFieldWidth(defaultKnownHostsPolicy_);
    addComboItems(
        defaultKnownHostsPolicy_,
        {{tr("Strict"), static_cast<int>(openscp::KnownHostsPolicy::Strict)},
         {tr("Accept new (TOFU)"),
          static_cast<int>(openscp::KnownHostsPolicy::AcceptNew)},
         {noVerificationPolicyText(
              openscpui::settingskeys::kDefaultNoHostVerificationTtlMinutes),
          static_cast<int>(openscp::KnownHostsPolicy::Off)}});
    addLabeledRow(policiesForm, securityPage, tr("Default known_hosts policy:"),
                  defaultKnownHostsPolicy_);
    defaultIntegrityPolicy_ = new QComboBox(securityPage);
    setFieldWidth(defaultIntegrityPolicy_);
    addComboItems(
        defaultIntegrityPolicy_,
        {{tr("Optional (recommended)"),
          static_cast<int>(openscp::TransferIntegrityPolicy::Optional)},
         {tr("Required (strict)"),
          static_cast<int>(openscp::TransferIntegrityPolicy::Required)},
         {tr("Off (not recommended)"),
          static_cast<int>(openscp::TransferIntegrityPolicy::Off)}});
    addLabeledRow(policiesForm, securityPage, tr("Default integrity policy:"),
                  defaultIntegrityPolicy_);
    noHostVerifyTtlMinSpin_ = addSpinRow(
        policiesForm, securityPage, tr("No-verification TTL:"), 1, 120,
        openscpui::settingskeys::kDefaultNoHostVerificationTtlMinutes,
        tr(" min"), 100, 1,
        tr("Duration of the temporary exception for no host-key verification "
           "policy."));
    const auto showNoVerificationTtl = [this](int minutes) {
        const int index = defaultKnownHostsPolicy_->findData(
            static_cast<int>(openscp::KnownHostsPolicy::Off));
        if (index >= 0) {
            defaultKnownHostsPolicy_->setItemText(
                index, noVerificationPolicyText(minutes));
        }
    };
    connect(noHostVerifyTtlMinSpin_, qOverload<int>(&QSpinBox::valueChanged),
            this, showNoVerificationTtl);
    QFormLayout *ftpsForm = addSection(securityPage, tr("FTPS"));
    addBrowsePathRow(ftpsForm, securityPage, tr("Default FTPS CA bundle:"),
                     tr("Select FTPS CA bundle"), true,
                     ftpsCaCertPathDefaultEdit_,
                     ftpsCaCertPathDefaultBrowseBtn_, tr("System CA bundle"));
    addTrackedCheckRows(
        ftpsForm, securityPage,
        {{&ftpsVerifyPeerDefault_,
          tr("Verify FTPS server certificate by default (recommended).")}});
    QFormLayout *credentialsForm =
        addSection(securityPage, tr("Credentials and terminal"));
    addTrackedCheckRows(
        credentialsForm, securityPage,
        {{&knownHostsHashed_,
          tr("Hash hostnames in known_hosts (recommended).")},
         {&fpHex_, tr("Show fingerprint in HEX (colon) format (visual only).")},
         {&terminalForceInteractiveLogin_,
          tr("Force interactive login when using Open in terminal "
             "(disable key/agent auth).")},
         {&terminalEnableSftpCliFallback_,
          tr("Enable automatic SFTP CLI fallback when using Open in "
             "terminal.")}});
#if !defined(__APPLE__) && !defined(Q_OS_MAC) && !defined(Q_OS_MACOS) &&       \
    !defined(Q_OS_WIN) && !defined(HAVE_LIBSECRET) &&                          \
    !defined(OPENSCP_BUILD_SECURE_ONLY)
    addTrackedCheckRows(
        credentialsForm, securityPage,
        {{&insecureFallback_,
          tr("Allow insecure credentials fallback (not recommended).")}});
#endif
}

void SettingsDialog::buildNetworkPage(const PageBuildContext &ctx) {
    QWidget *networkPage =
        createFormPage(ctx, tr("Network"), QStringLiteral("settings-network"));
    QFormLayout *networkForm = addSection(networkPage, tr("Session health"));
    sessionHealthIntervalSecSpin_ = addSpinRow(
        networkForm, networkPage, tr("Session health check interval:"), 60,
        86400, 600, tr(" s"));
}

void SettingsDialog::buildStagingPage(const PageBuildContext &ctx) {
    QWidget *stagingPage = createFormPage(ctx, tr("Staging and drag-out"),
                                          QStringLiteral("settings-staging"));
    QFormLayout *folderForm = addSection(stagingPage, tr("Folder and cleanup"));
    const QString defaultStagingRoot = openscpui::defaultStagingRootPath();
    addBrowsePathRow(folderForm, stagingPage, tr("Staging folder:"),
                     tr("Select staging folder"), false, stagingRootEdit_,
                     stagingBrowseBtn_, QString(), defaultStagingRoot,
                     tr("Restore default staging folder"),
                     &stagingRestoreDefaultBtn_);
    stagingRootEdit_->setObjectName(QStringLiteral("settingsStagingRoot"));
    stagingBrowseBtn_->setObjectName(
        QStringLiteral("settingsChooseStagingRoot"));
    stagingRestoreDefaultBtn_->setObjectName(
        QStringLiteral("settingsRestoreDefaultStagingRoot"));
    addTrackedCheckRows(
        folderForm, stagingPage,
        {{&autoCleanStaging_,
          tr("Auto-clean staging after successful drag-out (recommended).")}});
    stagingRetentionDaysSpin_ =
        addSpinRow(folderForm, stagingPage, tr("Startup cleanup retention:"), 1,
                   365, 7, tr(" days"), 110);
    QFormLayout *limitsForm = addSection(stagingPage, tr("Safety limits"));
    stagingPrepTimeoutMsSpin_ = addSpinRow(
        limitsForm, stagingPage, tr("Preparation timeout:"), 250, 60000, 2000,
        tr(" ms"), 110, 250, tr("Time before showing the Wait/Cancel dialog."));
    stagingConfirmItemsSpin_ = addSpinRow(
        limitsForm, stagingPage, tr("Confirm from items:"), 50, 100000,
        openscpui::settingskeys::kDefaultStagingConfirmationItems, QString(),
        110, 1,
        tr("Item count threshold to request confirmation for large batches."));
    stagingConfirmMiBSpin_ = addSpinRow(
        limitsForm, stagingPage, tr("Confirm from size:"), 128, 1024 * 1024,
        openscpui::settingskeys::kDefaultStagingConfirmationMiB, tr(" MiB"),
        120, 1,
        tr("Estimated size threshold to request confirmation for large "
           "batches."));
    auto *rowWidget = new QWidget(stagingPage);
    auto *row = new QHBoxLayout(rowWidget);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(6);
    maxDepthSpin_ = new QSpinBox(stagingPage);
    maxDepthSpin_->setAccessibleName(tr("Maximum depth:"));
    maxDepthSpin_->setRange(4, 256);
    maxDepthSpin_->setValue(32);
    setCompactFieldWidth(maxDepthSpin_, kCompactFieldMaxWidth);
    maxDepthSpin_->setToolTip(tr(
        "Limit for recursive folder drag-out to avoid deep trees and loops."));
    auto *hint = new QLabel(tr("Recommended: 32"), stagingPage);
    row->addWidget(maxDepthSpin_);
    row->addWidget(hint);
    row->addStretch(1);
    addLabeledRow(limitsForm, stagingPage, tr("Maximum depth:"), rowWidget,
                  maxDepthSpin_);
}

void SettingsDialog::setupSectionNavigation(const PageBuildContext &ctx) {
    if (!ctx.sectionList || !ctx.pages)
        return;
    connect(ctx.sectionList, &QListWidget::currentRowChanged, ctx.pages,
            &QStackedWidget::setCurrentIndex);
    connect(ctx.pages, &QStackedWidget::currentChanged, this, [this](int) {
        // Wrap the incoming page before it is painted; the deferred pass then
        // confirms the result once the page owns its final geometry.
        refreshWrappedCheckTexts();
        QTimer::singleShot(0, this, [this] { refreshWrappedCheckTexts(); });
    });
    ctx.sectionList->setCurrentRow(0);
}

void SettingsDialog::buildBottomButtons(QVBoxLayout *root) {
    auto *btnRow = new QWidget(this);
    auto *buttonLayout = new QHBoxLayout(btnRow);
    // Their right edge is that of the fields.
    buttonLayout->setContentsMargins(0, 0, 12, 8);
    buttonLayout->addStretch();
    closeBtn_ = new QPushButton(tr("Close"), btnRow);
    applyBtn_ = new QPushButton(tr("Apply"), btnRow);
    closeBtn_->setObjectName(QStringLiteral("settingsCloseButton"));
    applyBtn_->setObjectName(QStringLiteral("settingsApplyButton"));
    buttonLayout->addWidget(closeBtn_);
    buttonLayout->addWidget(applyBtn_);
    root->addWidget(btnRow);

    applyBtn_->setEnabled(false);
    applyBtn_->setAutoDefault(true);
    applyBtn_->setDefault(false);
    closeBtn_->setAutoDefault(false);
    closeBtn_->setDefault(false);
    connect(applyBtn_, &QPushButton::clicked, this, &SettingsDialog::onApply);
    connect(closeBtn_, &QPushButton::clicked, this, &SettingsDialog::reject);
}

void SettingsDialog::loadPersistedSettings() {
    openscpui::AppSettings settings;
    const auto bindings = buildSettingBindings();
    const QVariantMap persistedSnapshot =
        readPersistedSnapshot(settings, bindings);
    applySnapshotToControls(persistedSnapshot, bindings);
    updateQueueAutoClearDefaultsUi();
}

void SettingsDialog::updateQueueAutoClearDefaultsUi() {
    if (!queueAutoClearModeDefault_ || !queueAutoClearMinutesDefaultSpin_)
        return;
    const bool enabled =
        queueAutoClearModeDefault_->currentData().toInt() != kQueueAutoClearOff;
    queueAutoClearMinutesDefaultSpin_->setEnabled(enabled);
}

void SettingsDialog::connectDirtyTracking() {
    auto bindDirtyFlag = [this]<typename Sender, typename Signal>(
                             Sender *sender, Signal signal) {
        if (sender)
            connect(sender, signal, this,
                    &SettingsDialog::updateApplyFromControls);
    };

    for (QComboBox *combo :
         {langCombo_, appIconStyle_, clickMode_, openBehaviorMode_,
          localDeleteMode_, defaultProtocol_, scpModeDefault_,
          defaultKnownHostsPolicy_, defaultIntegrityPolicy_, existingFileMode_,
          localFileDurability_, queueAutoClearModeDefault_}) {
        bindDirtyFlag(combo, qOverload<int>(&QComboBox::currentIndexChanged));
    }
    for (QCheckBox *check :
         {showHidden_, reopenLocalFolders_, showConnOnStart_,
          showConnOnDisconnect_, showQueueOnEnqueue_, skipSystemFiles_,
          keepAwake_, alertWhenFinished_, deleteSecretsOnRemove_,
          ftpsVerifyPeerDefault_, knownHostsHashed_, fpHex_,
          terminalForceInteractiveLogin_, terminalEnableSftpCliFallback_,
          autoCleanStaging_}) {
        bindDirtyFlag(check, &QCheckBox::toggled);
    }
    for (QLineEdit *edit : {defaultDownloadDirEdit_, ftpsCaCertPathDefaultEdit_,
                            stagingRootEdit_}) {
        bindDirtyFlag(edit, &QLineEdit::textChanged);
    }
    for (QSpinBox *spin :
         {noHostVerifyTtlMinSpin_, maxConcurrentSpin_, globalSpeedDefaultSpin_,
          queueAutoClearMinutesDefaultSpin_, sessionHealthIntervalSecSpin_,
          stagingRetentionDaysSpin_, stagingPrepTimeoutMsSpin_,
          stagingConfirmItemsSpin_, stagingConfirmMiBSpin_, maxDepthSpin_}) {
        bindDirtyFlag(spin, qOverload<int>(&QSpinBox::valueChanged));
    }
    for (QKeySequenceEdit *editor :
         {queueShortcutEdit_, historyShortcutEdit_}) {
        if (editor) {
            connect(editor, &QKeySequenceEdit::keySequenceChanged, this,
                    &SettingsDialog::updateApplyFromControls);
        }
    }
}

void SettingsDialog::connectInsecureFallbackGuard() {
    if (!insecureFallback_)
        return;
    connect(insecureFallback_, &QCheckBox::toggled, this, [this](bool enabled) {
        if (enabled) {
            bool prevAutoDefault = false;
            bool prevDefault = false;
            if (applyBtn_) {
                prevAutoDefault = applyBtn_->autoDefault();
                prevDefault = applyBtn_->isDefault();
                applyBtn_->setAutoDefault(false);
                applyBtn_->setDefault(false);
            }
            const auto ret = UiAlerts::warning(
                this, tr("Enable insecure fallback"),
                tr("This stores credentials unencrypted on disk using "
                   "QSettings.\n"
                   "On Linux, it is recommended to install and use "
                   "libsecret/Secret Service for better security.\n\n"
                   "Do you still want to enable insecure fallback?"),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (applyBtn_) {
                applyBtn_->setAutoDefault(prevAutoDefault);
                applyBtn_->setDefault(prevDefault);
            }
            if (ret != QMessageBox::Yes) {
                insecureFallback_->blockSignals(true);
                insecureFallback_->setChecked(false);
                insecureFallback_->blockSignals(false);
            }
        }
        updateApplyFromControls();
    });
}

SettingsDialog::SettingsDialog(QWidget *parent) : QDialog(parent) {
    setWindowTitle(tr("Settings"));
    resize(860, 620);
    setMinimumSize(760, 560);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(10);

    auto *contentRow = new QHBoxLayout();
    contentRow->setContentsMargins(0, 0, 0, 0);
    contentRow->setSpacing(10);
    root->addLayout(contentRow, 1);

    auto *sectionList = new QListWidget(this);
    sectionList->setAccessibleName(windowTitle());
    setupSectionList(sectionList);
    contentRow->addWidget(sectionList);

    auto *pages = new QStackedWidget(this);
    contentRow->addWidget(pages, 1);
    const PageBuildContext ctx{sectionList, pages};

    buildGeneralPage(ctx);
    buildShortcutsPage(ctx);
    buildTransfersPage(ctx);
    buildSitesPage(ctx);
    buildSecurityPage(ctx);
    buildNetworkPage(ctx);
    buildStagingPage(ctx);
    normalizeFormAxes();
    setupSectionNavigation(ctx);
    buildBottomButtons(root);
    loadPersistedSettings();
    connectDirtyTracking();
    connectInsecureFallbackGuard();

    updateApplyFromControls();
    QTimer::singleShot(0, this, [this] { refreshWrappedCheckTexts(); });
}

void SettingsDialog::resizeEvent(QResizeEvent *event) {
    QDialog::resizeEvent(event);
    QTimer::singleShot(0, this, [this] { refreshWrappedCheckTexts(); });
}

void SettingsDialog::showEvent(QShowEvent *event) {
    QDialog::showEvent(event);
    // Layouts are already active when this arrives, so wrapping here spares
    // the first paint the reflow a deferred-only pass would expose.
    refreshWrappedCheckTexts();
}

void SettingsDialog::onApply() {
    openscpui::AppSettings settings;
    const auto bindings = buildSettingBindings();
    const QVariantMap persistedSnapshot =
        readPersistedSnapshot(settings, bindings);
    const QVariantMap currentSnapshot = readCurrentSnapshot(bindings);
    const QString prevLang =
        persistedSnapshot
            .value(QString::fromLatin1(openscpui::settingskeys::kUiLanguage))
            .toString();

    writeSnapshot(settings, persistedSnapshot, currentSnapshot, bindings);
    settings.sync();

    // Only notify if language actually changed
    const QString chosenLang =
        currentSnapshot
            .value(QString::fromLatin1(openscpui::settingskeys::kUiLanguage))
            .toString();
    if (prevLang != chosenLang) {
        UiAlerts::information(
            this, tr("Language"),
            tr("Language changes take effect after restart."));
    }
    if (applyBtn_) {
        applyBtn_->setEnabled(false);
        applyBtn_->setDefault(false);
    }
    emit settingsApplied();
}

void SettingsDialog::updateApplyFromControls() {
    openscpui::AppSettings settings;
    const auto bindings = buildSettingBindings();
    const QVariantMap persistedSnapshot =
        readPersistedSnapshot(settings, bindings);
    const QVariantMap currentSnapshot = readCurrentSnapshot(bindings);

    bool modified = false;
    for (const auto &binding : bindings) {
        if (currentSnapshot.value(binding.bindingKey) !=
            persistedSnapshot.value(binding.bindingKey)) {
            modified = true;
            break;
        }
    }

    if (applyBtn_) {
        applyBtn_->setEnabled(modified);
        applyBtn_->setDefault(modified);
    }
}
