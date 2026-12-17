// Small UI time helpers shared across views/dialogs.
#pragma once
#include <QDateTime>
#include <QLocale>
#include <QString>

namespace openscpui {

inline qint64 resolvedNow(qint64 nowMs) {
    return nowMs >= 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
}

// How the system writes a short date and time, so 12/24h and date formats
// match OS preferences. It is read once: macOS takes 0.15 ms to answer, and
// asking for each row took most of the time of painting a panel.
struct ShortTimeStyle {
    QLocale locale;
    QString format;
};

inline const ShortTimeStyle &systemShortTimeStyle() {
    static const ShortTimeStyle style = [] {
        const QLocale system = QLocale::system();
        const QString format = system.dateTimeFormat(QLocale::ShortFormat);
#ifdef Q_OS_MACOS
        // The system locale would ask again for each AM or PM.
        return ShortTimeStyle{QLocale(system.language(), system.territory()),
                              format};
#else
        return ShortTimeStyle{system, format};
#endif
    }();
    return style;
}

// Format a QDateTime (assumed to be in local time unless specified) for
// user-facing display in the short format of the system.
inline QString localShortTime(const QDateTime &dt) {
    if (!dt.isValid())
        return QStringLiteral("—");
    const ShortTimeStyle &style = systemShortTimeStyle();
    return style.locale.toString(dt, style.format);
}

// Overload for epoch seconds, shown in LOCAL time.
inline QString localShortTime(quint64 secs) {
    if (secs == 0)
        return QStringLiteral("—");
    return localShortTime(
        QDateTime::fromSecsSinceEpoch(static_cast<qint64>(secs)));
}

} // namespace openscpui
