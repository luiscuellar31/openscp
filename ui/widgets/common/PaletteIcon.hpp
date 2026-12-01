#pragma once

#include <QIcon>
#include <QString>

namespace openscpui {

// An SVG icon that one file serves in the light and dark themes. What it paints
// with currentColor takes the application's text color. An icon that never does
// keeps its own colors, and loses them while it is disabled.
QIcon paletteIcon(const QString &path);

} // namespace openscpui
