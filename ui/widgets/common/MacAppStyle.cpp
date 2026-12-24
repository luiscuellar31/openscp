#include "widgets/common/MacAppStyle.hpp"

#include "widgets/common/Appearance.hpp"

#include <QLineEdit>
#include <QOperatingSystemVersion>
#include <QPainter>
#include <QPlainTextEdit>
#include <QStyleOption>
#include <QTextEdit>

#include <Availability.h>

namespace openscpui {
namespace {

constexpr qreal kCorner = 5;
// The two arrows of a number field, and what separates them from it.
constexpr int kArrowsWidth = 18;
constexpr int kArrowsGap = 4;

// macOS 26 made the controls taller, for the programs built with its SDK. Qt
// draws them so, but still measures the ones of before.
constexpr int kTallControl = 24;
// What Qt leaves empty over and under a button or a list of that height.
constexpr int kTallMargin = 4;

bool hasTallControls() {
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
    return QOperatingSystemVersion::current() >=
           QOperatingSystemVersion(QOperatingSystemVersion::MacOS, 26);
#else
    return false;
#endif
}

// A field for several lines, with the same frame as those of one.
bool isTextArea(const QWidget *widget) {
    return qobject_cast<const QPlainTextEdit *>(widget) ||
           qobject_cast<const QTextEdit *>(widget);
}

void drawField(const QStyleOption &field, QPainter *painter) {
    QColor frame = field.palette.color(QPalette::WindowText);
    frame.setAlphaF(isDark(field.palette) ? .22f : .2f);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(frame);
    painter->setBrush(field.palette.brush(
        field.state.testFlag(QStyle::State_Enabled) ? QPalette::Base
                                                    : QPalette::Window));
    painter->drawRoundedRect(QRectF(field.rect).adjusted(.5, .5, -.5, -.5),
                             kCorner, kCorner);
    painter->restore();
}

// The arrow of what opens something, or makes a number larger or smaller.
void drawArrow(QPainter *painter, const QPointF &center, qreal degrees,
               const QColor &color) {
    const QPolygonF line{{-3.5, -1.75}, {0, 1.75}, {3.5, -1.75}};
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(
        QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->translate(center);
    painter->rotate(degrees);
    painter->drawPolyline(line);
    painter->restore();
}

} // namespace

void MacAppStyle::polish(QWidget *widget) {
    AppStyle::polish(widget);
    // Its viewport would cover the round corners of the frame.
    if (isTextArea(widget))
        static_cast<QAbstractScrollArea *>(widget)
            ->viewport()
            ->setAutoFillBackground(false);
}

void MacAppStyle::drawPrimitive(PrimitiveElement element,
                                const QStyleOption *option, QPainter *painter,
                                const QWidget *widget) const {
    switch (element) {
    case PE_PanelLineEdit:
        // macOS rounds the fields of the light theme only.
        if (const auto *field =
                qstyleoption_cast<const QStyleOptionFrame *>(option);
            field && field->lineWidth > 0) {
            drawField(*option, painter);
            return;
        }
        break;
    case PE_Frame:
        if (isTextArea(widget)) {
            drawField(*option, painter);
            return;
        }
        // Around a list, as thin as the other lines.
        painter->save();
        painter->setPen(lineColor(option->palette));
        painter->drawRect(option->rect.adjusted(0, 0, -1, -1));
        painter->restore();
        return;
    case PE_FrameTabWidget:
        // What is under the tabs has its own frame.
        return;
    case PE_IndicatorArrowDown:
    case PE_IndicatorArrowUp:
    case PE_IndicatorArrowLeft:
    case PE_IndicatorArrowRight:
        drawArrow(painter, QRectF(option->rect).center(),
                  element == PE_IndicatorArrowDown   ? 0
                  : element == PE_IndicatorArrowLeft ? 90
                  : element == PE_IndicatorArrowUp   ? 180
                                                     : -90,
                  option->palette.color(QPalette::WindowText));
        return;
    case PE_IndicatorCheckBox:
    case PE_IndicatorItemViewItemCheck:
    case PE_IndicatorRadioButton:
        drawIndicator(element, option, painter, widget);
        return;
    default:
        break;
    }
    AppStyle::drawPrimitive(element, option, painter, widget);
}

void MacAppStyle::drawIndicator(PrimitiveElement element,
                                const QStyleOption *option, QPainter *painter,
                                const QWidget *widget) const {
    // On macOS 27, Qt before 6.12.1 paints it in the corner of the widget,
    // wherever its place is, so in a list it cannot be seen (QTBUG-150017).
    // It is painted apart, and that picture put in its place.
    const qreal ratio = painter->device()->devicePixelRatioF();
    QPixmap picture(option->rect.size() * ratio);
    picture.setDevicePixelRatio(ratio);
    picture.fill(Qt::transparent);
    QStyleOption indicator(*option);
    indicator.rect.moveTo(0, 0);
    QPainter apart(&picture);
    AppStyle::drawPrimitive(element == PE_IndicatorItemViewItemCheck
                                ? PE_IndicatorCheckBox
                                : element,
                            &indicator, &apart, widget);
    apart.end();
    // Beside the first line of a long text, not halfway down it.
    QPoint place = option->rect.topLeft();
    if (const auto *button =
            qstyleoption_cast<const QStyleOptionButton *>(option))
        place.ry() -= static_cast<int>(button->text.count(QLatin1Char('\n'))) *
                      button->fontMetrics.lineSpacing() / 2;
    painter->drawPixmap(place, picture);
}

void MacAppStyle::drawControl(ControlElement element,
                              const QStyleOption *option, QPainter *painter,
                              const QWidget *widget) const {
    if (const auto *item =
            qstyleoption_cast<const QStyleOptionMenuItem *>(option);
        item && element == CE_MenuItem &&
        item->menuItemType == QStyleOptionMenuItem::Separator) {
        const QRect &area = item->rect;
        painter->fillRect(area.left() + 12, area.center().y(),
                          area.width() - 24, 1, lineColor(item->palette));
        return;
    }
    if (const auto *button =
            qstyleoption_cast<const QStyleOptionButton *>(option);
        button && element == CE_PushButton &&
        button->features.testFlag(QStyleOptionButton::HasMenu)) {
        drawMenuButton(*button, painter, widget);
        return;
    }
    if (const auto *list =
            qstyleoption_cast<const QStyleOptionComboBox *>(option);
        list && element == CE_ComboBoxLabel && hasTallControls()) {
        QStyleOptionComboBox label(*list);
        // Down to half the height of the taller control.
        label.rect.translate(0, 1);
        AppStyle::drawControl(element, &label, painter, widget);
        return;
    }
    AppStyle::drawControl(element, option, painter, widget);
}

// Qt draws it square, unlike every other button.
void MacAppStyle::drawMenuButton(const QStyleOptionButton &button,
                                 QPainter *painter,
                                 const QWidget *widget) const {
    QStyleOptionButton plain(button);
    plain.features.setFlag(QStyleOptionButton::HasMenu, false);
    drawControl(CE_PushButtonBevel, &plain, painter, widget);
    const QRect area = plain.rect;
    plain.rect = subElementRect(SE_PushButtonContents, &plain, widget)
                     .adjusted(0, 0, -12, 0);
    drawControl(CE_PushButtonLabel, &plain, painter, widget);
    drawArrow(painter, QPointF(area.right() - 14, area.center().y() + 1), 0,
              button.palette.color(QPalette::ButtonText));
}

void MacAppStyle::drawComplexControl(ComplexControl control,
                                     const QStyleOptionComplex *option,
                                     QPainter *painter,
                                     const QWidget *widget) const {
    if (const auto *spin =
            qstyleoption_cast<const QStyleOptionSpinBox *>(option);
        spin && control == CC_SpinBox) {
        drawSpinBox(*spin, painter, widget);
        return;
    }
    AppStyle::drawComplexControl(control, option, painter, widget);
}

// Qt draws the arrows square, unlike everything around them.
void MacAppStyle::drawSpinBox(const QStyleOptionSpinBox &spin,
                              QPainter *painter, const QWidget *widget) const {
    // The field inside it draws its own frame.
    if (spin.buttonSymbols == QAbstractSpinBox::NoButtons)
        return;
    const QRect up = subControlRect(CC_SpinBox, &spin, SC_SpinBoxUp, widget);
    const QRect down =
        subControlRect(CC_SpinBox, &spin, SC_SpinBoxDown, widget);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(Qt::NoPen);
    painter->setBrush(hoverColor(spin.palette));
    painter->drawRoundedRect(up.united(down), kCorner, kCorner);
    if (spin.state.testFlag(State_Sunken)) {
        painter->setClipRect(spin.activeSubControls == SC_SpinBoxUp ? up
                                                                    : down);
        painter->drawRoundedRect(up.united(down), kCorner, kCorner);
    }
    painter->restore();
    const auto arrow = [&](const QPointF &center, qreal degrees,
                           QAbstractSpinBox::StepEnabledFlag step) {
        QColor color = spin.palette.color(QPalette::ButtonText);
        if (!spin.stepEnabled.testFlag(step))
            color.setAlphaF(color.alphaF() * .35f);
        drawArrow(painter, center, degrees, color);
    };
    arrow(QRectF(up).center() + QPointF(0, 1), 180,
          QAbstractSpinBox::StepUpEnabled);
    arrow(QRectF(down).center() - QPointF(0, 1), 0,
          QAbstractSpinBox::StepDownEnabled);
}

QRect MacAppStyle::subControlRect(ComplexControl control,
                                  const QStyleOptionComplex *option,
                                  SubControl part,
                                  const QWidget *widget) const {
    const auto *spin = qstyleoption_cast<const QStyleOptionSpinBox *>(option);
    if (!spin || control != CC_SpinBox)
        return AppStyle::subControlRect(control, option, part, widget);
    const QRect &all = option->rect;
    QRect rect = all;
    if (part == SC_SpinBoxUp || part == SC_SpinBoxDown) {
        const int half = all.height() / 2;
        rect = QRect(all.right() + 1 - kArrowsWidth, all.top(), kArrowsWidth,
                     half);
        if (part == SC_SpinBoxDown)
            rect.translate(0, half);
    } else if (spin->buttonSymbols != QAbstractSpinBox::NoButtons) {
        rect.adjust(0, 0, -kArrowsWidth - kArrowsGap, 0);
    }
    return visualRect(option->direction, all, rect);
}

QRect MacAppStyle::subElementRect(SubElement element,
                                  const QStyleOption *option,
                                  const QWidget *widget) const {
    const QRect rect = AppStyle::subElementRect(element, option, widget);
    switch (element) {
    case SE_LineEditContents: {
        // It would start its text at the very edge.
        const auto *field = qobject_cast<const QLineEdit *>(widget);
        return field && field->hasFrame() ? rect.adjusted(4, 0, -4, 0) : rect;
    }
    case SE_PushButtonLayoutItem:
        return hasTallControls()
                   ? option->rect.adjusted(0, kTallMargin, 0, -kTallMargin)
                   : rect;
    case SE_ComboBoxLayoutItem:
        return hasTallControls()
                   ? QRect(rect.left(), option->rect.top() + kTallMargin,
                           rect.width(),
                           option->rect.height() - 2 * kTallMargin)
                   : rect;
    case SE_CheckBoxLayoutItem:
    case SE_RadioButtonLayoutItem:
        return hasTallControls()
                   ? rect.adjusted(option->rect.left() - rect.left(), 0, 0, 0)
                   : rect;
    case SE_TabWidgetTabContents: {
        // With no frame around it, a tab uses the whole width.
        const auto *tabs =
            qstyleoption_cast<const QStyleOptionTabWidgetFrame *>(option);
        return tabs && tabs->shape == QTabBar::RoundedNorth
                   ? option->rect.adjusted(0, tabs->tabBarSize.height() + 8, 0,
                                           0)
                   : rect;
    }
    case SE_ItemViewItemText: {
        // Qt leaves too much room between a check box and its words.
        const auto *item =
            qstyleoption_cast<const QStyleOptionViewItem *>(option);
        return item &&
                       item->features.testFlag(
                           QStyleOptionViewItem::HasCheckIndicator) &&
                       !item->features.testFlag(
                           QStyleOptionViewItem::HasDecoration)
                   ? rect.adjusted(-6, 0, 0, 0)
                   : rect;
    }
    default:
        return rect;
    }
}

QSize MacAppStyle::sizeFromContents(ContentsType type,
                                    const QStyleOption *option,
                                    const QSize &size,
                                    const QWidget *widget) const {
    QSize whole = AppStyle::sizeFromContents(type, option, size, widget);
    if ((type == CT_LineEdit || type == CT_SpinBox) && hasTallControls())
        whole.setHeight(qMax(whole.height(), kTallControl));
    return whole;
}

} // namespace openscpui
