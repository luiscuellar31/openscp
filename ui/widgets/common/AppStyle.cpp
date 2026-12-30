#include "widgets/common/AppStyle.hpp"

#include "widgets/common/Appearance.hpp"
#include "widgets/common/FusionAppStyle.hpp"
#include "widgets/common/PaletteIcon.hpp"
#ifdef Q_OS_MACOS
#include "widgets/common/MacAppStyle.hpp"
#endif

#include <QAbstractItemView>
#include <QApplication>
#include <QGridLayout>
#include <QHeaderView>
#include <QMainWindow>
#include <QMessageBox>
#include <QPainter>
#include <QProgressDialog>
#include <QStyleOption>

namespace openscpui {
namespace {

constexpr int kRowHeight = 24;
constexpr int kSectionRowHeight = 30;
constexpr qreal kCorner = 5;
// Between the icon and the words of a flat button, and before its key.
constexpr int kGap = 6;
constexpr int kKeyGap = 10;

bool isSectionList(const QWidget *widget) {
    return widget && widget->property(kSectionListProperty).toBool();
}

bool isPanelList(const QWidget *widget) {
    return widget && widget->property(kPanelListProperty).toBool();
}

bool isButtonList(const QWidget *widget) {
    return widget && widget->property(kButtonListProperty).toBool();
}

// The cell with the icon and the name of a file.
bool isPanelName(const QStyleOption *option, const QWidget *widget) {
    const auto *item = qstyleoption_cast<const QStyleOptionViewItem *>(option);
    return item && item->index.column() == 0 && isPanelList(widget);
}

// A tool button that shows its frame only under the pointer. One that opens a
// menu from an arrow of its own is left to the system.
const QStyleOptionToolButton *flatButton(const QStyleOption *option) {
    const auto *tool =
        qstyleoption_cast<const QStyleOptionToolButton *>(option);
    return tool && tool->state.testFlag(QStyle::State_AutoRaise) &&
                   tool->arrowType == Qt::NoArrow &&
                   !tool->features.testFlag(QStyleOptionToolButton::Menu)
               ? tool
               : nullptr;
}

// As in a menu, the words of a button and, after a tab, the key that does the
// same.
QString wordsOf(const QStyleOptionToolButton &tool) {
    return tool.text.section(QLatin1Char('\t'), 0, 0);
}

QString keyOf(const QStyleOptionToolButton &tool) {
    return tool.text.section(QLatin1Char('\t'), 1);
}

int widthOf(const QFontMetrics &metrics, const QString &text) {
    return metrics.size(Qt::TextShowMnemonic, text).width();
}

bool hasWords(const QStyleOptionToolButton &tool) {
    return !tool.text.isEmpty() &&
           tool.toolButtonStyle != Qt::ToolButtonIconOnly;
}

void fillRounded(QPainter *painter, const QRect &area, const QBrush &brush,
                 qreal corner) {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(Qt::NoPen);
    painter->setBrush(brush);
    painter->drawRoundedRect(QRectF(area).adjusted(1, 1, -1, -1), corner,
                             corner);
    painter->restore();
}

} // namespace

AppStyle::AppStyle() {
    // Some widgets ask for the name of the system's style.
    setObjectName(baseStyle()->objectName());
}

void AppStyle::polish(QWidget *widget) {
    QProxyStyle::polish(widget);
#ifndef Q_OS_MACOS
    // A question with no icon keeps an empty column before its words.
    if (const auto *question = qobject_cast<QMessageBox *>(widget)) {
        auto *grid = qobject_cast<QGridLayout *>(question->layout());
        QLayoutItem *first = grid ? grid->itemAtPosition(0, 0) : nullptr;
        if (first && first->spacerItem()) {
            first->spacerItem()->changeSize(0, 0, QSizePolicy::Fixed,
                                            QSizePolicy::Fixed);
            grid->setHorizontalSpacing(0);
            grid->setColumnStretch(1, 1);
        }
    }
#endif
}

void AppStyle::drawPrimitive(PrimitiveElement element,
                             const QStyleOption *option, QPainter *painter,
                             const QWidget *widget) const {
    const QRect &area = option->rect;
    const bool enabled = option->state.testFlag(State_Enabled);
    switch (element) {
    case PE_IndicatorToolBarSeparator: {
        const int inset = qMin(10, (area.height() - 16) / 2);
        painter->fillRect(area.center().x(), area.top() + inset, 1,
                          area.height() - 2 * inset,
                          lineColor(option->palette));
        return;
    }
    case PE_PanelStatusBar:
        painter->fillRect(area.left(), area.top(), area.width(), 1,
                          lineColor(option->palette));
        return;
    case PE_FrameStatusBarItem:
        return;
    case PE_PanelButtonTool: {
        if (!option->state.testFlag(State_AutoRaise))
            break;
        const bool pressed = option->state & (State_Sunken | State_On);
        if (enabled && (pressed || option->state.testFlag(State_MouseOver)))
            fillRounded(painter, area, hoverColor(option->palette, pressed),
                        kCorner);
        return;
    }
    case PE_PanelItemViewRow:
        QProxyStyle::drawPrimitive(element, option, painter, widget);
        if (enabled && option->state.testFlag(State_MouseOver) &&
            isButtonList(widget))
            painter->fillRect(area, hoverColor(option->palette));
        return;
    case PE_PanelItemViewItem:
        if (!isSectionList(widget))
            break;
        if (option->state.testFlag(State_Selected)) {
            fillRounded(
                painter, area,
                option->palette.brush(option->state.testFlag(State_Active)
                                          ? QPalette::Active
                                          : QPalette::Inactive,
                                      QPalette::Highlight),
                kCorner + 1);
        }
        return;
    default:
        break;
    }
    QProxyStyle::drawPrimitive(element, option, painter, widget);
}

void AppStyle::drawControl(ControlElement element, const QStyleOption *option,
                           QPainter *painter, const QWidget *widget) const {
    const QRect &area = option->rect;
    const QColor line = lineColor(option->palette);
    switch (element) {
    case CE_ToolBar:
        // The bars have no background of their own: with the title, they make
        // a single surface around the lists.
        if (widget && qobject_cast<QMainWindow *>(widget->parentWidget()))
            painter->fillRect(area.left(), area.bottom(), area.width(), 1,
                              line);
        return;
    case CE_Splitter:
        if (option->state.testFlag(State_Horizontal))
            painter->fillRect(area.center().x(), area.top(), 1, area.height(),
                              line);
        else
            painter->fillRect(area.left(), area.center().y(), area.width(), 1,
                              line);
        return;
    case CE_HeaderSection: {
        painter->fillRect(area, option->palette.base());
        painter->fillRect(area.left(), area.bottom(), area.width(), 1, line);
        const auto *header =
            qstyleoption_cast<const QStyleOptionHeader *>(option);
        if (header && header->position != QStyleOptionHeader::End &&
            header->position != QStyleOptionHeader::OnlyOneSection)
            painter->fillRect(area.right(), area.top() + 5, 1,
                              area.height() - 11, line);
        return;
    }
    case CE_HeaderLabel: {
        const auto *header =
            qstyleoption_cast<const QStyleOptionHeader *>(option);
        const auto *titles = qobject_cast<const QHeaderView *>(widget);
        if (!header || header->section != 0 ||
            header->direction == Qt::RightToLeft || !titles ||
            !isPanelList(titles->parentWidget()))
            break;
        // Over the icons. Qt does not ask an application's style where the
        // label goes.
        QStyleOptionHeader label(*header);
        label.rect.setLeft(titles->sectionViewportPosition(0) + kEdge);
        QProxyStyle::drawControl(element, &label, painter, widget);
        return;
    }
    default:
        break;
    }
    QProxyStyle::drawControl(element, option, painter, widget);
}

void AppStyle::drawFlatButton(const QStyleOptionToolButton &tool,
                              QPainter *painter, const QWidget *widget) const {
    proxy()->drawPrimitive(PE_PanelButtonTool, &tool, painter, widget);
    const bool enabled = tool.state.testFlag(State_Enabled);
    const QRect &area = tool.rect;
    // The button for what does not fit in a bar is narrower than its icons.
    const QSize iconSize =
        tool.icon.isNull() ? QSize(0, 0) : tool.iconSize.boundedTo(area.size());
    QRect icon(QPoint(area.left() + (area.width() - iconSize.width()) / 2,
                      area.top() + (area.height() - iconSize.height()) / 2),
               iconSize);
    QRect words = area;
    int alignment = Qt::AlignCenter;
    if (hasWords(tool) && tool.toolButtonStyle == Qt::ToolButtonTextUnderIcon) {
        icon.moveTop(area.top() + 6);
        words.setTop(icon.bottom() + 1);
        words.setBottom(area.bottom() - 2);
    } else if (hasWords(tool) && !iconSize.isEmpty()) {
        icon.moveLeft(area.left() + kButtonSide);
        words.setLeft(icon.right() + 1 + kGap);
        alignment = Qt::AlignVCenter | Qt::AlignLeft;
    }
    if (!iconSize.isEmpty())
        tool.icon.paint(painter, visualRect(tool.direction, area, icon),
                        Qt::AlignCenter,
                        enabled ? QIcon::Normal : QIcon::Disabled);
    if (!hasWords(tool))
        return;
    const int mnemonic = proxy()->styleHint(SH_UnderlineShortcut, &tool, widget)
                             ? Qt::TextShowMnemonic
                             : Qt::TextHideMnemonic;
    const auto group = enabled ? QPalette::Active : QPalette::Disabled;
    const QString text = wordsOf(tool);
    painter->save();
    painter->setFont(tool.font);
    painter->setPen(tool.palette.color(group, QPalette::WindowText));
    painter->drawText(visualRect(tool.direction, area, words),
                      alignment | mnemonic, text);
    if (const QString key = keyOf(tool); !key.isEmpty()) {
        words.setLeft(words.left() + widthOf(tool.fontMetrics, text) + kKeyGap);
        if (enabled)
            painter->setPen(
                tool.palette.color(group, QPalette::PlaceholderText));
        painter->drawText(visualRect(tool.direction, area, words), alignment,
                          key);
    }
    painter->restore();
}

void AppStyle::drawComplexControl(ComplexControl control,
                                  const QStyleOptionComplex *option,
                                  QPainter *painter,
                                  const QWidget *widget) const {
    if (const QStyleOptionToolButton *tool = flatButton(option);
        tool && control == CC_ToolButton) {
        drawFlatButton(*tool, painter, widget);
        return;
    }
    QProxyStyle::drawComplexControl(control, option, painter, widget);
}

int AppStyle::layoutSpacing(QSizePolicy::ControlType first,
                            QSizePolicy::ControlType second,
                            Qt::Orientation orientation,
                            const QStyleOption *option,
                            const QWidget *widget) const {
    int spacing =
        QProxyStyle::layoutSpacing(first, second, orientation, option, widget);
    // Only the style of macOS measures each pair of controls.
    if (spacing < 0)
        spacing = QProxyStyle::pixelMetric(orientation == Qt::Vertical
                                               ? PM_LayoutVerticalSpacing
                                               : PM_LayoutHorizontalSpacing,
                                           option, widget);
    // The buttons that close a dialog are as far from the rest of it as from
    // its edges, also in the small ones that Qt makes.
    return orientation == Qt::Vertical && second == QSizePolicy::ButtonBox
               ? qMax(spacing, 20)
               : spacing;
}

int AppStyle::pixelMetric(PixelMetric metric, const QStyleOption *option,
                          const QWidget *widget) const {
    switch (metric) {
    case PM_ToolBarFrameWidth:
    case PM_ToolBarItemSpacing:
        return 0;
    case PM_ToolBarItemMargin:
        return 3;
    case PM_ToolBarSeparatorExtent:
        return 13;
    case PM_ToolBarExtensionExtent:
        return 20;
    case PM_LayoutVerticalSpacing:
        // Layouts then ask layoutSpacing for each pair. Qt's progress dialog
        // places its parts by itself, with this measure alone.
        return qobject_cast<const QProgressDialog *>(widget)
                   ? QProxyStyle::pixelMetric(metric, option, widget)
                   : -1;
    default:
        return QProxyStyle::pixelMetric(metric, option, widget);
    }
}

QRect AppStyle::subElementRect(SubElement element, const QStyleOption *option,
                               const QWidget *widget) const {
    const QRect rect = QProxyStyle::subElementRect(element, option, widget);
    if ((element != SE_ItemViewItemDecoration &&
         element != SE_ItemViewItemText) ||
        !isPanelName(option, widget) || option->direction == Qt::RightToLeft)
        return rect;
    const QRect icon =
        QProxyStyle::subElementRect(SE_ItemViewItemDecoration, option, widget);
    const int shift = option->rect.left() + kEdge - icon.left();
    return element == SE_ItemViewItemText ? rect.adjusted(shift, 0, 0, 0)
                                          : rect.translated(shift, 0);
}

QSize AppStyle::sizeFromContents(ContentsType type, const QStyleOption *option,
                                 const QSize &size,
                                 const QWidget *widget) const {
    if (const QStyleOptionToolButton *tool = flatButton(option);
        tool && type == CT_ToolButton) {
        if (!hasWords(*tool))
            return tool->iconSize + QSize(12, 10);
        if (tool->toolButtonStyle == Qt::ToolButtonTextUnderIcon)
            return size + QSize(6, 10);
        int width =
            2 * kButtonSide + widthOf(tool->fontMetrics, wordsOf(*tool));
        if (!tool->icon.isNull())
            width += tool->iconSize.width() + kGap;
        if (const QString key = keyOf(*tool); !key.isEmpty())
            width += kKeyGap + widthOf(tool->fontMetrics, key);
        return {width, 26};
    }
    QSize whole = QProxyStyle::sizeFromContents(type, option, size, widget);
    if (type == CT_ItemViewItem &&
        qobject_cast<const QAbstractItemView *>(widget))
        whole.setHeight(qMax(whole.height(), isSectionList(widget)
                                                 ? kSectionRowHeight
                                                 : kRowHeight));
    if (type == CT_ItemViewItem && isPanelName(option, widget))
        whole.rwidth() += kEdge;
    return whole;
}

QIcon AppStyle::standardIcon(StandardPixmap icon, const QStyleOption *option,
                             const QWidget *widget) const {
    // The system's is black on a dark bar too, and is cut to a few pixels.
    if (icon == SP_ToolBarHorizontalExtensionButton)
        return paletteIcon(
            QStringLiteral(":/assets/icons/action-overflow.svg"));
    return QProxyStyle::standardIcon(icon, option, widget);
}

int AppStyle::styleHint(StyleHint hint, const QStyleOption *option,
                        const QWidget *widget, QStyleHintReturn *answer) const {
    // Those of a Linux desktop go by what the button was made as, not by what
    // it says: one that deletes would show a green check.
    if (hint == SH_DialogButtonBox_ButtonsHaveIcons)
        return 0;
    return QProxyStyle::styleHint(hint, option, widget, answer);
}

QStyle *createAppStyle() {
    // The one of the system, or the one that it was started with.
    const QString base = QApplication::style()->name();
#ifdef Q_OS_MACOS
    if (base == QLatin1String("macos"))
        return new MacAppStyle;
#endif
    if (base == QLatin1String("fusion"))
        return new FusionAppStyle;
    return new AppStyle;
}

} // namespace openscpui
