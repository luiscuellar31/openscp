#pragma once

namespace openscpui {

// Keeps the computer from going to sleep by itself until it is called with
// false or OpenSCP ends; the screen may still turn off. Call it only from the
// main thread, which holds the request on Windows. The tests set their own.
extern void (*keepComputerAwake)(bool awake);

} // namespace openscpui
