#include "widgets/common/StretchedColumns.hpp"

#include <QHeaderView>

namespace openscpui {
namespace {

// Narrower, most names could not be read.
constexpr int kNarrowest = 150;

void fitColumns(QHeaderView *header, const QList<int> &columns) {
    if (!header->isVisible())
        return;
    int room = header->viewport()->width();
    int shown = 0;
    for (int column = 0; column < header->count(); ++column) {
        if (!columns.contains(column))
            room -= header->sectionSize(column);
        else if (!header->isSectionHidden(column))
            ++shown;
    }
    const auto mode =
        room >= shown * kNarrowest ? QHeaderView::Stretch : QHeaderView::Fixed;
    for (const int column : columns) {
        if (header->sectionResizeMode(column) != mode)
            header->setSectionResizeMode(column, mode);
        if (mode == QHeaderView::Fixed)
            header->resizeSection(column, kNarrowest);
    }
}

} // namespace

void stretchColumns(QHeaderView *header, const QList<int> &columns) {
    for (const int column : columns)
        header->setSectionResizeMode(column, QHeaderView::Stretch);
    QObject::connect(header, &QHeaderView::geometriesChanged, header,
                     [header, columns] { fitColumns(header, columns); });
    // Later, as Qt still has the other columns to size when it says so.
    QObject::connect(
        header, &QHeaderView::sectionResized, header,
        [header, columns](int column, int before, int now) {
            const bool wasShownOrHidden = before == 0 || now == 0;
            if (wasShownOrHidden || !columns.contains(column))
                fitColumns(header, columns);
        },
        Qt::QueuedConnection);
}

} // namespace openscpui
