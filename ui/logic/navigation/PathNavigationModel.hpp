// Pure helpers used by the path navigation widget and its unit tests.
#pragma once

#include <QString>
#include <QVector>

namespace openscpui {

enum class PathFlavor { Local, Remote };

struct PathSegment {
    QString label;
    QString target;
    qsizetype displayStart = 0;
    qsizetype displayEnd = 0;
};

[[nodiscard]] QVector<PathSegment> buildPathSegments(const QString &path,
                                                     PathFlavor flavor);

// Joins the segments that lead to the `home` folder into one called `name`,
// also in the `text` they are shown as. Leaves alone a path outside of it.
void shortenHome(QVector<PathSegment> &segments, QString &text,
                 const QString &home, const QString &name);

} // namespace openscpui
