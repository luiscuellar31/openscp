#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/common/AppSettings.hpp"
#include "widgets/common/AppIcon.hpp"
#include "widgets/common/PaletteIcon.hpp"
#include "widgets/files/FileIcons.hpp"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QSettings>
#include <QSize>

#include <string>

namespace {

using openscp::testsupport::TemporaryDir;
using openscpui::AppIconStyle;

constexpr AppIconStyle kStyles[] = {
    AppIconStyle::Standard, AppIconStyle::MacosLight, AppIconStyle::MacosDark};

OPENSCP_TEST(testStyleKeysReadBack, test) {
    for (const AppIconStyle style : kStyles) {
        test.check(openscpui::appIconStyleFromKey(
                       openscpui::appIconStyleKey(style)) == style,
                   "each style should read back from the value it saves");
    }
}

OPENSCP_TEST(testUnknownStyleReadsAsDefault, test) {
    for (const QString &key : {QString(), QStringLiteral("macos-blue"),
                               QStringLiteral("Standard")}) {
        test.check(openscpui::appIconStyleFromKey(key) ==
                       openscpui::defaultAppIconStyle(),
                   "a missing or unknown value should read as the default");
    }
}

OPENSCP_TEST(testDefaultStyleFollowsPlatform, test) {
#ifdef Q_OS_MACOS
    test.check(openscpui::defaultAppIconStyle() == AppIconStyle::MacosLight,
               "macOS should start with the light tile");
#else
    test.check(openscpui::defaultAppIconStyle() == AppIconStyle::Standard,
               "other platforms should start with the standard icon");
#endif
}

OPENSCP_TEST(testSavedStyle, test) {
    TemporaryDir directory;
    QSettings settings(directory.filePath(QStringLiteral("settings.ini")),
                       QSettings::IniFormat);

    test.check(openscpui::savedAppIconStyle(settings) ==
                   openscpui::defaultAppIconStyle(),
               "without a saved choice the default style should apply");
    settings.setValue(openscpui::settingskeys::kUiAppIconStyle,
                      openscpui::appIconStyleKey(AppIconStyle::MacosDark));
    test.check(openscpui::savedAppIconStyle(settings) ==
                   AppIconStyle::MacosDark,
               "the saved choice should apply");
}

OPENSCP_TEST(testEveryStyleHasItsArtwork, test) {
    // QIcon skips a file it cannot read, so a missing size would not be
    // available.
    for (const AppIconStyle style : kStyles) {
        const QList<QSize> sizes = openscpui::appIcon(style).availableSizes();
        for (const int size : {16, 24, 32, 48, 64, 128, 256, 512}) {
            test.check(sizes.contains(QSize(size, size)),
                       "each style should embed its artwork at every size");
        }
    }
}

OPENSCP_TEST(testALargeIconIsSharpAfterASmallOne, test) {
    // The window asks for the small ones first. On a screen at 200 %, the About
    // dialog then got one of 32 pixels.
    const QIcon icon = openscpui::appIcon(AppIconStyle::Standard);
    test.check(icon.pixmap(QSize(16, 16), 2.0).width() == 32,
               "a small icon should have the pixels that the screen shows");
    test.check(icon.pixmap(QSize(96, 96), 2.0).width() == 192,
               "a large one should have them too, whatever was asked before");
}

bool writeSquare(const QString &path, const char *fill) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) &&
           file.write(QByteArray("<svg xmlns=\"http://www.w3.org/2000/svg\" "
                                 "viewBox=\"0 0 8 8\"><rect width=\"8\" "
                                 "height=\"8\" fill=\"") +
                      fill + "\"/></svg>") > 0;
}

QColor centerOf(const QPixmap &pixmap) {
    const QImage image = pixmap.toImage();
    return image.pixelColor(image.width() / 2, image.height() / 2);
}

OPENSCP_TEST(testActionIconsTakeTheThemesTextColor, test) {
    TemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("square.svg"));
    test.check(writeSquare(path, "currentColor"), "the icon needs its file");
    const QPalette original = QGuiApplication::palette();
    QPalette palette = original;
    palette.setColor(QPalette::Active, QPalette::WindowText,
                     QColor(0xc0, 0, 0));
    palette.setColor(QPalette::Disabled, QPalette::WindowText,
                     QColor(0x80, 0x80, 0x80));
    QGuiApplication::setPalette(palette);

    const QIcon icon = openscpui::paletteIcon(path);
    test.check(centerOf(icon.pixmap(QSize(16, 16))) == QColor(0xc0, 0, 0),
               "an icon should take the text color");
    test.check(centerOf(icon.pixmap(QSize(16, 16), QIcon::Disabled)) ==
                   QColor(0x80, 0x80, 0x80),
               "a disabled icon should take the disabled text color");
    palette.setColor(QPalette::Active, QPalette::WindowText,
                     QColor(0, 0, 0xc0));
    QGuiApplication::setPalette(palette);
    test.check(centerOf(icon.pixmap(QSize(16, 16))) == QColor(0, 0, 0xc0),
               "another theme should draw the icon in its own text color");
    const QPixmap sharp = icon.pixmap(QSize(16, 16), 2.0);
    test.check(sharp.size() == QSize(32, 32) &&
                   qFuzzyCompare(sharp.devicePixelRatio(), 2.0),
               "a dense screen should get the icon at its own resolution");
    // As the lists and the buttons paint it.
    QPixmap row(QSize(32, 32));
    row.setDevicePixelRatio(2.0);
    row.fill(Qt::white);
    {
        QPainter painter(&row);
        icon.paint(&painter, QRect(4, 4, 8, 8));
    }
    const QImage painted = row.toImage();
    test.check(painted.pixelColor(8, 8) == QColor(0, 0, 0xc0) &&
                   painted.pixelColor(23, 23) == QColor(0, 0, 0xc0) &&
                   painted.pixelColor(7, 7) == QColor(Qt::white) &&
                   painted.pixelColor(24, 24) == QColor(Qt::white),
               "an icon should fill the place where it is painted, and only "
               "that");
    QGuiApplication::setPalette(original);
}

OPENSCP_TEST(testALargeIconHasADrawingOfItsOwn, test) {
    TemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("square.svg"));
    test.check(
        writeSquare(path, "#c00000") &&
            writeSquare(directory.filePath(QStringLiteral("square-32.svg")),
                        "#0000c0"),
        "the icon needs its files");
    const QIcon icon = openscpui::paletteIcon(path);
    const QColor small(0xc0, 0, 0);
    test.check(centerOf(icon.pixmap(QSize(16, 16))) == small &&
                   centerOf(icon.pixmap(QSize(16, 16), 2.0)) == small,
               "a small icon should stay the same on a dense screen");
    test.check(centerOf(icon.pixmap(QSize(32, 32))) == QColor(0, 0, 0xc0),
               "a large one should not be the small one made bigger");
}

OPENSCP_TEST(testOnlyALargeIconShowsItsCount, test) {
    TemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("square.svg"));
    test.check(writeSquare(path, "#c00000"), "the icon needs its file");
    const auto picture = [&path](int size, int count) {
        return openscpui::paletteIcon(path, count)
            .pixmap(QSize(size, size))
            .toImage();
    };
    test.check(picture(32, 3) != picture(32, 0) &&
                   picture(32, 3) != picture(32, 4),
               "a large icon should show its number");
    test.check(picture(16, 3) == picture(16, 0),
               "a small one has no room for it");
}

OPENSCP_TEST(testIconsWithTheirOwnColorKeepIt, test) {
    TemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("star.svg"));
    test.check(writeSquare(path, "#edd400"), "the icon needs its file");
    // On macOS the text lets some of the background through.
    const QPalette original = QGuiApplication::palette();
    QPalette palette = original;
    palette.setColor(QPalette::Active, QPalette::WindowText,
                     QColor(0, 0, 0, 0xd8));
    QGuiApplication::setPalette(palette);
    const QIcon icon = openscpui::paletteIcon(path);
    test.check(centerOf(icon.pixmap(QSize(16, 16))) == QColor(0xed, 0xd4, 0x00),
               "an icon with its own color should keep it");
    const QColor disabled =
        centerOf(icon.pixmap(QSize(16, 16), QIcon::Disabled));
    test.check(disabled.saturation() == 0 && disabled.alpha() > 0 &&
                   disabled.alpha() < 0x80,
               "a disabled one should fade and lose its color");
    QGuiApplication::setPalette(original);
    test.check(openscpui::paletteIcon(
                   directory.filePath(QStringLiteral("missing.svg")))
                   .isNull(),
               "a missing file should give no icon");
}

QImage pictureOf(const QIcon &icon) {
    return icon.pixmap(QSize(16, 16)).toImage();
}

OPENSCP_TEST(testFilesShowTheIconOfTheirKind, test) {
    const auto picture = [](const char *name) {
        return pictureOf(
            openscpui::fileIcon(QString::fromLatin1(name), false, false));
    };
    const QImage unknown = picture("data.xyz");
    const QImage folder =
        pictureOf(openscpui::fileIcon(QStringLiteral("src"), true, false));
    test.check(!unknown.isNull() && !folder.isNull() && folder != unknown,
               "a folder and an unknown file should have their icons");
    for (const char *name : {"notes.txt", "index.html", "deploy.sh", "app.json",
                             "sales.csv", "manual.pdf", "photo.png", "song.mp3",
                             "video.mp4", "backup.tar.gz", "server.pem"}) {
        const QImage kind = picture(name);
        test.check(!kind.isNull() && kind != unknown,
                   std::string(name) + " should have the icon of its kind");
    }
    test.check(picture("PHOTO.PNG") == picture("photo.png"),
               "the case of an extension should not matter");
    const QImage fileLink = pictureOf(
        openscpui::fileIcon(QStringLiteral("notes.txt"), false, true));
    const QImage folderLink =
        pictureOf(openscpui::fileIcon(QStringLiteral("src"), true, true));
    test.check(!fileLink.isNull() && !folderLink.isNull() &&
                   fileLink != picture("notes.txt") && folderLink != folder &&
                   fileLink != folderLink,
               "a link should tell itself from what it leads to");
}

OPENSCP_TEST(testLocalFilesShowTheSameIcons, test) {
    const TemporaryDir directory;
    const QDir root(directory.path());
    QFile file(root.filePath(QStringLiteral("manual.pdf")));
    // On Windows, Qt makes a shortcut, which has to be named as one.
    const QString link = root.filePath(QStringLiteral("manual.lnk"));
    test.check(root.mkdir(QStringLiteral("src")) &&
                   file.open(QIODevice::WriteOnly) && file.link(link),
               "the icons need a folder, a file and a link");
    const openscpui::LocalFileIcons icons;
    const auto same = [&](const QString &path, const char *name, bool isDir,
                          bool isLink) {
        return pictureOf(icons.icon(QFileInfo(path))) ==
               pictureOf(openscpui::fileIcon(QString::fromLatin1(name), isDir,
                                             isLink));
    };
    test.check(
        same(file.fileName(), "manual.pdf", false, false) &&
            same(root.filePath(QStringLiteral("src")), "src", true, false) &&
            same(link, "manual.lnk", false, true),
        "a local entry should show what a remote one like it shows");
}

} // namespace

int main(int argc, char **argv) {
    openscp::test::TestHarness harness("application icon");
    return harness.runWithApplication<QGuiApplication>(argc, argv);
}
