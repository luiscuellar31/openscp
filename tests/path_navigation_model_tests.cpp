#include "TestHarness.hpp"
#include "logic/navigation/PathNavigationModel.hpp"

#include <QCoreApplication>
#include <QDir>

namespace {

using openscpui::PathFlavor;

OPENSCP_TEST(testRemoteSegments, test) {
    const auto segments = openscpui::buildPathSegments(
        QStringLiteral("//srv/./releases/../incoming/nightly"),
        PathFlavor::Remote);
    test.check(segments.size() == 4,
               "remote path should include root and every normalized segment");
    test.check(segments.at(0).label == QStringLiteral("/") &&
                   segments.at(0).target == QStringLiteral("/"),
               "remote segments should start at logical root");
    test.check(segments.at(2).label == QStringLiteral("incoming") &&
                   segments.at(2).target == QStringLiteral("/srv/incoming"),
               "remote parent segment should retain its complete target");
    test.check(segments.back().target ==
                   QStringLiteral("/srv/incoming/nightly"),
               "remote current segment should target the normalized path");
    const QString normalized = segments.back().target;
    const auto &incoming = segments.at(2);
    test.check(normalized.mid(incoming.displayStart,
                              incoming.displayEnd - incoming.displayStart) ==
                   incoming.label,
               "remote segment ranges should map to the flat path text");
}

OPENSCP_TEST(testLocalSegments, test) {
    const QString path = QDir::cleanPath(
        QDir::tempPath() + QStringLiteral("/openscp/navigation/deep"));
    const auto segments = openscpui::buildPathSegments(path, PathFlavor::Local);
#ifdef Q_OS_WIN
    test.check(!segments.isEmpty() &&
                   (segments.front().target.endsWith(QStringLiteral(":/")) ||
                    segments.front().target.startsWith(QStringLiteral("//"))),
               "local Windows segments should start at a drive or share root");
#else
    test.check(!segments.isEmpty() &&
                   segments.front().target == QStringLiteral("/"),
               "local POSIX segments should start at filesystem root");
#endif
    test.check(segments.back().label == QStringLiteral("deep") &&
                   segments.back().target == path,
               "local current segment should preserve the complete path");
    test.check(segments.at(segments.size() - 2).target ==
                   QDir::cleanPath(path + QStringLiteral("/..")),
               "local parent segment should navigate exactly one level up");
    const auto &current = segments.back();
    test.check(path.mid(current.displayStart,
                        current.displayEnd - current.displayStart) ==
                   current.label,
               "local segment ranges should map to the flat path text");
}

OPENSCP_TEST(testEmptyLocalPathUsesHome, test) {
    const auto segments =
        openscpui::buildPathSegments(QString(), PathFlavor::Local);
    test.check(!segments.isEmpty() &&
                   segments.back().target == QDir::cleanPath(QDir::homePath()),
               "an empty local path should resolve to the user's home folder");
}

OPENSCP_TEST(testHomeFolderIsShownByName, test) {
    const QString home = QStringLiteral("/users/ana");
    const auto shorten = [&home](QString &text, const QString &name) {
        // Remote paths look the same on every system.
        auto segments = openscpui::buildPathSegments(text, PathFlavor::Remote);
        openscpui::shortenHome(segments, text, home, name);
        return segments;
    };
    // A name shorter and one longer than the way to the folder.
    for (const QString &name :
         {QStringLiteral("Home"), QStringLiteral("Home-Verzeichnis")}) {
        QString text = QStringLiteral("/users/ana/docs/2026");
        const auto segments = shorten(text, name);
        test.check(text == name + QStringLiteral("/docs/2026") &&
                       segments.size() == 3 && segments.front().target == home,
                   "the way to the home folder should become one segment");
        for (const auto &part : segments) {
            test.check(text.mid(part.displayStart,
                                part.displayEnd - part.displayStart) ==
                           part.label,
                       "each segment should keep its place in the text");
        }
        test.check(segments.back().target ==
                       QStringLiteral("/users/ana/docs/2026"),
                   "a segment should still lead to the complete path");
    }
    for (const QString &outside :
         {QStringLiteral("/users"), QStringLiteral("/users/anabel/docs")}) {
        QString text = outside;
        const auto segments = shorten(text, QStringLiteral("Home"));
        test.check(text == outside &&
                       segments.front().target == QStringLiteral("/"),
                   "a path outside the home folder should stay complete");
    }
}

} // namespace

int main(int argc, char **argv) {
    openscp::test::TestHarness harness("path navigation model");
    return harness.runWithApplication<QCoreApplication>(argc, argv);
}
