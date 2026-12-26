#include "logic/connections/HostKeyPromptCoordinator.hpp"

#include <QCoreApplication>

#include <utility>

namespace openscpui {

void HostKeyPromptCoordinator::setPresentPrompt(PresentPrompt presenter) {
    std::lock_guard<std::mutex> lock(mutex_);
    presenter_ = std::move(presenter);
}

bool HostKeyPromptCoordinator::requestDecision(Prompt prompt,
                                               std::stop_token stopToken) {
    PresentPrompt presenter;
    Prompt promptToPresent;
    std::uint64_t cancellationGeneration = 0;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        cancellationGeneration = cancellationGeneration_;
        stateChanged_.wait(lock, stopToken, [&] {
            return !active_ ||
                   cancellationGeneration_ != cancellationGeneration;
        });
        if (stopToken.stop_requested() ||
            cancellationGeneration_ != cancellationGeneration)
            return false;

        active_ = true;
        decided_ = false;
        accepted_ = false;
        pending_ = std::move(prompt);
        pending_->requestId = nextRequestId_++;
        promptToPresent = *pending_;
        presenter = presenter_;
    }

    if (presenter) {
        presenter(promptToPresent);
    } else {
        (void)resolve(false);
    }

    bool accepted = false;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        stateChanged_.wait(lock, stopToken, [&] {
            return decided_ ||
                   cancellationGeneration_ != cancellationGeneration;
        });
        accepted = !stopToken.stop_requested() && decided_ && accepted_ &&
                   cancellationGeneration_ == cancellationGeneration;
        pending_.reset();
        active_ = false;
        decided_ = false;
        accepted_ = false;
    }
    stateChanged_.notify_all();
    return accepted;
}

bool HostKeyPromptCoordinator::resolve(bool accepted) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_ || decided_)
            return false;
        accepted_ = accepted;
        decided_ = true;
    }
    stateChanged_.notify_all();
    return true;
}

void HostKeyPromptCoordinator::cancel() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++cancellationGeneration_;
        pending_.reset();
    }
    stateChanged_.notify_all();
}

bool HostKeyPromptCoordinator::hasPendingPrompt() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pending_.has_value();
}

std::optional<HostKeyPromptCoordinator::Prompt>
HostKeyPromptCoordinator::pendingPrompt() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pending_;
}

HostKeyPromptText
hostKeyPromptText(const HostKeyPromptCoordinator::Prompt &prompt,
                  const QString &fixedFamily) {
    HostKeyPromptText text;
    const bool tls =
        prompt.kind == HostKeyPromptCoordinator::KeyKind::TlsPublicKey;
    // An unusual port may lead to another server than the host's own.
    const bool usualPort =
        prompt.port == 0 ||
        (tls ? prompt.port == 443 || prompt.port == 21 || prompt.port == 990
             : prompt.port == 22);
    const QString format = prompt.host.contains(QLatin1Char(':'))
                               ? QStringLiteral("[%1]:%2")
                               : QStringLiteral("%1:%2");
    const QString server =
        usualPort ? prompt.host
                  : format.arg(prompt.host, QString::number(prompt.port));
    QString explanation;
    QString algorithm;
    QString fingerprintLabel;
    text.title = QCoreApplication::translate("MainWindow", "Check the server");
    if (tls) {
        if (prompt.keyChanged) {
            text.warning = true;
            text.question = QCoreApplication::translate(
                                "MainWindow", "Trust the new key of %1?")
                                .arg(server);
            explanation = QCoreApplication::translate(
                "MainWindow",
                "The key of this server is not the one that was saved. Someone "
                "may be intercepting the connection, or the server may have a "
                "new key. Trust it only if you expected this change.");
            fingerprintLabel =
                QCoreApplication::translate("MainWindow", "New fingerprint:");
        } else {
            text.question =
                QCoreApplication::translate("MainWindow", "Trust %1?")
                    .arg(server);
            explanation = QCoreApplication::translate(
                "MainWindow",
                "This connection does not check the certificate of the server. "
                "If its administrator gave you the fingerprint of its key, "
                "check that it is this one. If you trust it, its key is saved, "
                "and later connections refuse any other key.");
            fingerprintLabel = QCoreApplication::translate(
                "MainWindow", "Public key fingerprint:");
        }
    } else {
        algorithm = QCoreApplication::translate("MainWindow", "Key type: %1")
                        .arg(prompt.algorithm);
        fingerprintLabel =
            QCoreApplication::translate("MainWindow", "Fingerprint:");
        if (prompt.canSave) {
            text.question =
                QCoreApplication::translate("MainWindow", "Trust %1?")
                    .arg(server);
            explanation = QCoreApplication::translate(
                "MainWindow",
                "This computer does not know this server yet. If its "
                "administrator gave you its fingerprint, check that it is this "
                "one. If you trust it, its key is saved in known_hosts, and "
                "later connections refuse any other key.");
        } else {
            text.question =
                QCoreApplication::translate("MainWindow", "Trust %1 this time?")
                    .arg(server);
            explanation = QCoreApplication::translate(
                "MainWindow",
                "This computer does not know this server yet. Its key cannot "
                "be saved, so you trust it only this time.");
        }
    }
    text.details =
        QStringLiteral("<p>%1</p><p>").arg(explanation.toHtmlEscaped());
    if (!algorithm.isEmpty())
        text.details += algorithm.toHtmlEscaped() + QStringLiteral("<br>");
    text.details +=
        QStringLiteral("%1<br><span style=\"font-family: '%2'\">%3</span></p>")
            .arg(fingerprintLabel.toHtmlEscaped(), fixedFamily.toHtmlEscaped(),
                 prompt.fingerprint.toHtmlEscaped());
    return text;
}

} // namespace openscpui
