# Keyboard shortcuts

Most OpenSCP shortcuts follow the familiar commander-style workflow: first
focus the panel you want to work with, then press the shortcut. File operations
such as copy, move, rename, and delete apply to that panel's selection.

Some remote actions may be unavailable when the connected protocol does not
support them. On macOS, a function-key shortcut may also require `Fn`, depending
on the keyboard configuration.

## Global shortcuts

| Action | Linux and Windows | macOS | Notes |
| --- | --- | --- | --- |
| Search in the current panel | `Ctrl+F` | `Cmd+F` | Searches the panel used last, whose header is in color. |
| Go to a folder | `Ctrl+L` or `Ctrl+O` | `Ctrl+L`, `Cmd+L`, or `Cmd+O` | Opens the **Go to folder** dialog for the current panel. |
| Show transfers | `F12` | `F12` | This default can be changed in Settings → Shortcuts. |
| Show navigation history | `Ctrl+Shift+H` | `Ctrl+Shift+H` | This default can be changed in Settings → Shortcuts. |
| Enter or leave full screen | `F11` | `Ctrl+Cmd+F` | Uses the standard shortcut for the platform. |
| Open settings | `Ctrl+,` | `Cmd+,` | Uses the standard preferences shortcut: `Ctrl+Shift+,` under KDE Plasma. |
| Show the current keyboard focus | `Shift+Esc` | `Shift+Esc` | Reveals the focus indicator without moving focus. |
| Quit OpenSCP | `Ctrl+Q` | `Cmd+Q` | Uses the standard quit shortcut. |

On Linux and Windows, `Alt` with the underlined letter of a menu opens it, such
as `Alt+F` for **File**, and the underlined letter of an item in an open menu
chooses that item.

## When a file panel has focus

The following shortcuts act on the file list that currently has focus:

| Shortcut | Action | Availability |
| --- | --- | --- |
| `F2` | Rename the selected item | Available locally and when the remote protocol supports renaming. |
| `F5` | Copy the selection to the other panel | Availability depends on the source and destination. |
| `F6` | Move the selection to the other panel | Availability depends on the source and destination. |
| `F7` | Download the remote selection to the local panel | Remote panel only. |
| `F8` | Choose files or folders to upload | Remote panel only. |
| `F9` | Create a folder | Available locally and when the remote protocol supports it. |
| `F10` | Create a file | Available locally and when the remote protocol supports it. |
| `Delete` | Delete the selection | Available locally and when the remote protocol supports deletion. |

## Working with paths

The path bar shows the current path in a conventional field, with an ellipsis at
each end that a long path does not fit in. On this computer, **Home** stands for
your home folder, and copying the whole text gives the complete path.
Click the name of any folder of the path to go back to it. From the keyboard,
focus the field with `Tab`, choose a folder with `Left`, `Right`, `Home`, or
`End`, and open it with `Space` or `Enter`. On the current folder they open the
**Go to folder** dialog. The star at the end of the field adds the current
folder to the favorites, or removes it; from the keyboard, the same entry is in
the panel's menu, which **More actions** at the end of its toolbar opens.

`Tab` and `Shift+Tab` also move through every enabled action of the two bars at
the top and of each panel's toolbar, and through both file panels. The first
traversal after the main window opens starts at **Connect**. A system-colored
outline identifies the focused action or panel only while navigating with the
keyboard. Press `Space` or `Enter` to activate a toolbar action. In the list of
saved sites, the arrow keys choose one and `Space` or `Enter` connects to it.
The buttons of the transfers under the panels come last, so `Shift+Tab` from
**Connect** or **Disconnect** gets to them.

From that dialog you can type or paste a path, return to a recent location, or
open one of the favorites saved for the current local panel or remote session.

## Changing shortcuts

The shortcuts for Transfers and History can be changed under
**Settings → Shortcuts**. The remaining shortcuts are currently fixed.

The complete keyboard and screen-reader audit is documented in
[ACCESSIBILITY.md](ACCESSIBILITY.md).
