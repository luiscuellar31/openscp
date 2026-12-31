#include "logic/common/UiFormatters.hpp"

#include <QCoreApplication>
#include <QLocale>

#include <algorithm>

QString formatByteSize(quint64 bytes) {
    const auto size = static_cast<qint64>(std::min(
        bytes, static_cast<quint64>(std::numeric_limits<qint64>::max())));
    double value = static_cast<double>(size);
    while (value >= 1024.0)
        value /= 1024.0;
    // A decimal tells 1.5 MB from 1.9 MB, but adds nothing to 48 MB.
    const int decimals = value < 9.95 ? 1 : 0;
    return QLocale().formattedDataSize(size, decimals,
                                       QLocale::DataSizeTraditionalFormat);
}

QString formatExactByteSize(quint64 bytes) {
    return QCoreApplication::translate("MainWindow", "%1 bytes")
        .arg(QLocale().toString(bytes));
}

QString formatPercent(int percent) {
    return QCoreApplication::translate("MainWindow", "%1%").arg(percent);
}

QString formatTransferRate(double kibibytesPerSecond) {
    if (kibibytesPerSecond <= 0.0)
        return QString::fromUtf8("—");
    const auto bytesPerSecond =
        static_cast<quint64>(kibibytesPerSecond * 1024.0);
    return formatByteSize(bytesPerSecond) + QStringLiteral("/s");
}

QString formatTimeLeft(int seconds) {
    if (seconds < 0)
        return QString::fromUtf8("—");
    const auto twoParts = [](int first, const char *firstUnit, int second,
                             const char *secondUnit) {
        return QStringLiteral("%1 %2 %3 %4")
            .arg(first)
            .arg(QLatin1String(firstUnit))
            .arg(second, 2, 10, QLatin1Char('0'))
            .arg(QLatin1String(secondUnit));
    };
    if (seconds >= 3600)
        return twoParts(seconds / 3600, "h", seconds % 3600 / 60, "min");
    if (seconds >= 60)
        return twoParts(seconds / 60, "min", seconds % 60, "s");
    return QStringLiteral("%1 s").arg(seconds);
}
