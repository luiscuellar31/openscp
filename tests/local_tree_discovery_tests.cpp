#include "PlatformTestSupport.hpp"
#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/remote/LocalTreeDiscovery.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QStringList>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <utility>

namespace {

using openscp::testsupport::TemporaryDir;
using openscp::testsupport::waitUntil;

bool writeFile(const QString &path, QByteArray contents = "x") {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    return file.write(contents) == contents.size();
}

OPENSCP_TEST(testBatchesEmptyFoldersAndEventLoop, test) {
    TemporaryDir root;
    test.check(QDir().mkpath(root.filePath("empty")),
               "empty directory fixture should initialize");
    test.check(QDir().mkpath(root.filePath("nested/deeper")),
               "nested directory fixture should initialize");
    for (int index = 0; index < 511; ++index) {
        test.check(writeFile(root.filePath(
                       QStringLiteral("nested/file-%1").arg(index))),
                   "batch fixture file should be writable");
    }

    LocalTreeDiscovery discovery;
    LocalTreeDiscoveryOptions options;
    options.roots = {{root.path()}};
    bool eventLoopAdvanced = false;
    bool finished = false;
    QVector<LocalTreeDiscoveryEntry> entries;
    int maximumBatchSize = 0;
    QObject::connect(&discovery, &LocalTreeDiscovery::batchReady, &discovery,
                     [&](const LocalTreeDiscoveryBatch &batch) {
                         maximumBatchSize = std::max(maximumBatchSize,
                                                     int(batch.entries.size()));
                         entries += batch.entries;
                     });
    QObject::connect(
        &discovery, &LocalTreeDiscovery::finished, &discovery,
        [&](const LocalTreeDiscoveryCounters &) { finished = true; });
    QTimer::singleShot(0, &discovery, [&] { eventLoopAdvanced = true; });

    discovery.start(options);
    test.check(waitUntil([&] { return finished; }), "discovery should finish");
    test.check(eventLoopAdvanced, "discovery must not block the Qt event loop");
    test.check(maximumBatchSize <= 250,
               "default discovery batches must contain at most 250 items");
    test.check(entries.size() == 515,
               "all files and directories should be emitted exactly once");
    QSet<QString> discoveredDirectories;
    for (const auto &entry : entries) {
        const QString parent = QFileInfo(entry.localPath).absolutePath();
        test.check(entry.relativePath.isEmpty() ||
                       discoveredDirectories.contains(parent),
                   "directories must precede their children across batches");
        if (entry.type == LocalTreeDiscoveryEntry::Type::Directory)
            discoveredDirectories.insert(entry.localPath);
    }
    const auto emptyDirectory = std::find_if(
        entries.cbegin(), entries.cend(),
        [&](const LocalTreeDiscoveryEntry &entry) {
            return entry.type == LocalTreeDiscoveryEntry::Type::Directory &&
                   entry.localPath == root.filePath("empty");
        });
    test.check(emptyDirectory != entries.cend(),
               "empty directories should be explicit discovery entries");
}

OPENSCP_TEST(testRootsInsideAcceptedRootsAreSkipped, test) {
    TemporaryDir root;
    const QString folder = root.filePath(QStringLiteral("dir"));
    const QString sibling = root.filePath(QStringLiteral("dir2"));
    test.check(QDir().mkpath(folder + QStringLiteral("/sub")) &&
                   QDir().mkpath(sibling) &&
                   writeFile(folder + QStringLiteral("/sub/inner.txt")) &&
                   writeFile(sibling + QStringLiteral("/other.txt")),
               "the root fixtures should be created");

    LocalTreeDiscovery discovery;
    LocalTreeDiscoveryOptions options;
    // The nested root and the duplicate add nothing; dir2 only shares a
    // prefix with dir.
    options.roots = {{folder},
                     {folder + QStringLiteral("/sub/inner.txt")},
                     {folder},
                     {sibling}};
    bool finished = false;
    QVector<LocalTreeDiscoveryEntry> entries;
    QObject::connect(&discovery, &LocalTreeDiscovery::batchReady, &discovery,
                     [&](const LocalTreeDiscoveryBatch &batch) {
                         entries += batch.entries;
                     });
    QObject::connect(
        &discovery, &LocalTreeDiscovery::finished, &discovery,
        [&](const LocalTreeDiscoveryCounters &) { finished = true; });
    discovery.start(options);
    test.check(waitUntil([&] { return finished; }), "discovery should finish");

    QStringList paths;
    for (const auto &entry : entries)
        paths.push_back(QDir(root.path()).relativeFilePath(entry.localPath));
    paths.sort();
    test.check(paths == QStringList{QStringLiteral("dir"),
                                    QStringLiteral("dir/sub"),
                                    QStringLiteral("dir/sub/inner.txt"),
                                    QStringLiteral("dir2"),
                                    QStringLiteral("dir2/other.txt")},
               "each entry should be discovered once: " +
                   paths.join(QLatin1Char(',')).toStdString());
}

OPENSCP_TEST(testIncrementalDescentAndCancellation, test) {
    TemporaryDir root;
    for (int index = 0; index < 128; ++index) {
        const QString path = root.filePath(QStringLiteral("dir-%1").arg(index));
        test.check(QDir().mkpath(path) &&
                       writeFile(QDir(path).filePath("leaf")),
                   "wide directory fixture should initialize");
    }

    LocalTreeDiscovery discovery;
    LocalTreeDiscoveryOptions options;
    options.roots = {{root.path()}};
    options.batchSize = 3;
    bool canceled = false;
    bool finished = false;
    QVector<LocalTreeDiscoveryEntry> entries;
    LocalTreeDiscoveryCounters finalCounters;
    QObject::connect(&discovery, &LocalTreeDiscovery::batchReady, &discovery,
                     [&](const LocalTreeDiscoveryBatch &batch) {
                         entries += batch.entries;
                         discovery.cancel();
                     });
    QObject::connect(&discovery, &LocalTreeDiscovery::canceled, &discovery,
                     [&](const LocalTreeDiscoveryCounters &counters) {
                         finalCounters = counters;
                         canceled = true;
                     });
    QObject::connect(
        &discovery, &LocalTreeDiscovery::finished, &discovery,
        [&](const LocalTreeDiscoveryCounters &) { finished = true; });

    discovery.start(options);
    test.check(waitUntil([&] { return canceled; }),
               "cancel during incremental descent should stop open iterators");
    test.check(!finished && entries.size() == 3 && finalCounters.itemCount == 3,
               "cancel at a batch boundary must prevent further enumeration");
    if (entries.size() == 3) {
        test.check(entries[1].type ==
                           LocalTreeDiscoveryEntry::Type::Directory &&
                       entries[2].localPath ==
                           QDir(entries[1].localPath).filePath("leaf"),
                   "descend into a directory before collecting its siblings");
    }
}

OPENSCP_TEST(testCancellation, test) {
    TemporaryDir root;
    for (int index = 0; index < 100; ++index) {
        test.check(
            writeFile(root.filePath(QStringLiteral("file-%1").arg(index))),
            "cancellation fixture file should be writable");
    }

    LocalTreeDiscovery discovery;
    LocalTreeDiscoveryOptions options;
    options.roots = {{root.path()}};
    options.batchSize = 1;
    bool canceled = false;
    int batches = 0;
    QObject::connect(&discovery, &LocalTreeDiscovery::batchReady, &discovery,
                     [&](const LocalTreeDiscoveryBatch &) {
                         ++batches;
                         if (batches == 1)
                             discovery.cancel();
                     });
    QObject::connect(
        &discovery, &LocalTreeDiscovery::canceled, &discovery,
        [&](const LocalTreeDiscoveryCounters &) { canceled = true; });

    discovery.start(options);
    test.check(waitUntil([&] { return canceled; }),
               "cancel should stop discovery and emit canceled");
    test.check(batches < 101,
               "cancel should prevent the remaining entries from batching");
}

OPENSCP_TEST(testLargeTreeConfirmationAndDepthCounters, test) {
    TemporaryDir root;
    test.check(QDir().mkpath(root.filePath("a/b/c")),
               "depth fixture should initialize");
    test.check(writeFile(root.filePath("one")) &&
                   writeFile(root.filePath("two")) &&
                   writeFile(root.filePath("three")),
               "limit fixture files should initialize");
    const bool madeSymlink = openscp::testsupport::createLocalLink(
        root.filePath("one"), root.filePath("one-link"));
    const bool madeInvalidName =
        writeFile(root.filePath(QStringLiteral("invalid\nname")));

    LocalTreeDiscovery discovery;
    LocalTreeDiscoveryOptions options;
    options.roots = {{root.path()}};
    options.batchSize = 2;
    options.confirmationItemLimit = 2;
    options.maximumDepth = 1;
    bool finished = false;
    int confirmations = 0;
    LocalTreeDiscoveryCounters finalCounters;
    QObject::connect(&discovery,
                     &LocalTreeDiscovery::largeTreeConfirmationRequired,
                     &discovery, [&](const LocalTreeDiscoveryCounters &) {
                         ++confirmations;
                         discovery.continueAfterLargeTreeConfirmation();
                     });
    QObject::connect(&discovery, &LocalTreeDiscovery::finished, &discovery,
                     [&](const LocalTreeDiscoveryCounters &counters) {
                         finalCounters = counters;
                         finished = true;
                     });

    discovery.start(options);
    test.check(waitUntil([&] { return finished; }),
               "confirmed large discovery should continue");
    test.check(confirmations == 1,
               "large-tree confirmation should be requested only once");
    test.check(finalCounters.depthLimits > 0,
               "maximum-depth omissions should be counted");
    if (madeSymlink) {
        test.check(finalCounters.skippedSymlinks == 1,
                   "symbolic-link omissions should be counted");
    }
    if (madeInvalidName) {
        test.check(finalCounters.invalidNames == 1,
                   "unsafe local names should be counted");
    }
}

OPENSCP_TEST(testBackpressureHysteresis, test) {
    TemporaryDir root;
    for (int index = 0; index < 20; ++index) {
        test.check(
            writeFile(root.filePath(QStringLiteral("file-%1").arg(index))),
            "backpressure fixture file should be writable");
    }

    LocalTreeDiscovery discovery;
    LocalTreeDiscoveryOptions options;
    options.roots = {{root.path()}};
    options.batchSize = 2;
    options.pendingHighWatermark = 2;
    options.pendingLowWatermark = 1;
    bool finished = false;
    int batches = 0;
    QObject::connect(&discovery, &LocalTreeDiscovery::batchReady, &discovery,
                     [&](const LocalTreeDiscoveryBatch &) {
                         ++batches;
                         if (batches == 2)
                             discovery.setPendingTaskCount(2);
                     });
    QObject::connect(
        &discovery, &LocalTreeDiscovery::finished, &discovery,
        [&](const LocalTreeDiscoveryCounters &) { finished = true; });

    discovery.start(options);
    test.check(waitUntil([&] { return batches >= 2; }),
               "backpressure fixture should produce initial batches");
    QElapsedTimer pauseTimer;
    pauseTimer.start();
    while (pauseTimer.elapsed() < 100) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    test.check(batches == 2 && !finished,
               "reaching the high watermark should pause further discovery");
    discovery.setPendingTaskCount(0);
    test.check(waitUntil([&] { return finished; }),
               "dropping below the low watermark should resume discovery");
    test.check(batches > 2,
               "resumed discovery should deliver remaining batches");
}

OPENSCP_TEST(testZeroDepthAndEmptyRoots, test) {
    TemporaryDir root;
    test.check(QDir().mkpath(root.filePath("empty")) &&
                   QDir().mkpath(root.filePath("nonempty")) &&
                   writeFile(root.filePath("nonempty/.hidden")),
               "depth-zero fixtures should initialize");
    LocalTreeDiscovery discovery;
    LocalTreeDiscoveryOptions options;
    options.roots = {{root.filePath("empty")}, {root.filePath("nonempty")}};
    options.maximumDepth = 0;
    options.batchSize = 1;
    bool finished = false;
    QVector<LocalTreeDiscoveryEntry> entries;
    LocalTreeDiscoveryCounters finalCounters;
    QObject::connect(&discovery, &LocalTreeDiscovery::batchReady, &discovery,
                     [&](const LocalTreeDiscoveryBatch &batch) {
                         entries += batch.entries;
                     });
    QObject::connect(&discovery, &LocalTreeDiscovery::finished, &discovery,
                     [&](const LocalTreeDiscoveryCounters &counters) {
                         finalCounters = counters;
                         finished = true;
                     });
    discovery.start(options);
    test.check(waitUntil([&] { return finished; }),
               "depth-zero discovery should finish");
    test.check(entries.size() == 2 && finalCounters.itemCount == 2 &&
                   finalCounters.depthLimits == 1 &&
                   finalCounters.knownBytes == 0,
               "emit both roots and count only the nonempty depth omission");
    if (entries.size() == 2) {
        test.check(entries[0].rootIndex == 0 && entries[1].rootIndex == 1 &&
                       entries[0].relativePath.isEmpty() &&
                       entries[1].relativePath.isEmpty(),
                   "multiple roots must retain their identities");
    }
}

OPENSCP_TEST(testHiddenEntriesSymlinkDirectoryAndByteLimit, test) {
    TemporaryDir root;
    TemporaryDir outside;
    test.check(QDir().mkpath(root.filePath(".empty")) &&
                   writeFile(root.filePath(".hidden"), "hello") &&
                   writeFile(outside.filePath("excluded")),
               "hidden-entry fixtures should initialize");
    const bool madeSymlink = openscp::testsupport::createLocalLink(
        outside.path(), root.filePath("directory-link"));
    LocalTreeDiscovery discovery;
    LocalTreeDiscoveryOptions options;
    options.roots = {{root.path()}};
    options.batchSize = 1;
    options.confirmationKnownBytesLimit = 4;
    bool finished = false;
    int confirmations = 0;
    LocalTreeDiscoveryCounters finalCounters;
    QVector<LocalTreeDiscoveryEntry> entries;
    QObject::connect(&discovery, &LocalTreeDiscovery::batchReady, &discovery,
                     [&](const LocalTreeDiscoveryBatch &batch) {
                         entries += batch.entries;
                     });
    QObject::connect(
        &discovery, &LocalTreeDiscovery::largeTreeConfirmationRequired,
        &discovery, [&](const LocalTreeDiscoveryCounters &counters) {
            ++confirmations;
            test.check(counters.knownBytes == 5,
                       "byte confirmation must include hidden files");
            discovery.continueAfterLargeTreeConfirmation();
        });
    QObject::connect(&discovery, &LocalTreeDiscovery::finished, &discovery,
                     [&](const LocalTreeDiscoveryCounters &counters) {
                         finalCounters = counters;
                         finished = true;
                     });
    discovery.start(options);
    test.check(waitUntil([&] { return finished; }),
               "hidden-entry discovery should finish after confirmation");
    test.check(
        confirmations == 1 && entries.size() == 3 &&
            finalCounters.itemCount == 3 && finalCounters.knownBytes == 5,
        "include hidden files and empty directories without link traversal");
    if (madeSymlink)
        test.check(finalCounters.skippedSymlinks == 1,
                   "directory symlinks must be skipped rather than descended");
}

OPENSCP_TEST(testSystemFilesCanBeLeftOut, test) {
    TemporaryDir root;
    const QString site = root.filePath("site");
    const QString chosen = root.filePath(".DS_Store");
    test.check(QDir().mkpath(site + "/img") && writeFile(chosen) &&
                   writeFile(site + "/.DS_Store") &&
                   writeFile(site + "/index.html") &&
                   writeFile(site + "/img/Thumbs.db") &&
                   writeFile(site + "/img/Desktop.ini") &&
                   writeFile(site + "/img/photo.jpg"),
               "the folder with system files should be created");
    for (const bool skip : {false, true}) {
        LocalTreeDiscovery discovery;
        LocalTreeDiscoveryOptions options;
        options.roots = {{site}, {chosen}};
        options.skipSystemFiles = skip;
        bool finished = false;
        quint64 skipped = 0;
        QStringList names;
        QObject::connect(&discovery, &LocalTreeDiscovery::batchReady,
                         &discovery, [&](const LocalTreeDiscoveryBatch &batch) {
                             for (const auto &entry : batch.entries)
                                 names << QFileInfo(entry.localPath).fileName();
                         });
        QObject::connect(&discovery, &LocalTreeDiscovery::finished, &discovery,
                         [&](const LocalTreeDiscoveryCounters &counters) {
                             skipped = counters.skippedSystemFiles;
                             finished = true;
                         });
        discovery.start(options);
        test.check(waitUntil([&] { return finished; }),
                   "a folder with system files should be scanned");
        names.sort();
        const QStringList expected =
            skip ? QStringList{".DS_Store", "img", "index.html", "photo.jpg",
                               "site"}
                 : QStringList{".DS_Store", ".DS_Store", "Desktop.ini",
                               "Thumbs.db", "img",       "index.html",
                               "photo.jpg", "site"};
        test.check(names == expected && skipped == (skip ? 3U : 0U),
                   "only the option should leave system files out: " +
                       names.join(QStringLiteral(" ")).toStdString());
    }
}

#ifdef Q_OS_WIN
OPENSCP_TEST(testWindowsShortcutsAreDiscoveredAsFiles, test) {
    // Qt's isDir(), size() and canonicalFilePath() describe the entry a
    // shortcut leads to; uploads take the shortcut as the file it is.
    TemporaryDir root;
    TemporaryDir outside;
    const QString folderShortcut = root.filePath("folder.lnk");
    const QString fileShortcut = root.filePath("file.lnk");
    test.check(writeFile(outside.filePath("big.txt"), QByteArray(5000, 'x')) &&
                   QFile::link(outside.path(), folderShortcut) &&
                   QFile::link(outside.filePath("big.txt"), fileShortcut),
               "shortcut fixtures should initialize");
    const auto ownSize = [](const QString &path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? quint64(file.size()) : 0;
    };

    // A shortcut root is not the folder it leads to, which is a root of its
    // own here.
    LocalTreeDiscovery discovery;
    LocalTreeDiscoveryOptions options;
    options.roots = {{outside.path()}, {folderShortcut}, {root.path()}};
    bool finished = false;
    QVector<LocalTreeDiscoveryEntry> entries;
    QObject::connect(&discovery, &LocalTreeDiscovery::batchReady, &discovery,
                     [&](const LocalTreeDiscoveryBatch &batch) {
                         entries += batch.entries;
                     });
    QObject::connect(
        &discovery, &LocalTreeDiscovery::finished, &discovery,
        [&](const LocalTreeDiscoveryCounters &) { finished = true; });
    discovery.start(options);
    test.check(waitUntil([&] { return finished; }),
               "shortcut discovery should finish");
    const auto typeAndSize = [&](int rootIndex, const QString &path) {
        for (const LocalTreeDiscoveryEntry &entry : entries) {
            if (entry.rootIndex == rootIndex && entry.localPath == path)
                return std::make_pair(int(entry.type), entry.size);
        }
        return std::make_pair(-1, quint64(0));
    };
    const auto file = int(LocalTreeDiscoveryEntry::Type::File);
    test.check(typeAndSize(0, outside.filePath("big.txt")).first == file &&
                   typeAndSize(1, folderShortcut) ==
                       std::make_pair(file, ownSize(folderShortcut)),
               "a shortcut root and the folder it leads to should both be "
               "uploaded");
    test.check(typeAndSize(2, folderShortcut) ==
                       std::make_pair(file, ownSize(folderShortcut)) &&
                   typeAndSize(2, fileShortcut) ==
                       std::make_pair(file, ownSize(fileShortcut)),
               "shortcuts in a folder should be files of their own size");
}
#endif

} // namespace

int main(int argc, char **argv) {
    openscp::test::TestHarness harness("local tree discovery");
    return harness.runWithApplication<QCoreApplication>(argc, argv);
}
