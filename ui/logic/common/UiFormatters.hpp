// Shared formatting for sizes, percentages, transfer rates and times.
#pragma once

#include <QString>
#include <QtCore/qglobal.h>

#include <limits>
#include <type_traits>

// In kB, MB or GB, as the user's language writes them.
[[nodiscard]] QString formatByteSize(quint64 bytes);
// With every byte counted.
[[nodiscard]] QString formatExactByteSize(quint64 bytes);
[[nodiscard]] QString formatPercent(int percent);
[[nodiscard]] QString formatTransferRate(double kibibytesPerSecond);
// A negative time is not known.
[[nodiscard]] QString formatTimeLeft(int seconds);

// tr() takes the count that picks a plural form as an int; a larger count
// reads as the largest.
template <typename Count> [[nodiscard]] int pluralCount(Count count) {
    static_assert(std::is_integral_v<Count>, "a plural count is an integer");
    if (count <= 0)
        return 0;
    return static_cast<quint64>(count) >
                   static_cast<quint64>(std::numeric_limits<int>::max())
               ? std::numeric_limits<int>::max()
               : static_cast<int>(count);
}
