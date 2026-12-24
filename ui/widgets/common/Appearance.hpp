// The colors and fonts that the application adds to the system's style.
#pragma once

#include <QColor>
#include <QFont>

class QFormLayout;
class QPalette;

namespace openscpui {

bool isDark(const QPalette &palette);
// A thin line between two areas.
QColor lineColor(const QPalette &palette);
// Behind a flat button under the pointer, or pressed.
QColor hoverColor(const QPalette &palette, bool pressed = false);
// The application's font, for the widgets to which macOS gives a smaller one.
QFont textFont();
// A form leaves the label of a row of several controls near its top, as such a
// row is taller than it looks. This puts it halfway down.
void centerRowLabels(const QFormLayout &form);

} // namespace openscpui
