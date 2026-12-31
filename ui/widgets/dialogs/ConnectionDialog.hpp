// Dialog to capture remote connection options (protocol/host/auth/security).
#pragma once
#include "openscp/SessionOptions.hpp"

#include <QDialog>
#include <QString>

class QLineEdit;
class QSpinBox;
class QComboBox;
class QToolButton;
class QCheckBox;
class QFormLayout;
class QLabel;
class QPushButton;
class QScrollArea;
class QDialogButtonBox;
class ConnectionDisclosureHeader;

class ConnectionDialog : public QDialog {
    Q_OBJECT
    public:
    // The dialog caps its height at four fifths of the screen, but never
    // shrinks past this: on a very short screen staying usable matters more
    // than honoring the cap.
    static constexpr int kMinimumUsableHeight = 320;

    explicit ConnectionDialog(QWidget *parent = nullptr);
    openscp::SessionOptions options() const;
    void setOptions(const openscp::SessionOptions &opt);
    // Fills in a server of the history, which only has its address and its
    // account: the rest follows Settings, as for a new connection.
    void setRecentServer(const openscp::SessionOptions &server);
    void setSiteNameVisible(bool visible);
    void setSiteName(const QString &name);
    QString siteName() const;
    void setInitialLocalPath(const QString &path);
    QString initialLocalPath() const;
    void setInitialRemotePath(const QString &path);
    QString initialRemotePath() const;
    void setRememberLastPaths(bool remember);
    bool rememberLastPaths() const;
    void setQuickConnectSaveOptionsVisible(bool visible);
    bool saveSiteRequested() const;
    bool saveCredentialsRequested() const;
    void setAcceptButtonText(const QString &text);
    void accept() override;

    private:
    // Each creates a section of the form, from top to bottom.
    void addSiteRows();
    void addServerRows();
    void addPathRows();
    void addSshKeyRows();
    void addNetworkRows();
    void addSecurityRows();
    // An eye that shows or hides the text of a password field.
    QToolButton *makeRevealButton(QLineEdit *field, const QString &name);
    // Puts the path of the chosen file in the field.
    QPushButton *makeFileChooser(QLineEdit *field, const QString &title,
                                 const QString &folder);
    void applyDefaultSettings();
    // What Settings choose for a new connection, but its protocol.
    void applyServerDefaults();
    void connectFields();
    void selectDirectConnection();
    void updateNetworkRows();
    void updateProtocolUi(openscp::Protocol protocol, bool resetPort = true);
    void updateSectionSummaries();
    void updatePathSectionVisibility();
    void adjustToContent();

    bool quickConnectSaveOptionsVisible_ = false;
    bool siteOptionsVisible_ = false;
    QFormLayout *formLayout_ = nullptr;
    QWidget *formContainer_ = nullptr;
    QScrollArea *scrollArea_ = nullptr;
    QDialogButtonBox *dialogButtons_ = nullptr;
    QComboBox *protocol_ = nullptr;
    QComboBox *scpMode_ = nullptr;
    QLineEdit *siteName_ = nullptr;
    QWidget *siteNameLabel_ = nullptr;
    QLineEdit *initialLocalPath_ = nullptr;
    QWidget *initialLocalPathRow_ = nullptr;
    QLineEdit *initialRemotePath_ = nullptr;
    QCheckBox *rememberLastPaths_ = nullptr;
    QCheckBox *saveSite_ = nullptr;
    QCheckBox *saveCredentials_ = nullptr;
    QLineEdit *host_ = nullptr;
    QSpinBox *port_ = nullptr;
    QLineEdit *user_ = nullptr;
    QLineEdit *pass_ = nullptr;
    QLineEdit *keyPath_ = nullptr; // path to ~/.ssh/id_ed25519 or similar
    QLineEdit *keyPass_ = nullptr; // key passphrase (if any)
    QWidget *keyPathRow_ = nullptr;
    QWidget *keyPassRow_ = nullptr;

    // known_hosts
    QLineEdit *khPath_ = nullptr;
    QComboBox *khPolicy_ = nullptr;
    QComboBox *integrityPolicy_ = nullptr;
    QWidget *khPathRow_ = nullptr;
    QComboBox *ftpsMode_ = nullptr;
    QCheckBox *ftpsVerifyPeer_ = nullptr;
    QLineEdit *ftpsCaPath_ = nullptr;
    QWidget *ftpsCaPathRow_ = nullptr;
    QComboBox *webDavScheme_ = nullptr;
    QLineEdit *webDavBasePath_ = nullptr;
    QCheckBox *webDavVerifyPeer_ = nullptr;
    QLineEdit *webDavCaPath_ = nullptr;
    QWidget *webDavCaPathRow_ = nullptr;

    // proxy
    QComboBox *proxyType_ = nullptr;
    QLineEdit *proxyHost_ = nullptr;
    QSpinBox *proxyPort_ = nullptr;
    QLineEdit *proxyUser_ = nullptr;
    QLineEdit *proxyPass_ = nullptr;
    QWidget *proxyHostPortRow_ = nullptr;
    QWidget *proxyPassRow_ = nullptr;
    QLabel *proxyNote_ = nullptr;
    QCheckBox *jumpEnabled_ = nullptr;
    QLineEdit *jumpHost_ = nullptr;
    QSpinBox *jumpPort_ = nullptr;
    QLineEdit *jumpUser_ = nullptr;
    QLineEdit *jumpKeyPath_ = nullptr;
    QWidget *jumpHostPortRow_ = nullptr;
    QWidget *jumpKeyPathRow_ = nullptr;

    ConnectionDisclosureHeader *pathsSection_ = nullptr;
    ConnectionDisclosureHeader *sshKeySection_ = nullptr;
    ConnectionDisclosureHeader *networkSection_ = nullptr;
    ConnectionDisclosureHeader *securitySection_ = nullptr;
    QPushButton *acceptButton_ = nullptr;

    openscp::ProxyType lastProxyType_ = openscp::ProxyType::None;
    openscp::FtpsMode lastFtpsMode_ = openscp::FtpsMode::Auto;
    openscp::WebDavScheme lastWebDavScheme_ = openscp::WebDavScheme::Https;
};
