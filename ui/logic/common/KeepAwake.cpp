#include "logic/common/KeepAwake.hpp"

#include <QtGlobal>

#if defined(Q_OS_MACOS)
#include <IOKit/pwr_mgt/IOPMLib.h>
#elif defined(Q_OS_WIN)
#include <windows.h>
#else
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QVariantMap>
#endif

namespace openscpui {

void (*keepComputerAwake)(bool) = [](bool awake) {
    static bool keeping = false;
    if (awake == keeping)
        return;
    keeping = awake;
#if defined(Q_OS_MACOS)
    static IOPMAssertionID assertion = kIOPMNullAssertionID;
    if (awake) {
        (void)IOPMAssertionCreateWithName(
            kIOPMAssertPreventUserIdleSystemSleep, kIOPMAssertionLevelOn,
            CFSTR("OpenSCP is transferring files"), &assertion);
    } else {
        (void)IOPMAssertionRelease(assertion);
    }
#elif defined(Q_OS_WIN)
    (void)SetThreadExecutionState(awake ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED
                                        : ES_CONTINUOUS);
#else
    // The desktop drops the request when the connection that made it closes.
    const QString connection = QStringLiteral("openscp-keep-awake");
    if (!awake) {
        QDBusConnection::disconnectFromBus(connection);
        return;
    }
    constexpr uint kNoSuspend = 4;
    QDBusMessage request = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.portal.Desktop"),
        QStringLiteral("/org/freedesktop/portal/desktop"),
        QStringLiteral("org.freedesktop.portal.Inhibit"),
        QStringLiteral("Inhibit"));
    request << QString() << kNoSuspend
            << QVariantMap{{QStringLiteral("reason"),
                            QCoreApplication::translate("MainWindow",
                                                        "Transferring files")}};
    (void)QDBusConnection::connectToBus(QDBusConnection::SessionBus, connection)
        .send(request);
#endif
};

} // namespace openscpui
