#include "widgets/files/FileIcons.hpp"

#include "logic/common/LocalLinks.hpp"
#include "widgets/common/PaletteIcon.hpp"

#include <QFileInfo>
#include <QHash>
#include <QStringList>

namespace openscpui {
namespace {

QIcon embeddedIcon(const char *name) {
    return paletteIcon(
        QStringLiteral(":/assets/icons/%1.svg").arg(QLatin1String(name)));
}

// Complete once built and never changed, since Qt's model of the local files
// asks for icons from threads of its own.
class Icons {
    public:
    Icons() {
        add("file-text", "txt md rst log rtf doc docx odt pages tex");
        add("file-code", "html htm css scss js mjs ts tsx jsx php py rb go rs "
                         "c h cc cpp cxx hpp java kt swift cs lua sql vue");
        add("file-script", "sh bash zsh fish bat cmd ps1 command");
        add("file-config", "json yaml yml toml ini conf cfg env xml plist "
                           "properties htaccess lock");
        add("file-sheet", "csv tsv xls xlsx ods numbers");
        add("file-pdf", "pdf");
        add("file-image", "png jpg jpeg gif webp svg bmp tif tiff heic ico "
                          "psd avif");
        add("file-audio", "mp3 wav flac ogg m4a aac opus aiff");
        add("file-video", "mp4 mov mkv avi webm m4v mpg mpeg");
        add("file-archive", "zip tar gz tgz bz2 xz zst 7z rar dmg pkg deb rpm "
                            "iso jar war");
        add("file-key", "pem key pub crt cer p12 pfx asc gpg ppk");
    }

    QIcon icon(const QString &name, bool isDir, bool isLink) const {
        if (isLink)
            return isDir ? folderLink_ : fileLink_;
        if (isDir)
            return folder_;
        return byExtension_.value(QFileInfo(name).suffix().toLower(), file_);
    }

    private:
    void add(const char *iconName, const char *extensions) {
        const QIcon icon = embeddedIcon(iconName);
        const QStringList each =
            QString::fromLatin1(extensions).split(QLatin1Char(' '));
        for (const QString &extension : each)
            byExtension_.insert(extension, icon);
    }

    QHash<QString, QIcon> byExtension_;
    QIcon file_ = embeddedIcon("file");
    QIcon fileLink_ = embeddedIcon("file-link");
    QIcon folder_ = embeddedIcon("folder");
    QIcon folderLink_ = embeddedIcon("folder-link");
};

} // namespace

QIcon fileIcon(const QString &name, bool isDir, bool isLink) {
    static const Icons icons;
    return icons.icon(name, isDir, isLink);
}

QIcon LocalFileIcons::icon(IconType type) const {
    return fileIcon(QString(), type != File, false);
}

QIcon LocalFileIcons::icon(const QFileInfo &info) const {
    // Qt counts shortcuts and aliases as links, but not junctions.
    return fileIcon(info.fileName(), info.isDir(),
                    info.isSymLink() || isLocalLink(info));
}

} // namespace openscpui
