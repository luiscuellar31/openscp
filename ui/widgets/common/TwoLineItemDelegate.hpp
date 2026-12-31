#pragma once

#include <QStyledItemDelegate>

namespace openscpui {

// A row with a name and, under it in gray, a detail, such as a site's server
// or a folder's path. The detail is the item's Qt::AccessibleDescriptionRole,
// which screen readers also read; a row without one keeps a single line.
class TwoLineItemDelegate final : public QStyledItemDelegate {
    public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem &option,
                                 const QModelIndex &index) const override;
};

} // namespace openscpui
