#include "widgets/common/HeaderColumnMenu.hpp"

#include <QAbstractItemModel>
#include <QHeaderView>
#include <QMenu>
#include <QPointer>

namespace openscpui {

QMenu *headerColumnMenu(QHeaderView *header, QWidget *parent, int fixedColumn) {
    auto *menu = new QMenu(parent);
    QAbstractItemModel *model = header ? header->model() : nullptr;
    if (!model)
        return menu;
    // In the order the header shows them.
    for (int visual = 0; visual < header->count(); ++visual) {
        const int logical = header->logicalIndex(visual);
        if (logical < 0 || logical == fixedColumn)
            continue;
        QAction *column = menu->addAction(
            model->headerData(logical, header->orientation()).toString());
        column->setCheckable(true);
        column->setChecked(!header->isSectionHidden(logical));
        QObject::connect(
            column, &QAction::toggled, header,
            [header = QPointer<QHeaderView>(header), logical](bool shown) {
                if (header)
                    header->setSectionHidden(logical, !shown);
            });
    }
    return menu;
}

void enableHeaderColumnMenu(QHeaderView *header, int fixedColumn) {
    if (!header)
        return;
    header->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(header, &QHeaderView::customContextMenuRequested, header,
                     [header, fixedColumn](const QPoint &position) {
                         QMenu *menu =
                             headerColumnMenu(header, header, fixedColumn);
                         menu->setAttribute(Qt::WA_DeleteOnClose);
                         menu->popup(header->viewport()->mapToGlobal(position));
                     });
}

} // namespace openscpui
