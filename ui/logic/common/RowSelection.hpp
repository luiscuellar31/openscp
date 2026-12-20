// Builds and reads whole-row selections of item views.
#pragma once

#include <QItemSelection>
#include <QModelIndex>
#include <QVector>

class QAbstractItemModel;
class QAbstractItemView;
class QFileSystemModel;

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

// Keeps the same entries selected in `view` whenever `files` sorts them, as it
// also does after each new file. Qt announces the start and the end of that
// sort in ways that do not match, so a view keeps only the ends of a selected
// block, and selects whatever lands between them.
void keepSelectionWhenSorted(QAbstractItemView &view,
                             const QFileSystemModel &files);

} // namespace openscpui
