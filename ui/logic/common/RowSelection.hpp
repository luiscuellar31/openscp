// Builds and reads whole-row selections of item views.
#pragma once

#include <QItemSelection>
#include <QModelIndex>
#include <QVector>

class QAbstractItemModel;
class QAbstractItemView;

namespace openscpui {

// One selection covering the given rows, with consecutive rows merged into
// ranges. Selecting it in a single call notifies observers once; selecting row
// by row notifies once per row, and every notification walks the selection
// built so far.
[[nodiscard]] QItemSelection rowSelection(const QAbstractItemModel &model,
                                          const QModelIndex &parent,
                                          QVector<int> rows);

// The first cell of each selected row, as QItemSelectionModel::selectedRows()
// gives it in a view that selects whole rows. Qt also checks each row against
// every range, which freezes the window when thousands of separate rows are
// selected, as searching a folder for "*.jpg" can leave them.
//
// Only rows of the folder in view count. A local panel keeps every folder it
// has listed in one model, where rows of another one can be selected without
// being seen, and a command must not reach files that nobody chose.
[[nodiscard]] QModelIndexList selectedRows(const QAbstractItemView &view);

} // namespace openscpui
