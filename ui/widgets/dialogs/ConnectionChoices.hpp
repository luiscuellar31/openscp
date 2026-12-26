#pragma once

class QComboBox;

namespace openscpui {

// What a connection lets choose, in the same words in the connection dialog and
// in Settings. The data of an item is its enumerator as an int; its tooltip
// says what it does, and the closed box shows that of the chosen one.
void addScpModes(QComboBox &combo);
void addServerChecks(QComboBox &combo);
void addCopyChecks(QComboBox &combo);

} // namespace openscpui
