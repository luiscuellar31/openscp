#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/connections/ConnectionStatusCoordinator.hpp"
#include "logic/connections/HostKeyPromptCoordinator.hpp"
#include "logic/connections/SessionHealthMonitor.hpp"
#include "logic/connections/TlsKeyTrust.hpp"

#include <QCoreApplication>
#include <QVector>

#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using HostPrompt = openscpui::HostKeyPromptCoordinator::Prompt;

HostPrompt prompt(QString host, quint16 port = 22) {
    return {std::move(host), port, QStringLiteral("ssh-ed25519"),
            QStringLiteral("SHA256:test"), true};
}

bool waitForPresentations(std::condition_variable &condition, std::mutex &mutex,
                          const std::vector<HostPrompt> &presented,
                          std::size_t expected) {
    std::unique_lock<std::mutex> lock(mutex);
    return condition.wait_for(lock, 2s,
                              [&] { return presented.size() >= expected; });
}

OPENSCP_TEST(testHostKeyAcceptanceAndRejection, test) {
    openscpui::HostKeyPromptCoordinator coordinator;
    std::mutex mutex;
    std::condition_variable presentedChanged;
    std::vector<HostPrompt> presented;
    coordinator.setPresentPrompt([&](const HostPrompt &value) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            presented.push_back(value);
        }
        presentedChanged.notify_all();
    });

    auto accepted = std::async(std::launch::async, [&] {
        return coordinator.requestDecision(prompt(QStringLiteral("alpha")));
    });
    const bool firstPresented =
        waitForPresentations(presentedChanged, mutex, presented, 1);
    test.check(firstPresented && coordinator.hasPendingPrompt(),
               "host-key requests should publish their pending prompt");
    test.check(coordinator.resolve(true),
               "an active host-key prompt should accept one decision");
    test.check(accepted.get(), "accepted host keys should unblock as trusted");

    auto rejected = std::async(std::launch::async, [&] {
        return coordinator.requestDecision(prompt(QStringLiteral("beta")));
    });
    const bool secondPresented =
        waitForPresentations(presentedChanged, mutex, presented, 2);
    test.check(secondPresented && coordinator.resolve(false),
               "a later host-key prompt should accept rejection");
    test.check(!rejected.get() && !coordinator.hasPendingPrompt(),
               "rejected host keys should clear pending state");
    test.check(!coordinator.resolve(true),
               "decisions without an active prompt should be ignored");
}

OPENSCP_TEST(testHostKeyCancellation, test) {
    openscpui::HostKeyPromptCoordinator coordinator;
    std::promise<void> presented;
    coordinator.setPresentPrompt(
        [&](const HostPrompt &) { presented.set_value(); });

    auto decision = std::async(std::launch::async, [&] {
        return coordinator.requestDecision(prompt(QStringLiteral("cancel")));
    });
    test.check(presented.get_future().wait_for(2s) == std::future_status::ready,
               "cancel fixture should reach presentation");
    coordinator.cancel();
    test.check(!decision.get() && !coordinator.hasPendingPrompt(),
               "cancellation should reject and wake a waiting connection");

    std::promise<void> presentedAgain;
    coordinator.setPresentPrompt(
        [&](const HostPrompt &) { presentedAgain.set_value(); });
    auto later = std::async(std::launch::async, [&] {
        return coordinator.requestDecision(prompt(QStringLiteral("later")));
    });
    test.check(presentedAgain.get_future().wait_for(2s) ==
                   std::future_status::ready,
               "cancellation should not poison later connection attempts");
    test.check(coordinator.resolve(true) && later.get(),
               "later host-key requests should remain usable");
}

OPENSCP_TEST(testConcurrentHostKeyPromptsAreSerialized, test) {
    openscpui::HostKeyPromptCoordinator coordinator;
    std::mutex mutex;
    std::condition_variable presentedChanged;
    std::vector<HostPrompt> presented;
    coordinator.setPresentPrompt([&](const HostPrompt &value) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            presented.push_back(value);
        }
        presentedChanged.notify_all();
    });

    auto first = std::async(std::launch::async, [&] {
        return coordinator.requestDecision(prompt(QStringLiteral("first")));
    });
    test.check(waitForPresentations(presentedChanged, mutex, presented, 1),
               "the first concurrent prompt should be presented");
    // Waiting only once the second request runs, for a presentation that
    // must not come, keeps a slow thread start from passing unchecked.
    std::promise<void> secondRunning;
    auto second = std::async(std::launch::async, [&] {
        secondRunning.set_value();
        return coordinator.requestDecision(prompt(QStringLiteral("second")));
    });
    secondRunning.get_future().wait();
    {
        std::unique_lock<std::mutex> lock(mutex);
        test.check(!presentedChanged.wait_for(
                       lock, 100ms, [&] { return presented.size() > 1; }),
                   "a second prompt must not overwrite the active prompt");
    }

    test.check(coordinator.resolve(true) && first.get(),
               "the first serialized prompt should resolve independently");
    test.check(waitForPresentations(presentedChanged, mutex, presented, 2),
               "the queued prompt should be presented after the first");
    const auto pending = coordinator.pendingPrompt();
    test.check(pending && pending->host == QStringLiteral("second"),
               "queued prompts should retain their own connection data");
    test.check(coordinator.resolve(false) && !second.get(),
               "the second serialized prompt should retain its decision");
}

OPENSCP_TEST(testHostKeyConnectionStopWithoutUiDispatch, test) {
    openscpui::HostKeyPromptCoordinator coordinator;
    std::stop_source cancellation;
    std::promise<void> presented;
    coordinator.setPresentPrompt(
        [&](const HostPrompt &) { presented.set_value(); });
    auto decision = std::async(std::launch::async, [&] {
        return coordinator.requestDecision(prompt(QStringLiteral("closing")),
                                           cancellation.get_token());
    });
    test.check(presented.get_future().wait_for(2s) == std::future_status::ready,
               "shutdown fixture should queue a host-key presentation");
    cancellation.request_stop();
    const bool ready = decision.wait_for(500ms) == std::future_status::ready;
    test.check(
        ready,
        "stopping a connection must wake a host-key wait without UI work");
    if (!ready)
        coordinator.cancel();
    test.check(!decision.get() && !coordinator.hasPendingPrompt(),
               "stopped host-key prompts must reject and clear pending state");
    test.check(!coordinator.requestDecision(prompt(QStringLiteral("stale")),
                                            cancellation.get_token()),
               "a prompt arriving after cancellation must not wait or present");
}

OPENSCP_TEST(testSessionHealthLifecycleAndOverlappingProbes, test) {
    openscpui::SessionHealthMonitor monitor;
    quint64 nextJobId = 0;
    QVector<QString> submittedPaths;
    QVector<quint64> canceledJobs;
    QVector<openscpui::SessionHealthMonitor::ProbeContext> successes;
    QVector<openscp::RemoteErrorKind> failures;

    openscpui::SessionHealthMonitor::Callbacks callbacks;
    callbacks.canProbe = [] { return true; };
    callbacks.probePath = [] { return QStringLiteral("/team"); };
    callbacks.submitProbe = [&](const QString &path) {
        submittedPaths.push_back(path);
        return ++nextJobId;
    };
    callbacks.cancelProbe = [&](quint64 jobId) {
        canceledJobs.push_back(jobId);
    };
    callbacks.periodicReason = [] { return QStringLiteral("periodic-test"); };
    callbacks.resumeReason = [](qint64 seconds) {
        return QStringLiteral("resume-%1").arg(seconds);
    };
    callbacks.probeSucceeded = [&](const auto &context) {
        successes.push_back(context);
    };
    callbacks.probeFailed = [&](const auto &,
                                const openscp::RemoteError &error) {
        failures.push_back(error.kind);
    };
    monitor.setCallbacks(std::move(callbacks));
    openscp::RemoteError timedOut;
    timedOut.kind = openscp::RemoteErrorKind::Timeout;
    monitor.setInterval(1);
    test.check(monitor.interval() == 60'000,
               "health intervals should enforce a safe minimum");

    monitor.start();
    monitor.recordActivity(1'000);
    test.check(!monitor.requestProbe(QStringLiteral("recent"), false, 30'000),
               "recent successful activity should suppress periodic probes");
    test.check(monitor.requestProbe(QStringLiteral("forced"), true, 30'000) &&
                   monitor.hasProbeInFlight() && monitor.activeJobId() == 1,
               "forced probes should start with a stable job ID");
    test.check(!monitor.requestProbe(QStringLiteral("overlap"), true, 30'001),
               "overlapping health probes should be rejected");
    test.check(!monitor.completeProbe(
                   999, openscpui::SessionHealthMonitor::ProbeOutcome::Failed,
                   timedOut, 30'002),
               "stale probe completions should be ignored");
    test.check(monitor.completeProbe(
                   1, openscpui::SessionHealthMonitor::ProbeOutcome::Succeeded,
                   {}, 30'002) &&
                   successes.size() == 1 && !monitor.hasProbeInFlight(),
               "successful probes should record activity and clear state");

    test.check(monitor.requestProbe(QStringLiteral("failure"), false, 100'003),
               "idle sessions should permit a later periodic probe");
    test.check(monitor.completeProbe(
                   2, openscpui::SessionHealthMonitor::ProbeOutcome::Failed,
                   timedOut, 100'004) &&
                   failures ==
                       QVector<openscp::RemoteErrorKind>{
                           openscp::RemoteErrorKind::Timeout},
               "failed probes should report their transport error once");

    test.check(
        monitor.requestProbe(QStringLiteral("disconnect"), true, 100'005),
        "disconnect fixture should start an active probe");
    monitor.stop();
    test.check(!monitor.isRunning() && !monitor.hasProbeInFlight() &&
                   canceledJobs == QVector<quint64>{3},
               "stopping health monitoring should cancel its active probe");
    test.check(submittedPaths.size() == 3 &&
                   submittedPaths.front() == QStringLiteral("/team"),
               "health probes should use the current remote path callback");
}

OPENSCP_TEST(testSessionHealthResumeProbe, test) {
    openscpui::SessionHealthMonitor monitor;
    QString submittedReason;
    quint64 nextJobId = 40;
    openscpui::SessionHealthMonitor::Callbacks callbacks;
    callbacks.canProbe = [] { return true; };
    callbacks.submitProbe = [&](const QString &) { return ++nextJobId; };
    callbacks.resumeReason = [&](qint64 seconds) {
        submittedReason = QStringLiteral("resume-%1").arg(seconds);
        return submittedReason;
    };
    monitor.setCallbacks(std::move(callbacks));
    monitor.start();

    monitor.handleApplicationState(Qt::ApplicationInactive, 1'000);
    monitor.handleApplicationState(Qt::ApplicationActive, 50'000);
    test.check(!monitor.hasProbeInFlight(),
               "short application inactivity should not probe the session");
    monitor.handleApplicationState(Qt::ApplicationSuspended, 100'000);
    monitor.handleApplicationState(Qt::ApplicationActive, 161'000);
    test.check(monitor.hasProbeInFlight() && monitor.activeJobId() == 41 &&
                   submittedReason == QStringLiteral("resume-61"),
               "long resume intervals should trigger one forced probe");
    test.check(monitor.completeProbe(
                   41, openscpui::SessionHealthMonitor::ProbeOutcome::Canceled),
               "canceled resume probes should clear overlap protection");
    monitor.stop();
}

OPENSCP_TEST(testConnectionStatusLifecycle, test) {
    openscpui::ConnectionStatusCoordinator coordinator;
    QVector<openscpui::ConnectionStatusCoordinator::Snapshot> snapshots;
    coordinator.setRenderCallback(
        [&](const auto &snapshot) { snapshots.push_back(snapshot); });

    test.check(snapshots.size() == 1 && !snapshots.back().connected,
               "connection status should publish its disconnected state");
    coordinator.start(QStringLiteral("SFTP"), 1'000);
    test.check(coordinator.isConnected() && snapshots.back().connected &&
                   snapshots.back().connectionType == QStringLiteral("SFTP") &&
                   snapshots.back().elapsedSeconds == 0,
               "starting a session should publish its type and zero elapsed "
               "time");

    coordinator.refresh(6'500);
    test.check(snapshots.back().elapsedSeconds == 5,
               "refresh should publish deterministic elapsed seconds");
    coordinator.refresh(500);
    test.check(snapshots.back().elapsedSeconds == 0,
               "clock changes should never produce negative durations");

    coordinator.reset();
    test.check(!coordinator.isConnected() && !snapshots.back().connected &&
                   snapshots.back().connectionType.isEmpty() &&
                   snapshots.back().elapsedSeconds == 0,
               "reset should stop and clear connection session state");
}

openscp::SessionOptions unverifiedFtpsOptions() {
    openscp::SessionOptions options;
    options.protocol = openscp::Protocol::Ftps;
    options.host = "Files.Example";
    options.port = 990;
    options.ftps_verify_peer = false;
    return options;
}

OPENSCP_TEST(testTlsKeyIsTrustedOnFirstUseAndWhenChanged, test) {
    const std::string serverPin = "sha256//c2VydmVyLWtleQ==";
    const openscpui::FetchTlsKeyPin fetch =
        [&](const openscp::SessionOptions &, std::string &pin, std::string &) {
            pin = serverPin;
            return true;
        };
    std::vector<bool> askedAsChange;
    bool answer = true;
    const openscpui::ConfirmTlsKey confirm = [&](const std::string &pin,
                                                 bool changed) {
        askedAsChange.push_back(changed && pin == serverPin);
        return answer;
    };
    openscp::SessionOptions options = unverifiedFtpsOptions();
    std::string error;

    test.check(openscpui::pinServerTlsKey(options, fetch, confirm, error) &&
                   options.tls_pinned_public_key == serverPin &&
                   askedAsChange == std::vector<bool>{false},
               "a first key should be pinned once the user trusts it");

    askedAsChange.clear();
    test.check(openscpui::pinServerTlsKey(options, fetch, confirm, error) &&
                   askedAsChange.empty(),
               "the trusted key should not be asked about again");

    const std::string previousPin = "sha256//cHJldmlvdXMta2V5";
    options.tls_pinned_public_key = previousPin;
    answer = false;
    test.check(!openscpui::pinServerTlsKey(options, fetch, confirm, error) &&
                   askedAsChange == std::vector<bool>{true} &&
                   options.tls_pinned_public_key == previousPin &&
                   !error.empty(),
               "a changed key should be asked about as a change and refused "
               "when the user declines");

    askedAsChange.clear();
    const openscpui::FetchTlsKeyPin unreachable =
        [](const openscp::SessionOptions &, std::string &, std::string &e) {
            e = "unreachable";
            return false;
        };
    test.check(
        !openscpui::pinServerTlsKey(options, unreachable, confirm, error) &&
            error == "unreachable" && askedAsChange.empty(),
        "a failed key probe should ask nothing");
}

OPENSCP_TEST(testTlsKeyPinsAreRememberedPerServer, test) {
    openscp::testsupport::IsolatedSettings settings;
    test.check(settings.isValid(), "test settings should be isolated");
    const std::string pin = "sha256//c2VydmVyLWtleQ==";
    openscp::SessionOptions options = unverifiedFtpsOptions();
    test.check(!openscpui::trustedTlsKeyPin(options).has_value(),
               "no key should be trusted before the first connection");
    openscpui::rememberTlsKeyPin(options, pin);

    openscp::SessionOptions sameServer = options;
    sameServer.host = " files.example ";
    test.check(openscpui::trustedTlsKeyPin(sameServer) == pin,
               "the pin should be found again for the same server");
    openscp::SessionOptions otherPort = options;
    otherPort.port = 21;
    openscp::SessionOptions webDav = options;
    webDav.protocol = openscp::Protocol::WebDav;
    test.check(!openscpui::trustedTlsKeyPin(otherPort).has_value() &&
                   !openscpui::trustedTlsKeyPin(webDav).has_value(),
               "pins should not cross ports or protocols");
    test.check(openscpui::tlsKeyFingerprint(pin) ==
                   QStringLiteral("SHA256:c2VydmVyLWtleQ=="),
               "a pin should be shown as a SHA256 fingerprint");
}

OPENSCP_TEST(testTlsKeyPinsDoNotCrossHostsWithAZoneIndex, test) {
    // The port went in with a second arg(), which also replaced the "%4" of
    // a zone index: fe80::1%4 and fe80::1990, both on port 990, shared a pin.
    openscp::testsupport::IsolatedSettings settings;
    test.check(settings.isValid(), "test settings should be isolated");
    openscp::SessionOptions zoned = unverifiedFtpsOptions();
    zoned.host = "fe80::1%4";
    zoned.port = 990;
    openscpui::rememberTlsKeyPin(zoned, "sha256//c2VydmVyLWtleQ==");
    openscp::SessionOptions other = zoned;
    other.host = "fe80::1990";
    test.check(openscpui::trustedTlsKeyPin(zoned).has_value() &&
                   !openscpui::trustedTlsKeyPin(other).has_value(),
               "a pin should stay with the host that has the zone index");
}

// The host key prompt asks a short question and keeps every detail it gave
// before under it, escaped, since a server's name and key reach rich text.
OPENSCP_TEST(testHostKeyPromptTextKeepsEveryDetail, test) {
    HostPrompt prompt;
    prompt.host = QStringLiteral("<b>staging</b>.example");
    prompt.algorithm = QStringLiteral("ssh-ed25519");
    prompt.fingerprint = QStringLiteral("SHA256:9QkT<x>q4dX");
    prompt.canSave = true;
    const auto saved =
        openscpui::hostKeyPromptText(prompt, QStringLiteral("Menlo"));
    test.check(saved.question.contains(prompt.host) && !saved.warning,
               "the question should name the server as it was given");
    test.check(saved.details.contains(QStringLiteral("ssh-ed25519")) &&
                   saved.details.contains(QStringLiteral("known_hosts")) &&
                   saved.details.contains(QStringLiteral("Menlo")) &&
                   saved.details.contains(
                       QStringLiteral("SHA256:9QkT&lt;x&gt;q4dX")) &&
                   !saved.details.contains(QStringLiteral("<x>")),
               "the details should keep the algorithm, what trusting does and "
               "the fingerprint, escaped, in the fixed font: " +
                   saved.details.toStdString());

    const auto questionFor = [&prompt](const QString &host, quint16 port) {
        HostPrompt other = prompt;
        other.host = host;
        other.port = port;
        return openscpui::hostKeyPromptText(other, QString()).question;
    };
    test.check(questionFor(QStringLiteral("localhost"), 2222)
                       .contains(QStringLiteral("localhost:2222")) &&
                   questionFor(QStringLiteral("::1"), 2222)
                       .contains(QStringLiteral("[::1]:2222")) &&
                   !questionFor(QStringLiteral("server.example"), 22)
                        .contains(QStringLiteral(":22")),
               "the question should name a port that is not the usual one");

    prompt.canSave = false;
    const auto once =
        openscpui::hostKeyPromptText(prompt, QStringLiteral("Menlo"));
    test.check(once.details.contains(QStringLiteral("only this time")),
               "a key that cannot be saved should say it is trusted once");

    prompt.kind = openscpui::HostKeyPromptCoordinator::KeyKind::TlsPublicKey;
    prompt.keyChanged = true;
    const auto changed =
        openscpui::hostKeyPromptText(prompt, QStringLiteral("Menlo"));
    test.check(changed.warning && changed.question.contains(prompt.host) &&
                   changed.details.contains(
                       QStringLiteral("SHA256:9QkT&lt;x&gt;q4dX")),
               "a changed key should warn and keep its new fingerprint");
}

} // namespace

int main(int argc, char **argv) {
    openscp::test::TestHarness harness("connection coordinator");
    return harness.runWithApplication<QCoreApplication>(argc, argv);
}
