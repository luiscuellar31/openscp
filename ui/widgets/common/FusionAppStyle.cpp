#include "widgets/common/FusionAppStyle.hpp"

#include "widgets/common/Appearance.hpp"

#include <QLineEdit>
#include <QPainter>
#include <QStyleOption>

namespace openscpui {
namespace {

// Of the fields and buttons that Fusion draws.
constexpr qreal kCorner = 2;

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
    case PE_IndicatorCheckBox:
        AppStyle::drawPrimitive(element, option, painter, widget);
        if (dark &&
            !(focused && option->state.testFlag(State_KeyboardFocusChange)))
            drawDarkFieldEdge(painter, option->rect, option->palette, 0);
        return;
    case PE_FrameTabWidget:
        AppStyle::drawPrimitive(element, option, painter, widget);
        // Its last row is a shadow.
        if (dark)
            drawDarkFieldEdge(painter, option->rect.adjusted(0, 0, 0, -1),
                              option->palette);
        return;
    default:
        break;
    }
    AppStyle::drawPrimitive(element, option, painter, widget);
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

QRect FusionAppStyle::subElementRect(SubElement element,
                                     const QStyleOption *option,
                                     const QWidget *widget) const {
    const QRect rect = AppStyle::subElementRect(element, option, widget);
    if (element != SE_LineEditContents)
        return rect;
    // It would start its text closer to the edge than the other controls.
    const auto *field = qobject_cast<const QLineEdit *>(widget);
    return field && field->hasFrame() ? rect.adjusted(2, 0, -2, 0) : rect;
}

} // namespace openscpui
