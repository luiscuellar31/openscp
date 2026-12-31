#include "widgets/common/FusionAppStyle.hpp"

#include "widgets/common/Appearance.hpp"

#include <QDateTime>
#include <QLineEdit>
#include <QPainter>
#include <QStyleOption>

namespace openscpui {
namespace {

// Of the fields and buttons that Fusion draws.
constexpr qreal kCorner = 2;
constexpr int kBarHeight = 6;
// Between a progress bar and its percentage.
constexpr int kGap = 8;
// What a bar with no known end takes to go from side to side and back.
constexpr int kTurnMs = 2400;
// Beside the words of a cell. Those of two columns almost touched.
constexpr int kCellSide = 5;
// Over and under a title, for one as tall as a row, and what is left on each
// side for it to start where the words of its column do.
constexpr int kTitleMargin = 3;
constexpr int kTitleSide = kCellSide - kTitleMargin;

void drawEdge(QPainter *painter, const QRect &area, const QColor &color,
              qreal corner) {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(color);
    painter->setBrush(Qt::NoBrush);
    painter->drawRoundedRect(QRectF(area).adjusted(.5, .5, -.5, -.5), corner,
                             corner);
    painter->restore();
}

// Fusion makes the edge of a field darker than the window, so in the dark theme
// it can hardly be seen. This one is lighter.
void drawDarkFieldEdge(QPainter *painter, const QRect &area,
                       const QPalette &palette, qreal corner = kCorner) {
    const QColor back = palette.color(QPalette::Window);
    const QColor text = palette.color(QPalette::WindowText);
    const auto mix = [](int from, int to) { return from + (to - from) / 4; };
    drawEdge(painter, area,
             QColor(mix(back.red(), text.red()),
                    mix(back.green(), text.green()),
                    mix(back.blue(), text.blue())),
             corner);
}

} // namespace

// These two replace the colors that Qt has for a desktop that does not say
// which are its own.
void FusionAppStyle::polish(QPalette &palette) {
    AppStyle::polish(palette);
    if (palette.color(QPalette::Link) == QColor(Qt::blue))
        palette.setColor(QPalette::Link, QColor(26, 95, 180));
}

void FusionAppStyle::polish(QWidget *widget) {
    AppStyle::polish(widget);
    if (!widget->inherits("QTipLabel"))
        return;
    QPalette colors = widget->palette();
    if (colors.color(QPalette::ToolTipBase) != QColor(255, 255, 220))
        return;
    colors.setColor(QPalette::ToolTipBase, QColor(30, 30, 30));
    colors.setColor(QPalette::ToolTipText, Qt::white);
    widget->setPalette(colors);
}

void FusionAppStyle::drawPrimitive(PrimitiveElement element,
                                   const QStyleOption *option,
                                   QPainter *painter,
                                   const QWidget *widget) const {
    const bool dark = isDark(option->palette);
    const bool focused = option->state.testFlag(State_HasFocus);
    switch (element) {
    case PE_FrameLineEdit:
        if (!dark || focused)
            break;
        drawDarkFieldEdge(painter, option->rect, option->palette);
        return;
    case PE_Frame:
        // The list that a combo box opens has the edge of a menu.
        if (!dark || (widget && widget->inherits("QComboBoxPrivateContainer")))
            break;
        drawDarkFieldEdge(painter, option->rect, option->palette);
        return;
    case PE_IndicatorCheckBox: {
        AppStyle::drawPrimitive(element, option, painter, widget);
        const auto *check =
            qstyleoption_cast<const QStyleOptionButton *>(option);
        if (check && dark &&
            !(focused && option->state.testFlag(State_KeyboardFocusChange)))
            drawDarkFieldEdge(painter, besideFirstLine(*check), option->palette,
                              0);
        return;
    }
    case PE_FrameTabWidget:
        AppStyle::drawPrimitive(element, option, painter, widget);
        // Its last row is a shadow.
        if (dark)
            drawDarkFieldEdge(painter, option->rect.adjusted(0, 0, 0, -1),
                              option->palette);
        return;
    case PE_PanelButtonCommand:
        AppStyle::drawPrimitive(element, option, painter, widget);
        // Fusion darkens a pressed button, which says little on a dark one.
        if (dark && option->state & (State_Sunken | State_On))
            fillRounded(painter, option->rect,
                        hoverColor(option->palette, true), kCorner);
        return;
    case PE_PanelItemViewRow:
        AppStyle::drawPrimitive(element, option, painter, widget);
        // On top of the usual tone, which is that of the stripes of a list.
        if (option->state.testFlag(State_Enabled) &&
            option->state.testFlag(State_MouseOver) && widget &&
            widget->property(kButtonListProperty).toBool())
            painter->fillRect(option->rect, hoverColor(option->palette, true));
        return;
    case PE_FrameFocusRect:
        if (const auto *focus =
                qstyleoption_cast<const QStyleOptionFocusRect *>(option);
            focus && option->state.testFlag(State_KeyboardFocusChange))
            drawFocus(*focus, painter, widget);
        return;
    case PE_PanelTipLabel: {
        QColor edge = option->palette.color(QPalette::ToolTipText);
        edge.setAlphaF(.2f);
        painter->fillRect(option->rect, option->palette.toolTipBase());
        drawEdge(painter, option->rect, edge, 0);
        return;
    }
    default:
        break;
    }
    AppStyle::drawPrimitive(element, option, painter, widget);
}

// A line, without the tint of Fusion's: over a whole row, it would look chosen.
void FusionAppStyle::drawFocus(const QStyleOptionFocusRect &focus,
                               QPainter *painter, const QWidget *widget) const {
    const bool section =
        widget && widget->property(kSectionListProperty).toBool();
    // The chosen section can be told apart without it.
    if (section && !widget->window()->testAttribute(Qt::WA_KeyboardFocusChange))
        return;
    const bool chosen =
        focus.backgroundColor == focus.palette.color(QPalette::Highlight);
    QColor edge = focus.palette.color(chosen ? QPalette::HighlightedText
                                             : QPalette::Highlight);
    edge.setAlphaF(chosen && !section ? .3f : .6f);
    drawEdge(painter, section ? focus.rect.adjusted(3, 3, -3, -3) : focus.rect,
             edge, section ? 4 : 1);
}

void FusionAppStyle::drawControl(ControlElement element,
                                 const QStyleOption *option, QPainter *painter,
                                 const QWidget *widget) const {
    if (const auto *bar =
            qstyleoption_cast<const QStyleOptionProgressBar *>(option);
        bar && element == CE_ProgressBar &&
        bar->state.testFlag(State_Horizontal)) {
        drawProgressBar(*bar, painter, widget);
        return;
    }
    if (const auto *header =
            qstyleoption_cast<const QStyleOptionHeader *>(option);
        header && element == CE_HeaderLabel) {
        QStyleOptionHeader label(*header);
        label.rect.adjust(kTitleSide, 0, -kTitleSide, 0);
        AppStyle::drawControl(element, &label, painter, widget);
        return;
    }
    AppStyle::drawControl(element, option, painter, widget);
    const bool isOpenMenu = option->state.testFlag(State_Selected) &&
                            option->state.testFlag(State_Sunken);
    if (element == CE_MenuBarEmptyArea ||
        (element == CE_MenuBarItem && !isOpenMenu)) {
        // Fusion's line under the menus is cut after each title at 200 %.
        const QRect &area = option->rect;
        painter->fillRect(area.left(), area.bottom() - 1, area.width(), 2,
                          option->palette.window());
        painter->fillRect(area.left(), area.bottom(), area.width(), 1,
                          lineColor(option->palette));
    }
}

// Thin, with its percentage beside it. Fusion's marks the end of what is done
// even at 0 %, and in a chosen row it cannot be told apart.
void FusionAppStyle::drawProgressBar(const QStyleOptionProgressBar &bar,
                                     QPainter *painter,
                                     const QWidget *widget) const {
    QRect track(bar.rect.left(),
                bar.rect.top() + (bar.rect.height() - kBarHeight) / 2,
                bar.rect.width(), kBarHeight);
    painter->save();
    if (bar.textVisible && !bar.text.isEmpty()) {
        QRect words = bar.rect;
        words.setLeft(
            words.right() + 1 -
            qMax(bar.fontMetrics.horizontalAdvance(bar.text),
                 bar.fontMetrics.horizontalAdvance(QStringLiteral("100%"))));
        track.setRight(words.left() - kGap);
        painter->setPen(bar.palette.color(QPalette::WindowText));
        painter->drawText(visualRect(bar.direction, bar.rect, words),
                          Qt::AlignRight | Qt::AlignVCenter, bar.text);
    }
    QRect done = track;
    const qint64 steps = qint64(bar.maximum) - bar.minimum;
    if (steps == 0) {
        // Fusion's would look done, so thin. It is not seen, but it has the
        // bar painted again and again.
        painter->setOpacity(0);
        AppStyle::drawControl(CE_ProgressBar, &bar, painter, widget);
        painter->setOpacity(1);
        const auto turn =
            static_cast<int>(QDateTime::currentMSecsSinceEpoch() % kTurnMs);
        done.setWidth(track.width() / 4);
        done.moveLeft(track.left() + (track.width() - done.width()) *
                                         qAbs(2 * turn - kTurnMs) / kTurnMs);
    } else {
        const qint64 past = qMax<qint64>(qint64(bar.progress) - bar.minimum, 0);
        done.setWidth(static_cast<int>(track.width() * past / steps));
        if (past > 0)
            done.setWidth(qMax(done.width(), kBarHeight));
    }
    const bool chosen = bar.state.testFlag(State_Selected);
    QColor rest = bar.palette.color(QPalette::HighlightedText);
    rest.setAlphaF(.35f);
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(Qt::NoPen);
    painter->setBrush(chosen ? rest : hoverColor(bar.palette, true));
    painter->drawRoundedRect(visualRect(bar.direction, bar.rect, track),
                             kBarHeight / 2., kBarHeight / 2.);
    if (!done.isEmpty()) {
        painter->setBrush(bar.palette.brush(chosen ? QPalette::HighlightedText
                                                   : QPalette::Highlight));
        painter->drawRoundedRect(visualRect(bar.direction, bar.rect, done),
                                 kBarHeight / 2., kBarHeight / 2.);
    }
    painter->restore();
}

void FusionAppStyle::drawComplexControl(ComplexControl control,
                                        const QStyleOptionComplex *option,
                                        QPainter *painter,
                                        const QWidget *widget) const {
    AppStyle::drawComplexControl(control, option, painter, widget);
    const auto *spin = qstyleoption_cast<const QStyleOptionSpinBox *>(option);
    if (spin && control == CC_SpinBox && spin->frame && isDark(spin->palette) &&
        !spin->state.testFlag(State_HasFocus))
        drawDarkFieldEdge(painter, spin->rect.adjusted(0, 1, 0, -1),
                          spin->palette);
}

int FusionAppStyle::pixelMetric(PixelMetric metric, const QStyleOption *option,
                                const QWidget *widget) const {
    switch (metric) {
    case PM_FocusFrameHMargin:
        // Qt adds one point to it.
        return kCellSide - 1;
    case PM_HeaderMargin:
        return kTitleMargin;
    case PM_ToolTipLabelFrameWidth:
        return 5;
    default:
        return AppStyle::pixelMetric(metric, option, widget);
    }
}

QRect FusionAppStyle::subElementRect(SubElement element,
                                     const QStyleOption *option,
                                     const QWidget *widget) const {
    // The whole row, not only its words.
    if (element == SE_ItemViewItemFocusRect)
        return option->rect;
    const QRect rect = AppStyle::subElementRect(element, option, widget);
    if (element != SE_LineEditContents)
        return rect;
    // It would start its text closer to the edge than the other controls.
    const auto *field = qobject_cast<const QLineEdit *>(widget);
    return field && field->hasFrame() ? rect.adjusted(2, 0, -2, 0) : rect;
}

QSize FusionAppStyle::sizeFromContents(ContentsType type,
                                       const QStyleOption *option,
                                       const QSize &size,
                                       const QWidget *widget) const {
    QSize whole = AppStyle::sizeFromContents(type, option, size, widget);
    if (type == CT_HeaderSection)
        whole.rwidth() += 2 * kTitleSide;
    return whole;
}

} // namespace openscpui
