#include "widgets/common/TwoLineItemDelegate.hpp"

#include <QApplication>
#include <QPainter>
#include <QStyle>
#include <QTableView>

namespace openscpui {
namespace {

QString detailOf(const QModelIndex &index) {
    return index.data(Qt::AccessibleDescriptionRole).toString();
}

} // namespace

void TwoLineItemDelegate::paint(QPainter *painter,
                                const QStyleOptionViewItem &option,
                                const QModelIndex &index) const {
    const QString detail = detailOf(index);
    if (detail.isEmpty()) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }

    QStyleOptionViewItem item = option;
    initStyleOption(&item, index);
    const QString name = item.text;
    const QIcon icon = item.icon;
    // The style draws the background, selection and focus; the icon and the
    // two lines of text are drawn here.
    item.text.clear();
    item.icon = {};
    const QWidget *widget = item.widget;
    QStyle *style = widget ? widget->style() : QApplication::style();
    style->drawControl(QStyle::CE_ItemViewItem, &item, painter, widget);

    const QRect area =
        style->subElementRect(QStyle::SE_ItemViewItemText, &item, widget)
            .adjusted(2, 0, -2, 0);
    const QPalette::ColorGroup group =
        !(item.state & QStyle::State_Enabled) ? QPalette::Disabled
        : (item.state & QStyle::State_Active) ? QPalette::Active
                                              : QPalette::Inactive;
    const bool selected = item.state & QStyle::State_Selected;
    // On Windows 10, lists have a light selection that keeps the text dark.
    const bool lightSelection =
        style->objectName() == QLatin1String("windowsvista") &&
        !qobject_cast<const QTableView *>(widget);
    const QColor nameColor = item.palette.color(
        group, selected && !lightSelection ? QPalette::HighlightedText
                                           : QPalette::Text);
    const QColor detailColor =
        selected ? nameColor
                 : item.palette.color(group, QPalette::PlaceholderText);
    // A selected icon has the color of the text of an active selection, which
    // an inactive or a light one does not use.
    const bool selectedIcon =
        selected && nameColor == item.palette.color(QPalette::Active,
                                                    QPalette::HighlightedText);
    icon.paint(
        painter,
        style->subElementRect(QStyle::SE_ItemViewItemDecoration, &item, widget),
        item.decorationAlignment,
        group == QPalette::Disabled ? QIcon::Disabled
        : selectedIcon              ? QIcon::Selected
                                    : QIcon::Normal);

    const QFontMetrics metrics(item.font);
    const int lineHeight = metrics.height();
    const int top = area.top() + (area.height() - 2 * lineHeight) / 2;
    const QRect nameLine(area.left(), top, area.width(), lineHeight);
    const QRect detailLine(area.left(), top + lineHeight, area.width(),
                           lineHeight);

    painter->save();
    painter->setFont(item.font);
    painter->setPen(nameColor);
    painter->drawText(nameLine, Qt::AlignLeft | Qt::AlignVCenter,
                      metrics.elidedText(name, Qt::ElideRight, area.width()));
    painter->setPen(detailColor);
    // A path's end tells entries apart, so it keeps both ends.
    painter->drawText(
        detailLine, Qt::AlignLeft | Qt::AlignVCenter,
        metrics.elidedText(detail, Qt::ElideMiddle, area.width()));
    painter->restore();
}

QSize TwoLineItemDelegate::sizeHint(const QStyleOptionViewItem &option,
                                    const QModelIndex &index) const {
    QSize size = QStyledItemDelegate::sizeHint(option, index);
    if (!detailOf(index).isEmpty())
        size.setHeight(
            qMax(size.height(), 2 * option.fontMetrics.height() + 8));
    return size;
}

} // namespace openscpui
