#include "logic/connections/SessionHealthMonitor.hpp"

#include "logic/common/TimeUtils.hpp"

#include <QCoreApplication>
#include <QGuiApplication>

#include <algorithm>
#include <utility>

namespace openscpui {
namespace {

constexpr int kMinimumIntervalMs = 60 * 1000;
constexpr qint64 kRecentActivityMs = 60 * 1000;
constexpr qint64 kResumeProbeThresholdMs = 60 * 1000;

} // namespace

SessionHealthMonitor::SessionHealthMonitor(QObject *parent) : QObject(parent) {
    timer_.setSingleShot(false);
    timer_.setInterval(10 * 60 * 1000);
    connect(&timer_, &QTimer::timeout, this,
            [this] { (void)requestProbe(false); });

    auto *application =
        qobject_cast<QGuiApplication *>(QCoreApplication::instance());
    if (application) {
        connect(application, &QGuiApplication::applicationStateChanged, this,
                [this](Qt::ApplicationState state) {
                    handleApplicationState(state);
                });
    }
}

void SessionHealthMonitor::setCallbacks(Callbacks callbacks) {
    callbacks_ = std::move(callbacks);
}

void SessionHealthMonitor::setInterval(int milliseconds) {
    timer_.setInterval(std::max(milliseconds, kMinimumIntervalMs));
}

int SessionHealthMonitor::interval() const noexcept {
    return timer_.interval();
}

void SessionHealthMonitor::start() {
    if (running_)
        return;
    running_ = true;
    inactiveSinceMs_ = 0;
    if (!timer_.isActive())
        timer_.start();
}

void SessionHealthMonitor::stop() {
    running_ = false;
    timer_.stop();
    inactiveSinceMs_ = 0;
    if (activeJobId_ != 0 && callbacks_.cancelProbe)
        callbacks_.cancelProbe(activeJobId_);
    activeJobId_ = 0;
    lastSuccessfulActivityAtMs_ = 0;
}

bool SessionHealthMonitor::isRunning() const noexcept {
    return running_;
}

void SessionHealthMonitor::recordActivity(qint64 nowMs) {
    lastSuccessfulActivityAtMs_ = resolvedNow(nowMs);
}

bool SessionHealthMonitor::requestProbe(bool force, qint64 nowMs) {
    if (!running_ || activeJobId_ != 0 || !callbacks_.submitProbe)
        return false;
    if (callbacks_.canProbe && !callbacks_.canProbe())
        return false;

    const qint64 now = resolvedNow(nowMs);
    if (!force && lastSuccessfulActivityAtMs_ > 0 &&
        now - lastSuccessfulActivityAtMs_ < kRecentActivityMs) {
        return false;
    }

    QString path = callbacks_.probePath ? callbacks_.probePath() : QString();
    if (path.isEmpty())
        path = QStringLiteral("/");
    activeJobId_ = callbacks_.submitProbe(path);
    return activeJobId_ != 0;
}

bool SessionHealthMonitor::completeProbe(quint64 jobId, ProbeOutcome outcome,
                                         const openscp::RemoteError &error,
                                         qint64 nowMs) {
    if (jobId == 0 || jobId != activeJobId_)
        return false;

    activeJobId_ = 0;
    if (outcome == ProbeOutcome::Succeeded)
        recordActivity(nowMs);
    else if (outcome == ProbeOutcome::Failed && callbacks_.probeFailed)
        callbacks_.probeFailed(error);
    return true;
}

void SessionHealthMonitor::handleApplicationState(Qt::ApplicationState state,
                                                  qint64 nowMs) {
    if (!running_)
        return;
    const qint64 now = resolvedNow(nowMs);
    if (state != Qt::ApplicationActive) {
        if (inactiveSinceMs_ <= 0)
            inactiveSinceMs_ = now;
        return;
    }
    if (inactiveSinceMs_ <= 0)
        return;

    const qint64 inactiveMs = now - inactiveSinceMs_;
    inactiveSinceMs_ = 0;
    if (inactiveMs >= kResumeProbeThresholdMs)
        (void)requestProbe(true, now);
}

bool SessionHealthMonitor::hasProbeInFlight() const noexcept {
    return activeJobId_ != 0;
}

quint64 SessionHealthMonitor::activeJobId() const noexcept {
    return activeJobId_;
}

} // namespace openscpui
