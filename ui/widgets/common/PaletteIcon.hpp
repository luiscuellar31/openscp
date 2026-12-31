#pragma once

#include <QIcon>
#include <QString>

namespace openscpui {

// An SVG icon that one file serves in the light and dark themes. What it paints
// with currentColor takes the application's text color. An icon that never does
// keeps its own colors, and loses them while it is disabled. At 24 pixels or
// more it uses the file beside it whose name ends in "-32", if there is one,
// and shows a `count` above zero in its corner.
QIcon paletteIcon(const QString &path, int count = 0);

} // namespace openscpui
