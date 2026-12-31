#pragma once

#include <QString>
#include <QtGlobal>

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>

namespace openscpui {

class HostKeyPromptCoordinator final {
    public:
    // An SSH host key, or the TLS public key of a server whose certificate
    // is not verified.
    enum class KeyKind { SshHostKey, TlsPublicKey };

    struct Prompt {
        QString host;
        quint16 port = 0;
        QString algorithm;
        QString fingerprint;
        bool canSave = false;
        quint64 requestId = 0;
        KeyKind kind = KeyKind::SshHostKey;
        // Another key was trusted for this server before.
        bool keyChanged = false;
    };

    using PresentPrompt = std::function<void(const Prompt &)>;

    void setPresentPrompt(PresentPrompt presenter);
    [[nodiscard]] bool requestDecision(Prompt prompt,
                                       std::stop_token stopToken = {});
    [[nodiscard]] bool resolve(bool accepted);
    void cancel();

    [[nodiscard]] bool hasPendingPrompt() const;
    [[nodiscard]] std::optional<Prompt> pendingPrompt() const;

    private:
    mutable std::mutex mutex_;
    std::condition_variable_any stateChanged_;
    PresentPrompt presenter_;
    std::optional<Prompt> pending_;
    quint64 nextRequestId_ = 1;
    std::uint64_t cancellationGeneration_ = 0;
    bool active_ = false;
    bool decided_ = false;
    bool accepted_ = false;
};

// What a prompt says. The question names the server and is plain text. The
// details are rich text, every value escaped, with the fingerprint in
// fixedFamily so it can be compared character by character.
struct HostKeyPromptText {
    QString title;
    QString question;
    QString details;
    // The server's key changed since it was trusted.
    bool warning = false;
};

[[nodiscard]] HostKeyPromptText
hostKeyPromptText(const HostKeyPromptCoordinator::Prompt &prompt,
                  const QString &fixedFamily);

} // namespace openscpui
