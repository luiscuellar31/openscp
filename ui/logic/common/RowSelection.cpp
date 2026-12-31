#include "logic/common/RowSelection.hpp"

#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QFileSystemModel>
#include <QItemSelectionModel>

#include <algorithm>
#include <memory>
#include <utility>

namespace openscpui {

QItemSelection rowSelection(const QAbstractItemModel &model,
                            const QModelIndex &parent, QVector<int> rows) {
    QItemSelection selection;
    if (rows.isEmpty())
        return selection;

    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    const int lastColumn = std::max(0, model.columnCount(parent) - 1);
    const int rowCount = model.rowCount(parent);
    for (qsizetype index = 0; index < rows.size();) {
        const int first = rows[index];
        if (first < 0 || first >= rowCount) {
            ++index;
            continue;
        }
        int last = first;
        while (++index < rows.size() && rows[index] == last + 1 &&
               rows[index] < rowCount) {
            last = rows[index];
        }
        selection.select(model.index(first, 0, parent),
                         model.index(last, lastColumn, parent));
    }
    return selection;
}

QModelIndexList selectedRows(const QAbstractItemView &view) {
    QModelIndexList rows;
    const QModelIndex folder = view.rootIndex();
    // A local panel that loses its folder shows the whole disk instead.
    const bool lostFolder =
        !folder.isValid() &&
        qobject_cast<const QFileSystemModel *>(view.model());
    if (!view.selectionModel() || lostFolder)
        return rows;
    const QItemSelection selection = view.selectionModel()->selection();
    for (const QItemSelectionRange &range : selection) {
        if (range.parent() != folder)
            continue;
        for (int row = range.top(); row <= range.bottom(); ++row) {
            const QModelIndex index = range.model()->index(row, 0, folder);
            if (index.flags().testFlag(Qt::ItemIsSelectable))
                rows.push_back(index);
        }
    }
    return rows;
}

void keepSelectionWhenSorted(QAbstractItemView &view,
                             const QFileSystemModel &files) {
    const auto chosen = std::make_shared<QList<QPersistentModelIndex>>();
    QObject::connect(
        &files, &QAbstractItemModel::layoutAboutToBeChanged, &view,
        [&view, &files, chosen] {
            // While connected, the right panel shows another model.
            const QModelIndexList rows =
                view.model() == &files ? selectedRows(view) : QModelIndexList();
            *chosen = QList<QPersistentModelIndex>(rows.cbegin(), rows.cend());
        });
    QObject::connect(
        &files, &QAbstractItemModel::layoutChanged, &view,
        [&view, &files, chosen] {
            if (chosen->isEmpty())
                return;
            QVector<int> rows;
            rows.reserve(chosen->size());
            for (const QPersistentModelIndex &row : std::as_const(*chosen))
                rows.push_back(row.row());
            chosen->clear();
            view.selectionModel()->clearSelection();
            view.selectionModel()->select(
                rowSelection(files, view.rootIndex(), std::move(rows)),
                QItemSelectionModel::Select);
        });
}

} // namespace openscpui
