# Using OpenSCP

[Leer en español](USAGE_ES.md)

This guide covers how OpenSCP behaves once it is running: moving between
folders, what connections, transfers, and synchronization do in unusual cases,
and how to get diagnostic output. See also:

- [Keyboard shortcuts](KEYBOARD_SHORTCUTS.md)
- [Updating OpenSCP](UPDATES.md)
- [Platform and protocol compatibility](PLATFORM_COMPATIBILITY.md)

## The window

**Connect** and **Disconnect** share the first place of the main bar. **Upload**
and **Download**, beside them, copy what is selected to the folder of the other
panel. While one of these buttons cannot be used, point at it to read what is
missing. The bar below creates, renames and deletes files in the panel in use:
it starts by saying which one that is, and each command shows the key that does
the same.

The band over each panel says whose files it shows: those of this computer or
those of the server, with your account there. The left one, where downloads go,
also says how much is free on its disk. The panel in use has its band in color,
blue for this computer and green for a server, and the other one in gray.
Searching and opening a path act on the panel in use, wherever the keyboard
focus is. The line under each panel counts what its folder holds and what is
selected. **Refresh** lists the folder again, for instance to see what another
computer changed in a network folder.

Until you connect, the right panel has your saved sites. Click one, or press
`Enter` on it, to connect. **Another server** connects to one that you have not
saved, and **Manage sites** is where you add, edit or delete them. **Open a
local folder** uses the panel for another folder of this computer, and **Connect
to a server**, in the band over it, brings the sites back.

While files are transferred, up to three of them are listed under the panels,
each with its progress, its speed and the time left, and with buttons to pause
or cancel it. When a transfer fails, or leaves something for you to check, the
reason stays there until you dismiss it. **Show transfers**, beside it, opens the
queue, as **Transfers** does in the main bar: it has all of them. The number on
that button says how many are not finished. **Settings → General → Open the
queue when transfers are added** opens it by itself.

The status bar keeps what was done last, how it ended and at what time, and why
when it failed. Point at it to read what does not fit. On its right are the
protocol in use, with a padlock or with a warning when the connection is not
secure, and how long you have been connected. A connection that is not secure
also has its warning over the files of the server.

A right click on the titles of a list shows or hides its columns. The names take
the room that the other columns leave. In a narrow panel, the dates leave out
their time.

## Path navigation

Each panel presents its current location as one conventional path field. Click
any folder within the path to open it, or click the last one, where you are, to
open the **Go to folder** dialog. You can also use `Ctrl+L` (`Cmd+L` is
additionally supported on macOS) or the platform Open shortcut: `Ctrl+O` on
Linux and Windows and `Cmd+O` on macOS. On this computer, **Home** at the start
of a path stands for your home folder; the tooltip of each folder has its
complete path.

The dialog accepts a path directly and provides recent paths and the favorites
for the selected local panel or remote session. See
[Keyboard shortcuts](KEYBOARD_SHORTCUTS.md) for the complete shortcut
reference and panel-specific behavior.

A local panel starts in the home folder. **Settings → General → Open the last
used folders on startup** makes it start where it was when OpenSCP was closed,
or in the closest folder above that still exists.

## Connections

Canceling a connection or closing the window also cancels pending SSH
authentication and fingerprint prompts. SSH tries the resolved addresses as
Happy Eyeballs does: when one has not answered within 250 ms, or refuses, the
next one starts, alternating IPv6 and IPv4, and all attempts share a 20-second
limit. Name resolution uses the system resolver and may take longer
independently of that TCP limit.

The first time that you connect to an SSH server that is not in `known_hosts`,
OpenSCP shows the fingerprint of its key and you decide whether to trust it. With
**Only known servers (strict)**, under **Security → Server identity** of its
connection, it is refused without asking. **Settings → Security** has the same
option for the connections that you create from then on.

A server whose host key changed is refused, also when it now offers only a key
of another type than the saved one. If you know why it changed, remove the saved
key with `ssh-keygen -R server`, or `ssh-keygen -R '[server]:port'` for a port
other than 22, and connect again to check the new fingerprint.

## Deleting

On this computer, Delete moves the selection to the Trash, or to the Recycle Bin
on Windows. **Settings → General → When deleting on this computer** can make it
permanent instead. What the Trash does not take is deleted permanently only
after a second question, which names up to five items. That happens on many
network disks, with links in the Flatpak, and with links, folders and read-only
files in the Snap. On a server, and in a synchronization, deleting is always
permanent.

The question names the item, or says how many would go and from which folder. On
this computer, OpenSCP never deletes, moves or replaces a whole disk, the home
folder, or a folder that holds it. A folder with another disk mounted inside
does not go to the Trash, and deleting it permanently leaves that disk alone. A
folder that the system does not let you delete keeps all it holds. A deletion
that takes more than a second shows its progress, and Cancel stops it before the
next item.

A server can show a link as the folder that it leads to, as the `www` of many
web hosts. Over FTP and SFTP, deleting it deletes only the link, and a move to
this computer or a recursive change of permissions leaves out the files behind
it; a copy includes them. To move them, choose the folder that the link leads
to. WebDAV does not tell links apart, so there deleting and moving do reach
those files, as does a move from an FTP server that hides its links.

Moving also asks first, from either panel, and names the source and the
destination. A move to another disk copies and then deletes the source. When
another program adds or changes something there meanwhile, the copy does not
have it, so the whole source stays. A copy or move that cannot read something
fails and names it, rather than leaving it out.

## Transfers

When a file already exists at the destination, OpenSCP asks, and `Enter` skips
it. **Settings → Transfers → When a file already exists** can answer for the
transfers between this computer and a server: skip it, copy only what is newer,
or keep both, which adds a number to the name of the new file. A move leaves in
place what it skips. OpenSCP still asks when a server does not tell the date, in
a synchronization, and when a remote file is opened. Uploads with SCP only
cannot look first, so they replace the file.

The same page can leave out `.DS_Store`, `Thumbs.db` and `desktop.ini`, which
Finder and Explorer keep in the folders they show, when a folder is uploaded.
Moving a folder takes them along, and a file chosen by itself is always
uploaded.

It can also keep the computer awake while files are transferred, and while a
question about them waits for your answer. The screen may still turn off, and
closing the lid or choosing Sleep works as usual. On Linux the desktop does it,
through its portal (`xdg-desktop-portal`).

And it can call attention, in the Dock or the taskbar, when the transfers finish
or stop while you use another application.

Local downloads reject symbolic links in user-writable destination parent
folders. Choose the physical destination folder when a download path contains
a link.

A transfer writes a partial file, named as its destination plus
`.openscp-part`, and renames it once it is complete. Classic SCP uploads have
none, because they write the destination directly. OpenSCP 1.3.0 and earlier
used `.part`, a name that other programs also use, so a transfer that they left
unfinished starts over and its `.part` file stays. Delete it if you do not need
it.

Downloads require regular partial files. If the entry with that name is a FIFO
(named pipe), the download reports a local I/O error without waiting for a
reader or replacing that entry. Choose another destination or inspect the
conflicting entry before retrying.

Transfers sharing a destination or its partial file run sequentially. Local
names differing only in case or Unicode normalization also run sequentially,
even on case-sensitive volumes. Removing a task with its partial data keeps the
partial file while another task in the queue can still resume from it, and
removes nothing for finished tasks.

SFTP uploads keep the date of the local file, and a file that replaces another
keeps the permissions that one had on the server. FTP and WebDAV servers set
both themselves.

For a local move upload on macOS and Linux, OpenSCP uploads the file and
preserves the local source with a warning, as it says before it starts.
Automatic removal cannot safely exclude another process replacing the source
after verification. Review the completed upload and the local source before
removing it manually, then retry the task to finish cleanup without uploading
again. After a restart, cleanup requires manual review because the original file
identity is no longer available. On Windows, OpenSCP removes the local source
after the upload if it is unchanged: it holds the file open against changes
while it checks and deletes it. A move download deletes the remote source as
soon as it ends. If that has to be retried later, OpenSCP deletes the source
only while its size and date still match the downloaded copy.

## Synchronization

Synchronization resolves a linked local root to its physical path and rejects
linked folders below that root.

Synchronization never copies FIFOs, sockets, or devices, and leaves out names
with a backslash or control characters, which uploads also refuse. A name that
differs from one on the other side only in letter case or Unicode normalization
appears as a conflict and is neither copied nor deleted.

Links in the destination are not followed either. What the source has with the
name of such a link, or inside it, appears as a conflict and is not copied. To
synchronize the folder that a link leads to, open it in the panel first.

**Delete what the source does not have** proposes a deletion only where OpenSCP
could read the source and the item is not there. What is behind a link, in a
folder that could not be read, or too deep in the source stays in the
destination.

An FTP or SFTP server can show a link as a folder. When that folder is only in
the destination, that option deletes the link and not the files that it leads
to. WebDAV does not tell links apart, so check what the preview would delete.

## Diagnostics

These optional environment variables are useful when diagnosing a problem:

- `OPENSCP_LOG_LEVEL=off|error|warn|info|debug`
- `OPENSCP_TRANSFER_INTEGRITY=off|optional|required`
- `OPENSCP_KNOWNHOSTS_PLAIN=1|0`
- `OPENSCP_FP_HEX_ONLY=1`
- `OPENSCP_ENV=dev|prod` selects the runtime environment
- `OPENSCP_LOG_SENSITIVE=1` permits sensitive diagnostic details only together
  with `OPENSCP_ENV=dev`
- `OPENSCP_ENABLE_INSECURE_FALLBACK=1` only when the build permits it

Messages go to the standard error stream. On Windows, which shows no console
for OpenSCP, they also go to the debugger output, which
[DebugView](https://learn.microsoft.com/sysinternals/downloads/debugview)
shows as they come. To keep them in a file instead, start OpenSCP from
PowerShell with the error stream saved to one:

```powershell
$env:OPENSCP_LOG_LEVEL = 'debug'
Start-Process OpenSCP.exe -RedirectStandardError openscp.log
```

Sensitive logging is disabled by default and should only be used temporarily in
a controlled development environment.
