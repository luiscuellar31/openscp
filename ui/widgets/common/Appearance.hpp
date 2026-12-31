// The colors and fonts that the application adds to the system's style.
#pragma once

#include <QColor>
#include <QFont>

class QBrush;
class QFormLayout;
class QPainter;
class QPalette;
class QRect;
class QStyleOptionButton;

namespace openscpui {

// Where the icons and the words at the left edge of a panel or of the window
// start, and what separates an icon from its words.
inline constexpr int kEdge = 10;
inline constexpr int kIconGap = 5;
// On each side of what a flat button holds.
inline constexpr int kButtonSide = 8;

bool isDark(const QPalette &palette);
// A thin line between two areas.
QColor lineColor(const QPalette &palette);
// Behind a flat button under the pointer, or pressed.
QColor hoverColor(const QPalette &palette, bool pressed = false);
// Fills what is inside the edge of an area.
void fillRounded(QPainter *painter, const QRect &area, const QBrush &brush,
                 qreal corner);
// Where the box of a check goes: beside the first line of a long text, not
// halfway down it.
QRect besideFirstLine(const QStyleOptionButton &check);
// The application's font, for the widgets to which macOS gives a smaller one.
QFont textFont();
// The system's font for headers and other secondary text.
QFont smallFont();
// A form leaves the label of a row of several controls near its top, as such a
// row is taller than it looks. This puts it halfway down.
void centerRowLabels(const QFormLayout &form);

} // namespace openscpui
