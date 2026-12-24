#include "widgets/common/Appearance.hpp"

#include <QApplication>
#include <QFormLayout>
#include <QPalette>
#include <QWidget>

namespace openscpui {
namespace {

QColor fadedText(const QPalette &palette, float opacity) {
    QColor color = palette.color(QPalette::WindowText);
    color.setAlphaF(opacity);
    return color;
}

} // namespace

bool isDark(const QPalette &palette) {
    return palette.color(QPalette::Window).lightness() < 128;
}

QColor lineColor(const QPalette &palette) {
    return fadedText(palette, .13f);
}

QColor hoverColor(const QPalette &palette, bool pressed) {
    return fadedText(palette, pressed ? .16f : .08f);
}

QFont textFont() {
    QFont font = QApplication::font();
    // Unless it is set, the size is the one of the widget's class.
    font.setPointSizeF(font.pointSizeF());
    return font;
}

QFont smallFont() {
    return QApplication::font("QHeaderView");
}

void centerRowLabels(const QFormLayout &form) {
    for (int row = 0; row < form.rowCount(); ++row) {
        const QLayoutItem *label = form.itemAt(row, QFormLayout::LabelRole);
        const QLayoutItem *field = form.itemAt(row, QFormLayout::FieldRole);
        if (!label || !label->widget() || !field || !field->widget())
            continue;
        if (field->widget()->layout())
            label->widget()->setMinimumHeight(
                field->widget()->sizeHint().height());
    }
}

} // namespace openscpui
