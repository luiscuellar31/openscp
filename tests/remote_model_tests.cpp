// Data-model tests for remote listings. The model must remain independent of
// network clients and expose stable Qt model semantics while controller jobs
// run elsewhere.
#include "TestHarness.hpp"
#include "logic/remote/RemoteModel.hpp"

#include <QCoreApplication>
#include <QIcon>
#include <QItemSelectionModel>
#include <QMimeData>
#include <QPersistentModelIndex>
#include <QStringList>
#include <QUrl>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

openscp::FileInfo entry(std::string name, bool directory, std::uint64_t size,
                        bool hasSize, std::uint64_t mtime, std::uint32_t mode) {
    openscp::FileInfo info;
    info.name = std::move(name);
    info.is_dir = directory;
    info.size = size;
    info.has_size = hasSize;
    info.mtime = mtime;
    info.mode = mode;
    return info;
}

OPENSCP_TEST(testLoadingAndReplacement, test) {
    RemoteModel model;
    int loadSignals = 0;
    QString loadedPath;
    QObject::connect(&model, &RemoteModel::rootPathLoaded,
                     [&](const QString &path) {
                         ++loadSignals;
                         loadedPath = path;
                     });

    model.setLoading(QStringLiteral("//incoming/./nightly"));
    test.check(model.isLoading() && model.rowCount() == 1,
               "loading state should expose one placeholder row");
    test.check(model.data(model.index(0, 0), Qt::DisplayRole).toString() ==
                   QStringLiteral("Loading…"),
               "loading state should expose a readable placeholder");
    test.check(model.flags(model.index(0, 0)) == Qt::ItemIsEnabled,
               "loading placeholder must not be selectable or draggable");

    const std::vector<openscp::FileInfo> entries{
        entry("zeta.txt", false, 4096, true, 1'700'000'000, 0100644),
        entry("folder", true, 0, false, 1'700'000'001, 0040755),
        entry(".hidden", false, 1, true, 1'700'000'002, 0100600),
        entry("unknown.bin", false, 0, false, 0, 0100644),
    };
    model.setEntries(QStringLiteral("//incoming/./nightly"), entries);

    test.check(!model.isLoading() && model.rowCount() == 3,
               "entry replacement should clear loading and filter hidden rows");
    test.check(model.rootPath() == QStringLiteral("/incoming/nightly") &&
                   loadedPath == model.rootPath() && loadSignals == 1,
               "entry replacement should normalize and announce its root");
    test.check(model.nameAt(model.index(0, 0)) == QStringLiteral("folder") &&
                   model.isDir(model.index(0, 0)),
               "directories should sort before files");
    // It showed "folder/", as ls -F does; the icon tells a folder.
    test.check(model.data(model.index(0, 0), Qt::DisplayRole).toString() ==
                   QStringLiteral("folder"),
               "a folder should show its name as the local panel does");
    test.check(
        model.data(model.index(0, 0), Qt::AccessibleDescriptionRole)
                    .toString() == QStringLiteral("Folder") &&
            !model.data(model.index(1, 0), Qt::AccessibleDescriptionRole)
                 .isValid(),
        "a screen reader should tell a folder, which only the icon shows");
    test.check(model.data(model.index(1, 1), Qt::TextAlignmentRole).toInt() ==
                   static_cast<int>(Qt::AlignTrailing | Qt::AlignVCenter),
               "sizes should line up at their end, as in the local panel");
    test.check(model.data(model.index(0, 3), Qt::DisplayRole).toString() ==
                   QStringLiteral("drwxr-xr-x"),
               "permission text should preserve the remote mode");
    test.check(model.nameAt(model.index(1, 0)) ==
                       QStringLiteral("unknown.bin") &&
                   !model.hasSize(model.index(1, 0)),
               "unknown file sizes should remain distinguishable from zero");
    test.check(model.data(model.index(1, 1), Qt::DisplayRole).toString() ==
                   QString::fromUtf8("—"),
               "unknown sizes should have an explicit display value");
    test.check(model.flags(model.index(2, 0)).testFlag(Qt::ItemIsDragEnabled),
               "loaded entries should be draggable");
}

OPENSCP_TEST(testEntriesAskForTheIconOfTheirKind, test) {
    RemoteModel model;
    model.setEntries(
        QStringLiteral("/srv"),
        {entry("current", true, 0, false, 1'700'000'000, 0120777),
         entry("site.html", false, 10, true, 1'700'000'000, 0100644)});
    test.check(!model.data(model.index(0, 0), Qt::DecorationRole).isValid(),
               "a model without icons should show none");

    QStringList asked;
    model.setIcons([&asked](const QString &name, bool isDir, bool isLink) {
        asked << QStringLiteral("%1 %2 %3").arg(name).arg(isDir).arg(isLink);
        return QIcon();
    });
    for (int row = 0; row < model.rowCount(); ++row) {
        for (int column = 0; column < model.columnCount(); ++column)
            (void)model.data(model.index(row, column), Qt::DecorationRole);
    }
    test.check(asked == QStringList{QStringLiteral("current 1 1"),
                                    QStringLiteral("site.html 0 0")},
               "only the name should have an icon, of a link or a folder");
}

OPENSCP_TEST(testFilteringSortingAndMimeData, test) {
    RemoteModel model;
    model.setShowHidden(true);
    model.setEntries(QStringLiteral("/"),
                     {entry("small", false, 1, true, 0, 0100644),
                      entry("large", false, 50, true, 0, 0100644),
                      entry(".config", false, 10, true, 0, 0100600),
                      entry("dir", true, 0, false, 0, 0040755)});

    test.check(model.rowCount() == 4,
               "show-hidden should retain dot-prefixed entries");
    model.sort(1, Qt::DescendingOrder);
    test.check(model.isDir(model.index(0, 0)),
               "directories should remain grouped first for every sort");
    test.check(model.nameAt(model.index(1, 0)) == QStringLiteral("large") &&
                   model.sizeAt(model.index(1, 0)) == 50,
               "size sorting should order files without losing metadata");

    std::unique_ptr<QMimeData> mime(
        model.mimeData({model.index(1, 0), model.index(1, 1)}));
    test.check(mime != nullptr && mime->urls().isEmpty(),
               "the data-only model must not synchronously stage drag files");
    test.check(model.mimeTypes() ==
                   QStringList{QStringLiteral("text/uri-list")},
               "remote drags should advertise native file URLs");
}

QStringList namesInRowOrder(const RemoteModel &model) {
    QStringList names;
    for (int row = 0; row < model.rowCount(); ++row)
        names.push_back(model.nameAt(model.index(row, 0)));
    return names;
}

OPENSCP_TEST(testNamesSortAsInTheLocalPanel, test) {
    RemoteModel model;
    model.setEntries(QStringLiteral("/"),
                     {entry("photo10.jpg", false, 1, true, 0, 0100644),
                      entry("Photo1.jpg", false, 1, true, 0, 0100644),
                      entry("photo2.jpg", false, 1, true, 0, 0100644),
                      entry("album", false, 1, true, 0, 0100644)});
    test.check(namesInRowOrder(model) ==
                   QStringList{QStringLiteral("album"),
                               QStringLiteral("Photo1.jpg"),
                               QStringLiteral("photo2.jpg"),
                               QStringLiteral("photo10.jpg")},
               "names should sort by their numbers and whatever their case");
}

OPENSCP_TEST(testSortingKeepsSelectionOnItsEntries, test) {
    RemoteModel model;
    model.setEntries(QStringLiteral("/"),
                     {entry("alpha", false, 30, true, 3, 0100644),
                      entry("beta", false, 10, true, 1, 0100644),
                      entry("gamma", false, 20, true, 2, 0100644),
                      entry("tie-b", false, 5, true, 0, 0100644),
                      entry("tie-a", false, 5, true, 0, 0100644),
                      entry("dir", true, 0, false, 0, 0040755)});
    test.check(
        namesInRowOrder(model) ==
            QStringList({"dir", "alpha", "beta", "gamma", "tie-a", "tie-b"}),
        "entries should load sorted by name with folders first");

    QItemSelectionModel selection(&model);
    const QModelIndex beta = model.index(2, 0);
    selection.select(beta,
                     QItemSelectionModel::Select | QItemSelectionModel::Rows);
    selection.setCurrentIndex(beta, QItemSelectionModel::NoUpdate);
    const QPersistentModelIndex betaSize(model.index(2, 1));

    for (const auto &[column, order] :
         {std::pair{1, Qt::AscendingOrder}, std::pair{2, Qt::DescendingOrder},
          std::pair{0, Qt::DescendingOrder}}) {
        model.sort(column, order);
        const QModelIndexList selectedRows = selection.selectedRows();
        test.check(selectedRows.size() == 1 &&
                       model.nameAt(selectedRows.first()) ==
                           QStringLiteral("beta"),
                   "sorting should keep the selection on the same entry");
        test.check(model.nameAt(selection.currentIndex()) ==
                       QStringLiteral("beta"),
                   "sorting should keep the current index on the same entry");
        test.check(betaSize.row() == selection.currentIndex().row() &&
                       betaSize.column() == 1,
                   "sorting should keep persistent indexes in their column");
    }

    model.sort(1, Qt::AscendingOrder);
    test.check(
        namesInRowOrder(model) ==
            QStringList({"dir", "tie-a", "tie-b", "beta", "gamma", "alpha"}),
        "equal sizes should fall back to the name");
    model.sort(1, Qt::DescendingOrder);
    test.check(
        namesInRowOrder(model) ==
            QStringList({"dir", "alpha", "gamma", "beta", "tie-b", "tie-a"}),
        "a descending sort should reverse ties too");
}

OPENSCP_TEST(testAnUploadedEntryTakesItsPlaceWithoutAListing, test) {
    // An upload updates its own row instead of listing a large folder again.
    RemoteModel model;
    model.setEntries(QStringLiteral("/"),
                     {entry("alpha", false, 30, true, 3, 0100644),
                      entry("gamma", false, 20, true, 2, 0100644)});
    QItemSelectionModel selection(&model);
    const QModelIndex gamma = model.index(1, 0);
    selection.select(gamma,
                     QItemSelectionModel::Select | QItemSelectionModel::Rows);
    selection.setCurrentIndex(gamma, QItemSelectionModel::NoUpdate);

    model.upsertEntry(entry("beta", false, 10, true, 1, 0100644));
    test.check(namesInRowOrder(model) ==
                   QStringList({"alpha", "beta", "gamma"}),
               "a new entry should take its place in the sort order");
    const QModelIndexList selectedRows = selection.selectedRows();
    test.check(
        selectedRows.size() == 1 &&
            model.nameAt(selectedRows.first()) == QStringLiteral("gamma") &&
            model.nameAt(selection.currentIndex()) == QStringLiteral("gamma"),
        "the selection should stay on its entry");

    model.upsertEntry(entry("alpha", false, 99, true, 4, 0100644));
    test.check(namesInRowOrder(model) ==
                       QStringList({"alpha", "beta", "gamma"}) &&
                   model.sizeAt(model.index(0, 0)) == 99,
               "an entry by that name should be replaced, not added");
    model.upsertEntry(entry(".hidden", false, 1, true, 5, 0100600));
    test.check(model.rowCount() == 3 && model.hasEntry(QStringLiteral("beta")),
               "a hidden entry should stay out while hidden entries do");
}

OPENSCP_TEST(testLargeListingsShowTheirData, test) {
    RemoteModel model;
    std::vector<openscp::FileInfo> entries;
    entries.reserve(10'000);
    for (int index = 0; index < 10'000; ++index) {
        entries.push_back(entry("file-" + std::to_string(index) + ".dat", false,
                                static_cast<std::uint64_t>(index) + 1, true,
                                1'700'000'000, 0100640));
    }
    model.setEntries(QStringLiteral("/large"), entries);

    test.check(model.rowCount() == 10'000,
               "large remote listings should retain every visible entry");
    for (int row = 0; row < model.rowCount(); row += 97) {
        test.check(!model.data(model.index(row, 1), Qt::DisplayRole)
                        .toString()
                        .isEmpty(),
                   "large listing sizes should remain formatted");
        test.check(
            model.data(model.index(row, 3), Qt::DisplayRole).toString() ==
                QStringLiteral("-rw-r-----"),
            "large listings should show their permissions");
    }
}

} // namespace

int main(int argc, char **argv) {
    openscp::test::TestHarness harness("RemoteModel");
    return harness.runWithApplication<QCoreApplication>(argc, argv);
}
