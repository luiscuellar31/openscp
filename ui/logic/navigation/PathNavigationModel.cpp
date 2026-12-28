#include "logic/navigation/PathNavigationModel.hpp"

#include "logic/navigation/RemotePath.hpp"

#include <QDir>
#include <QFileInfo>
#include <QStringList>

#include <algorithm>

namespace openscpui {
namespace {

void appendDescendants(QVector<PathSegment> &segments, QString target,
                       const QStringList &parts, qsizetype firstPart = 0) {
    for (qsizetype index = firstPart; index < parts.size(); ++index) {
        if (!target.endsWith(QLatin1Char('/')))
            target += QLatin1Char('/');
        const qsizetype displayStart = target.size();
        target += parts.at(index);
        segments.push_back(
            {parts.at(index), target, displayStart, target.size()});
    }
}

QVector<PathSegment> buildRemoteSegments(const QString &path) {
    const QString normalized = normalizeRemotePath(path);
    QVector<PathSegment> segments{
        {QStringLiteral("/"), QStringLiteral("/"), 0, 1}};
    appendDescendants(segments, QStringLiteral("/"),
                      normalized.split(QLatin1Char('/'), Qt::SkipEmptyParts));
    return segments;
}

QVector<PathSegment> buildLocalSegments(const QString &path) {
    QString normalized = QDir::fromNativeSeparators(path);
    if (normalized.isEmpty())
        normalized = QDir::homePath();
    if (!QFileInfo(normalized).isAbsolute())
        normalized = QDir::current().absoluteFilePath(normalized);
    normalized = QDir::cleanPath(normalized);

    QVector<PathSegment> segments;
#ifdef Q_OS_WIN
    if (normalized.startsWith(QStringLiteral("//"))) {
        const QStringList parts =
            normalized.mid(2).split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (parts.size() >= 2) {
            const QString shareRoot =
                QStringLiteral("//%1/%2").arg(parts.at(0), parts.at(1));
            segments.push_back({shareRoot, shareRoot, 0, shareRoot.size()});
            appendDescendants(segments, shareRoot, parts, 2);
            return segments;
        }
    }
    if (normalized.size() >= 2 && normalized.at(1) == QLatin1Char(':')) {
        const QString drive = normalized.left(2);
        const QString driveRoot = drive + QLatin1Char('/');
        segments.push_back({drive, driveRoot, 0, drive.size()});
        appendDescendants(
            segments, driveRoot,
            normalized.mid(2).split(QLatin1Char('/'), Qt::SkipEmptyParts));
        return segments;
    }
#endif

    segments.push_back({QStringLiteral("/"), QStringLiteral("/"), 0, 1});
    appendDescendants(segments, QStringLiteral("/"),
                      normalized.split(QLatin1Char('/'), Qt::SkipEmptyParts));
    return segments;
}

} // namespace

QVector<PathSegment> buildPathSegments(const QString &path, PathFlavor flavor) {
    return flavor == PathFlavor::Remote ? buildRemoteSegments(path)
                                        : buildLocalSegments(path);
}

void shortenHome(QVector<PathSegment> &segments, QString &text,
                 const QString &home, const QString &name) {
    const auto found = std::find_if(
        segments.begin(), segments.end(),
        [&home](const PathSegment &part) { return part.target == home; });
    // A home folder at the root, as of a service, leaves nothing to shorten.
    if (found == segments.begin() || found == segments.end())
        return;
    const qsizetype cut = found->displayEnd - name.size();
    text = name + text.mid(found->displayEnd);
    segments.erase(segments.begin(), found);
    for (PathSegment &part : segments) {
        part.displayStart -= cut;
        part.displayEnd -= cut;
    }
    segments.front().label = name;
    segments.front().displayStart = 0;
}

} // namespace openscpui
