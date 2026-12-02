#pragma once

class QHeaderView;
class QMenu;
class QWidget;

namespace openscpui {

// A menu of the header's columns, checked when shown, to show or hide each.
// The first column, which names the row, always stays.
QMenu *headerColumnMenu(QHeaderView *header, QWidget *parent);

// Opens that menu from the header's context menu.
void enableHeaderColumnMenu(QHeaderView *header);

} // namespace openscpui
