// Builds the connection form and exposes getters/setters for SessionOptions.
#include "widgets/dialogs/ConnectionDialog.hpp"

#include "logic/common/AppSettings.hpp"
#include "logic/common/UiAlerts.hpp"
#include "widgets/common/Appearance.hpp"
#include "widgets/common/KeyboardFocusIndicator.hpp"
#include "widgets/common/PaletteIcon.hpp"

#include <QAbstractButton>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QPalette>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStringList>
#include <QStyle>
#include <QStyleOptionToolButton>
#include <QStylePainter>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <QtGlobal>

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <string_view>

// A checkable tool button drawn as its arrow or icon and text alone, whose
// arrow or icon shows its state. macOS frames every tool button outside a
// toolbar, and any style draws a checked one pressed.
class FlatToggleButton final : public QToolButton {
    public:
    using QToolButton::QToolButton;

    protected:
    void paintEvent(QPaintEvent *) override {
        QStylePainter painter(this);
        QStyleOptionToolButton option;
        initStyleOption(&option);
        option.state &= ~QStyle::State_On;
        const int frame =
            style()->pixelMetric(QStyle::PM_DefaultFrameWidth, &option, this);
        option.rect.adjust(frame, frame, -frame, -frame);
        painter.drawControl(QStyle::CE_ToolButtonLabel, option);
    }
};

class ConnectionDisclosureHeader final : public QWidget {
    public:
    ConnectionDisclosureHeader(const QString &title, const QString &objectName,
                               QWidget *parent)
        : QWidget(parent) {
        setObjectName(objectName);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

        auto *headerLayout = new QHBoxLayout(this);
        // Space, not a band, sets a section apart.
        headerLayout->setContentsMargins(0, 8, 0, 0);
        headerLayout->setSpacing(8);

        toggle_ = new FlatToggleButton(this);
        toggle_->setObjectName(objectName + QStringLiteral("Toggle"));
        toggle_->setText(title);
        toggle_->setAccessibleName(title);
        toggle_->setCheckable(true);
        toggle_->setFocusPolicy(Qt::TabFocus);
        toggle_->setAutoRaise(true);
        toggle_->setArrowType(Qt::RightArrow);
        toggle_->setIconSize(QSize(10, 10));
        toggle_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        toggle_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        QFont titleFont = openscpui::textFont();
        titleFont.setBold(true);
        toggle_->setFont(titleFont);
        new openscpui::KeyboardFocusIndicator(toggle_);
        headerLayout->addWidget(toggle_);
        headerLayout->addStretch(1);

        summary_ = new QLabel(this);
        summary_->setObjectName(objectName + QStringLiteral("Summary"));
        summary_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        summary_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        headerLayout->addWidget(summary_);

        connect(toggle_, &QToolButton::toggled, this, [this](bool expanded) {
            toggle_->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
            summary_->setVisible(!expanded && !summary_->toolTip().isEmpty());
        });
    }

    [[nodiscard]] bool isExpanded() const { return toggle_->isChecked(); }

    void setExpanded(bool expanded) { toggle_->setChecked(expanded); }

    void setSummary(const QString &summary) {
        summary_->setText(summary);
        summary_->setToolTip(summary);
        toggle_->setAccessibleDescription(summary);
        summary_->setVisible(!isExpanded() && !summary.isEmpty());
    }

    QToolButton *toggleButton() const { return toggle_; }

    private:
    QToolButton *toggle_ = nullptr;
    QLabel *summary_ = nullptr;
};

namespace {

openscp::SecureString secureUtf8(const QString &value) {
    QByteArray bytes = value.toUtf8();
    openscp::SecureString secure(std::string_view(
        bytes.constData(), static_cast<std::size_t>(bytes.size())));
    bytes.fill('\0');
    return secure;
}

template <typename Enum> Enum selectedValue(const QComboBox *combo) {
    return static_cast<Enum>(combo->currentData().toInt());
}

QLineEdit *makeTextField(const QString &placeholder, QWidget *parent) {
    auto *field = new QLineEdit(parent);
    field->setPlaceholderText(placeholder);
    // Reserve enough room for useful values without letting a disclosed row
    // dictate a different dialog width.
    field->setMinimumWidth(320);
    return field;
}

QSpinBox *makePortField(std::uint16_t port, QWidget *parent) {
    auto *field = new QSpinBox(parent);
    field->setRange(1, 65535);
    field->setValue(port);
    field->setFixedWidth(110);
    return field;
}

// `field` takes the width that the widget beside it leaves.
QWidget *makeFieldRow(QWidget *field, QWidget *beside, QWidget *parent) {
    auto *row = new QWidget(parent);
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    layout->addWidget(field, 1);
    layout->addWidget(beside);
    return row;
}

void setFormRowVisible(QFormLayout *layout, QWidget *field, bool visible) {
    if (!layout || !field)
        return;
    if (QWidget *label = layout->labelForField(field))
        label->setVisible(visible);
    field->setVisible(visible);
}

void setFormRowsVisible(QFormLayout *layout, bool visible,
                        std::initializer_list<QWidget *> fields) {
    for (QWidget *field : fields)
        setFormRowVisible(layout, field, visible);
}

// A label only names the widget it sits next to, so a screen reader had no
// name for a field that shares its row with a button or a port.
void nameFieldsInRows(QFormLayout *layout) {
    for (int row = 0; row < layout->rowCount(); ++row) {
        QLayoutItem *labelItem = layout->itemAt(row, QFormLayout::LabelRole);
        QLayoutItem *fieldItem = layout->itemAt(row, QFormLayout::FieldRole);
        auto *label =
            qobject_cast<QLabel *>(labelItem ? labelItem->widget() : nullptr);
        if (!label || !fieldItem || !fieldItem->widget() ||
            !fieldItem->widget()->layout())
            continue;
        for (QWidget *field : fieldItem->widget()->findChildren<QWidget *>(
                 QString(), Qt::FindDirectChildrenOnly)) {
            if (!qobject_cast<QAbstractButton *>(field))
                field->setAccessibleName(label->text());
        }
    }
}

void stabilizeFormLabelColumn(QFormLayout *layout) {
    if (!layout)
        return;

    QList<QWidget *> labels;
    int widestLabel = 0;
    for (int row = 0; row < layout->rowCount(); ++row) {
        QLayoutItem *item = layout->itemAt(row, QFormLayout::LabelRole);
        QWidget *label = item ? item->widget() : nullptr;
        if (!label)
            continue;
        labels.push_back(label);
        widestLabel = std::max(widestLabel, label->sizeHint().width());
    }
    for (QWidget *label : labels)
        label->setMinimumWidth(widestLabel);
}

} // namespace

ConnectionDialog::ConnectionDialog(QWidget *parent) : QDialog(parent) {
    setWindowTitle(tr("Connect"));
    auto *outerLayout = new QVBoxLayout(this);
    formContainer_ = new QWidget();
    formLayout_ = new QFormLayout(formContainer_);
    formLayout_->setContentsMargins(0, 0, 0, 0);
    formLayout_->setVerticalSpacing(8);
    formLayout_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    scrollArea_ = new QScrollArea(this);
    scrollArea_->setObjectName(QStringLiteral("connectionOptionsScrollArea"));
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    scrollArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scrollArea_->setWidget(formContainer_);
    outerLayout->addWidget(scrollArea_, 1);

    // Tab visits the fields in the order they are created, so these create
    // them from top to bottom.
    addSiteRows();
    addServerRows();
    addPathRows();
    addSshKeyRows();
    addNetworkRows();
    addSecurityRows();
    applyDefaultSettings();
    nameFieldsInRows(formLayout_);
    // Hidden rows otherwise change QFormLayout's shared label column when
    // opened. Reserving the widest translated label keeps every state aligned.
    stabilizeFormLabelColumn(formLayout_);

    setSiteNameVisible(false);
    setQuickConnectSaveOptionsVisible(false);
    connectFields();
    updateProtocolUi(selectedValue<openscp::Protocol>(protocol_));

    dialogButtons_ = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    dialogButtons_->setObjectName(QStringLiteral("connectionDialogButtons"));
    acceptButton_ = dialogButtons_->button(QDialogButtonBox::Ok);
    if (acceptButton_) {
        acceptButton_->setObjectName(QStringLiteral("connectionAcceptButton"));
        // The Site Manager renames it Add site or Save.
        acceptButton_->setText(tr("Connect"));
    }
    outerLayout->addWidget(dialogButtons_);
    connect(dialogButtons_, &QDialogButtonBox::accepted, this,
            &QDialog::accept);
    connect(dialogButtons_, &QDialogButtonBox::rejected, this,
            &QDialog::reject);

    // Initial focus to guide users to provide an explicit target host.
    QTimer::singleShot(0, host_, [this] {
        if (host_)
            host_->setFocus(Qt::OtherFocusReason);
    });
    adjustToContent();
}

void ConnectionDialog::addSiteRows() {
    siteName_ = makeTextField(tr("My server"), this);
    siteName_->setObjectName(QStringLiteral("connectionSiteName"));
    saveSite_ = new QCheckBox(tr("Save to saved sites"), this);
    saveSite_->setChecked(true);
    saveCredentials_ = new QCheckBox(tr("Save passwords/passphrases"), this);

    formLayout_->addRow(tr("Site name:"), siteName_);
    siteNameLabel_ = formLayout_->labelForField(siteName_);
    formLayout_->addRow(QString(), saveSite_);
    formLayout_->addRow(QString(), saveCredentials_);
}

void ConnectionDialog::addServerRows() {
    protocol_ = new QComboBox(this);
    protocol_->setObjectName(QStringLiteral("connectionProtocol"));
    protocol_->addItem(tr("SFTP"), static_cast<int>(openscp::Protocol::Sftp));
    protocol_->addItem(tr("SCP"), static_cast<int>(openscp::Protocol::Scp));
    protocol_->addItem(tr("FTP"), static_cast<int>(openscp::Protocol::Ftp));
    protocol_->addItem(tr("FTPS"), static_cast<int>(openscp::Protocol::Ftps));
    protocol_->addItem(tr("WebDAV"),
                       static_cast<int>(openscp::Protocol::WebDav));

    scpMode_ = new QComboBox(this);
    scpMode_->addItem(tr("Automatic (safe SFTP uploads)"),
                      static_cast<int>(openscp::ScpTransferMode::Auto));
    scpMode_->addItem(tr("SCP only (uploads are non-atomic)"),
                      static_cast<int>(openscp::ScpTransferMode::ScpOnly));
    scpMode_->setItemData(
        0,
        tr("Uploads use a temporary remote file and atomic rename through "
           "SFTP."),
        Qt::ToolTipRole);
    scpMode_->setItemData(
        1,
        tr("Classic SCP writes directly to the final remote path and "
           "replaces a file of the same name without asking. A canceled or "
           "failed upload may leave a partial destination."),
        Qt::ToolTipRole);

    ftpsMode_ = new QComboBox(this);
    ftpsMode_->addItem(tr("Automatic (based on port)"),
                       static_cast<int>(openscp::FtpsMode::Auto));
    ftpsMode_->addItem(tr("Explicit TLS (AUTH TLS)"),
                       static_cast<int>(openscp::FtpsMode::ExplicitTls));
    ftpsMode_->addItem(tr("Implicit TLS"),
                       static_cast<int>(openscp::FtpsMode::ImplicitTls));

    webDavScheme_ = new QComboBox(this);
    webDavScheme_->addItem(tr("HTTPS (recommended)"),
                           static_cast<int>(openscp::WebDavScheme::Https));
    webDavScheme_->addItem(tr("HTTP (insecure)"),
                           static_cast<int>(openscp::WebDavScheme::Http));
    webDavBasePath_ = makeTextField(QStringLiteral("/"), this);
    webDavBasePath_->setText(QStringLiteral("/"));
    webDavBasePath_->setToolTip(
        tr("Remote paths are confined below this WebDAV collection."));

    // No implicit host or user, to avoid accidental connections.
    host_ = makeTextField(QString(), this);
    host_->setObjectName(QStringLiteral("connectionHost"));
    port_ = makePortField(
        openscp::defaultPortForProtocol(openscp::Protocol::Sftp), this);
    port_->setObjectName(QStringLiteral("connectionPort"));
    port_->setToolTip(tr("Server port for the selected protocol"));
    user_ = makeTextField(tr("user"), this);
    user_->setObjectName(QStringLiteral("connectionUser"));
    pass_ = makeTextField(tr("optional"), this);
    pass_->setObjectName(QStringLiteral("connectionPassword"));
    auto *showPassword = makeRevealButton(pass_, tr("Show password"));
    showPassword->setObjectName(QStringLiteral("connectionShowPassword"));

    formLayout_->addRow(tr("Protocol:"), protocol_);
    formLayout_->addRow(tr("SCP mode:"), scpMode_);
    formLayout_->addRow(tr("FTPS mode:"), ftpsMode_);
    formLayout_->addRow(tr("WebDAV scheme:"), webDavScheme_);
    formLayout_->addRow(tr("WebDAV base path:"), webDavBasePath_);
    formLayout_->addRow(tr("Host / Port:"), makeFieldRow(host_, port_, this));
    formLayout_->addRow(tr("User:"), user_);
    formLayout_->addRow(tr("Password:"),
                        makeFieldRow(pass_, showPassword, this));
}

void ConnectionDialog::addPathRows() {
    pathsSection_ = new ConnectionDisclosureHeader(
        tr("Startup folders"), QStringLiteral("connectionPathsSection"), this);
    initialLocalPath_ =
        makeTextField(tr("Home/current directory when empty"), this);
    auto *chooseLocalPath = new QPushButton(tr("Choose…"), this);
    chooseLocalPath->setAutoDefault(false);
    connect(chooseLocalPath, &QPushButton::clicked, this, [this] {
        const QString start = initialLocalPath_->text().trimmed().isEmpty()
                                  ? QDir::homePath()
                                  : initialLocalPath_->text().trimmed();
        const QString selectedPath = QFileDialog::getExistingDirectory(
            this, tr("Select initial local path"), start);
        if (!selectedPath.isEmpty())
            initialLocalPath_->setText(QDir::cleanPath(selectedPath));
    });
    initialLocalPathRow_ =
        makeFieldRow(initialLocalPath_, chooseLocalPath, this);
    initialLocalPathRow_->setObjectName(
        QStringLiteral("connectionInitialLocalPathRow"));
    initialRemotePath_ = makeTextField(QStringLiteral("/"), this);
    initialRemotePath_->setObjectName(
        QStringLiteral("connectionInitialRemotePath"));
    initialRemotePath_->setText(QStringLiteral("/"));
    rememberLastPaths_ =
        new QCheckBox(tr("Remember the last local and remote paths"), this);
    rememberLastPaths_->setObjectName(
        QStringLiteral("connectionRememberLastPaths"));

    formLayout_->addRow(pathsSection_);
    formLayout_->addRow(tr("Initial local path:"), initialLocalPathRow_);
    formLayout_->addRow(tr("Initial remote path:"), initialRemotePath_);
    formLayout_->addRow(QString(), rememberLastPaths_);
}

void ConnectionDialog::addSshKeyRows() {
    sshKeySection_ = new ConnectionDisclosureHeader(
        tr("SSH key"), QStringLiteral("connectionSshKeySection"), this);
    keyPath_ = makeTextField(tr("~/.ssh/id_ed25519"), this);
    keyPathRow_ =
        makeFieldRow(keyPath_,
                     makeFileChooser(keyPath_, tr("Select private key"),
                                     QDir::homePath() + "/.ssh"),
                     this);
    keyPathRow_->setObjectName(QStringLiteral("connectionSshKeyPathRow"));
    keyPass_ = makeTextField(tr("optional"), this);
    keyPassRow_ = makeFieldRow(
        keyPass_, makeRevealButton(keyPass_, tr("Show passphrase")), this);
    keyPassRow_->setObjectName(QStringLiteral("connectionSshKeyPassphraseRow"));

    formLayout_->addRow(sshKeySection_);
    formLayout_->addRow(tr("Private key path:"), keyPathRow_);
    formLayout_->addRow(tr("Key passphrase:"), keyPassRow_);
}

void ConnectionDialog::addNetworkRows() {
    networkSection_ = new ConnectionDisclosureHeader(
        tr("Proxy and jump host"), QStringLiteral("connectionNetworkSection"),
        this);
    proxyType_ = new QComboBox(this);
    proxyType_->setObjectName(QStringLiteral("connectionProxyType"));
    proxyType_->addItem(tr("Direct (no proxy)"),
                        static_cast<int>(openscp::ProxyType::None));
    proxyType_->addItem(tr("SOCKS5"),
                        static_cast<int>(openscp::ProxyType::Socks5));
    proxyType_->addItem(tr("HTTP CONNECT"),
                        static_cast<int>(openscp::ProxyType::HttpConnect));
    proxyHost_ = makeTextField(tr("proxy.example.com"), this);
    proxyPort_ = makePortField(
        openscp::defaultPortForProxyType(openscp::ProxyType::Socks5), this);
    proxyHostPortRow_ = makeFieldRow(proxyHost_, proxyPort_, this);
    proxyHostPortRow_->setObjectName(
        QStringLiteral("connectionProxyHostPortRow"));
    proxyUser_ = makeTextField(tr("optional"), this);
    proxyPass_ = makeTextField(tr("optional"), this);
    proxyPassRow_ = makeFieldRow(
        proxyPass_, makeRevealButton(proxyPass_, tr("Show password")), this);

    jumpEnabled_ = new QCheckBox(tr("Use SSH jump host (bastion)"), this);
    jumpEnabled_->setObjectName(QStringLiteral("connectionJumpEnabled"));
    jumpHost_ = makeTextField(tr("bastion.example.com"), this);
    jumpHost_->setObjectName(QStringLiteral("connectionJumpHost"));
    jumpPort_ = makePortField(22, this);
    jumpHostPortRow_ = makeFieldRow(jumpHost_, jumpPort_, this);
    jumpUser_ = makeTextField(tr("optional"), this);
    jumpKeyPath_ = makeTextField(tr("optional"), this);
    jumpKeyPathRow_ = makeFieldRow(
        jumpKeyPath_,
        makeFileChooser(jumpKeyPath_, tr("Select jump private key"),
                        QDir::homePath() + "/.ssh"),
        this);

    formLayout_->addRow(networkSection_);
    formLayout_->addRow(tr("Proxy:"), proxyType_);
    formLayout_->addRow(tr("Proxy host / port:"), proxyHostPortRow_);
    formLayout_->addRow(tr("Proxy user:"), proxyUser_);
    formLayout_->addRow(tr("Proxy password:"), proxyPassRow_);
    formLayout_->addRow(QString(), jumpEnabled_);
    formLayout_->addRow(tr("Jump host / port:"), jumpHostPortRow_);
    formLayout_->addRow(tr("Jump user:"), jumpUser_);
    formLayout_->addRow(tr("Jump private key:"), jumpKeyPathRow_);
}

void ConnectionDialog::addSecurityRows() {
    securitySection_ = new ConnectionDisclosureHeader(
        tr("Security"), QStringLiteral("connectionSecuritySection"), this);
    khPath_ = makeTextField(tr("~/.ssh/known_hosts"), this);
    khPathRow_ = makeFieldRow(khPath_,
                              makeFileChooser(khPath_, tr("Select known_hosts"),
                                              QDir::homePath() + "/.ssh"),
                              this);
    khPathRow_->setObjectName(QStringLiteral("connectionKnownHostsPathRow"));
    khPolicy_ = new QComboBox(this);
    khPolicy_->addItem(tr("Strict"),
                       static_cast<int>(openscp::KnownHostsPolicy::Strict));
    khPolicy_->addItem(tr("Accept new (TOFU)"),
                       static_cast<int>(openscp::KnownHostsPolicy::AcceptNew));
    khPolicy_->addItem(
        tr("No verification (double confirmation, expires in %1 min)")
            .arg(openscpui::effectiveNoHostVerificationTtlMinutes(
                openscpui::AppSettings())),
        static_cast<int>(openscp::KnownHostsPolicy::Off));

    integrityPolicy_ = new QComboBox(this);
    integrityPolicy_->addItem(
        tr("Optional (recommended)"),
        static_cast<int>(openscp::TransferIntegrityPolicy::Optional));
    integrityPolicy_->addItem(
        tr("Required (strict)"),
        static_cast<int>(openscp::TransferIntegrityPolicy::Required));
    integrityPolicy_->addItem(
        tr("Off (not recommended)"),
        static_cast<int>(openscp::TransferIntegrityPolicy::Off));
    integrityPolicy_->setToolTip(
        tr("Checksum verification for resume and final transfer validation."));

    ftpsVerifyPeer_ =
        new QCheckBox(tr("Verify FTPS server certificate (recommended)"), this);
    ftpsCaPath_ = makeTextField(tr("System CA bundle"), this);
    ftpsCaPathRow_ =
        makeFieldRow(ftpsCaPath_,
                     makeFileChooser(ftpsCaPath_, tr("Select FTPS CA bundle"),
                                     QDir::homePath()),
                     this);
    webDavVerifyPeer_ = new QCheckBox(
        tr("Verify WebDAV server certificate (recommended)"), this);
    webDavCaPath_ = makeTextField(tr("System CA bundle"), this);
    webDavCaPathRow_ = makeFieldRow(
        webDavCaPath_,
        makeFileChooser(webDavCaPath_, tr("Select WebDAV CA bundle"),
                        QDir::homePath()),
        this);

    formLayout_->addRow(securitySection_);
    formLayout_->addRow(tr("Known hosts file:"), khPathRow_);
    formLayout_->addRow(tr("Policy:"), khPolicy_);
    formLayout_->addRow(tr("Integrity:"), integrityPolicy_);
    formLayout_->addRow(QString(), ftpsVerifyPeer_);
    formLayout_->addRow(tr("FTPS CA bundle:"), ftpsCaPathRow_);
    formLayout_->addRow(QString(), webDavVerifyPeer_);
    formLayout_->addRow(tr("WebDAV CA bundle:"), webDavCaPathRow_);
    openscpui::centerRowLabels(*formLayout_);
}

QToolButton *ConnectionDialog::makeRevealButton(QLineEdit *field,
                                                const QString &name) {
    // An eye beside the field shows what it hides. A button rather than an
    // action in the field, so Tab reaches it; its name is for screen readers.
    const auto revealIcon = [](bool shown) {
        return openscpui::paletteIcon(
            shown ? QStringLiteral(":/assets/icons/action-hide-password.svg")
                  : QStringLiteral(":/assets/icons/action-show-password.svg"));
    };
    field->setEchoMode(QLineEdit::Password);
    auto *button = new FlatToggleButton(this);
    button->setCheckable(true);
    button->setAutoRaise(true);
    button->setIcon(revealIcon(false));
    button->setToolTip(name);
    button->setAccessibleName(name);
    new openscpui::KeyboardFocusIndicator(button);
    connect(button, &QToolButton::toggled, this,
            [field, button, revealIcon](bool shown) {
                field->setEchoMode(shown ? QLineEdit::Normal
                                         : QLineEdit::Password);
                button->setIcon(revealIcon(shown));
            });
    return button;
}

QPushButton *ConnectionDialog::makeFileChooser(QLineEdit *field,
                                               const QString &title,
                                               const QString &folder) {
    auto *button = new QPushButton(tr("Choose…"), this);
    button->setAutoDefault(false);
    connect(button, &QPushButton::clicked, this, [this, field, title, folder] {
        const QString selectedPath =
            QFileDialog::getOpenFileName(this, title, folder);
        if (!selectedPath.isEmpty())
            field->setText(selectedPath);
    });
    return button;
}

void ConnectionDialog::applyDefaultSettings() {
    const openscpui::AppSettings settings;
    const auto storedText = [&settings](const char *key) {
        return settings.value(key).toString().trimmed();
    };
    const auto select = [](QComboBox *combo, int value) {
        const int index = combo->findData(value);
        if (index >= 0)
            combo->setCurrentIndex(index);
    };
    // An unknown name reads as SFTP and as the automatic mode.
    const auto protocol = openscp::protocolFromStorageName(
        storedText(openscpui::settingskeys::kDefaultProtocol).toStdString());
    select(protocol_, static_cast<int>(protocol));
    const auto scpMode = openscp::scpTransferModeFromStorageName(
        storedText(openscpui::settingskeys::kDefaultScpTransferMode)
            .toStdString());
    select(scpMode_, static_cast<int>(scpMode));
    // The combos start at the strict policy and at optional integrity, which
    // an unknown value leaves selected.
    select(khPolicy_,
           settings
               .value(openscpui::settingskeys::kDefaultKnownHostsPolicy,
                      static_cast<int>(openscp::KnownHostsPolicy::Strict))
               .toInt());
    select(
        integrityPolicy_,
        settings
            .value(openscpui::settingskeys::kDefaultTransferIntegrityPolicy,
                   static_cast<int>(openscp::TransferIntegrityPolicy::Optional))
            .toInt());
    ftpsVerifyPeer_->setChecked(
        settings.value(openscpui::settingskeys::kFtpsVerifyPeerDefault, true)
            .toBool());
    ftpsCaPath_->setText(
        storedText(openscpui::settingskeys::kFtpsCaCertPathDefault));
    webDavVerifyPeer_->setChecked(true);
}

void ConnectionDialog::connectFields() {
    connect(saveSite_, &QCheckBox::toggled, this, [this](bool checked) {
        saveCredentials_->setEnabled(checked);
        if (!checked)
            saveCredentials_->setChecked(false);
        if (quickConnectSaveOptionsVisible_)
            setSiteNameVisible(checked);
    });

    connect(protocol_, &QComboBox::currentIndexChanged, this, [this](int) {
        QPointer<QWidget> previouslyFocused = focusWidget();
        updateProtocolUi(selectedValue<openscp::Protocol>(protocol_));
        adjustToContent();
        if (previouslyFocused && previouslyFocused != protocol_ &&
            previouslyFocused != host_ &&
            !previouslyFocused->isVisibleTo(this)) {
            host_->setFocus(Qt::OtherFocusReason);
        }
    });
    connect(ftpsMode_, &QComboBox::currentIndexChanged, this, [this](int) {
        const auto selectedMode = openscp::normalizeFtpsMode(
            selectedValue<openscp::FtpsMode>(ftpsMode_));
        if (selectedValue<openscp::Protocol>(protocol_) ==
            openscp::Protocol::Ftps) {
            if (selectedMode == openscp::FtpsMode::ExplicitTls &&
                (lastFtpsMode_ == openscp::FtpsMode::ImplicitTls ||
                 port_->value() == 990)) {
                port_->setValue(21);
            } else if (selectedMode == openscp::FtpsMode::ImplicitTls &&
                       (lastFtpsMode_ == openscp::FtpsMode::ExplicitTls ||
                        port_->value() == 21)) {
                port_->setValue(990);
            }
        }
        lastFtpsMode_ = selectedMode;
    });
    connect(webDavScheme_, &QComboBox::currentIndexChanged, this, [this](int) {
        const auto protocol = selectedValue<openscp::Protocol>(protocol_);
        const auto selectedScheme = openscp::normalizeWebDavScheme(
            selectedValue<openscp::WebDavScheme>(webDavScheme_));
        const int previousDefaultPort =
            openscp::defaultPortForWebDavScheme(lastWebDavScheme_);
        if (protocol == openscp::Protocol::WebDav &&
            port_->value() == previousDefaultPort) {
            port_->setValue(
                openscp::defaultPortForWebDavScheme(selectedScheme));
        }
        lastWebDavScheme_ = selectedScheme;
        updateProtocolUi(protocol, false);
        adjustToContent();
    });

    // A connection takes a proxy or a jump host, not both.
    connect(proxyType_, &QComboBox::currentIndexChanged, this, [this](int) {
        if (selectedValue<openscp::ProxyType>(proxyType_) !=
            openscp::ProxyType::None) {
            const QSignalBlocker blocker(jumpEnabled_);
            jumpEnabled_->setChecked(false);
        }
        updateNetworkRows();
        updateSectionSummaries();
        adjustToContent();
    });
    connect(jumpEnabled_, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked)
            selectDirectConnection();
        updateNetworkRows();
        updateSectionSummaries();
        adjustToContent();
    });

    connect(pathsSection_->toggleButton(), &QToolButton::toggled, this,
            [this](bool) {
                updatePathSectionVisibility();
                adjustToContent();
            });
    for (ConnectionDisclosureHeader *section :
         {sshKeySection_, networkSection_, securitySection_}) {
        connect(section->toggleButton(), &QToolButton::toggled, this,
                [this](bool) {
                    updateProtocolUi(
                        selectedValue<openscp::Protocol>(protocol_), false);
                    adjustToContent();
                });
    }

    for (QLineEdit *field : {initialLocalPath_, initialRemotePath_, keyPath_}) {
        connect(field, &QLineEdit::textChanged, this,
                &ConnectionDialog::updateSectionSummaries);
    }
    for (QCheckBox *check :
         {rememberLastPaths_, ftpsVerifyPeer_, webDavVerifyPeer_}) {
        connect(check, &QCheckBox::toggled, this,
                &ConnectionDialog::updateSectionSummaries);
    }
    for (QComboBox *combo : {khPolicy_, integrityPolicy_}) {
        connect(combo, &QComboBox::currentIndexChanged, this,
                &ConnectionDialog::updateSectionSummaries);
    }
}

void ConnectionDialog::selectDirectConnection() {
    const QSignalBlocker blocker(proxyType_);
    proxyType_->setCurrentIndex(
        proxyType_->findData(static_cast<int>(openscp::ProxyType::None)));
}

void ConnectionDialog::updateNetworkRows() {
    const auto caps = openscp::capabilitiesForProtocol(
        selectedValue<openscp::Protocol>(protocol_));
    const bool expanded = networkSection_->isExpanded();
    networkSection_->setVisible(caps.supports_proxy || caps.supports_jump_host);

    if (!caps.supports_proxy)
        selectDirectConnection();
    const auto proxyType = openscp::normalizeProxyType(
        selectedValue<openscp::ProxyType>(proxyType_));
    const bool useProxy = proxyType != openscp::ProxyType::None;
    setFormRowVisible(formLayout_, proxyType_, caps.supports_proxy && expanded);
    setFormRowsVisible(formLayout_, useProxy && expanded,
                       {proxyHostPortRow_, proxyUser_, proxyPassRow_});
    // The port follows the type until the user writes another one.
    if (!useProxy) {
        proxyPort_->setValue(
            openscp::defaultPortForProxyType(openscp::ProxyType::Socks5));
    } else if (lastProxyType_ == openscp::ProxyType::None ||
               proxyPort_->value() ==
                   openscp::defaultPortForProxyType(lastProxyType_)) {
        proxyPort_->setValue(openscp::defaultPortForProxyType(proxyType));
    }
    lastProxyType_ = proxyType;

    if (!caps.supports_jump_host) {
        const QSignalBlocker blocker(jumpEnabled_);
        jumpEnabled_->setChecked(false);
    }
    setFormRowVisible(formLayout_, jumpEnabled_,
                      caps.supports_jump_host && expanded);
    setFormRowsVisible(formLayout_, jumpEnabled_->isChecked() && expanded,
                       {jumpHostPortRow_, jumpUser_, jumpKeyPathRow_});
}

void ConnectionDialog::updateSectionSummaries() {
    if (pathsSection_) {
        const bool remembersFolders =
            rememberLastPaths_ && rememberLastPaths_->isChecked();
        const bool hasCustomFolders =
            (initialLocalPath_ &&
             !initialLocalPath_->text().trimmed().isEmpty()) ||
            (initialRemotePath_ &&
             !initialRemotePath_->text().trimmed().isEmpty() &&
             initialRemotePath_->text().trimmed() != QLatin1String("/"));
        pathsSection_->setSummary(remembersFolders ? tr("Remember last folders")
                                  : hasCustomFolders ? tr("Custom folders")
                                                     : tr("Default folders"));
    }

    if (sshKeySection_) {
        const QString keyPath =
            keyPath_ ? keyPath_->text().trimmed() : QString();
        sshKeySection_->setSummary(keyPath.isEmpty() ? tr("Not configured")
                                                     : tr("Configured"));
    }

    if (networkSection_) {
        QString networkSummary = tr("Direct connection");
        if (jumpEnabled_ && jumpEnabled_->isChecked())
            networkSummary = tr("SSH jump host");
        else if (proxyType_) {
            const auto proxyType =
                openscp::normalizeProxyType(static_cast<openscp::ProxyType>(
                    proxyType_->currentData().toInt()));
            if (proxyType != openscp::ProxyType::None)
                networkSummary = proxyType_->currentText();
        }
        networkSection_->setSummary(networkSummary);
    }

    if (securitySection_ && protocol_) {
        const auto protocol =
            static_cast<openscp::Protocol>(protocol_->currentData().toInt());
        const auto caps = openscp::capabilitiesForProtocol(protocol);
        QStringList securitySummary;
        if (caps.supports_known_hosts && khPolicy_) {
            const auto knownHostsPolicy = openscp::normalizeKnownHostsPolicy(
                static_cast<openscp::KnownHostsPolicy>(
                    khPolicy_->currentData().toInt()));
            if (knownHostsPolicy == openscp::KnownHostsPolicy::AcceptNew)
                securitySummary.push_back(tr("Accept new hosts"));
            else if (knownHostsPolicy == openscp::KnownHostsPolicy::Off)
                securitySummary.push_back(tr("No host verification"));
        }
        if (protocol == openscp::Protocol::Ftps && ftpsVerifyPeer_ &&
            !ftpsVerifyPeer_->isChecked())
            securitySummary.push_back(tr("Certificate verification off"));
        if (protocol == openscp::Protocol::WebDav && webDavVerifyPeer_ &&
            webDavScheme_) {
            const auto scheme = openscp::normalizeWebDavScheme(
                static_cast<openscp::WebDavScheme>(
                    webDavScheme_->currentData().toInt()));
            if (scheme == openscp::WebDavScheme::Https &&
                !webDavVerifyPeer_->isChecked())
                securitySummary.push_back(tr("Certificate verification off"));
        }
        if (caps.can_checksum && integrityPolicy_) {
            const auto integrityPolicy =
                openscp::normalizeTransferIntegrityPolicy(
                    static_cast<openscp::TransferIntegrityPolicy>(
                        integrityPolicy_->currentData().toInt()));
            if (integrityPolicy == openscp::TransferIntegrityPolicy::Required) {
                securitySummary.push_back(tr("Integrity required"));
            } else if (integrityPolicy ==
                       openscp::TransferIntegrityPolicy::Off) {
                securitySummary.push_back(tr("Integrity off"));
            }
        }
        if (securitySummary.isEmpty())
            securitySummary.push_back(tr("Default security"));
        securitySection_->setSummary(
            securitySummary.join(QStringLiteral(", ")));
    }
}

void ConnectionDialog::updatePathSectionVisibility() {
    const bool showRows =
        siteOptionsVisible_ && pathsSection_ && pathsSection_->isExpanded();
    if (pathsSection_)
        pathsSection_->setVisible(siteOptionsVisible_);
    setFormRowsVisible(
        formLayout_, showRows,
        {initialLocalPathRow_, initialRemotePath_, rememberLastPaths_});
    updateSectionSummaries();
}

void ConnectionDialog::adjustToContent() {
    if (!formLayout_ || !formContainer_ || !scrollArea_ || !dialogButtons_ ||
        !layout()) {
        return;
    }

    const bool restoreUpdates = updatesEnabled();
    if (restoreUpdates)
        setUpdatesEnabled(false);

    const int preservedWidth = width();
    formLayout_->invalidate();
    formLayout_->activate();
    const QSize formMinimumSize = formLayout_->minimumSize();
    const int contentHeight = formLayout_->sizeHint().height();
    formContainer_->setMinimumSize(formMinimumSize.width(), contentHeight);

    const QMargins margins = layout()->contentsMargins();
    const int verticalScrollBarWidth =
        style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, scrollArea_);
    const int minimumDialogWidth =
        formMinimumSize.width() + margins.left() + margins.right() +
        (2 * scrollArea_->frameWidth()) + verticalScrollBarWidth;
    setMinimumWidth(std::max(minimumWidth(), minimumDialogWidth));

    QScreen *targetScreen = screen();
    if (!targetScreen)
        targetScreen = QGuiApplication::primaryScreen();
    const int maximumFrameHeight =
        targetScreen ? targetScreen->availableGeometry().height() * 4 / 5 : 720;
    const int frameDecorationHeight =
        std::max(0, frameGeometry().height() - height());
    const int maximumDialogHeight = std::max(
        kMinimumUsableHeight, maximumFrameHeight - frameDecorationHeight);
    const int fixedChromeHeight = margins.top() + margins.bottom() +
                                  std::max(0, layout()->spacing()) +
                                  dialogButtons_->sizeHint().height();
    constexpr int kMinimumScrollHeight = 200;
    scrollArea_->setFixedHeight(std::min(
        contentHeight, std::max(kMinimumScrollHeight,
                                maximumDialogHeight - fixedChromeHeight)));

    layout()->invalidate();
    layout()->activate();
    resize(std::max(preservedWidth, minimumWidth()),
           std::min(maximumDialogHeight, sizeHint().height()));

    // The frame decoration above is an estimate: the window manager reports
    // its final size only after the resize, and on macOS it grows by a few
    // pixels, which leaves the dialog just over the cap. Measure the real
    // frame and take the overflow out of the scroll area, the part meant to
    // absorb it.
    const int frameOverflow = frameGeometry().height() - maximumFrameHeight;
    if (frameOverflow > 0 && scrollArea_->height() > kMinimumScrollHeight) {
        scrollArea_->setFixedHeight(std::max(
            kMinimumScrollHeight, scrollArea_->height() - frameOverflow));
        layout()->invalidate();
        layout()->activate();
        resize(width(), sizeHint().height());
    }

    if (restoreUpdates) {
        setUpdatesEnabled(true);
        update();
    }
}

void ConnectionDialog::setSiteNameVisible(bool visible) {
    siteOptionsVisible_ = visible;
    if (siteName_)
        siteName_->setVisible(visible);
    if (siteNameLabel_)
        siteNameLabel_->setVisible(visible);
    updatePathSectionVisibility();
    adjustToContent();
}

void ConnectionDialog::setSiteName(const QString &name) {
    if (siteName_)
        siteName_->setText(name);
}

QString ConnectionDialog::siteName() const {
    return siteName_ ? siteName_->text() : QString();
}

void ConnectionDialog::setInitialLocalPath(const QString &path) {
    if (initialLocalPath_) {
        initialLocalPath_->setText(path);
        if (!path.trimmed().isEmpty() && pathsSection_)
            pathsSection_->setExpanded(true);
    }
}

QString ConnectionDialog::initialLocalPath() const {
    return initialLocalPath_ ? initialLocalPath_->text().trimmed() : QString();
}

void ConnectionDialog::setInitialRemotePath(const QString &path) {
    if (!initialRemotePath_)
        return;
    QString normalized = path.trimmed();
    if (normalized.isEmpty())
        normalized = QStringLiteral("/");
    if (!normalized.startsWith('/'))
        normalized.prepend('/');
    initialRemotePath_->setText(normalized);
    if (normalized != QLatin1String("/") && pathsSection_)
        pathsSection_->setExpanded(true);
}

QString ConnectionDialog::initialRemotePath() const {
    QString path =
        initialRemotePath_ ? initialRemotePath_->text().trimmed() : QString();
    if (path.isEmpty())
        path = QStringLiteral("/");
    if (!path.startsWith('/'))
        path.prepend('/');
    return path;
}

void ConnectionDialog::setRememberLastPaths(bool remember) {
    if (rememberLastPaths_) {
        rememberLastPaths_->setChecked(remember);
        if (remember && pathsSection_)
            pathsSection_->setExpanded(true);
    }
}

bool ConnectionDialog::rememberLastPaths() const {
    return rememberLastPaths_ && rememberLastPaths_->isChecked();
}

void ConnectionDialog::setQuickConnectSaveOptionsVisible(bool visible) {
    quickConnectSaveOptionsVisible_ = visible;
    if (saveSite_)
        saveSite_->setVisible(visible);
    if (saveCredentials_) {
        saveCredentials_->setVisible(visible);
        saveCredentials_->setEnabled(saveSite_ && saveSite_->isChecked());
    }
    if (visible) {
        setSiteNameVisible(saveSite_ && saveSite_->isChecked());
    }
}

bool ConnectionDialog::saveSiteRequested() const {
    return quickConnectSaveOptionsVisible_ && saveSite_ &&
           saveSite_->isChecked();
}

bool ConnectionDialog::saveCredentialsRequested() const {
    return quickConnectSaveOptionsVisible_ && saveCredentials_ &&
           saveCredentials_->isChecked();
}

void ConnectionDialog::setAcceptButtonText(const QString &text) {
    if (acceptButton_ && !text.trimmed().isEmpty())
        acceptButton_->setText(text);
}

void ConnectionDialog::accept() {
    // options() leaves out a jump host without a name, and the connection
    // would go straight to the server.
    if (jumpEnabled_->isChecked() && jumpHost_->text().trimmed().isEmpty()) {
        UiAlerts::warning(this, tr("Jump host required"),
                          tr("Enter the SSH jump host, or turn it off to "
                             "connect without it."));
        networkSection_->setExpanded(true);
        jumpHost_->setFocus(Qt::OtherFocusReason);
        scrollArea_->ensureWidgetVisible(jumpHost_);
        return;
    }
    QDialog::accept();
}

openscp::SessionOptions ConnectionDialog::options() const {
    openscp::SessionOptions sessionOptions;
    if (protocol_) {
        sessionOptions.protocol =
            static_cast<openscp::Protocol>(protocol_->currentData().toInt());
    }
    if (scpMode_) {
        sessionOptions.scp_transfer_mode =
            static_cast<openscp::ScpTransferMode>(
                scpMode_->currentData().toInt());
    }
    if (ftpsMode_) {
        sessionOptions.ftps_mode = openscp::normalizeFtpsMode(
            static_cast<openscp::FtpsMode>(ftpsMode_->currentData().toInt()));
    }
    if (sessionOptions.protocol != openscp::Protocol::Scp)
        sessionOptions.scp_transfer_mode = openscp::ScpTransferMode::Auto;
    if (webDavScheme_) {
        sessionOptions.webdav_scheme =
            openscp::normalizeWebDavScheme(static_cast<openscp::WebDavScheme>(
                webDavScheme_->currentData().toInt()));
    }
    if (webDavBasePath_) {
        sessionOptions.webdav_base_path = openscp::webDavBasePathFromText(
            webDavBasePath_->text().trimmed().toStdString());
    }
    sessionOptions.host = host_->text().toStdString();
    sessionOptions.port = static_cast<std::uint16_t>(port_->value());
    sessionOptions.username = user_->text().toStdString();

    // Password (if provided)
    if (!pass_->text().isEmpty())
        sessionOptions.password = secureUtf8(pass_->text());

    // Private key path (if provided)
    if (!keyPath_->text().isEmpty())
        sessionOptions.private_key_path = keyPath_->text().toStdString();

    // Key passphrase (if provided)
    if (!keyPass_->text().isEmpty())
        sessionOptions.private_key_passphrase = secureUtf8(keyPass_->text());

    // known_hosts
    if (!khPath_->text().isEmpty())
        sessionOptions.known_hosts_path = khPath_->text().toStdString();
    sessionOptions.known_hosts_policy =
        openscp::knownHostsPolicyFromStorageValue(
            khPolicy_->currentData().toInt());
    if (integrityPolicy_) {
        sessionOptions.transfer_integrity_policy =
            openscp::transferIntegrityPolicyFromStorageValue(
                integrityPolicy_->currentData().toInt());
    }
    if (ftpsVerifyPeer_) {
        sessionOptions.ftps_verify_peer = ftpsVerifyPeer_->isChecked();
    }
    if (ftpsCaPath_ && !ftpsCaPath_->text().trimmed().isEmpty()) {
        sessionOptions.ftps_ca_cert_path =
            ftpsCaPath_->text().trimmed().toStdString();
    }
    if (webDavVerifyPeer_) {
        sessionOptions.webdav_verify_peer = webDavVerifyPeer_->isChecked();
    }
    if (webDavCaPath_ && !webDavCaPath_->text().trimmed().isEmpty()) {
        sessionOptions.webdav_ca_cert_path =
            webDavCaPath_->text().trimmed().toStdString();
    }
    if (proxyType_) {
        sessionOptions.proxy_type = openscp::normalizeProxyType(
            static_cast<openscp::ProxyType>(proxyType_->currentData().toInt()));
    }
    const auto caps = openscp::capabilitiesForProtocol(sessionOptions.protocol);
    const bool jumpSupported = caps.supports_jump_host;
    const bool useJump = jumpEnabled_ && jumpSupported &&
                         jumpEnabled_->isChecked() &&
                         !jumpHost_->text().trimmed().isEmpty();
    const bool useProxy =
        caps.supports_proxy &&
        (sessionOptions.proxy_type != openscp::ProxyType::None) && !useJump;
    if (useProxy) {
        sessionOptions.proxy_host = proxyHost_->text().trimmed().toStdString();
        sessionOptions.proxy_port =
            static_cast<std::uint16_t>(proxyPort_->value());
        if (!proxyUser_->text().isEmpty())
            sessionOptions.proxy_username = proxyUser_->text().toStdString();
        if (!proxyPass_->text().isEmpty())
            sessionOptions.proxy_password = secureUtf8(proxyPass_->text());
    }
    if (useJump) {
        sessionOptions.proxy_type = openscp::ProxyType::None;
        sessionOptions.jump_host = jumpHost_->text().trimmed().toStdString();
        sessionOptions.jump_port =
            static_cast<std::uint16_t>(jumpPort_->value());
        if (!jumpUser_->text().isEmpty())
            sessionOptions.jump_username = jumpUser_->text().toStdString();
        if (!jumpKeyPath_->text().isEmpty())
            sessionOptions.jump_private_key_path =
                jumpKeyPath_->text().toStdString();
    } else {
        sessionOptions.jump_host.reset();
        sessionOptions.jump_username.reset();
        sessionOptions.jump_private_key_path.reset();
    }
    if (!caps.supports_proxy) {
        sessionOptions.proxy_type = openscp::ProxyType::None;
        sessionOptions.proxy_host.clear();
        sessionOptions.proxy_port = 0;
        sessionOptions.proxy_username.reset();
        sessionOptions.proxy_password.reset();
    }
    if (sessionOptions.protocol != openscp::Protocol::Ftps) {
        sessionOptions.ftps_mode = openscp::FtpsMode::Auto;
        sessionOptions.ftps_verify_peer = true;
        sessionOptions.ftps_ca_cert_path.reset();
    }
    if (sessionOptions.protocol != openscp::Protocol::WebDav) {
        sessionOptions.webdav_scheme = openscp::WebDavScheme::Https;
        sessionOptions.webdav_base_path = "/";
        sessionOptions.webdav_verify_peer = true;
        sessionOptions.webdav_ca_cert_path.reset();
    } else if (sessionOptions.webdav_scheme == openscp::WebDavScheme::Http) {
        sessionOptions.webdav_verify_peer = false;
        sessionOptions.webdav_ca_cert_path.reset();
    }

    return sessionOptions;
}

void ConnectionDialog::setOptions(const openscp::SessionOptions &options) {
    openscp::Protocol effectiveProtocol = options.protocol;
    if (protocol_) {
        int pidx = protocol_->findData(static_cast<int>(options.protocol));
        if (pidx >= 0) {
            QSignalBlocker block(protocol_);
            protocol_->setCurrentIndex(pidx);
        } else {
            effectiveProtocol = openscp::Protocol::Sftp;
        }
        updateProtocolUi(effectiveProtocol);
    }
    if (scpMode_) {
        const int modeIdx =
            scpMode_->findData(static_cast<int>(options.scp_transfer_mode));
        if (modeIdx >= 0)
            scpMode_->setCurrentIndex(modeIdx);
    }
    if (!options.host.empty())
        host_->setText(QString::fromStdString(options.host));
    if (options.port)
        port_->setValue(static_cast<int>(options.port));
    if (!options.username.empty())
        user_->setText(QString::fromStdString(options.username));
    if (options.password && !options.password->empty())
        pass_->setText(QString::fromUtf8(
            options.password->data(),
            static_cast<qsizetype>(options.password->size())));
    if (options.private_key_path && !options.private_key_path->empty())
        keyPath_->setText(QString::fromStdString(*options.private_key_path));
    if (options.private_key_passphrase &&
        !options.private_key_passphrase->empty())
        keyPass_->setText(QString::fromUtf8(
            options.private_key_passphrase->data(),
            static_cast<qsizetype>(options.private_key_passphrase->size())));
    if (options.known_hosts_path && !options.known_hosts_path->empty())
        khPath_->setText(QString::fromStdString(*options.known_hosts_path));
    // Policy
    int idx = khPolicy_->findData(static_cast<int>(options.known_hosts_policy));
    if (idx >= 0)
        khPolicy_->setCurrentIndex(idx);
    if (integrityPolicy_) {
        int integrityPolicyIndex = integrityPolicy_->findData(
            static_cast<int>(options.transfer_integrity_policy));
        if (integrityPolicyIndex >= 0)
            integrityPolicy_->setCurrentIndex(integrityPolicyIndex);
    }
    if (ftpsMode_) {
        const auto mode = openscp::normalizeFtpsMode(options.ftps_mode);
        const int ftpsModeIndex = ftpsMode_->findData(static_cast<int>(mode));
        if (ftpsModeIndex >= 0)
            ftpsMode_->setCurrentIndex(ftpsModeIndex);
        lastFtpsMode_ = mode;
    }
    if (ftpsVerifyPeer_)
        ftpsVerifyPeer_->setChecked(options.ftps_verify_peer);
    if (ftpsCaPath_) {
        if (options.ftps_ca_cert_path && !options.ftps_ca_cert_path->empty()) {
            ftpsCaPath_->setText(
                QString::fromStdString(*options.ftps_ca_cert_path));
        } else {
            ftpsCaPath_->clear();
        }
    }
    if (webDavScheme_) {
        const int webDavSchemeIndex = webDavScheme_->findData(static_cast<int>(
            openscp::normalizeWebDavScheme(options.webdav_scheme)));
        if (webDavSchemeIndex >= 0)
            webDavScheme_->setCurrentIndex(webDavSchemeIndex);
        lastWebDavScheme_ =
            openscp::normalizeWebDavScheme(options.webdav_scheme);
    }
    if (webDavBasePath_) {
        webDavBasePath_->setText(
            QString::fromStdString(openscp::webDavBasePathToText(
                openscp::normalizeWebDavBasePath(options.webdav_base_path))));
    }
    if (webDavVerifyPeer_)
        webDavVerifyPeer_->setChecked(options.webdav_verify_peer);
    if (webDavCaPath_) {
        if (options.webdav_ca_cert_path &&
            !options.webdav_ca_cert_path->empty()) {
            webDavCaPath_->setText(
                QString::fromStdString(*options.webdav_ca_cert_path));
        } else {
            webDavCaPath_->clear();
        }
    }

    const auto caps = openscp::capabilitiesForProtocol(effectiveProtocol);
    const bool jumpSupportedInUi = caps.supports_jump_host;
    const bool hasJump = jumpSupportedInUi && options.jump_host.has_value() &&
                         !options.jump_host->empty();
    const bool proxySupportedInUi = caps.supports_proxy;
    const auto requestedProxyType =
        openscp::normalizeProxyType(options.proxy_type);
    const openscp::ProxyType effectiveProxyType =
        (!proxySupportedInUi || hasJump) ? openscp::ProxyType::None
                                         : requestedProxyType;
    if (proxyType_) {
        int proxyTypeIndex =
            proxyType_->findData(static_cast<int>(effectiveProxyType));
        if (proxyTypeIndex >= 0)
            proxyType_->setCurrentIndex(proxyTypeIndex);
    }
    if (effectiveProxyType != openscp::ProxyType::None &&
        !options.proxy_host.empty())
        proxyHost_->setText(QString::fromStdString(options.proxy_host));
    if (effectiveProxyType != openscp::ProxyType::None) {
        const std::uint16_t effectiveProxyPort =
            (options.proxy_port != 0)
                ? options.proxy_port
                : openscp::defaultPortForProxyType(effectiveProxyType);
        if (effectiveProxyPort != 0)
            proxyPort_->setValue(static_cast<int>(effectiveProxyPort));
    }
    if (effectiveProxyType != openscp::ProxyType::None &&
        options.proxy_username && !options.proxy_username->empty())
        proxyUser_->setText(QString::fromStdString(*options.proxy_username));
    if (effectiveProxyType != openscp::ProxyType::None &&
        options.proxy_password && !options.proxy_password->empty())
        proxyPass_->setText(QString::fromUtf8(
            options.proxy_password->data(),
            static_cast<qsizetype>(options.proxy_password->size())));
    if (jumpEnabled_)
        jumpEnabled_->setChecked(hasJump);
    if (hasJump)
        jumpHost_->setText(QString::fromStdString(*options.jump_host));
    if (options.jump_port != 0)
        jumpPort_->setValue(static_cast<int>(options.jump_port));
    if (options.jump_username && !options.jump_username->empty())
        jumpUser_->setText(QString::fromStdString(*options.jump_username));
    if (options.jump_private_key_path &&
        !options.jump_private_key_path->empty())
        jumpKeyPath_->setText(
            QString::fromStdString(*options.jump_private_key_path));

    const bool sshAuthSupported =
        effectiveProtocol == openscp::Protocol::Sftp ||
        effectiveProtocol == openscp::Protocol::Scp;
    const bool hasSshKey =
        (options.private_key_path && !options.private_key_path->empty()) ||
        (options.private_key_passphrase &&
         !options.private_key_passphrase->empty());
    if (sshKeySection_)
        sshKeySection_->setExpanded(sshAuthSupported && hasSshKey);

    if (networkSection_)
        networkSection_->setExpanded(hasJump || effectiveProxyType !=
                                                    openscp::ProxyType::None);

    const bool hasCustomSecurity =
        (options.known_hosts_path && !options.known_hosts_path->empty()) ||
        options.known_hosts_policy != openscp::KnownHostsPolicy::Strict ||
        options.transfer_integrity_policy !=
            openscp::TransferIntegrityPolicy::Optional ||
        (effectiveProtocol == openscp::Protocol::Ftps &&
         (!options.ftps_verify_peer ||
          (options.ftps_ca_cert_path &&
           !options.ftps_ca_cert_path->empty()))) ||
        (effectiveProtocol == openscp::Protocol::WebDav &&
         (!options.webdav_verify_peer ||
          (options.webdav_ca_cert_path &&
           !options.webdav_ca_cert_path->empty())));
    if (securitySection_)
        securitySection_->setExpanded(hasCustomSecurity);

    updateProtocolUi(effectiveProtocol, false);
    updateSectionSummaries();
    adjustToContent();
}

void ConnectionDialog::updateProtocolUi(openscp::Protocol protocol,
                                        bool resetPort) {
    if (!host_ || !port_)
        return;
    const bool isWebDavProtocol = (protocol == openscp::Protocol::WebDav);
    const bool isFtpsProtocol = (protocol == openscp::Protocol::Ftps);
    const bool securityExpanded =
        securitySection_ && securitySection_->isExpanded();
    const auto selectedWebDavScheme =
        webDavScheme_
            ? openscp::normalizeWebDavScheme(static_cast<openscp::WebDavScheme>(
                  webDavScheme_->currentData().toInt()))
            : openscp::WebDavScheme::Https;
    if (formLayout_ && scpMode_) {
        const bool isScpProtocol = (protocol == openscp::Protocol::Scp);
        setFormRowVisible(formLayout_, scpMode_, isScpProtocol);
    }
    if (formLayout_) {
        if (ftpsMode_) {
            setFormRowVisible(formLayout_, ftpsMode_, isFtpsProtocol);
        }
        if (ftpsVerifyPeer_) {
            setFormRowVisible(formLayout_, ftpsVerifyPeer_,
                              isFtpsProtocol && securityExpanded);
        }
        if (ftpsCaPathRow_) {
            setFormRowVisible(formLayout_, ftpsCaPathRow_,
                              isFtpsProtocol && securityExpanded);
        }
        if (webDavScheme_) {
            setFormRowVisible(formLayout_, webDavScheme_, isWebDavProtocol);
        }
        if (webDavBasePath_) {
            setFormRowVisible(formLayout_, webDavBasePath_, isWebDavProtocol);
        }
        const bool showWebDavTlsRows =
            isWebDavProtocol && securityExpanded &&
            (selectedWebDavScheme == openscp::WebDavScheme::Https);
        if (webDavVerifyPeer_) {
            setFormRowVisible(formLayout_, webDavVerifyPeer_,
                              showWebDavTlsRows);
        }
        if (webDavCaPathRow_) {
            setFormRowVisible(formLayout_, webDavCaPathRow_, showWebDavTlsRows);
        }
    }
    const openscp::ProtocolCapabilities caps =
        openscp::capabilitiesForProtocol(protocol);
    switch (protocol) {
    case openscp::Protocol::Sftp:
        host_->setPlaceholderText(tr("sftp.example.com"));
        break;
    case openscp::Protocol::Scp:
        host_->setPlaceholderText(tr("scp.example.com"));
        break;
    case openscp::Protocol::Ftp:
        host_->setPlaceholderText(tr("ftp.example.com"));
        break;
    case openscp::Protocol::Ftps:
        host_->setPlaceholderText(tr("ftps.example.com"));
        break;
    case openscp::Protocol::WebDav:
        host_->setPlaceholderText(tr("webdav.example.com"));
        break;
    }
    if (resetPort) {
        std::uint16_t protocolDefaultPort =
            openscp::defaultPortForProtocol(protocol);
        if (protocol == openscp::Protocol::Ftps && ftpsMode_) {
            const auto mode =
                openscp::normalizeFtpsMode(static_cast<openscp::FtpsMode>(
                    ftpsMode_->currentData().toInt()));
            if (mode == openscp::FtpsMode::ExplicitTls)
                protocolDefaultPort = 21;
            else if (mode == openscp::FtpsMode::ImplicitTls)
                protocolDefaultPort = 990;
        }
        if (isWebDavProtocol) {
            protocolDefaultPort =
                openscp::defaultPortForWebDavScheme(selectedWebDavScheme);
        }
        port_->setValue(static_cast<int>(protocolDefaultPort));
    }

    const bool sshAuthSupported = (protocol == openscp::Protocol::Sftp ||
                                   protocol == openscp::Protocol::Scp);
    const bool sshKeyExpanded = sshKeySection_ && sshKeySection_->isExpanded();
    if (sshKeySection_)
        sshKeySection_->setVisible(sshAuthSupported);
    setFormRowsVisible(formLayout_, sshAuthSupported && sshKeyExpanded,
                       {keyPathRow_, keyPassRow_});

    const bool securityAvailable = caps.supports_known_hosts ||
                                   caps.can_checksum || isFtpsProtocol ||
                                   isWebDavProtocol;
    if (securitySection_)
        securitySection_->setVisible(securityAvailable);
    setFormRowsVisible(formLayout_,
                       caps.supports_known_hosts && securityExpanded,
                       {khPathRow_, khPolicy_});
    setFormRowVisible(formLayout_, integrityPolicy_,
                      caps.can_checksum && securityExpanded);

    updateNetworkRows();
    updateSectionSummaries();
}
