#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/common/AppSettings.hpp"
#include "widgets/dialogs/ConnectionDialog.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPalette>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <iostream>
#include <optional>
#include <string>

namespace {

using openscp::testsupport::flushUiEvents;

QToolButton *sectionToggle(ConnectionDialog &dialog, const char *name) {
    return dialog.findChild<QToolButton *>(QString::fromLatin1(name));
}

void clearSettings() {
    QSettings().clear();
}

OPENSCP_TEST(testSavedSiteFormStartsCompact, test) {
    clearSettings();
    ConnectionDialog dialog;
    dialog.setSiteNameVisible(true);
    dialog.ensurePolished();
    dialog.show();
    flushUiEvents();

    auto *pathsToggle = sectionToggle(dialog, "connectionPathsSectionToggle");
    auto *sshToggle = sectionToggle(dialog, "connectionSshKeySectionToggle");
    auto *networkToggle =
        sectionToggle(dialog, "connectionNetworkSectionToggle");
    auto *securityToggle =
        sectionToggle(dialog, "connectionSecuritySectionToggle");
    auto *host = dialog.findChild<QWidget *>(QStringLiteral("connectionHost"));
    auto *pathRow = dialog.findChild<QWidget *>(
        QStringLiteral("connectionInitialLocalPathRow"));
    auto *keyRow =
        dialog.findChild<QWidget *>(QStringLiteral("connectionSshKeyPathRow"));
    auto *proxyType =
        dialog.findChild<QComboBox *>(QStringLiteral("connectionProxyType"));
    auto *knownHostsRow = dialog.findChild<QWidget *>(
        QStringLiteral("connectionKnownHostsPathRow"));
    auto *pathsSection =
        dialog.findChild<QWidget *>(QStringLiteral("connectionPathsSection"));
    auto *pathsSummary = dialog.findChild<QLabel *>(
        QStringLiteral("connectionPathsSectionSummary"));
    auto *securitySummary = dialog.findChild<QLabel *>(
        QStringLiteral("connectionSecuritySectionSummary"));
    auto *scrollArea = dialog.findChild<QScrollArea *>(
        QStringLiteral("connectionOptionsScrollArea"));
    auto *dialogButtons = dialog.findChild<QDialogButtonBox *>(
        QStringLiteral("connectionDialogButtons"));

    test.check(pathsToggle && sshToggle && networkToggle && securityToggle &&
                   host && pathRow && keyRow && proxyType && knownHostsRow &&
                   pathsSection && pathsSummary && scrollArea && dialogButtons,
               "the compact connection form should expose every section");
    if (!pathsToggle || !sshToggle || !networkToggle || !securityToggle ||
        !host || !pathRow || !keyRow || !proxyType || !knownHostsRow ||
        !pathsSection || !pathsSummary || !scrollArea || !dialogButtons) {
        return;
    }

    test.check(!host->isHidden(),
               "essential connection fields should remain visible");
    test.check(!pathsToggle->isChecked() && !sshToggle->isChecked() &&
                   !networkToggle->isChecked() && !securityToggle->isChecked(),
               "optional sections should start collapsed");
    test.check(pathRow->isHidden() && keyRow->isHidden() &&
                   proxyType->isHidden() && knownHostsRow->isHidden(),
               "collapsed sections should hide their detailed fields");
    test.check(securitySummary &&
                   securitySummary->text() == securitySummary->toolTip(),
               "default section summaries should fit without truncation");

    const QSize compactSize = dialog.size();
    const int compactFrameHeight = dialog.frameGeometry().height();
    const int compactContentHeight = scrollArea->widget()->minimumHeight();
    const QPoint compactPosition = dialog.pos();
    const int compactHeaderWidth = pathsSection->width();
    const int compactToggleX = pathsToggle->mapTo(&dialog, QPoint()).x();
    pathsToggle->click();
    flushUiEvents();

    test.check(dialog.width() == compactSize.width(),
               "expanding a section should preserve the dialog width");
    test.check(pathsSection->width() == compactHeaderWidth &&
                   pathsSummary->isHidden(),
               "expanded headers should preserve their width and hide their "
               "redundant summaries");
    test.check(pathsToggle->mapTo(&dialog, QPoint()).x() == compactToggleX,
               "the disclosure arrow should stay left-aligned when opened");
    test.check(dialog.pos() == compactPosition,
               "expanding a section should not move the dialog");

    sshToggle->click();
    const int socksIndex =
        proxyType->findData(static_cast<int>(openscp::ProxyType::Socks5));
    if (socksIndex >= 0)
        proxyType->setCurrentIndex(socksIndex);
    networkToggle->click();
    securityToggle->click();
    flushUiEvents();

    test.check(!pathRow->isHidden() && !keyRow->isHidden() &&
                   !proxyType->isHidden() && !knownHostsRow->isHidden(),
               "expanding sections should reveal their detailed fields");
    // Users could think that the encryption of SFTP covered the proxy too.
    auto *proxyNote =
        dialog.findChild<QLabel *>(QStringLiteral("connectionProxyNote"));
    test.check(proxyNote && !proxyNote->isHidden() &&
                   proxyNote->width() >= proxyNote->sizeHint().width(),
               "a proxy should show whole that its login is not encrypted");
    const bool compactAtScreenLimit =
        dialog.screen() &&
        compactFrameHeight >=
            dialog.screen()->availableGeometry().height() * 4 / 5;
    test.check(compactAtScreenLimit ? scrollArea->widget()->minimumHeight() >
                                          compactContentHeight
                                    : dialog.height() > compactSize.height(),
               "progressive disclosure should grow the dialog or its "
               "scrollable content");
    test.check(dialog.width() == compactSize.width(),
               "opening every section should not widen the dialog");
    if (dialog.screen()) {
        // The dialog caps itself at four fifths of the screen, but keeps a
        // usable minimum when that cap would leave it too short to operate.
        // Both limits are deliberate, so the contract is the larger of the
        // two. The numbers are reported so a failure says which one bound.
        const int screenLimit =
            dialog.screen()->availableGeometry().height() * 4 / 5;
        const int frameDecoration =
            std::max(0, dialog.frameGeometry().height() - dialog.height());
        const int usableMinimum =
            ConnectionDialog::kMinimumUsableHeight + frameDecoration;
        test.check(
            dialog.frameGeometry().height() <=
                std::max(screenLimit, usableMinimum),
            "expanded content should stay within the screen height limit "
            "(frame " +
                std::to_string(dialog.frameGeometry().height()) +
                ", screen limit " + std::to_string(screenLimit) +
                ", usable minimum " + std::to_string(usableMinimum) + ")");
    }
    test.check(scrollArea->verticalScrollBarPolicy() == Qt::ScrollBarAsNeeded,
               "overflowing optional fields should use internal scrolling");
    test.check(!dialogButtons->isHidden() &&
                   dialogButtons->parentWidget() == &dialog,
               "dialog actions should remain fixed outside the scroll area");
}

OPENSCP_TEST(testSavedSiteFormRejectsHorizontalClipping, test) {
    clearSettings();
    ConnectionDialog dialog;
    // A caller or window manager may provide an undersized initial geometry.
    // The dialog must recover because horizontal scrolling is intentionally
    // disabled for this form.
    dialog.resize(1, dialog.height());
    dialog.setSiteNameVisible(true);
    dialog.ensurePolished();
    dialog.show();
    flushUiEvents();

    auto *siteName =
        dialog.findChild<QWidget *>(QStringLiteral("connectionSiteName"));
    auto *scrollArea = dialog.findChild<QScrollArea *>(
        QStringLiteral("connectionOptionsScrollArea"));
    test.check(siteName && scrollArea,
               "the connection form and its viewport should exist");
    if (!siteName || !scrollArea)
        return;

    const QPoint siteNameRight = siteName->mapTo(
        scrollArea->viewport(), QPoint(siteName->width() - 1, 0));
    const QPoint scrollAreaRight =
        scrollArea->mapTo(&dialog, QPoint(scrollArea->width() - 1, 0));
    test.check(scrollArea->viewport()->width() >=
                       scrollArea->widget()->minimumSizeHint().width() &&
                   scrollAreaRight.x() <= dialog.contentsRect().right() &&
                   siteNameRight.x() <=
                       scrollArea->viewport()->rect().right() &&
                   scrollArea->horizontalScrollBar()->maximum() == 0,
               "the initial form should fit without horizontal clipping");
}

OPENSCP_TEST(testProtocolHidesUnsupportedSections, test) {
    clearSettings();
    ConnectionDialog dialog;
    auto *protocol =
        dialog.findChild<QComboBox *>(QStringLiteral("connectionProtocol"));
    auto *sshSection =
        dialog.findChild<QWidget *>(QStringLiteral("connectionSshKeySection"));

    test.check(protocol && sshSection,
               "protocol and SSH disclosure controls should exist");
    if (!protocol || !sshSection)
        return;

    const int ftpIndex =
        protocol->findData(static_cast<int>(openscp::Protocol::Ftp));
    test.check(ftpIndex >= 0, "FTP should be available in the protocol list");
    if (ftpIndex < 0)
        return;

    protocol->setCurrentIndex(ftpIndex);
    test.check(sshSection->isHidden(),
               "FTP should not expose SSH key configuration");
}

OPENSCP_TEST(testConfiguredSectionsExpandWhenEditing, test) {
    clearSettings();
    ConnectionDialog dialog;
    openscp::SessionOptions options;
    options.protocol = openscp::Protocol::Sftp;
    options.host = "sftp.example";
    options.port = 22;
    options.username = "alice";
    options.private_key_path = "/tmp/id_ed25519";
    options.proxy_type = openscp::ProxyType::Socks5;
    options.proxy_host = "proxy.example";
    options.proxy_port = 1080;
    options.known_hosts_policy = openscp::KnownHostsPolicy::Off;

    dialog.setOptions(options);
    auto *sshToggle = sectionToggle(dialog, "connectionSshKeySectionToggle");
    auto *networkToggle =
        sectionToggle(dialog, "connectionNetworkSectionToggle");
    auto *securityToggle =
        sectionToggle(dialog, "connectionSecuritySectionToggle");
    auto *networkSummary = dialog.findChild<QLabel *>(
        QStringLiteral("connectionNetworkSectionSummary"));

    test.check(sshToggle && networkToggle && securityToggle && networkSummary,
               "configured disclosure controls should be discoverable");
    if (!sshToggle || !networkToggle || !securityToggle || !networkSummary)
        return;

    test.check(sshToggle->isChecked() && networkToggle->isChecked() &&
                   securityToggle->isChecked(),
               "non-default edited settings should expand their sections");
    test.check(!networkSummary->text().trimmed().isEmpty(),
               "collapsed sections should retain a meaningful summary");

    const openscp::SessionOptions restored = dialog.options();
    test.check(restored.private_key_path == options.private_key_path &&
                   restored.proxy_type == options.proxy_type &&
                   restored.proxy_host == options.proxy_host &&
                   restored.proxy_port == options.proxy_port &&
                   restored.known_hosts_policy == options.known_hosts_policy,
               "disclosure state must not change connection semantics");
}

OPENSCP_TEST(testTabFollowsTheForm, test) {
    // Tab went from the protocol up to the site name, then down to the startup
    // folders and back up to the host, and reached the section headers last.
    clearSettings();
    ConnectionDialog dialog;
    dialog.setSiteNameVisible(true);
    dialog.show();
    for (QToolButton *button : dialog.findChildren<QToolButton *>()) {
        if (button->objectName().endsWith(QStringLiteral("SectionToggle")))
            button->setChecked(true);
    }
    auto *protocol =
        dialog.findChild<QComboBox *>(QStringLiteral("connectionProtocol"));
    auto *scrollArea = dialog.findChild<QScrollArea *>(
        QStringLiteral("connectionOptionsScrollArea"));
    test.check(protocol && scrollArea, "the dialog should have its form");
    if (!protocol || !scrollArea)
        return;
    const QWidget *form = scrollArea->widget();
    for (int index = 0; index < protocol->count(); ++index) {
        protocol->setCurrentIndex(index);
        QApplication::processEvents();
        int visited = 0;
        QRect previous;
        for (QWidget *field = dialog.nextInFocusChain(); field != &dialog;
             field = field->nextInFocusChain()) {
            if (!form->isAncestorOf(field) || !field->isVisible() ||
                !(field->focusPolicy() & Qt::TabFocus) || field->focusProxy())
                continue;
            const QRect current(field->mapTo(form, QPoint()), field->size());
            // The next field is in a later row, or later in the same one.
            test.check(previous.isNull() || current.top() > previous.bottom() ||
                           current.left() > previous.right(),
                       protocol->currentText().toStdString() +
                           ": Tab should not go back up to " +
                           field->objectName().toStdString());
            previous = current;
            ++visited;
        }
        test.check(visited > 10, "Tab should visit the whole form");
    }
}

OPENSCP_TEST(testEditingKeepsTheJumpHost, test) {
    // Windows used to drop a saved site's jump host when the site was edited.
    clearSettings();
    ConnectionDialog dialog;
    openscp::SessionOptions options;
    options.protocol = openscp::Protocol::Sftp;
    options.host = "sftp.example";
    options.port = 22;
    options.username = "alice";
    options.jump_host = std::string("bastion.example");
    options.jump_port = 2222;
    options.jump_username = std::string("ops");
    options.jump_private_key_path = std::string("/tmp/bastion_ed25519");

    dialog.setOptions(options);
    const openscp::SessionOptions restored = dialog.options();
    test.check(restored.jump_host == options.jump_host &&
                   restored.jump_port == options.jump_port &&
                   restored.jump_username == options.jump_username &&
                   restored.jump_private_key_path ==
                       options.jump_private_key_path,
               "editing a site should keep its SSH jump host");
}

OPENSCP_TEST(testAJumpHostNeedsItsName, test) {
    // The form took the empty name for no jump host at all, and the
    // connection went straight to the server without a word.
    clearSettings();
    ConnectionDialog dialog;
    auto *jump =
        dialog.findChild<QCheckBox *>(QStringLiteral("connectionJumpEnabled"));
    auto *jumpHost =
        dialog.findChild<QLineEdit *>(QStringLiteral("connectionJumpHost"));
    test.check(jump && jumpHost, "the form should have its jump host");
    if (!jump || !jumpHost)
        return;
    dialog.show();
    jump->setChecked(true);
    jumpHost->setText(QStringLiteral("  "));
    bool warned = false;
    QTimer::singleShot(0, &dialog, [&warned] {
        if (auto *box = qobject_cast<QMessageBox *>(
                QApplication::activeModalWidget())) {
            warned = true;
            box->accept();
        }
    });
    dialog.accept();
    test.check(warned && dialog.isVisible() && jumpHost->isVisible(),
               "an empty jump host should keep the form open and be shown");

    jumpHost->setText(QStringLiteral("bastion.example"));
    dialog.accept();
    test.check(!dialog.isVisible() && dialog.result() == QDialog::Accepted &&
                   dialog.options().jump_host ==
                       std::optional<std::string>("bastion.example"),
               "a named jump host should be accepted");
}

OPENSCP_TEST(testANewConnectionAsksAboutAnUnknownServer, test) {
    // It refused any server that was not in known_hosts yet, so the first
    // connection to each one failed.
    using openscp::KnownHostsPolicy;
    clearSettings();
    const auto policyWith = [](const QVariant &stored) {
        if (stored.isValid()) {
            openscpui::AppSettings().setValue(
                openscpui::settingskeys::kDefaultKnownHostsPolicy, stored);
        }
        return ConnectionDialog().options().known_hosts_policy;
    };
    test.check(policyWith({}) == KnownHostsPolicy::AcceptNew,
               "a new connection should ask the first time");
    test.check(policyWith(static_cast<int>(KnownHostsPolicy::Strict)) ==
                   KnownHostsPolicy::Strict,
               "what was chosen in Settings should be kept");
    test.check(policyWith(999) == KnownHostsPolicy::Strict,
               "an unknown value should be the strictest one");
}

OPENSCP_TEST(testTheSecuritySectionSaysHowTheServerIsChecked, test) {
    using openscp::KnownHostsPolicy;
    clearSettings();
    ConnectionDialog dialog;
    auto *toggle = sectionToggle(dialog, "connectionSecuritySectionToggle");
    auto *summary = dialog.findChild<QLabel *>(
        QStringLiteral("connectionSecuritySectionSummary"));
    test.check(toggle && summary, "the form should have its security section");
    if (!toggle || !summary)
        return;
    const auto summaryWith = [&](KnownHostsPolicy policy) {
        openscp::SessionOptions options;
        options.host = "files.example";
        options.known_hosts_policy = policy;
        dialog.setOptions(options);
        return summary->toolTip();
    };
    test.check(summaryWith(KnownHostsPolicy::AcceptNew) ==
                       QStringLiteral("Default security") &&
                   !toggle->isChecked(),
               "asking the first time is the default");
    test.check(summaryWith(KnownHostsPolicy::Strict) ==
                       QStringLiteral("Only known servers (strict)") &&
                   !toggle->isChecked(),
               "a strict site should say so with its section closed");
    test.check(summaryWith(KnownHostsPolicy::Off) ==
                       QStringLiteral("Does not check the server") &&
                   toggle->isChecked(),
               "a site that checks nothing should open the section");
}

OPENSCP_TEST(testARecentServerFollowsSettings, test) {
    // The history only has the address and the account of a server, and the
    // form took the rest from the core instead of from Settings.
    clearSettings();
    {
        openscpui::AppSettings settings;
        settings.setValue(openscpui::settingskeys::kDefaultKnownHostsPolicy,
                          static_cast<int>(openscp::KnownHostsPolicy::Off));
        settings.setValue(
            openscpui::settingskeys::kDefaultTransferIntegrityPolicy,
            static_cast<int>(openscp::TransferIntegrityPolicy::Required));
        settings.setValue(openscpui::settingskeys::kFtpsCaCertPathDefault,
                          QStringLiteral("/ca/office.pem"));
        settings.setValue(
            openscpui::settingskeys::kDefaultScpTransferMode,
            QString::fromLatin1(openscp::scpTransferModeStorageName(
                openscp::ScpTransferMode::ScpOnly)));
    }
    openscp::SessionOptions recent;
    recent.host = "files.example";
    recent.port = 2222;
    recent.username = "alice";
    ConnectionDialog ssh;
    ssh.setRecentServer(recent);
    const openscp::SessionOptions asked = ssh.options();
    test.check(asked.host == recent.host && asked.port == recent.port &&
                   asked.username == recent.username,
               "the form should have the server of the history");
    test.check(asked.known_hosts_policy == openscp::KnownHostsPolicy::Off &&
                   asked.transfer_integrity_policy ==
                       openscp::TransferIntegrityPolicy::Required,
               "an SSH server should be checked as Settings say");

    recent.protocol = openscp::Protocol::Scp;
    ConnectionDialog scp;
    scp.setRecentServer(recent);
    test.check(scp.options().scp_transfer_mode ==
                   openscp::ScpTransferMode::ScpOnly,
               "an SCP server should use the mode chosen in Settings");

    recent.protocol = openscp::Protocol::Ftps;
    recent.port = 21;
    ConnectionDialog ftps;
    ftps.setRecentServer(recent);
    test.check(ftps.options().ftps_ca_cert_path ==
                   std::optional<std::string>("/ca/office.pem"),
               "an FTPS server should be checked as Settings say");
}

OPENSCP_TEST(testEditingKeepsAWebDavBasePathWithPercentSigns, test) {
    // The dialog showed a folder named "a%20b" as typed, and reading it back
    // decoded it into "a b".
    clearSettings();
    ConnectionDialog dialog;
    openscp::SessionOptions options;
    options.protocol = openscp::Protocol::WebDav;
    options.host = "dav.example";
    options.port = 443;
    options.username = "alice";
    options.webdav_base_path = "/shared/a%20b";
    dialog.setOptions(options);
    test.check(dialog.options().webdav_base_path == "/shared/a%20b",
               "editing a site should keep its WebDAV base path");
}

OPENSCP_TEST(testAcceptButtonCanDescribeTheAction, test) {
    clearSettings();
    ConnectionDialog dialog;
    auto *acceptButton = dialog.findChild<QPushButton *>(
        QStringLiteral("connectionAcceptButton"));
    // It said OK.
    test.check(acceptButton &&
                   acceptButton->text() == QStringLiteral("Connect"),
               "a quick connection should say what its button does");
    dialog.setAcceptButtonText(QStringLiteral("Add site"));
    test.check(acceptButton &&
                   acceptButton->text() == QStringLiteral("Add site"),
               "callers should be able to name the resulting action");
}

// "Show" and "Hide" became an eye, which screen readers know only by name.
OPENSCP_TEST(testPasswordEyeShowsThePassword, test) {
    clearSettings();
    ConnectionDialog dialog;
    auto *eye = dialog.findChild<QToolButton *>(
        QStringLiteral("connectionShowPassword"));
    auto *password =
        dialog.findChild<QLineEdit *>(QStringLiteral("connectionPassword"));
    test.check(eye && password && !eye->icon().isNull() &&
                   !eye->accessibleName().trimmed().isEmpty() &&
                   password->echoMode() == QLineEdit::Password,
               "the password should start hidden, beside a named eye");
    // Drawn without a frame, the eye shows the keyboard's focus through the
    // shared indicator, as the section headers do.
    test.check(
        eye && eye->focusPolicy() != Qt::NoFocus &&
            eye->findChild<QWidget *>(QStringLiteral("keyboardFocusIndicator"),
                                      Qt::FindDirectChildrenOnly),
        "the eye should take the keyboard focus and show it");
    if (!eye || !password)
        return;
    eye->click();
    test.check(eye->isChecked() && password->echoMode() == QLineEdit::Normal,
               "the eye should show the password");
    eye->click();
    test.check(!eye->isChecked() && password->echoMode() == QLineEdit::Password,
               "the eye should hide it again");
}

OPENSCP_TEST(testDisclosureHeadersFollowPaletteAndInputModality, test) {
    clearSettings();
    ConnectionDialog dialog;
    dialog.setSiteNameVisible(true);

    const QColor expectedTextColor(255, 255, 255);
    QPalette highContrastPalette = dialog.palette();
    highContrastPalette.setColor(QPalette::Active, QPalette::WindowText,
                                 expectedTextColor);
    highContrastPalette.setColor(QPalette::Inactive, QPalette::WindowText,
                                 expectedTextColor);
    dialog.setPalette(highContrastPalette);
    dialog.show();
    flushUiEvents();

    auto *toggle = sectionToggle(dialog, "connectionPathsSectionToggle");
    auto *summary = dialog.findChild<QLabel *>(
        QStringLiteral("connectionPathsSectionSummary"));
    QWidget *focusIndicator =
        toggle ? toggle->findChild<QWidget *>(
                     QStringLiteral("keyboardFocusIndicator"),
                     Qt::FindDirectChildrenOnly)
               : nullptr;
    test.check(toggle && summary,
               "a disclosure header should expose its toggle and summary");
    if (!toggle || !summary)
        return;

    const QColor summaryTextColor =
        summary->palette().color(QPalette::Active, QPalette::WindowText);
    test.check(summaryTextColor == expectedTextColor &&
                   summaryTextColor.alpha() == 255,
               "summary text should inherit the full-opacity system palette");
    test.check(focusIndicator &&
                   !toggle->styleSheet().contains(QStringLiteral(":focus")) &&
                   !toggle->testAttribute(Qt::WA_MacShowFocusRect),
               "disclosure focus styling should use the shared indicator");

    QKeyEvent keyboardPress(QEvent::KeyPress, Qt::Key_Left, Qt::NoModifier);
    QApplication::sendEvent(toggle, &keyboardPress);
    toggle->setFocus(Qt::TabFocusReason);
    flushUiEvents();
    test.check(toggle->hasFocus(),
               "the disclosure toggle should accept keyboard focus");
    test.check(toggle->property("keyboardFocusVisible").toBool() &&
                   focusIndicator && focusIndicator->isVisible(),
               "keyboard focus should show the disclosure outline");

    const QPointF pointerPosition(2.0, 2.0);
    const QPointF globalPointerPosition =
        summary->mapToGlobal(pointerPosition.toPoint());
    QMouseEvent pointerPress(QEvent::MouseButtonPress, pointerPosition,
                             globalPointerPosition, Qt::LeftButton,
                             Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(summary, &pointerPress);
    flushUiEvents();
    test.check(toggle->hasFocus() &&
                   !toggle->property("keyboardFocusVisible").toBool() &&
                   focusIndicator && !focusIndicator->isVisible(),
               "pointer input should hide a retained keyboard-focus outline");
}

} // namespace

int main(int argc, char **argv) {
    QApplication application(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("OpenSCP-tests"));
    QApplication::setApplicationName(QStringLiteral("connection-dialog-tests"));

    openscp::testsupport::IsolatedSettings settingsRoot;
    if (!settingsRoot.isValid()) {
        std::cerr << "[FAIL] could not create isolated settings directory\n";
        return 1;
    }

    openscp::test::TestHarness harness("Connection dialog");
    const int result = harness.run(argc, argv);
    clearSettings();
    openscp::testsupport::drainThreadPool();
    return result;
}
