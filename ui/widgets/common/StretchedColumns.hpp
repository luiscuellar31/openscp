#pragma once

#include <QList>

class QHeaderView;

namespace openscpui {

// Makes those columns share the room that the others leave. When it is too
// little to read them, they keep a width of their own and the list scrolls
// sideways.
void stretchColumns(QHeaderView *header, const QList<int> &columns);

} // namespace openscpui
