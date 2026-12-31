// The icon of each kind of file, the same in the local and remote panels.
#pragma once

#include <QAbstractFileIconProvider>
#include <QIcon>
#include <QString>

namespace openscpui {

// Goes by the extension of the name alone: the file may be on a server.
QIcon fileIcon(const QString &name, bool isDir, bool isLink);

// Gives those icons to Qt's model of the local files.
class LocalFileIcons final : public QAbstractFileIconProvider {
    public:
    QIcon icon(IconType type) const override;
    QIcon icon(const QFileInfo &info) const override;
};

} // namespace openscpui
