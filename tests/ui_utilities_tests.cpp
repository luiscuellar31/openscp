#include "PlatformTestSupport.hpp"
#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "TestTrash.hpp"
#include "logic/common/ActionReport.hpp"
#include "logic/common/AppSettings.hpp"
#include "logic/common/MainWindowSharedUtils.hpp"
#include "logic/common/RowSelection.hpp"
#include "logic/common/StagingStore.hpp"
#include "logic/common/TimeUtils.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/navigation/RemotePath.hpp"
#include "logic/remote/RemoteModel.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#ifdef __APPLE__
#include <QProcess>
#endif
#include <QSettings>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTranslator>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <sys/xattr.h>
#endif

namespace {

using openscp::testsupport::TemporaryDir;
using openscp::testsupport::TestTrash;

OPENSCP_TEST(testRemotePaths, test) {
    test.check(normalizeRemotePath(QString()) == QStringLiteral("/"),
               "an empty remote path should normalize to root");
    test.check(normalizeRemotePath(QStringLiteral("folder\\child")) ==
                   QStringLiteral("/folder/child"),
               "remote paths should normalize both separator styles");
    test.check(normalizeRemotePath(QStringLiteral("/one/./two/../three")) ==
                   QStringLiteral("/one/three"),
               "dot segments should be resolved");
    test.check(normalizeRemotePath(QStringLiteral("../../outside")) ==
                   QStringLiteral("/outside"),
               "remote paths should remain confined to the logical root");
    test.check(joinRemotePath(QStringLiteral("/base"), QStringLiteral("a/b")) ==
                   QStringLiteral("/base/a/b"),
               "joining should accept a safe relative path");
    test.check(joinRemotePath(QStringLiteral("/base"),
                              QStringLiteral("../b")) == QStringLiteral("/b"),
               "joining should normalize traversal segments");
    // Without its spaces, deleting "report " would delete "report".
    test.check(
        joinRemotePath(QStringLiteral("/base"), QStringLiteral("report ")) ==
                QStringLiteral("/base/report ") &&
            joinRemotePath(QStringLiteral("/base"), QStringLiteral(" ")) ==
                QStringLiteral("/base/ "),
        "spaces at the end of a name should be kept");
}

OPENSCP_TEST(testRemoteEntryNameSafety, test) {
    test.check(isSafeRemoteEntryName(QStringLiteral("report.txt")),
               "ordinary remote entry names should be accepted");
    test.check(isSafeRemoteEntryName(QString::fromUtf8("résumé 2026")),
               "Unicode and spaces should be accepted in remote names");
    for (const QString &name :
         {QString(), QStringLiteral("."), QStringLiteral(".."),
          QStringLiteral("folder/file"), QStringLiteral("folder\\file"),
          QStringLiteral("line\nbreak"), QString(QChar(0x7f))}) {
        test.check(!isSafeRemoteEntryName(name),
                   "unsafe remote entry names should be rejected");
    }
}

OPENSCP_TEST(testByteFormatting, test) {
    const QLocale original;
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
    for (const auto &[bytes, expected] :
         {std::pair<quint64, const char *>{0, "0 bytes"},
          {1023, "1,023 bytes"},
          {1536, "1.5 kB"},
          {10220, "10 kB"},
          {48000000, "46 MB"},
          {5ULL << 30, "5.0 GB"}}) {
        const QString text = formatByteSize(bytes);
        test.check(text == QLatin1String(expected),
                   std::string(expected) + " was " + text.toStdString());
    }
    test.check(
        !formatByteSize(std::numeric_limits<quint64>::max()).startsWith(u'-'),
        "a size that a server makes up should not turn negative");
    test.check(formatExactByteSize(1572864) ==
                   QStringLiteral("1,572,864 bytes"),
               "the exact size should count every byte");
    test.check(formatTransferRate(1.5) == QStringLiteral("1.5 kB/s"),
               "transfer rates should reuse byte-size formatting");
    test.check(formatTransferRate(0.0) == QString::fromUtf8("—"),
               "unknown transfer rates should use an em dash");

    QLocale::setDefault(QLocale(QLocale::Spanish, QLocale::Spain));
    test.check(formatByteSize(1536) == QStringLiteral("1,5 kB"),
               "sizes should use the decimal sign of the user's language");
    QLocale::setDefault(original);
}

// "02:34" read as an hour of the day.
OPENSCP_TEST(testTheTimeLeftNamesItsUnits, test) {
    for (const auto &[seconds, expected] :
         std::initializer_list<std::pair<int, const char *>>{
             {-1, "—"},
             {0, "0 s"},
             {59, "59 s"},
             {60, "1 min 00 s"},
             {154, "2 min 34 s"},
             {3599, "59 min 59 s"},
             {3900, "1 h 05 min"},
             {90000, "25 h 00 min"}}) {
        const QString text = formatTimeLeft(seconds);
        test.check(text == QString::fromUtf8(expected),
                   std::string(expected) + ", not " + text.toStdString());
    }
}

OPENSCP_TEST(testShortTimesReadAsTheSystemWritesThem, test) {
    const QDateTime evening(QDate(2026, 3, 9), QTime(19, 5));
    const QString expected =
        QLocale::system().toString(evening, QLocale::ShortFormat);
    test.check(openscpui::localShortTime(evening) == expected &&
                   openscpui::localShortTime(static_cast<quint64>(
                       evening.toSecsSinceEpoch())) == expected,
               "a time should read as the system writes it: " +
                   openscpui::localShortTime(evening).toStdString());
    test.check(openscpui::localShortTime(QDateTime()) == QStringLiteral("—") &&
                   openscpui::localShortTime(quint64(0)) == QStringLiteral("—"),
               "an unknown time should be a dash");
    test.check(
        openscpui::localShortDate(evening) ==
            QLocale::system().toString(evening.date(), QLocale::ShortFormat),
        "so should a date alone: " +
            openscpui::localShortDate(evening).toStdString());
}

OPENSCP_TEST(testPathDepthOrdering, test) {
    const PathDepthComparator shallowestFirst{.deepestFirst = false};
    test.check(
        shallowestFirst(QStringLiteral("/root"), QStringLiteral("/root/child")),
        "shallow ordering should place parent paths first");
    test.check(
        shallowestFirst(QStringLiteral("/root/a"), QStringLiteral("/root/b")),
        "shallow ordering should break equal-depth ties ascending");

    const PathDepthComparator deepestFirst{.deepestFirst = true};
    test.check(
        deepestFirst(QStringLiteral("/root/child"), QStringLiteral("/root")),
        "deep ordering should place child paths first");
    test.check(
        deepestFirst(QStringLiteral("/root/b"), QStringLiteral("/root/a")),
        "deep ordering should break equal-depth ties descending");
}

OPENSCP_TEST(testLeftOutSummaryHasOneOrder, test) {
    // A drag-out and a folder download each wrote this summary, in their own
    // order and translation context.
    test.check(leftOutSummary({}).isEmpty(),
               "a scan that left nothing out should say nothing");
    test.check(leftOutSummary({.invalidNames = 2, .skippedLinks = 3}) ==
                   QStringLiteral("Left out: 2 items with invalid names, 3 "
                                  "links"),
               "the counts that are zero should be left out");
    test.check(
        leftOutSummary({.invalidNames = 2,
                        .unlistedFolders = 3,
                        .unreadableItems = 4,
                        .skippedLinks = 5,
                        .systemFiles = 6,
                        .depthLimits = 7}) ==
            QStringLiteral(
                "Left out: 2 items with invalid names, 3 folders that could "
                "not be read, 4 items that could not be read, 5 links, 6 "
                "system files, the contents of 7 folders that are too deep"),
        "the counts should keep one order");
}

OPENSCP_TEST(testAFailedConnectionSaysWhatToCheck, test) {
    // What the clients answer when something of the connection is wrong.
    const std::initializer_list<std::pair<const char *, const char *>> cases = {
        {"Could not connect to host/port: TCP connection failed: Connection "
         "refused.",
         "Check the port"},
        {"FTP connect probe failed: Could not connect to server: Failed to "
         "connect to 127.0.0.1:2121 after 0 ms: Could not connect to server",
         "cannot be reached"},
        {"SSH handshake failed: Timed out waiting on socket",
         "did not answer in time"},
        {"getaddrinfo: nodename nor servname provided, or not known",
         "was not found"},
        {"FTP connect probe failed: Could not resolve hostname: Could not "
         "resolve host: server.invalid",
         "was not found"},
        {"Password/kbdint authentication failed (methods: password) [rc_pw=-18,"
         " rc_kbd=-1, errno=-18]",
         "Could not log in"},
        {"FTP connect probe failed: Login denied: Access denied: 530 (server "
         "response 530)",
         "Could not log in"},
        {"WebDAV connect probe failed with HTTP status 401.",
         "Could not log in"},
        {"WebDAV connect probe failed with HTTP status 403.",
         "You do not have permission"},
        {"WebDAV connect probe failed with HTTP status 404.", "WebDAV folder"},
        {"SOCKS5 proxy authentication failed.", "The proxy did not accept"},
        {"No credentials: no key, agent or password is available",
         "has neither"},
        {"Unknown host in known_hosts", "Ask the first time"},
        {"known_hosts does not exist (strict policy)", "Ask the first time"},
        {"known_hosts exists but could not be read, so the host key cannot be "
         "verified",
         "have permission to open it"},
        {"Host key does not match known_hosts (TOFU rejects changed keys)",
         "not the one this computer knows"},
        {"WebDAV PROPFIND failed: SSL peer certificate or SSH remote key was "
         "not OK: certificate is not trusted",
         "does not trust the certificate"},
        {"FTPS connect probe failed: Problem with the SSL CA cert (path? "
         "access rights?): error setting certificate file: /missing.pem",
         "file of trusted certificates"},
        {"FTP connect probe failed: Login denied: CONNECT tunnel failed, "
         "response 407",
         "The proxy did not accept"},
        {"FTP connect probe failed: Login denied: Received HTTP code 407 from "
         "proxy after CONNECT",
         "The proxy did not accept"},
        {"FTPS connect probe failed: Requested SSL level failed (server "
         "response 502)",
         "does not offer FTPS"},
        {"SSH jump tunnel failed before the SSH handshake. ana@gateway: "
         "Permission denied (publickey).",
         "ana@gateway: Permission denied (publickey)."},
        {"SSH handshake failed: Unable to exchange encryption keys",
         "Unable to exchange encryption keys"},
        {"", "Check the server"},
    };
    for (const auto &[raw, expected] : cases) {
        const QString problem = connectionProblem(QString::fromUtf8(raw));
        test.check(problem.contains(QString::fromUtf8(expected)),
                   std::string(raw) +
                       " should be explained: " + problem.toStdString());
    }
}

OPENSCP_TEST(testAFailedOperationSaysWhy, test) {
    using Kind = openscp::RemoteErrorKind;
    const auto told = [](Kind kind, const char *raw, std::int64_t code = 0) {
        openscp::RemoteError error;
        error.kind = kind;
        error.message = raw;
        error.native_code = code;
        return remoteProblem(error, raw, QStringLiteral("It may be full."));
    };
    // The text of the backend only names the call that failed.
    test.check(
        told(Kind::PermissionDenied, "sftp_mkdir failed") ==
                QStringLiteral("You do not have permission on the server.") &&
            told(Kind::NotFound, "Could not open remote file for reading") ==
                QStringLiteral("File or folder does not exist."),
        "the kind of error should say why an operation failed");
    test.check(told(Kind::RemoteIo, "sftp_mkdir failed", 4) ==
                   QStringLiteral("The server gave no reason. It may be full."),
               "a server that gives no reason should not be quoted");
    test.check(told(Kind::RemoteIo, "FTP answered 451: try later", 451) ==
                   QStringLiteral("FTP answered 451: try later"),
               "what a server says should reach the user");
    test.check(
        told(Kind::LocalIo, "Could not safely open local file for "
                            "writing: Permission denied") ==
                QStringLiteral(
                    "You do not have permission on this computer.") &&
            told(Kind::LocalIo, "Could not open local file for "
                                "reading") ==
                QStringLiteral("The file could not be read on this computer."),
        "a problem of this computer should not blame the server");
    // The kind belongs to another call, or OpenSCP already explained it.
    openscp::RemoteError earlier;
    earlier.kind = Kind::NotFound;
    earlier.message = "remote stat failed";
    test.check(remoteProblem(earlier, "It already exists on the server.") ==
                   QStringLiteral("It already exists on the server."),
               "a text that explains itself should stay");
}

OPENSCP_TEST(testLocalRenameUsesTheFilesystemMove, test) {
    TemporaryDir temporary;

    const QString source = temporary.filePath(QStringLiteral("source.txt"));
    const QString destination =
        temporary.filePath(QStringLiteral("destination.txt"));
    QFile sourceFile(source);
    test.check(sourceFile.open(QIODevice::WriteOnly) &&
                   sourceFile.write("payload") == 7,
               "the local rename fixture should be writable");
    sourceFile.close();

    QString error;
    test.check(renameLocalEntry(source, destination, &error) ==
                       LocalRenameResult::Moved &&
                   !QFile::exists(source) && QFile::exists(destination),
               "a same-volume rename should move the entry without copying");

    QFile movedFile(destination);
    test.check(movedFile.open(QIODevice::ReadOnly) &&
                   movedFile.readAll() == QByteArrayLiteral("payload"),
               "a native rename should preserve the file contents");

    const QString missingParentTarget =
        temporary.filePath(QStringLiteral("missing/target.txt"));
    error.clear();
    test.check(renameLocalEntry(destination, missingParentTarget, &error) ==
                       LocalRenameResult::Failed &&
                   QFile::exists(destination) && !error.isEmpty(),
               "non-volume rename failures should preserve the source and "
               "report an error");
}

OPENSCP_TEST(testLocalRemoveKeepsLinkTargets, test) {
    TemporaryDir temporary;

    const QDir root(temporary.path());
    const QString target = root.filePath(QStringLiteral("target"));
    const QString targetFile = root.filePath(QStringLiteral("target/data.txt"));
    test.check(root.mkpath(QStringLiteral("target/sub")),
               "the local remove fixture should create a folder tree");
    QFile data(targetFile);
    test.check(data.open(QIODevice::WriteOnly) && data.write("payload") == 7,
               "the local remove fixture should be writable");
    data.close();

    const QString link = root.filePath(QStringLiteral("link"));
    test.check(openscp::testsupport::createLocalLink(target, link),
               "the local remove fixture should link to the folder");
    test.check(removeLocalEntry(link) && !QFileInfo::exists(link) &&
                   !QFileInfo(link).isSymLink(),
               "removing a folder link should remove the link itself");
    test.check(QFile::exists(targetFile) &&
                   QDir(root.filePath(QStringLiteral("target/sub"))).exists(),
               "removing a folder link should keep the linked folder intact");

    const QString dangling = root.filePath(QStringLiteral("dangling"));
    if (openscp::testsupport::createLocalLink(
            root.filePath(QStringLiteral("missing")), dangling)) {
        test.check(removeLocalEntry(dangling) &&
                       !QFileInfo(dangling).isSymLink(),
                   "removing a dangling link should remove the link");
    } else {
        test.skip("removing a dangling link needs symbolic links");
    }

    const QString outside = root.filePath(QStringLiteral("outside"));
    test.check(root.mkpath(QStringLiteral("outside/kept")) &&
                   openscp::testsupport::createLocalLink(
                       outside, root.filePath(QStringLiteral("target/link"))),
               "the local remove fixture should link out of the tree");
    test.check(removeLocalEntry(target) && !QFileInfo::exists(target),
               "removing a folder should remove its whole tree");
    test.check(QDir(outside + QStringLiteral("/kept")).exists(),
               "a link inside the tree should keep the linked folder intact");
    test.check(removeLocalEntry(target),
               "removing a missing entry should count as removed");
}

std::filesystem::path nativePath(const QString &path) {
    return openscp::testsupport::nativeTestPath(path);
}

bool writeLocalFile(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) &&
           file.write(contents) == contents.size();
}

QByteArray readLocalFile(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

OPENSCP_TEST(testLocalRemoveRefusesWhatNobodyChose, test) {
    TemporaryDir temporary;
    const QDir root(temporary.path());
    const QString home = root.filePath(QStringLiteral("home"));
    const QString data = root.filePath(QStringLiteral("home/data.txt"));
    const bool ready = root.mkpath(QStringLiteral("home/folder")) &&
                       writeLocalFile(data, "payload");
    test.check(ready, "the refused removals should have files to lose");
    if (!ready)
        return;
    const auto refuses = [&](const QString &path) {
        QString error;
        return !removeLocalEntry(path, &error) && !error.isEmpty() &&
               QFile::exists(data);
    };

    // A relative path counts from the folder where the program started, which
    // is the temporary one here.
    const QString startedIn = QDir::currentPath();
    if (QDir::setCurrent(root.path())) {
        for (const char *path : {"", ".", "home", "home/..", "./home"}) {
            test.check(refuses(QString::fromLatin1(path)),
                       std::string("a removal should refuse \"") + path +
                           "\", which is not absolute");
        }
        QDir::setCurrent(startedIn);
    }
    test.check(refuses(root.filePath(QStringLiteral("home/folder/.."))),
               "a removal should refuse a path that climbs");
#ifdef Q_OS_WIN
    test.skip("Windows does not let a test choose the home folder");
#else
    const QByteArray realHome = qgetenv("HOME");
    qputenv("HOME", QFile::encodeName(home));
    test.check(refuses(home), "a removal should refuse the home folder");
    test.check(refuses(root.path()),
               "a removal should refuse a folder that holds the home folder");
    const QString link = root.filePath(QStringLiteral("link"));
    test.check(openscp::testsupport::createLocalLink(home, link) &&
                   removeLocalEntry(link) && QFile::exists(data),
               "a link to the home folder should go alone");
    // Replacing one renamed it first, and then deleted it under that name.
    const QString other = root.filePath(QStringLiteral("other"));
    test.check(root.mkpath(other), "another folder should take its place");
    QString error;
    for (const auto operation : {copyLocalEntry, moveLocalEntry}) {
        test.check(!operation(other, home, error, {}, true) &&
                       error.contains(home) && QFile::exists(data),
                   "nothing should replace the home folder: " +
                       error.toStdString());
    }
    test.check(
        !moveLocalEntry(home, root.filePath(QStringLiteral("moved")), error) &&
            QFile::exists(data),
        "the home folder should not be moved");
    qputenv("HOME", realHome);
#endif
}

OPENSCP_TEST(testLocalTrashTakesTheEntryItself, test) {
    TemporaryDir temporary;
    const QDir root(temporary.path());
    const QDir trash(root.filePath(QStringLiteral("trash")));
    const QString folder = root.filePath(QStringLiteral("folder"));
    const QString data = root.filePath(QStringLiteral("folder/data.txt"));
    const QString link = root.filePath(QStringLiteral("link"));
    const bool ready = root.mkpath(folder) && root.mkpath(trash.path()) &&
                       writeLocalFile(data, "payload") &&
                       openscp::testsupport::createLocalLink(folder, link);
    test.check(ready, "the Trash should have entries to take");
    if (!ready)
        return;

    QString error;
    TestTrash::reset();
    test.check(trashLocalEntry(folder, &error) == LocalTrashResult::Failed &&
                   error.contains(QDir::toNativeSeparators(folder)) &&
                   readLocalFile(data) == "payload",
               "without a Trash the entry should stay: " + error.toStdString());
    moveToSystemTrash = [](const QString &) { return true; };
    test.check(trashLocalEntry(folder) == LocalTrashResult::Failed,
               "an entry that stayed should not count as moved");
    moveToSystemTrash = &TestTrash::take;
#ifndef _WIN32
    if (::geteuid() != 0) {
        const QByteArray holder = QFile::encodeName(folder);
        ::chmod(holder.constData(), 0);
        test.check(trashLocalEntry(data) == LocalTrashResult::Failed,
                   "an entry that cannot be read should not count as moved");
        ::chmod(holder.constData(), 0755);
    }
#endif

    TestTrash::reset(trash.path());
    test.check(trashLocalEntry(link, &error) == LocalTrashResult::Moved &&
                   error.isEmpty() && !QFileInfo(link).isSymLink() &&
                   readLocalFile(data) == "payload",
               "a link should go to the Trash without what it leads to");
    test.check(trashLocalEntry(folder, &error) == LocalTrashResult::Moved &&
                   !QFileInfo::exists(folder) &&
                   readLocalFile(trash.filePath(
                       QStringLiteral("folder/data.txt"))) == "payload",
               "a folder should go to the Trash with all it holds");
    test.check(TestTrash::asked == QStringList({link, folder}),
               "the Trash should be asked for each entry once");

    TestTrash::reset(trash.path());
    test.check(trashLocalEntry(folder) == LocalTrashResult::Moved &&
                   TestTrash::asked.isEmpty(),
               "an entry that is gone should count as moved");
    TestTrash::reset();
}

// The Trash takes a folder with the disks mounted inside, and emptying it could
// then empty them.
OPENSCP_TEST(testLocalTrashIsNotAskedForWhatMustStay, test) {
    TemporaryDir temporary;
    const QDir root(temporary.path());
    const QString home = root.filePath(QStringLiteral("home"));
    const bool ready = root.mkpath(QStringLiteral("home/folder"));
    test.check(ready, "the Trash should have folders to refuse");
    if (!ready)
        return;
    // It takes nothing here, so not even a failure moves anything.
    TestTrash::reset();
    const auto refuses = [](const QString &path) {
        QString error;
        return trashLocalEntry(path, &error) == LocalTrashResult::Refused &&
               !error.isEmpty() && TestTrash::asked.isEmpty();
    };
    for (const char *path : {"", ".", "home"}) {
        test.check(refuses(QString::fromLatin1(path)),
                   std::string("the Trash should not be asked for \"") + path +
                       "\", which is not absolute");
    }
    test.check(refuses(root.filePath(QStringLiteral("home/folder/.."))),
               "the Trash should not be asked for a path that climbs");
    test.check(refuses(QDir::rootPath()),
               "the Trash should not be asked for a whole disk");
#ifdef Q_OS_WIN
    const QString dotted = root.filePath(QStringLiteral("home/name."));
    const std::filesystem::path exact(
        L"\\\\?\\" + QDir::toNativeSeparators(dotted).toStdWString());
    std::error_code error;
    test.check(std::filesystem::create_directory(exact, error) &&
                   trashLocalEntry(dotted) == LocalTrashResult::Failed &&
                   TestTrash::asked.isEmpty() && removeLocalEntry(dotted),
               "the Trash should not be asked for a name that Windows changes");
#else
    const QByteArray realHome = qgetenv("HOME");
    qputenv("HOME", QFile::encodeName(home));
    test.check(refuses(home) && refuses(root.path()),
               "the Trash should not be asked for the home folder");
    qputenv("HOME", realHome);
    test.check(refuses(QStringLiteral("/dev")),
               "the Trash should not be asked for a mounted disk");
#ifdef Q_OS_MACOS
    test.check(refuses(QStringLiteral("/System/Volumes")),
               "the Trash should not be asked for a folder with disks inside");
#endif
#endif
}

OPENSCP_TEST(testLocalRemoveStopsWhenCanceled, test) {
    TemporaryDir temporary;
    const QDir root(temporary.path());
    const QString folder = root.filePath(QStringLiteral("folder"));
    bool ready = root.mkpath(folder);
    for (const char *name : {"a", "b", "c"})
        ready = ready &&
                writeLocalFile(QDir(folder).filePath(QLatin1String(name)), "x");
    test.check(ready, "the canceled removal should have files");
    if (!ready)
        return;

    // The folder itself, the first file, and then no more.
    int asked = 0;
    QString error;
    test.check(!removeLocalEntry(folder, &error, [&] { return ++asked > 2; }) &&
                   !error.isEmpty() &&
                   QDir(folder).entryList(QDir::Files).size() == 2,
               "a canceled removal should leave the rest");
    test.check(removeLocalEntry(folder, &error) && error.isEmpty() &&
                   !QFileInfo::exists(folder),
               "the same removal should end when nothing cancels it");
}

#ifndef _WIN32
// Emptying a folder that then could not go is how deleting "/opt" lost all it
// held.
OPENSCP_TEST(testLocalRemoveKeepsAFolderThatCannotGoWhole, test) {
    if (::geteuid() == 0) {
        test.skip("nothing keeps root from removing a folder");
        return;
    }
    TemporaryDir temporary;
    const QDir root(temporary.path());
    const QString locked = root.filePath(QStringLiteral("locked"));
    const QString folder = root.filePath(QStringLiteral("locked/folder"));
    const QString data = root.filePath(QStringLiteral("locked/folder/data"));
    const bool ready = root.mkpath(folder) && writeLocalFile(data, "payload");
    test.check(ready, "the folder that cannot go should have a file");
    if (!ready)
        return;

    const QByteArray lockedPath = QFile::encodeName(locked);
    ::chmod(lockedPath.constData(), 0555);
    for (const QString &path : {folder, locked}) {
        QString error;
        test.check(!removeLocalEntry(path, &error) && QFile::exists(data) &&
                       error.contains(folder),
                   "a folder that cannot go should keep its files: " +
                       error.toStdString());
    }
    ::chmod(lockedPath.constData(), 0755);
#ifdef __APPLE__
    // As macOS does with Documents.
    const auto rule = [&](const QStringList &change) {
        return QProcess::execute(QStringLiteral("/bin/chmod"),
                                 change + QStringList{folder}) == 0;
    };
    test.check(
        rule({QStringLiteral("+a"), QStringLiteral("everyone deny delete")}) &&
            !removeLocalEntry(folder) && QFile::exists(data),
        "a folder that the system protects should keep its files");
    test.check(rule({QStringLiteral("-N")}),
               "the rule should go before the folder");
#endif
    test.check(removeLocalEntry(locked) && !QFileInfo::exists(locked),
               "the same folder should go once nothing keeps it");
}
#endif

#ifdef _WIN32
// Windows drops a final dot, so deleting "name." deleted "name". And it does
// not find a path over 260 characters, which counted as already deleted.
OPENSCP_TEST(testLocalRemoveTakesWindowsPathsAsTheyAre, test) {
    TemporaryDir temporary;
    const QString plain = temporary.filePath(QStringLiteral("name"));
    const QString dotted = plain + QLatin1Char('.');
    // Only this way of writing the path can create such a folder.
    const std::filesystem::path exact(
        L"\\\\?\\" + QDir::toNativeSeparators(dotted).toStdWString());
    std::error_code error;
    test.check(writeLocalFile(plain, "kept") &&
                   std::filesystem::create_directory(exact, error),
               "both names should exist");
    test.check(removeLocalEntry(dotted) && readLocalFile(plain) == "kept" &&
                   !std::filesystem::exists(exact, error),
               "deleting a name with a final dot should leave the other one");

    const QString top = temporary.filePath(QString(100, QLatin1Char('a')));
    const QString deep =
        QStringLiteral("%1/%2/%2").arg(top, QString(100, QLatin1Char('b')));
    test.check(QDir().mkpath(deep) &&
                   writeLocalFile(deep + QStringLiteral("/data"), "x"),
               "the deep folder should have a file");
    test.check(removeLocalEntry(top) && !QFileInfo::exists(top),
               "a folder with long paths should go whole");
}
#endif

bool createRelativeLink(const QString &linkPath, const char *target) {
    std::error_code error;
    std::filesystem::create_symlink(target, nativePath(linkPath), error);
    return !error;
}

QString linkText(const QString &linkPath) {
    std::error_code error;
    const std::filesystem::path target =
        std::filesystem::read_symlink(nativePath(linkPath), error);
    return error ? QString() : QString::fromStdString(target.string());
}

OPENSCP_TEST(testLocalCopyKeepsHiddenEntriesAndLinks, test) {
    TemporaryDir temporary;

    const QDir root(temporary.path());
    const QString source = root.filePath(QStringLiteral("source"));
    const QString copy = root.filePath(QStringLiteral("copy"));
    test.check(root.mkpath(QStringLiteral("source/.git")) &&
                   root.mkpath(QStringLiteral("source/sub")),
               "the local copy fixture should create its folders");
    test.check(
        writeLocalFile(source + QStringLiteral("/.env"), "hidden") &&
            writeLocalFile(source + QStringLiteral("/.git/config"), "git") &&
            writeLocalFile(source + QStringLiteral("/sub/inner.txt"), "inner"),
        "the local copy fixture should write its files");
    const bool linked =
        createRelativeLink(source + QStringLiteral("/folder-link"), "sub") &&
        createRelativeLink(source + QStringLiteral("/sub/file-link"),
                           "inner.txt") &&
        createRelativeLink(source + QStringLiteral("/dangling"), "missing");
#ifdef Q_OS_WIN
    // Only administrators, or Developer Mode, may make symbolic links.
    if (!linked) {
        test.skip("copying links needs symbolic links");
        return;
    }
#endif
    test.check(linked, "the local copy fixture should create relative links");

    QString error;
    test.check(copyLocalEntry(source, copy, error) && error.isEmpty(),
               "copying a folder with hidden entries and links should work");
    test.check(readLocalFile(copy + QStringLiteral("/.env")) == "hidden" &&
                   readLocalFile(copy + QStringLiteral("/.git/config")) ==
                       "git",
               "a folder copy should include hidden files and folders");
    test.check(QFileInfo(copy + QStringLiteral("/folder-link")).isSymLink() &&
                   linkText(copy + QStringLiteral("/folder-link")) ==
                       QStringLiteral("sub"),
               "a folder link should be copied as the same relative link");
    test.check(QFileInfo(copy + QStringLiteral("/sub/file-link")).isSymLink() &&
                   linkText(copy + QStringLiteral("/sub/file-link")) ==
                       QStringLiteral("inner.txt"),
               "a file link should be copied as a link, not as a file");
    test.check(QFileInfo(copy + QStringLiteral("/dangling")).isSymLink(),
               "a dangling link should be copied too");
    test.check(readLocalFile(copy + QStringLiteral("/sub/inner.txt")) ==
                   "inner",
               "regular files should be copied with their contents");

    const QString linkCopy = root.filePath(QStringLiteral("link-copy"));
    error.clear();
    test.check(copyLocalEntry(source + QStringLiteral("/folder-link"), linkCopy,
                              error) &&
                   QFileInfo(linkCopy).isSymLink(),
               "copying a selected link should copy the link itself");
}

#ifdef Q_OS_WIN
OPENSCP_TEST(testWindowsLocalCopyKeepsShortcutsAsFiles, test) {
    // Qt's isDir() and isFile() describe the entry a shortcut leads to, but
    // the shortcut is an ordinary file, which Explorer copies as it is.
    TemporaryDir temporary;
    const QDir root(temporary.path());
    const QString source = root.filePath(QStringLiteral("source"));
    const QString target = root.filePath(QStringLiteral("target"));
    test.check(
        root.mkpath(QStringLiteral("source")) &&
            root.mkpath(QStringLiteral("target")) &&
            writeLocalFile(target + QStringLiteral("/inside.txt"), "inside") &&
            QFile::link(target, source + QStringLiteral("/folder.lnk")) &&
            QFile::link(target + QStringLiteral("/inside.txt"),
                        source + QStringLiteral("/file.lnk")) &&
            QFile::link(target + QStringLiteral("/missing.txt"),
                        source + QStringLiteral("/broken.lnk")),
        "the shortcut fixture should be created");

    const QString copy = root.filePath(QStringLiteral("copy"));
    QString error;
    const bool copied = copyLocalEntry(source, copy, error);
    test.check(copied, "a folder with shortcuts should be copied: " +
                           error.toStdString());
    for (const char *name : {"folder.lnk", "file.lnk", "broken.lnk"}) {
        const QString shortcut = QStringLiteral("/") + QLatin1String(name);
        test.check(QFileInfo(copy + shortcut).isShortcut() &&
                       readLocalFile(copy + shortcut) ==
                           readLocalFile(source + shortcut),
                   std::string("a shortcut should be copied as itself: ") +
                       name);
    }

    // Not a copy of the folder it leads to, so not one into itself either.
    const QString back = target + QStringLiteral("/back.lnk");
    error.clear();
    const bool copiedBack =
        copyLocalEntry(source + QStringLiteral("/folder.lnk"), back, error);
    test.check(copiedBack && QFileInfo(back).isShortcut(),
               "a folder shortcut should be copied into its own folder: " +
                   error.toStdString());
}
#endif

OPENSCP_TEST(testLocalCopyKeepsPermissionsAndDates, test) {
    // Everyone could read the copy of a private folder, and moving a folder
    // to another disk gave the date of the move to all of it.
    TemporaryDir root;
    const QString source = root.filePath(QStringLiteral("source"));
    const QString copy = root.filePath(QStringLiteral("copy"));
    test.check(
        QDir().mkpath(source + QStringLiteral("/inner")) &&
            writeLocalFile(source + QStringLiteral("/inner/data.txt"), "data"),
        "the copy source should be created");
#ifndef Q_OS_WIN
    const auto privateFolder = QFileDevice::ReadOwner |
                               QFileDevice::WriteOwner | QFileDevice::ExeOwner;
    const auto readableFolder =
        privateFolder | QFileDevice::ReadGroup | QFileDevice::ExeGroup;
    test.check(QFile::setPermissions(source, privateFolder) &&
                   QFile::setPermissions(source + QStringLiteral("/inner"),
                                         readableFolder),
               "the copy source should have its permissions");
#endif
    // From the inside out: writing in a folder changes its date.
    const QStringList entries{QStringLiteral("/inner/data.txt"),
                              QStringLiteral("/inner"), QString()};
    const auto twoDaysAgo =
        std::filesystem::file_time_type::clock::now() - std::chrono::hours(48);
    for (const QString &entry : entries)
        std::filesystem::last_write_time((source + entry).toStdString(),
                                         twoDaysAgo);

    bool exposed = false;
    QString error;
    const bool copied = copyLocalEntry(source, copy, error, [&] {
        const QFileInfoList staged =
            QDir(root.path())
                .entryInfoList({QStringLiteral(".openscp-stage-*")},
                               QDir::Dirs | QDir::Hidden);
        for (const QFileInfo &folder : staged)
            exposed |= bool(folder.permissions() &
                            (QFileDevice::ReadGroup | QFileDevice::ExeGroup |
                             QFileDevice::ReadOther | QFileDevice::ExeOther));
        return false;
    });
    test.check(copied, "the folder should be copied: " + error.toStdString());
    for (const QString &entry : entries) {
        const qint64 difference =
            QFileInfo(source + entry)
                .lastModified()
                .secsTo(QFileInfo(copy + entry).lastModified());
        test.check(difference >= -2 && difference <= 2,
                   "the copy should keep the date of " +
                       (QStringLiteral("source") + entry).toStdString());
    }
#ifndef Q_OS_WIN
    const auto permissionsOf = [&](const QString &path) {
        return QFileInfo(path).permissions() &
               (privateFolder | QFileDevice::ReadGroup |
                QFileDevice::WriteGroup | QFileDevice::ExeGroup |
                QFileDevice::ReadOther | QFileDevice::WriteOther |
                QFileDevice::ExeOther);
    };
    test.check(permissionsOf(copy) == privateFolder &&
                   permissionsOf(copy + QStringLiteral("/inner")) ==
                       readableFolder,
               "the copy should keep the permissions of its folders");
    test.check(!exposed, "a private folder should be private while copied");
#else
    (void)exposed;
#endif
}

OPENSCP_TEST(testLocalCopyStopsWhenCanceled, test) {
    TemporaryDir root;
    const QString source = root.filePath(QStringLiteral("source"));
    const QString destination = root.filePath(QStringLiteral("destination"));
    test.check(QDir().mkpath(source + QStringLiteral("/nested")),
               "the copy source should be created");
    for (int index = 0; index < 5; ++index) {
        QFile file(QDir(source).filePath(QStringLiteral("file-%1").arg(index)));
        test.check(file.open(QIODevice::WriteOnly) && file.write("x") == 1,
                   "a source file should be written");
    }
    QFile existing(destination);
    test.check(existing.open(QIODevice::WriteOnly) &&
                   existing.write("keep") == 4,
               "the existing destination should be written");
    existing.close();

    int asked = 0;
    QString error;
    test.check(!copyLocalEntry(source, destination, error,
                               [&asked] { return ++asked > 3; }) &&
                   !error.isEmpty(),
               "a canceled copy should fail");
    QFile kept(destination);
    test.check(kept.open(QIODevice::ReadOnly) && kept.readAll() == "keep",
               "a canceled copy should leave the destination as it was");
    const QStringList leftovers =
        QDir(root.path())
            .entryList({QStringLiteral(".openscp-*")},
                       QDir::AllEntries | QDir::Hidden);
    test.check(leftovers.isEmpty(),
               "a canceled copy should remove what it staged: " +
                   leftovers.join(QLatin1Char(',')).toStdString());
}

OPENSCP_TEST(testLocalCopiesReplaceOnlyWhatWasAgreed, test) {
    // The question came before a long copy, and what showed up meanwhile at
    // the destination was replaced without another word.
    TemporaryDir temporary;
    const QDir root(temporary.path());
    const QString source = root.filePath(QStringLiteral("source"));
    const QString target = root.filePath(QStringLiteral("target"));
    for (const auto operation : {copyLocalEntry, moveLocalEntry}) {
        const bool move = operation == moveLocalEntry;
        const std::string name = move ? "a move" : "a copy";
        test.check(writeLocalFile(source, "new") &&
                       writeLocalFile(target, "kept"),
                   name + " should have its files");
        QString error;
        test.check(!operation(source, target, error, {}, false) &&
                       error.contains(QDir::toNativeSeparators(target)) &&
                       readLocalFile(target) == "kept" &&
                       readLocalFile(source) == "new" &&
                       root.entryList(QDir::Files | QDir::Hidden).size() == 2,
                   name + " should keep a file nobody agreed to replace");
        test.check(operation(source, target, error, {}, true) &&
                       readLocalFile(target) == "new" &&
                       QFile::exists(source) != move &&
                       root.entryList(QDir::Files | QDir::Hidden).size() ==
                           (move ? 1 : 2),
                   name + " should replace a file when agreed: " +
                       error.toStdString());
    }
}

#ifdef __APPLE__
// An alias made in Finder is a file, but it was taken for a symbolic link, and
// a copy with one inside failed.
OPENSCP_TEST(testLocalCopiesTakeAliasesAsFiles, test) {
    TemporaryDir temporary;
    const QDir root(temporary.path());
    const QString alias = root.filePath(QStringLiteral("source/alias"));
    test.check(root.mkpath(QStringLiteral("source")) &&
                   writeLocalFile(alias, "bookmark"),
               "the copy should have its file");
    // The flag that Finder gives to an alias.
    QByteArray finderInfo(32, '\0');
    finderInfo[8] = '\x80';
    test.check(::setxattr(QFile::encodeName(alias).constData(),
                          "com.apple.FinderInfo", finderInfo.constData(), 32, 0,
                          0) == 0 &&
                   QFileInfo(alias).isAlias(),
               "the file should be an alias");
    const QString copy = root.filePath(QStringLiteral("copy"));
    QString error;
    test.check(
        copyLocalEntry(root.filePath(QStringLiteral("source")), copy, error) &&
            readLocalFile(copy + QStringLiteral("/alias")) == "bookmark",
        "an alias should be copied as a file: " + error.toStdString());
}

// Copies lost the tags of Finder, and a locked file could not be copied and
// left its staged copy behind.
OPENSCP_TEST(testLocalCopiesKeepTagsAndTakeLockedFiles, test) {
    TemporaryDir temporary;
    const QString source = temporary.filePath(QStringLiteral("source"));
    const QString copy = temporary.filePath(QStringLiteral("copy"));
    const QString file = QStringLiteral("/file");
    constexpr char tags[] = "com.apple.metadata:_kMDItemUserTags";
    const auto setTag = [&](const QString &path, const char *tag) {
        return ::setxattr(QFile::encodeName(path).constData(), tags, tag,
                          std::strlen(tag), 0, 0) == 0;
    };
    const auto tagOf = [&](const QString &path) {
        char tag[8] = {};
        ::getxattr(QFile::encodeName(path).constData(), tags, tag,
                   sizeof(tag) - 1, 0, 0);
        return std::string(tag);
    };
    const QByteArray locked = QFile::encodeName(source + file);
    test.check(QDir().mkpath(source) && writeLocalFile(source + file, "data") &&
                   setTag(source, "blue") && setTag(source + file, "red") &&
                   ::chflags(locked.constData(), UF_IMMUTABLE) == 0,
               "the folder should have a tag and a locked file with another");
    QString error;
    test.check(copyLocalEntry(source, copy, error) &&
                   readLocalFile(copy + file) == "data",
               "a locked file should be copied: " + error.toStdString());
    test.check(tagOf(copy) == "blue" && tagOf(copy + file) == "red",
               "the copies should keep their tags");
    test.check(QFile::remove(copy + file),
               "the copy of a locked file should not be locked");
    ::chflags(locked.constData(), 0);
}
#endif

#ifndef _WIN32
// A copy left out what it could not list and said that all went well.
OPENSCP_TEST(testLocalCopiesLeaveNothingOut, test) {
    if (::geteuid() == 0) {
        test.skip("root can read every folder");
        return;
    }
    TemporaryDir temporary;
    const QDir root(temporary.path());
    const QString source = root.filePath(QStringLiteral("source"));
    const QString locked = root.filePath(QStringLiteral("source/locked"));
    const QString copy = root.filePath(QStringLiteral("copy"));
    test.check(root.mkpath(locked) &&
                   writeLocalFile(locked + QStringLiteral("/data"), "x"),
               "the copy should have a folder to read");
    const QByteArray lockedPath = QFile::encodeName(locked);
    QString error;
    ::chmod(lockedPath.constData(), 0);
    const QString denied =
        QStringLiteral("You do not have permission on this computer.\n");
    test.check(!copyLocalEntry(source, copy, error) &&
                   error == denied + locked && !QFileInfo::exists(copy),
               "a copy should name the folder that it cannot read: " +
                   error.toStdString());
    ::chmod(lockedPath.constData(), 0700);
    test.check(copyLocalEntry(source, copy, error) &&
                   readLocalFile(copy + QStringLiteral("/locked/data")) == "x",
               "a folder that can be read should be copied whole: " +
                   error.toStdString());

    // Neither a folder nor a file goes where nothing can be written, and the
    // name of the unfinished copy says nothing to the user.
    const QString full = root.filePath(QStringLiteral("full"));
    test.check(root.mkpath(full), "the copies should have a destination");
    ::chmod(QFile::encodeName(full).constData(), 0500);
    const QString file = locked + QStringLiteral("/data");
    test.check(!copyLocalEntry(source, full + QStringLiteral("/copy"), error) &&
                   error == denied + full + QStringLiteral("/copy"),
               "a folder that cannot be created should have its reason: " +
                   error.toStdString());
    test.check(!copyLocalEntry(file, full + QStringLiteral("/data"), error) &&
                   error == denied + file,
               "a file that cannot be copied should have its reason: " +
                   error.toStdString());
    ::chmod(QFile::encodeName(full).constData(), 0700);
    ::chmod(QFile::encodeName(file).constData(), 0);
    test.check(!copyLocalEntry(file, full + QStringLiteral("/data"), error) &&
                   error == denied + file,
               "a file that cannot be read should have its reason: " +
                   error.toStdString());
    ::chmod(QFile::encodeName(file).constData(), 0600);

    // Not every disk takes a name like this one, which Qt cannot write.
    if (std::ofstream(nativePath(source) / "caf\xE9")) {
        test.check(!copyLocalEntry(source, copy, error, {}, true) &&
                       error.contains(QStringLiteral("caf")),
                   "a copy should name the file that it cannot copy: " +
                       error.toStdString());
    }
}
#endif

// It would show a question, and fail without a window system, for an entry
// that has a place at the destination.
OPENSCP_TEST(testLocalCopiesSkipWhatHasNoPlaceAtTheDestination, test) {
    TemporaryDir temporary;
    const QDir root(temporary.path());
    int skipped = 0;
    auto pairs = buildLocalDestinationPairsWithOverwritePrompt(
        nullptr, {QFileInfo(QDir::rootPath())}, root, &skipped);
    test.check(pairs.isEmpty() && skipped == 1,
               "a whole disk should not replace the destination folder");

    // With one folder in both panels, F5 and Yes replaced a file with its own
    // copy.
    const QString folder = root.filePath(QStringLiteral("folder"));
    const QString file = root.filePath(QStringLiteral("folder/file"));
    const QString link = root.filePath(QStringLiteral("link"));
    test.check(root.mkpath(folder) && writeLocalFile(file, "original"),
               "the file should exist");
    if (!openscp::testsupport::createLocalLink(folder, link)) {
        test.skip("this account cannot create links");
        return;
    }
    pairs = buildLocalDestinationPairsWithOverwritePrompt(
        nullptr, {QFileInfo(file)}, QDir(link), &skipped);
    test.check(pairs.isEmpty() && skipped == 1,
               "a file should be skipped in the folder it is in");
    for (const auto operation : {copyLocalEntry, moveLocalEntry}) {
        QString error;
        int asked = 0;
        // It is asked once more when the copy is made.
        test.check(operation(
                       file, QDir(link).filePath(QStringLiteral("file")), error,
                       [&asked] { return ++asked > 1; }, true) &&
                       readLocalFile(file) == "original",
                   "a file should not replace itself: " + error.toStdString());
    }
}

// On a Samba share, a file that had a name with a dot in front meanwhile stayed
// hidden, and no program could write over it.
OPENSCP_TEST(testAFileIsNotHiddenWhileItIsCopied, test) {
    TemporaryDir temporary;
    const QDir root(temporary.path());
    const QString source = root.filePath(QStringLiteral("source"));
    const QDir folder(root.filePath(QStringLiteral("folder")));
    const QString copy = folder.filePath(QStringLiteral("copy"));
    test.check(root.mkpath(folder.path()) && writeLocalFile(source, "new") &&
                   writeLocalFile(copy, "old"),
               "the files should exist");
    bool staged = false;
    bool dotted = false;
    QString error;
    const bool copied = copyLocalEntry(
        source, copy, error,
        [&] {
            const QStringList names =
                folder.entryList(QDir::Files | QDir::Hidden);
            staged |= names.size() == 2;
            for (const QString &name : names)
                dotted |= name.startsWith(QLatin1Char('.'));
            return false;
        },
        true);
    test.check(copied && staged && !dotted && readLocalFile(copy) == "new",
               "a copy of a file should not have a name with a dot in front: " +
                   error.toStdString());
}

// The source went once the copy ended, also what another program had written
// there meanwhile. Later only that stayed, and moving it again replaced the
// complete copy with it.
OPENSCP_TEST(testAMoveToAnotherDiskDeletesOnlyWhatItCopied, test) {
    TemporaryDir temporary;
    const QString memory = QStringLiteral("/dev/shm");
    if (!QFileInfo(memory).isWritable() ||
        QStorageInfo(temporary.path()) == QStorageInfo(memory)) {
        test.skip("only Linux always has a second disk, in memory");
        return;
    }
    TemporaryDir other(memory + QStringLiteral("/openscp-XXXXXX"));
    const QDir source(temporary.filePath(QStringLiteral("source")));
    const QString moved = other.filePath(QStringLiteral("moved"));
    const auto count = [](const QString &folder) {
        std::error_code error;
        return std::distance(
            std::filesystem::directory_iterator(nativePath(folder), error),
            std::filesystem::directory_iterator());
    };
    test.check(QDir().mkpath(source.path()) &&
                   writeLocalFile(source.filePath("changed"), "1") &&
                   writeLocalFile(source.filePath("same"), "1"),
               "the move should have its files");

    QString error;
    // Qt cannot write the last name, so that file looked unchanged and went.
    for (const char *name : {"changed", "added", "caf\xE9"}) {
        const auto before = count(source.path());
        const auto file = nativePath(source.path()) / name;
        const auto after = before + (std::filesystem::exists(file) ? 0 : 1);
        // It is asked before each entry and once they are all copied.
        bool written = false;
        const auto meanwhile = [&] {
            const QStringList staged =
                QDir(other.path())
                    .entryList({QStringLiteral(".openscp-stage-*")},
                               QDir::Dirs | QDir::Hidden);
            if (!written && !staged.isEmpty() &&
                count(other.filePath(staged.front())) == before)
                written = bool(std::ofstream(file) << "later");
            return false;
        };
        test.check(
            !moveLocalEntry(source.path(), moved, error, meanwhile, true) &&
                written && error.contains(source.path()) &&
                count(moved) == before && count(source.path()) == after,
            "a move should keep its source when it changed: " +
                error.toStdString());
    }
    test.check(std::filesystem::remove(nativePath(source.path()) / "caf\xE9") &&
                   moveLocalEntry(source.path(), moved, error, {}, true) &&
                   !source.exists() && count(moved) == 3,
               "a move should leave nothing when all was copied: " +
                   error.toStdString());
}

OPENSCP_TEST(testLocalCopyRejectsUnsafeSources, test) {
    TemporaryDir temporary;

    const QDir root(temporary.path());
    const QString source = root.filePath(QStringLiteral("source"));
    test.check(root.mkpath(QStringLiteral("source/sub")) &&
                   writeLocalFile(source + QStringLiteral("/data.txt"), "data"),
               "the unsafe copy fixture should create a folder tree");

    QString error;
    const QString nested = source + QStringLiteral("/sub/copy");
    test.check(!copyLocalEntry(source, nested, error) && !error.isEmpty(),
               "copying a folder into itself should fail");
    test.check(!QFileInfo::exists(nested) &&
                   QDir(source + QStringLiteral("/sub"))
                       .entryList(QDir::AllEntries | QDir::Hidden |
                                  QDir::System | QDir::NoDotAndDotDot)
                       .isEmpty(),
               "a rejected copy into itself should leave nothing behind");

#ifndef _WIN32
    const QString fifoSource = root.filePath(QStringLiteral("fifo-source"));
    const QString fifoCopy = root.filePath(QStringLiteral("fifo-copy"));
    const QString fifo = fifoSource + QStringLiteral("/pipe");
    test.check(root.mkpath(QStringLiteral("fifo-source")) &&
                   ::mkfifo(QFile::encodeName(fifo).constData(), 0600) == 0,
               "the unsafe copy fixture should create a FIFO");

    // A regression must fail instead of hanging the test worker.
    struct AlarmGuard {
        ~AlarmGuard() { ::alarm(0); }
    } alarmGuard;
    ::alarm(5);
    error.clear();
    test.check(!copyLocalEntry(fifoSource, fifoCopy, error) &&
                   !error.isEmpty() && !QFileInfo::exists(fifoCopy),
               "copying a folder with a FIFO should fail without blocking");
    test.check(QFileInfo(fifo).exists(),
               "a failed copy should keep the source FIFO");
#endif
}

OPENSCP_TEST(testStagingBatchNames, test) {
    const QString name = openscpui::newStagingBatchName();
    test.check(openscpui::isStagingBatchName(name),
               "the startup cleanup should recognize new staging batches: " +
                   name.toStdString());
    test.check(openscpui::isStagingBatchName(QStringLiteral("20260101-120000")),
               "batches named by older releases should still be recognized");
    test.check(!openscpui::isStagingBatchName(QStringLiteral("Documents")) &&
                   !openscpui::isStagingBatchName(
                       QStringLiteral("20260101-120000-123")),
               "other folders in the staging root should be left alone");
}

OPENSCP_TEST(testStagingRootFollowsTheDownloadsFolder, test) {
    const QString downloads =
        QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    test.check(
        downloads.isEmpty() ||
            openscpui::defaultStagingRootPath() ==
                QDir(downloads).filePath(QStringLiteral("OpenSCP-Dragged")),
        "the default staging root should be in the Downloads folder");
#ifdef Q_OS_LINUX
    // XDG can name that folder in the user's language; releases before 1.3.0
    // used ~/Downloads anyway.
    TemporaryDir config;
    QFile userDirs(
        QDir(config.path()).filePath(QStringLiteral("user-dirs.dirs")));
    test.check(userDirs.open(QIODevice::WriteOnly) &&
                   userDirs.write("XDG_DOWNLOAD_DIR=\"$HOME/Descargas\"\n") > 0,
               "the XDG folder names should be written");
    userDirs.close();
    const bool hadConfigHome = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
    const QByteArray configHome = qgetenv("XDG_CONFIG_HOME");
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(config.path()));
    const QDir home(QDir::homePath());
    test.check(openscpui::defaultStagingRootPath() ==
                   home.filePath(QStringLiteral("Descargas/OpenSCP-Dragged")),
               "the default staging root should follow the XDG Downloads "
               "folder");
    QSettings unset(QDir(config.path()).filePath(QStringLiteral("unset.ini")),
                    QSettings::IniFormat);
    test.check(openscpui::stagingRootsForStartupCleanup(unset).contains(
                   home.filePath(QStringLiteral("Downloads/OpenSCP-Dragged"))),
               "the startup cleanup should still go through the previous "
               "default root");
    QSettings chosen(QDir(config.path()).filePath(QStringLiteral("chosen.ini")),
                     QSettings::IniFormat);
    chosen.setValue(openscpui::settingskeys::kStagingRoot, config.path());
    test.check(openscpui::stagingRootsForStartupCleanup(chosen) ==
                   QStringList{config.path()},
               "a chosen staging root should be the only one cleaned");
    if (hadConfigHome)
        qputenv("XDG_CONFIG_HOME", configHome);
    else
        qunsetenv("XDG_CONFIG_HOME");
#endif
}

OPENSCP_TEST(testExpiredInsecureTransportConfirmationsAreRemoved, test) {
    // An accepted warning kept the name of its server saved for good.
    TemporaryDir directory;
    QSettings settings(directory.filePath(QStringLiteral("settings.ini")),
                       QSettings::IniFormat);
    const QString group =
        QLatin1String(openscpui::settingskeys::kInsecureTransportConfirmations);
    const QString expired = group + QStringLiteral("/ftp/old.example:21");
    const QString current = group + QStringLiteral("/ftp/new.example:21");
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    settings.setValue(expired, now - 1);
    settings.setValue(current, now + 3600);
    settings.setValue(openscpui::settingskeys::kFingerprintHex, true);
    openscpui::removeExpiredInsecureTransportConfirmations(settings);
    test.check(!settings.contains(expired),
               "an expired confirmation should be removed");
    test.check(settings.contains(current) &&
                   settings.contains(openscpui::settingskeys::kFingerprintHex),
               "one still accepted and the other settings should stay");
}

OPENSCP_TEST(testStagingBatchRemovalTakesAnEmptyRoot, test) {
    TemporaryDir directory;
    const QString root =
        QDir(directory.path()).filePath(QStringLiteral("OpenSCP-Dragged"));
    const QString first = QDir(root).filePath(openscpui::newStagingBatchName());
    const QString second =
        QDir(root).filePath(QStringLiteral("20260101-120000"));
    QFile payload(QDir(first).filePath(QStringLiteral("payload.txt")));
    test.check(QDir().mkpath(first) && QDir().mkpath(second) &&
                   payload.open(QIODevice::WriteOnly),
               "the staging batches should be created");
    payload.close();

    openscpui::removeStagingBatch(first);
    test.check(!QFileInfo::exists(first) && QFileInfo::exists(root),
               "a root with another batch should stay");
    openscpui::removeStagingBatch(second);
    test.check(!QFileInfo::exists(root),
               "a root left empty should be removed with its last batch");

    const QString chosen =
        QDir(directory.path()).filePath(QStringLiteral("staging"));
    const QString batch =
        QDir(chosen).filePath(openscpui::newStagingBatchName());
    test.check(QDir().mkpath(batch), "the chosen root's batch should exist");
    openscpui::removeStagingBatch(batch);
    test.check(!QFileInfo::exists(batch) && QFileInfo::exists(chosen),
               "a staging root the user chose should stay when left empty");
}

OPENSCP_TEST(testExpiredStagingBatchesAreRemoved, test) {
    TemporaryDir directory;
    const QDir base(directory.path());
    const QString root = base.filePath(QStringLiteral("OpenSCP-Dragged"));
    const QString oldBatch =
        QDir(root).filePath(QStringLiteral("20200101-120000"));
    const QString newBatch =
        QDir(root).filePath(openscpui::newStagingBatchName());
    const QString other = QDir(root).filePath(QStringLiteral("Documents"));
    const QString outside = base.filePath(QStringLiteral("outside"));
    test.check(QDir().mkpath(oldBatch) && QDir().mkpath(newBatch) &&
                   QDir().mkpath(other) && QDir().mkpath(outside),
               "the staging folders should be created");
    const auto age = [](const QString &path) {
        std::error_code error;
        std::filesystem::last_write_time(
            QFile::encodeName(path).toStdString(),
            std::filesystem::file_time_type::clock::now() -
                std::chrono::hours(24 * 30),
            error);
        return !error;
    };
    test.check(age(oldBatch) && age(other) && age(outside),
               "the old folders should be dated back");
    const QString link = QDir(root).filePath(QStringLiteral("20200101-130000"));
    test.check(openscp::testsupport::createLocalLink(outside, link),
               "a batch-named link should exist");

    const int removed = openscpui::removeStagingBatchesOlderThan(
        root, QDateTime::currentDateTimeUtc().addDays(-7));
    test.check(removed == 1 && !QFileInfo::exists(oldBatch) &&
                   QFileInfo::exists(newBatch) && QFileInfo::exists(other) &&
                   QFileInfo::exists(outside),
               "only batches older than the retention should be removed");

    // In a folder the user chose, their own dated folders look like batches
    // of releases before the random suffix.
    const QString chosen = base.filePath(QStringLiteral("chosen"));
    const QString ownFolder =
        QDir(chosen).filePath(QStringLiteral("20200101-120000"));
    const QString chosenBatch =
        QDir(chosen).filePath(openscpui::newStagingBatchName());
    test.check(QDir().mkpath(ownFolder) && QDir().mkpath(chosenBatch) &&
                   age(ownFolder) && age(chosenBatch),
               "the chosen root's old folders should exist");
    test.check(openscpui::removeStagingBatchesOlderThan(
                   chosen, QDateTime::currentDateTimeUtc().addDays(-7)) == 1 &&
                   QFileInfo::exists(ownFolder) &&
                   !QFileInfo::exists(chosenBatch),
               "a chosen root should lose only batches OpenSCP named");
}

OPENSCP_TEST(testOnlyStagingBatchesAreCleanedAfterADrop, test) {
    TemporaryDir directory;
    const QDir base(directory.path());
    const QString root = base.filePath(QStringLiteral("staging"));
    const QString batch = QDir(root).filePath(openscpui::newStagingBatchName());
    const QString outside = base.filePath(QStringLiteral("20260101-120000"));
    test.check(
        QDir().mkpath(batch) && QDir().mkpath(outside) &&
            QDir().mkpath(QDir(root).filePath(QStringLiteral("Documents"))) &&
            QDir().mkpath(
                QDir(root).filePath(QStringLiteral("20200101-120000"))) &&
            QDir().mkpath(QDir(batch).filePath(QStringLiteral("nested"))),
        "the staging fixture should be created");
    QSettings settings(base.filePath(QStringLiteral("settings.ini")),
                       QSettings::IniFormat);
    settings.setValue(openscpui::settingskeys::kStagingRoot, root);

    test.check(openscpui::stagingBatchPathForCleanup(settings, batch) ==
                   QFileInfo(batch).canonicalFilePath(),
               "a batch in the staging root should be cleaned");
    const QStringList refused = {
        QString(),
        root,
        outside,
        QDir(root).filePath(QStringLiteral("Documents")),
        QDir(batch).filePath(QStringLiteral("nested")),
        QDir(root).filePath(QStringLiteral("../20260101-120000")),
        QDir(root).filePath(QStringLiteral("20991231-235959")),
        // A folder the user chose may hold their own dated folders.
        QDir(root).filePath(QStringLiteral("20200101-120000")),
    };
    for (const QString &path : refused) {
        test.check(
            openscpui::stagingBatchPathForCleanup(settings, path).isEmpty(),
            "only a batch directly in the staging root may be cleaned: " +
                path.toStdString());
    }
    const QString link = QDir(root).filePath(QStringLiteral("20260101-130000"));
    test.check(
        openscp::testsupport::createLocalLink(outside, link) &&
            openscpui::stagingBatchPathForCleanup(settings, link).isEmpty(),
        "a link named like a batch should not be followed");
}

// The default QSettings folders of this binary, set once in main(): a test
// that pointed them at folders of its own would leave every later test on
// folders that no longer exist.
struct SettingsFolders {
    TemporaryDir user;
    TemporaryDir machine;
};

SettingsFolders &settingsFolders() {
    static SettingsFolders folders;
    return folders;
}

OPENSCP_TEST(testSettingsReadOnlyTheUsersOwnFile, test) {
    // With IniFormat, QSettings would read a key missing from the user's file
    // from the organization-wide file and from the machine-wide one, which on
    // Windows sits under C:\ProgramData, where any user may write.
    QString organization;
    QString application;
    {
        const openscpui::AppSettings store;
        organization = store.organizationName();
        application = store.applicationName();
    }
    const QString planted = QStringLiteral("/planted/by/another/account");
    {
        QSettings machineWide(QSettings::IniFormat, QSettings::SystemScope,
                              organization, application);
        machineWide.setValue(openscpui::settingskeys::kStagingRoot, planted);
        QSettings organizationWide(QSettings::IniFormat, QSettings::UserScope,
                                   organization);
        organizationWide.setValue(
            openscpui::settingskeys::kDefaultKnownHostsPolicy,
            QStringLiteral("off"));
    }

    const openscpui::AppSettings store;
    test.check(!store.contains(openscpui::settingskeys::kStagingRoot) &&
                   openscpui::effectiveStagingRootPath(store) != planted,
               "a machine-wide file must not supply the user's settings");
    test.check(
        !store.contains(openscpui::settingskeys::kDefaultKnownHostsPolicy),
        "an organization-wide file must not supply the user's settings");
    const openscpui::AppSettings named(organization, application);
    test.check(!named.contains(openscpui::settingskeys::kStagingRoot),
               "settings opened by name should read only the user's file");
}

#ifdef Q_OS_UNIX
OPENSCP_TEST(testReadingSettingsLeavesTheirFileAlone, test) {
    // Settings are opened and closed for every read; making an already
    // private file private again changed its metadata each time.
    TemporaryDir folder;
    const QString path = folder.filePath(QStringLiteral("settings.ini"));
    {
        openscpui::AppSettings store(path, QSettings::IniFormat);
        store.setValue(QStringLiteral("key"), QStringLiteral("value"));
    }
    constexpr QFileDevice::Permissions othersMayRead =
        QFileDevice::ReadGroup | QFileDevice::ReadOther;
    QFileInfo file(path);
    test.check(file.exists() && (file.permissions() & othersMayRead) == 0,
               "a settings file should be written for its owner alone");
    const QDateTime changed = file.metadataChangeTime();
    // The clock must pass the last change, or a new one would not show.
    while (QDateTime::currentDateTimeUtc() <= changed.addMSecs(20))
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    {
        const openscpui::AppSettings store(path, QSettings::IniFormat);
        (void)store.value(QStringLiteral("key"));
    }
    file.refresh();
    test.check(file.metadataChangeTime() == changed,
               "reading a setting should leave its file as it was");

    test.check(QFile::setPermissions(path, QFileDevice::ReadOwner |
                                               QFileDevice::WriteOwner |
                                               othersMayRead),
               "the settings file should take a looser mode");
    {
        const openscpui::AppSettings store(path, QSettings::IniFormat);
        (void)store.value(QStringLiteral("key"));
    }
    file.refresh();
    test.check((file.permissions() & othersMayRead) == 0,
               "a settings file others can read should be made private again");
}

OPENSCP_TEST(testNewSettingsFilesAreNeverReadableByOthers, test) {
    // QSettings writes through a temporary file that takes the mode of the
    // file it replaces; for a new file, the umask's. Both were readable by
    // others until the write ended, while another thread could look.
    std::vector<QSettings::Format> formats = {QSettings::IniFormat};
#ifndef Q_OS_DARWIN
    // What the app uses outside Windows: the same INI file.
    formats.push_back(QSettings::NativeFormat);
#endif
    TemporaryDir folder;
    for (const QSettings::Format format : formats) {
        bool exposed = false;
        for (int round = 0; round < 10 && !exposed; ++round) {
            const QString directory =
                folder.filePath(QStringLiteral("%1-%2")
                                    .arg(static_cast<int>(format))
                                    .arg(round));
            const QString path = directory + QStringLiteral("/settings.ini");
            test.check(QDir().mkpath(directory),
                       "the settings folder should be created");
            std::atomic<bool> writing{true};
            std::atomic<bool> loose{false};
            std::thread watcher([&] {
                while (writing.load()) {
                    for (const QFileInfo &entry : QDir(directory).entryInfoList(
                             QDir::Files | QDir::Hidden)) {
                        // QSettings' lock file holds no settings.
                        if (entry.suffix() == QStringLiteral("lock"))
                            continue;
                        struct stat status {};
                        if (::stat(
                                QFile::encodeName(entry.filePath()).constData(),
                                &status) == 0 &&
                            (status.st_mode & 0077) != 0)
                            loose = true;
                    }
                }
            });
            {
                openscpui::AppSettings store(path, format);
                store.setValue(QStringLiteral("key"), QStringLiteral("value"));
            }
            writing = false;
            watcher.join();
            exposed = loose.load();
        }
        test.check(!exposed,
                   "a new settings file should never be readable by others, "
                   "not even while it is first written (format " +
                       std::to_string(static_cast<int>(format)) + ")");
    }
}
#endif

OPENSCP_TEST(testCountsTakeTheirPluralForms, test) {
    // A count picks its form in every language, English too: the status bar
    // said "Queued: 1 downloads".
    const std::vector<std::pair<const char *, const char *>> messages = {
        {"MainWindow", "Queued: %n downloads"},
        {"MainWindow", "Uploaded %n files"},
        {"SyncCoordinator", "%n folders could not be read."},
        {"SyncDialog", "%n conflicts"}};
    for (const char *language : {"de", "en", "es", "fr", "pt"}) {
        QTranslator translator;
        const QString catalog =
            QStringLiteral(":/i18n/openscp_%1.qm").arg(QLatin1String(language));
        test.check(translator.load(catalog),
                   "the catalog should load: " + catalog.toStdString());
        QCoreApplication::installTranslator(&translator);
        for (const auto &[context, source] : messages) {
            const QString one =
                QCoreApplication::translate(context, source, nullptr, 1);
            const QString two =
                QCoreApplication::translate(context, source, nullptr, 2);
            test.check(
                QString(one).replace(QLatin1Char('1'), QLatin1Char('#')) !=
                    QString(two).replace(QLatin1Char('2'), QLatin1Char('#')),
                std::string(language) + " should not say one and two " +
                    "the same way: " + one.toStdString() + " / " +
                    two.toStdString());
        }
        QCoreApplication::removeTranslator(&translator);
    }
}

// The result read "Moved OK: 1  |  Failed: 0  |  Skipped: 0".
OPENSCP_TEST(testAnOperationOnFilesSaysHowItEnded, test) {
    using openscpui::ActionResult;
    using openscpui::EntryOperation;
    const QString name = QStringLiteral("a%1.txt");
    const auto says = [&](EntryOperation operation,
                          const openscpui::EntryOutcome &outcome,
                          const char *text, ActionResult result) {
        const openscpui::ActionReport report =
            openscpui::describe(operation, outcome);
        test.check(report.text == QString::fromLatin1(text) &&
                       report.result == result &&
                       report.detail == outcome.error,
                   "it should say \"" + std::string(text) +
                       "\": " + report.text.toStdString());
    };
    const EntryOperation copy = EntryOperation::Copy;
    says(copy, {name, 1}, "Copied a%1.txt", ActionResult::Done);
    says(EntryOperation::Move, {name, 1}, "Moved a%1.txt", ActionResult::Done);
    says(EntryOperation::MoveToTrash, {name, 1}, "Moved a%1.txt to the Trash",
         ActionResult::Done);
    says(EntryOperation::Delete,
         {name, 0, 1, 0, false, QStringLiteral("In use")},
         "Could not delete a%1.txt", ActionResult::Failed);
    says(copy, {{}, 3}, "Copied 3 items", ActionResult::Done);
    says(copy, {{}, 0, 2}, "Could not copy 2 items", ActionResult::Failed);
    says(copy, {{}, 3, 2, 1}, "Copied 3 items, 2 failed, 1 skipped",
         ActionResult::Failed);
    says(copy, {{}, 0, 0, 2}, "Skipped 2 items", ActionResult::Canceled);
    says(copy, {{}, 3, 0, 0, true}, "Copied 3 items before canceling",
         ActionResult::Canceled);
    // Part of a folder can be gone, so it does not say that nothing was.
    says(EntryOperation::Delete, {name, 0, 0, 0, true},
         "Canceled before finishing", ActionResult::Canceled);
}

// A value from another version, or one edited by hand, must not replace files
// without asking.
OPENSCP_TEST(testAnUnknownExistingFileModeAsks, test) {
    const std::pair<const char *, TransferConflictPolicy> cases[] = {
        {"", TransferConflictPolicy::Ask},
        {"ask", TransferConflictPolicy::Ask},
        {"skip", TransferConflictPolicy::Skip},
        {"newer", TransferConflictPolicy::NewerOnly},
        {"rename", TransferConflictPolicy::Rename},
        {"overwrite", TransferConflictPolicy::Ask},
    };
    openscpui::AppSettings settings;
    for (const auto &[mode, policy] : cases) {
        settings.setValue(openscpui::settingskeys::kTransferExistingFileMode,
                          QString::fromLatin1(mode));
        test.check(storedExistingFilePolicy(settings) == policy,
                   std::string("the mode should have its policy: ") + mode);
    }
    settings.remove(openscpui::settingskeys::kTransferExistingFileMode);
}

OPENSCP_TEST(testLocalEntryNamesFollowThisComputer, test) {
    test.check(isValidLocalEntryName(QStringLiteral("report.txt")),
               "an ordinary name should be a valid local name");
    test.check(!isValidLocalEntryName(QStringLiteral("..")),
               "a relative reference is never a local name");
#ifdef Q_OS_WIN
    // REPORT~1.TXT and DOCUME~1 have the form of the short names Windows
    // makes for long ones, which open the long-named entry instead.
    for (const char *name :
         {"a:b", "CON", "nul.txt", "COM1.log", "trailing.", "trailing ",
          "what?", "pipe|name", "REPORT~1.TXT", "docume~1", "RE3A5F~1.TXT"}) {
        QString why;
        test.check(!isValidLocalEntryName(QString::fromUtf8(name), &why) &&
                       !why.isEmpty(),
                   std::string("Windows should refuse the local name ") + name);
    }
    // No short name Windows makes has a space, a longer base or extension,
    // or no number after the tilde.
    for (const char *name : {"README.TXT", "a b~1.txt", "FILE~1.HTML",
                             "notes~2026.txt", "draft.txt~", "~$draft.docx"}) {
        test.check(isValidLocalEntryName(QString::fromUtf8(name)),
                   std::string("Windows should accept the local name ") + name);
    }
#else
    test.check(isValidLocalEntryName(QStringLiteral("a:b")) &&
                   isValidLocalEntryName(QStringLiteral("CON")) &&
                   isValidLocalEntryName(QStringLiteral("trailing.")) &&
                   isValidLocalEntryName(QStringLiteral("REPORT~1.TXT")),
               "POSIX should accept the names only Windows refuses");
#endif
}

OPENSCP_TEST(testTerminalTransferStatuses, test) {
    using Status = TransferTask::Status;
    for (const Status status : {Status::Done, Status::Error, Status::Canceled,
                                Status::Skipped, Status::Warning}) {
        test.check(isTerminalTransferStatus(status),
                   "every completed outcome should be terminal");
    }
    for (const Status status :
         {Status::Queued, Status::Running, Status::Paused,
          Status::WaitingForConnection, Status::RetryWaiting}) {
        test.check(!isTerminalTransferStatus(status),
                   "an actionable transfer state should not be terminal");
    }
}

void fillModel(RemoteModel &model, int rows) {
    std::vector<openscp::FileInfo> entries;
    entries.reserve(static_cast<std::size_t>(rows));
    for (int row = 0; row < rows; ++row) {
        openscp::FileInfo info;
        info.name = "entry-" + std::to_string(row);
        info.has_size = true;
        info.mode = 0100644u;
        entries.push_back(info);
    }
    model.setEntries(QStringLiteral("/"), entries);
}

OPENSCP_TEST(testRowSelectionMergesConsecutiveRows, test) {
    RemoteModel model;
    fillModel(model, 10);
    const QItemSelection selection =
        openscpui::rowSelection(model, {}, {4, 1, 2, 3, 7, 1});
    test.check(selection.size() == 2,
               "consecutive rows should become one range each");
    if (selection.size() != 2)
        return;
    test.check(selection[0].top() == 1 && selection[0].bottom() == 4 &&
                   selection[1].top() == 7 && selection[1].bottom() == 7,
               "ranges should cover the rows that were asked for, in order");
    test.check(selection[0].left() == 0 &&
                   selection[0].right() == model.columnCount() - 1,
               "each range should cover the whole row");
    QVector<int> selectedRows;
    for (const QModelIndex &index : selection.indexes()) {
        if (index.column() == 0)
            selectedRows.push_back(index.row());
    }
    std::sort(selectedRows.begin(), selectedRows.end());
    test.check(selectedRows == QVector<int>({1, 2, 3, 4, 7}),
               "the selection should hold every requested row once");
}

OPENSCP_TEST(testRowSelectionIgnoresRowsOutsideTheModel, test) {
    RemoteModel model;
    fillModel(model, 3);
    test.check(openscpui::rowSelection(model, {}, {}).isEmpty(),
               "no rows should give an empty selection");
    const QItemSelection selection =
        openscpui::rowSelection(model, {}, {-1, 0, 1, 3, 99});
    test.check(selection.size() == 1 && selection[0].top() == 0 &&
                   selection[0].bottom() == 1,
               "rows outside the model should be left out");
}

} // namespace

int main(int argc, char **argv) {
    moveToSystemTrash = &TestTrash::take;
    const SettingsFolders &folders = settingsFolders();
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       folders.user.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope,
                       folders.machine.path());
    openscp::test::TestHarness harness("UI utility");
    return harness.runWithApplication<QCoreApplication>(argc, argv);
}
