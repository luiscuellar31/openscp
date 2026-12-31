# OpenSCP privacy policy

Last updated: December 31, 2026. This policy covers OpenSCP 1.3.0 and later on
Windows, macOS, and Linux.

OpenSCP is an open-source file transfer client that runs on your computer. It
has no accounts, advertising, analytics, or telemetry, and it sends nothing to
the project that develops it. What it saves stays on your computer, and what you
transfer goes only to the servers that you connect to, through a proxy or jump
host if you set one. The only other service that it contacts is GitHub, for
updates.

## What OpenSCP saves on your computer

| Data | Why |
| --- | --- |
| **Saved sites:** the name, protocol, server, port, user name, starting folders, proxy, and jump host of each one, and the paths of its key and certificate files | To connect again without typing them |
| **Saved credentials:** the password, private key passphrase, and proxy password of a saved site, when you type them in the site or choose to save them while connecting | To sign in without asking you each time |
| **History and favorites:** recent servers with your user name on each, recent folders of this computer and of each server, and the folders that you mark as favorites | To go back to them |
| **Transfer queue:** the paths, server, and options of each transfer that is not finished, never the contents of the files | To continue after OpenSCP closes |
| **Server identities:** the SSH host keys that you accept, in the `known_hosts` file that OpenSSH also uses, and the public keys of servers whose certificate you chose not to verify | To notice when a server is not the one that you trusted |
| **Accepted warnings:** the server and time of each insecure connection that you accepted | To not repeat the warning for some minutes |
| **Temporary copies:** the files that you drag out of a server | The place where you drop them needs them on this computer |
| **Settings:** your preferences, window layout, synchronization filters, last check for updates, and the last folders of this computer if you choose to open them on startup | To keep OpenSCP as you left it |

OpenSCP keeps credentials only in the secure storage of your system, never as
plain text in its own files:

- **Windows:** encrypted with the Data Protection API (DPAPI), which ties them
  to your Windows account.
- **macOS:** in the Keychain.
- **Linux:** in the keyring of your desktop, such as GNOME Keyring or KWallet.
  The Flatpak may keep them in an encrypted file of its own instead.

When that storage is not available, the packages that the project publishes do
not save credentials.

On Windows, OpenSCP also marks the files that you download with the address of
their server, as a browser does, so that Windows can check them before they
open.

### Where it is

| Data | Windows | macOS | Linux |
| --- | --- | --- | --- |
| Sites, history, favorites, and settings | `%APPDATA%\OpenSCP\OpenSCP.ini` | `~/Library/Preferences/com.openscp.OpenSCP.plist` | `~/.config/OpenSCP/` |
| Credentials | `%APPDATA%\OpenSCP\Secrets.ini`, encrypted | Keychain items named `OpenSCP` | Keyring items named `OpenSCP secret` |
| Transfer queue | `%LOCALAPPDATA%\OpenSCP`, with downloaded updates | `~/Library/Application Support/OpenSCP/` | `~/.local/share/OpenSCP/` |

Temporary copies go to `OpenSCP-Dragged`, in your Downloads folder, and SSH host
keys to `.ssh/known_hosts`, in your home folder, unless you choose another place
for them. The Flatpak keeps its own files in
`~/.var/app/io.github.luiscuellar31.openscp/`.

## What OpenSCP sends, and to whom

**To the servers that you connect to** over SFTP, SCP, FTP, FTPS, or WebDAV:
your user name, the password or other answers that the server asks for, the
files and folders that you choose to transfer, and what you do there, such as
listing, renaming, or deleting. Signing in with a private key sends its public
key and a signature, never the private key or its passphrase. When a connection
has no key file, OpenSCP may offer the server the keys of your SSH agent in the
same way. Whoever runs each server decides what it keeps.

SFTP, SCP, FTPS, and WebDAV over HTTPS are encrypted. FTP and WebDAV over HTTP
are not, so others on the network could read your password and your files.
OpenSCP warns you before it connects that way, and while you are connected.

**To a proxy or jump host,** when you set one: the server that you want to
reach, and the sign-in details that you gave for the proxy or jump host. The
sign-in to a proxy is not encrypted.

**To GitHub,** for the updates described below.

While it checks the certificate of an FTPS or WebDAV server, Windows may
download a missing certificate from Microsoft or from its issuer. Links open in
your browser. **Open in terminal** starts the `ssh` of your system with the
details of the connection, never with a password, and your shell may keep that
command in its history.

### Update checks

OpenSCP looks for a new version when you choose **Check for updates…**, and
about once a day if you turn on **Automatically check for updates**, which is
off by default. It asks GitHub over HTTPS for the latest release. The request
carries the version of OpenSCP, the language of your system, and, as any
connection does, your IP address. It never carries saved sites, credentials,
history, or file names. OpenSCP downloads an update, also from GitHub, only
after you agree to install it. GitHub handles these requests under its
[privacy statement](https://docs.github.com/site-policy/privacy-policies/github-general-privacy-statement).

A package manager that installs or updates OpenSCP, such as winget, has its own
policy.

## How long it is kept

What OpenSCP saves stays until you delete it, with these exceptions:

- The history keeps the last 20 servers, the last 20 folders of this computer,
  and the last 20 of each server.
- A transfer leaves the saved queue when nothing is left to do for it, or when
  you remove it.
- An accepted warning lasts 15 minutes, or what you choose in Settings, up to 2
  hours. It is deleted the next time that OpenSCP starts after that.
- Temporary copies are deleted once they are copied to the other panel. Any
  others, such as those of a canceled drag or those dropped on another
  application, which may read them later, are deleted when OpenSCP starts after
  7 days. Settings can change this.
- What an interrupted transfer already wrote stays at its destination, on this
  computer or on the server, until the transfer finishes or you delete it.
- On Windows, a downloaded update is deleted the next time that OpenSCP starts.
  The log of its installation stays until the next update.

Files that you download, or open from a server, stay where they were saved. What
you upload stays on the server until you or whoever runs it deletes it.

## How to delete it

- **A saved site:** delete it from **Saved sites**. Its credentials, recent
  folders, and favorites are deleted with it. So is the public key of its
  server, if you chose not to verify the certificate and no other saved site
  uses that server.
- **Saved credentials:** edit the site, empty their fields, and save. OpenSCP
  1.3.0 and earlier kept the credentials of a deleted site unless you had turned
  on their deletion in Settings. Delete those [where they are](#where-it-is). On
  Windows, deleting `Secrets.ini` deletes the credentials of every site.
- **An SSH host key:** OpenSCP offers to remove it when you delete the last site
  that uses it. `ssh-keygen -R server` also removes it, or
  `ssh-keygen -R '[server]:port'` for a port other than 22.
- **History:** choose **Clear history** in the **History** window.
- **Favorites:** remove them in the **Favorites** window. Those of a server
  appear there while you are connected to it.
- **Transfers:** remove them from the queue.
- **Everything:** uninstalling OpenSCP normally keeps your data, in case you
  install it again. To delete it too, close OpenSCP and delete the files and
  folders [listed above](#where-it-is), except `known_hosts`, which other
  programs use. The public key of a server that you did not verify, and that is
  not in a saved site, is only deleted this way.
  - On macOS, also delete the `OpenSCP` items in **Keychain Access**, and
    `~/Library/Preferences/io.github.luiscuellar31.openscp.plist`, where the
    system keeps the last folder chosen in a file dialog.
  - On Linux, also delete the `OpenSCP secret` items in the password manager of
    your desktop.

The project never receives this data, so it cannot show, correct, or delete it
for you.

## Logs and problem reports

OpenSCP keeps no log of your connections or transfers, and sends no crash
reports. Its [diagnostic messages](docs/USAGE.md#diagnostics) go to the standard
error stream: OpenSCP does not save them, but your system may keep them in its
own log. A developer option, off by default, adds sensitive details to them and,
on macOS and Linux, records servers and their host keys in
`~/.openscp/openscp.auth`, which you can delete.

What you write in a GitHub issue is public. Leave out passwords, server names,
and anything else that you do not want to share.

## Changes and contact

Changes to this policy appear on this page, and
[its history](https://github.com/luiscuellar31/openscp/commits/main/PRIVACY.md)
shows each one. For questions,
[open an issue](https://github.com/luiscuellar31/openscp/issues), or send a
[private report](https://github.com/luiscuellar31/openscp/security/advisories/new)
if it should not be public.
