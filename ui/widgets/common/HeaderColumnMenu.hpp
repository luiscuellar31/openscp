#pragma once

class QHeaderView;
class QMenu;
class QWidget;

namespace openscpui {

// A menu of the header's columns, checked when shown, to show or hide each.
// The column that names the row, logical `fixedColumn`, always stays.
QMenu *headerColumnMenu(QHeaderView *header, QWidget *parent,
                        int fixedColumn = 0);

// Opens that menu from the header's context menu.
void enableHeaderColumnMenu(QHeaderView *header, int fixedColumn = 0);

} // namespace openscpui
