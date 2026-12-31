# Architecture

This page is a map for contributors. It explains where a change belongs and
records a few rules that are easy to miss when reading one class at a time.

## Project layers

Read the table from top to bottom. A target may use the OpenSCP targets listed
below it, but lower layers must not depend on the UI layers.

| Layer | Target | Uses | Responsibility |
| --- | --- | --- | --- |
| Application | `openscp` | `openscp_ui_widgets` | Starts the application and assembles the main window. |
| Widgets | `openscp_ui_widgets` | `openscp_ui_logic` | Dialogs and reusable visual components. |
| Application logic | `openscp_ui_logic` | `openscp_core`, `openscp_sync_logic` | Sessions, navigation, transfers, and saved data. |
| Foundation | `openscp_sync_logic` | — | File comparison and synchronization plans. |
| Foundation | `openscp_core` | — | Protocols, remote paths, secure values, and safe local-file helpers. |

Protocol code must not know about windows or dialogs, and network work must
never run inside a model or widget.

Tests should link the closest target that owns the behavior. Integration tests
use the same protocol implementations as the application.

## Core source layout

The core keeps its public API small and puts everything else close to the
backend or helper that owns it:

| Directory | Built into | What belongs here |
| --- | --- | --- |
| `core/include/openscp/` | Public interface of `openscp_core` | Contracts and types shared with other targets, such as `RemoteClient`, `ClientFactory`, protocol values, remote errors, session options, and shared services. |
| `core/src/` | `openscp_core` | Backend composition that does not belong to one protocol family, currently `ClientFactory.cpp`. |
| `core/src/common/` | `openscp_core` | Private helpers shared by more than one backend. |
| `core/src/libssh2/` | `openscp_core` | SFTP and SCP implementations, with lower-level helpers under `detail/`. |
| `core/src/curl/` | `openscp_core` | FTP, FTPS, and WebDAV implementations and their shared curl plumbing. |
| `core/src/mock/` | `openscp_core` in test builds | The in-memory remote client used by unit tests. |

Public includes use the `openscp/` prefix, for example
`#include "openscp/RemoteClient.hpp"`. Production targets should create clients
through `ClientFactory` and work against `RemoteClient`; they should not include
a concrete backend. Tests may include `core/src/` when they are deliberately
testing an implementation detail, but that private include path must not leak
into production targets.

When adding a core file, first ask whether another target truly needs to include
it. If it does, it belongs in `core/include/openscp/`; otherwise, keep it under
the most specific `core/src/` directory. List both headers and sources in
`core/CMakeLists.txt` so they also appear correctly in IDE project trees.

## UI source layout

The UI follows the same ownership rule, first by target layer and then by
product domain or widget role:

| Directory | Built into | What belongs here |
| --- | --- | --- |
| `ui/app/` | `openscp`, `openscp_main_window` | Entry point and application composition. |
| `ui/widgets/` | `openscp_ui_widgets` | Dialogs and reusable visual components, grouped by widget role. |
| `ui/logic/` | `openscp_ui_logic` | UI-facing behavior, grouped by product domain. |
| `ui/sync/` | `openscp_sync_logic` | Data-only comparison and synchronization planning. |

UI includes name the owning directory, for example
`#include "logic/transfers/TransferManager.hpp"` or
`#include "widgets/dialogs/ConnectionDialog.hpp"`. The shared include root is
`ui/`; do not add every domain directory separately. Keeping the path visible
makes ownership clear and avoids ambiguous filenames. The generated
`AppVersion.hpp` is the only flat UI include.

When adding a UI file, start with the target that should own it, then choose the
closest product domain or widget role. List both headers and sources in that
target's `CMakeLists.txt` entry so they also appear correctly in IDE project
trees.

## Connections and remote work

All protocols implement `openscp::RemoteClient`. `ClientFactory` chooses the
backend from `SessionOptions`: libssh2 handles SFTP and SCP, while libcurl
handles FTP, FTPS, and WebDAV.

A backend is responsible for validating remote paths, reporting the operations
it supports, protecting secrets with `SecureString`, and making cancellation
unblock network waits promptly. The libcurl backends share their connection,
proxy, TLS, and transfer plumbing; each protocol file keeps only its own request
and response rules. The site's proxy setting alone decides how they connect:
the proxy variables of the environment, `NO_PROXY` included, never apply.

The WebDAV listing parser checks XML resource budgets before building
TinyXML2 documents. An allocation-free linear scan bounds payload bytes,
nesting, and node/attribute work, including non-DAV content; attributes per
element are capped separately to bound duplicate-attribute checks. The scan
hands each `response` record to TinyXML2 on its own as soon as it closes, so
the node budget bounds each record, and separately the content around the
records, instead of the whole listing, and memory stays proportional to one
record. TinyXML2 validates each record; the scan checks that the elements
around them nest and close. The existing response-record and path-byte budgets
apply independently, and rejected listings expose no partial results.

WebDAV servers apply DELETE, and MOVE with `Overwrite: T`, to whole
collections. The WebDAV backend therefore checks the target with PROPFIND
first: `removeDir` deletes only empty collections, `removeFile` refuses
collections, and uploads and overwriting renames replace only files, sending
`Overwrite: F` when nothing is at the destination.

Requests on a collection the client knows, such as the connection probe of the
base, a listing, or the DELETE of an empty collection, use its URL with the
trailing slash. Redirects are never followed, but a request that the server
redirects to the same path plus a slash, as Apache's mod_dir does by default,
is repeated once with that collection URL.

The transfer queue treats NotFound from a delete as done, so a backend must
report a missing path as NotFound. FTP answers 550 both for a missing path and
for refused access, so after a failed DELE, RMD or RNFR the FTP backend looks
the path up before reporting PermissionDenied. When a server refuses RNTO over
an existing file, as IIS does by default, the FTP backend moves that file aside
under a free name and renames again, then deletes it, or moves it back if the
rename still fails; publishing an upload and a rename that replaces a file
both do this. Once the file is aside, those steps do not stop for a pause or a
cancel, which would leave nothing at the destination. SFTP does the same when
its server lacks posix-rename: there `interrupt()` would shut the connection
down, so while the file is aside it only notes the interrupt and shuts down
once the replacement ends.

SFTP uploads give the remote file the date of the local one, so a later
synchronization does not take it for a newer file, and the permission bits of
the file it replaces or, for a new file, those of the local one. SFTP writes the
partial file with mode 0600 and applies both just before the rename. Classic SCP
sends the local bits, which the server applies to new files only. FTP and
WebDAV leave permissions and dates to the server.

`partialPathFor` names the partial file for every protocol and for the queue's
reservations and cleanup. Its suffix, `.openscp-part`, names OpenSCP because
other programs keep their own files as `.part`, which a transfer would replace,
and Nextcloud refuses names that end so. `uploadPartialSuffix` gives none to
classic SCP. A name with no room for the suffix within 255 bytes keeps its
first bytes and a hash of the whole name instead, the same each time, so a
resume finds it.

Downloads write their local partial file with mode 0600 too. Just before the
rename, `applyDownloadPermissions` gives it the mode of the file it replaces
or, for a new file, the remote mode from SFTP or SCP (0666 for FTP and WebDAV)
less the umask and writable by its owner, as OpenSSH's sftp does. Windows has
no permission bits.

`SessionController` owns the active connection. `RemoteOperationController`
runs control-connection jobs one at a time and returns completed results.
Interrupting can drop the control connection, as
SFTP does, so work that is only replaced (a newer listing, a search at its
match limit, a sync scan over its size limit) cancels without interrupting
and lets the active call finish. The FTP and WebDAV backends keep an
interrupt until `clearInterrupt()`, which the controller and each transfer
worker call before starting work, so an interrupt that arrives between two of
a job's calls still stops the next one. The main window does not replace a
listing with a refresh of the same folder: the refresh runs once after it, and
the view stays usable meanwhile, so uploads that keep finishing cannot keep
every listing from showing. Uploads update the visible folder a second after
they stop finishing: one into the folder updates its row from a `stat`, and
one into a folder it lists changes nothing it shows. The folder is listed
again when an upload adds a folder to it, when more than 16 uploads finished
in it together, or when one row cannot show the change: the upload's partial
file was listed, it replaced an entry spelled with other case, or the `stat` has
no permissions, as with FTP servers without MLST.
`RemoteTreeWalker` and `LocalTreeDiscovery` scan directories outside the UI
thread and can be canceled. Deleting a remote folder removes the links inside
it as entries and never follows them. Some servers list a link as the folder it
leads to, so each folder is first deleted with `removeLink()`: SFTP asks what it
is, and FTP sends `RMD` and `DELE`, which a server refuses for a folder that
holds something. Other walks that change what they find, which are moves to this
computer and recursive permission changes, set `skipLinksShownAsFolders`: they
ask `isLink()` before entering each folder, and leave out a link and a folder
that gives no answer. FTP enters the folder and compares where `PWD` says it is,
so it misses a link on a server that gives the path of the link itself. WebDAV
cannot tell a link from a folder.
Local discovery enumerates without sorting or materializing directory listings.
Its depth-first traversal retains one nonrecursive Qt iterator per ancestor and
emits each directory before its children, including empty directories, so
upload batches can resolve parent-task dependencies. Enumeration takes O(K)
work for K directory entries; pending traversal state is bounded by depth and
the configured batch size rather than directory width. Batch acknowledgement,
queue backpressure and large-tree confirmation pause enumeration. The depth
limit checks only whether a first entry exists, using the same hidden/system
filters; links are never followed and the existing omission counters remain.
`skipSystemFiles` leaves out what Finder and Explorer keep in the folders they
show; a move never sets it, since its folders would stay behind, not empty.
Sibling order follows the filesystem and is not guaranteed.

Models store results; they do not fetch them. Dialogs collect input; they do not
call a remote client. Host-key prompts, health checks, and connection timing are
kept separate from blocking network operations.

A backend describes a failure in English, for a log, and gives its kind in
`RemoteError`. What the user reads comes from `connectionProblem` when a
connection fails and from `remoteProblem` when an operation does; only a failure
of no known kind shows the text of the backend.

Each initial connection has a runtime-only stop token owned by
`SessionController`. `ClientFactory` interrupts the pending client when it is
stopped and unregisters that callback before releasing the client. SSH also
registers interruption for direct backend connections, publishes its socket
under the state mutex before proxy negotiation, and connects over TCP as
Happy Eyeballs (RFC 8305) does: `connectToFirstEndpoint` starts the next
resolved address when an attempt has not connected after 250 ms or fails,
alternating families, keeps the earlier attempts going, and gives all of them
a shared 20-second deadline. The platform's synchronous DNS resolver remains
outside that TCP deadline. Its HTTP CONNECT sends the proxy credentials only
after a 407 that offers Basic, over a new connection to the proxy, and names
the other schemes a proxy asks for, which it does not support.
Every libssh2 call on an SSH session blocks for at most 20 seconds: libssh2
puts the socket in non-blocking mode and waits in `poll()`, so no call returns
`LIBSSH2_ERROR_EAGAIN` and socket timeouts do nothing, and `interrupt()` ends a
call early by shutting the socket down. That timeout also covers each blocking
SFTP write, so an upload passes
about two seconds of data per write at the rate it has reached, from 32 KiB up
to its 2 MiB buffer. A request that times out ends the session: libssh2 would
take its late answer for the answer to the next request. An SCP download that
may fall back to SFTP does so instead, and that connection uses SCP no more.

When an interrupt, a timeout or the server ends the control connection,
`RemoteOperationController` opens it again before the next job, and once in the
middle of a job that changes nothing. If that fails it emits `sessionLost`, and
the main window disconnects and says why; if the user stays connected, for the
transfers under way, `keepSession` lets the next job try once more. The
connection factories take a stop token, so clearing the session does not wait
for a server that does not answer.

The libcurl backends end a transfer that moves nothing for a minute. An upload
that has sent everything waits longer for the reply, in proportion to its size,
because some servers copy or scan the file before they answer.

`known_hosts` is read and written as OpenSSH does: names are saved and looked up
in lower case, the server is asked first for the key types already recorded, and
one that then only offers a key of another type is refused as changed instead of
being offered as a new host. When the user trusts a new key that cannot be
saved, the session's options carry its fingerprint, so the worker and reopened
connections, which never ask, accept that key and no other.

SSH interruption and the initial disconnect shutdown hold the state mutex
through the socket syscall, preventing a concurrent disconnect from closing
and reusing the descriptor. Disconnect releases that mutex before waiting for
the I/O mutex, so shutdown can unblock an active operation without reversing
the I/O-to-state lock order. Session and socket ownership are then detached
under both locks; only the caller that detaches them performs cleanup.
On Windows the socket calls go through `PlatformSocket`, over Winsock. Shutting
a Windows socket down does not wake a thread blocked in `select()` or `recv()`
on it, so interruption also cancels the socket's pending I/O with `CancelIoEx`,
and disconnect repeats that until the I/O mutex is free.

An SSH jump host runs `ssh -W host:port` with the arguments that
`ssh_jump_command()` builds for both platforms. On POSIX, ssh gets one end of a
`socketpair()` as its standard input and output and libssh2 the other. Its
descriptors are close-on-exec from the start, atomically on Linux, and ssh
keeps no descriptor but its standard streams, so tunnels that start at once
never hold each other's connections open. On
Windows, `SshJumpTunnel` starts ssh.exe, found in an absolute folder of `PATH`
but never through the current directory or a relative entry, or else the
OpenSSH client that Windows installs, through
`CreateProcessW` with only its three pipes inheritable; two threads copy between
those pipes and one end of a checked pair of loopback sockets, whose other end
goes to libssh2, and a third keeps the end of ssh.exe's stderr for the error
message. Disconnect closes libssh2's socket, so ssh.exe's input ends and it
exits, or is stopped after half a second.

"Open in terminal" belongs to `TerminalCommandBuilder`, which builds the ssh
and sftp arguments once and then quotes them for the platform: as a POSIX
shell command for Terminal.app or a Linux terminal, and on Windows as a
PowerShell script that a new console runs, starting each program through
.NET's `Process.Start` with a command line quoted for the Microsoft C runtime;
`Start-Process` would look the program up again by its ID and miss one that
had already ended, losing its exit code. A jump
host with its own key goes through a `ProxyCommand`, which ssh runs through a
shell on POSIX and through `CreateProcessW` on Windows, so there it is a
command line for the C runtime that names ssh.exe by its full path.

FTPS and HTTPS WebDAV connections that verify certificates without a chosen CA
file trust the system's roots. OpenSSL has none of its own on Windows, so
there `WindowsServerTrust_win` replaces its check of the server's chain with
`CertGetCertificateChain` and the SSL policy of Windows, which fetch missing
roots and honor the Disallowed store; libcurl still checks the host name. On
Linux, `configureTlsPolicy` hands libcurl the first system CA bundle it finds,
because libcurl's built-in path belongs to the distribution that built it: the
AppImage's points where Debian and Ubuntu keep nothing. A chosen CA file is the
only one trusted on Linux and Windows; the libcurl of macOS still trusts the
system's roots beside it.

FTPS and HTTPS WebDAV connections that skip certificate verification pin the
server's TLS public key. Before the control connection, the connection worker
reads the key through `FetchServerPublicKeyPin`, a handshake without
credentials, and `TlsKeyTrust` compares it with the pin remembered for that
protocol, host and port. A new or changed key goes through the host-key prompt;
once trusted, the session's options carry the pin, so libcurl refuses any other
key on the control, worker and reopened connections. The pin is remembered
after the connection succeeds.

Keyboard-interactive prompts have one classifier, `classifyKbdIntPrompt`, which
uses whole words and the prompt's echo flag. The SSH backend answers the account
name and, in the first round only, the account password; every other prompt,
one-time codes included, goes to the connection's prompt callback, which asks
the user with the server's echo setting. Connections without that callback,
such as transfer workers, fail on those prompts instead of guessing, and a
prompt the user cancels fails too. Either way the connection ends before any
answer: libssh2 would send empty ones, which servers count as failed attempts
that can lock the account.

`AuthenticationInput` opens a window-modal input dialog without a nested event loop and
waits on shared reply state with the connection stop token. Pending and visible
prompts can be canceled without the worker requiring UI event dispatch; a
visible dialog closes on cancellation. Replies use `SecureString` until copied
to the existing authentication callback. Host-key decisions use the same stop
token, including requests arriving after cancellation. The main window cancels
its connection before joining workers; queued connection results retain their
client ownership until delivered or discarded and recheck cancellation before
establishing a session.

## Transfers and synchronization

`TransferManager` is the entry point for the transfer queue. It coordinates
worker connections, task state, retries, conflicts, path reservations,
persistence, and notifications. On Windows it marks each completed download
with the Mark of the Web through `markDownloadedFile`, before the file gets its
source's date, which writing the mark would replace, recording the session's
server, from `downloadOriginUrl`, and the security zone that Internet Options
give it. `enqueueTasks` adds many tasks under one lock
with one `tasksAdded` signal and one worker wake-up; a request can depend on an
earlier request of the same call. Synchronization plans, local discovery
batches, remote prescan batches and the remote cleanups of removed uploads
enter the queue through it. Before dispatching a download or upload, it
reserves both the final destination and its deterministic partial path under
the queue mutex; both remain reserved through publication and are released
together. Conflict renaming checks and reserves the same pair. Local reservation
keys conservatively normalize Unicode and fold case on every volume, including
for upload sources; this may serialize case-distinct local names on a
case-sensitive volume. Remote keys retain case. A download whose destination
exists only under another spelling (`storedLocalName()`), as when two remote
names that differ in case meet in one file on a volume that ignores case, takes
a free name whatever the conflict policy. A download fails instead when a folder named
after its remote path exists only under another spelling, so that two remote
folders that differ in case never merge into one. That includes a folder that
was already there, which nothing tells from one another remote folder made,
and the folder chosen to download into when it has a remote folder's name.
Linux has no call for the stored name, so `storedLocalName()` reads the folder
there, but only if the name also exists with its case swapped, as on FAT, exFAT
or CIFS volumes. `ConflictCoordinator` asks about one conflict of
a batch at a time; the queue reads and sets a batch's policy under a lock that
a prompt does not hold, so it never waits for the user. A batch starts with the
policy in Settings, from `storedExistingFilePolicy()`; a synchronization, and a
remote file that is opened, always start with `Ask`. Partial-file cleanup applies
only to uploads and downloads that have not finished their transfer. For a
removed download it acquires the same reservations and leaves the file intact
while another task, queued or running, can still use it. A removed upload
queues its remote cleanup unless another upload of the session targets the
same destination or the session uses classic SCP, which writes the
destination directly. Each upload carries, and saves, its session's partial
suffix, so one restored before its site connects names its own file. For a
local upload move, it defers source
cleanup while another queued task needs that path and reserves the source
during cleanup. A runtime local-path index shares the reservation keys and
tracks upload sources plus local destinations and download partial paths. It
is maintained under the queue mutex on insertion, removal, restore, conflict
renaming and centralized phase changes. Only transfer-phase tasks are indexed;
status and active ownership are checked when consulting it, so canceled tasks
still in flight remain protected and status retries need no reindexing. Cleanup
examines only users of its source path and memoizes dependency ancestry within
each query to avoid repeatedly walking shared chains. After normalizing the
source path, a query takes expected O(C + A) work for C indexed candidates and
A distinct ancestors. Direct and transitive dependents of the move and waiters
in its own batch are excluded to prevent deadlocks. It keeps
pending and failed task counts per batch so worker selection does not rescan a
batch for each waiting task. Reverse dependency and batch-waiter indexes are
maintained under the same mutex on insertion, removal and restore. Failure
propagation visits only indexed dependents, expands each affected batch once,
and marks a task skipped before visiting its dependents to
avoid duplicate work and cycles. Active and terminal tasks stop that branch of
propagation. Relationships stay indexed until removal, independently of task
status, so retries retain them. Removing a task that did not end counts as
canceling it, so a mirror's deletions never run without the copies they wait
for. Retrying a task walks the same indexes the
other way: each task skipped for it comes back once none of its other
prerequisites or batch tasks still fails, and a skipped task counts as a
failure, not as completed work. Once a batch loses failed work that was removed,
only retrying them directly brings back the tasks that wait for it. The folders
that a retried file goes into come back with it if they were canceled or
skipped. The indexes are runtime-only and do not change the persisted format.

A worker that cannot open a connection returns its task to the queue without
spending its attempts. If other workers are connected, the server is taken to
accept fewer connections, and that worker stays idle until the session
changes; if every worker inside the parallel limit was refused, the first one
that was not works in their place. If none is connected, three failures in a
row stop dispatching: pending tasks of the session, and those added meanwhile,
wait for a connection until they are resumed or retried or the session
connects again, and the main window reports it. Disconnecting also leaves the
session's queued and running work waiting; a new connection factory for the
current session, which reconnecting to the same site sets without changing the
session key, queues that work again. A transfer that had written part of its
file continues it then, as after a failed reconnection or when the user retries
it, unless that data failed its integrity check. Switching sessions leaves
paused tasks paused, and a restored queue starts paused. Pausing the queue
pauses every task, also those added later, so resuming one starts no other.
The connection factory gets a stop token of the manager's that
clearing or replacing the session, or shutting down, requests, so a worker
still connecting gives up instead of making them wait. The supporting classes
have narrower jobs:

- `TransferQueue` stores tasks and selects work fairly.
- `TransferExecutor` runs a selected transfer.
- `BandwidthLimiter` applies speed limits.
- `TransferQueuePersistence` saves unfinished tasks safely. A queue too large
  to save removes the previous file, so a stale queue is never restored, and
  `TransferQueueWriter` reports a failed save once until a save succeeds. The
  manager tries a failed save again five seconds later, even when the queue
  has not changed since, with one retry waiting at a time and twice as long
  after each failure in a row, up to five minutes. Each save rewrites the
  whole queue, so a queue that keeps changing is saved at least every two
  seconds, or every millisecond per saved task in a larger queue, up to 30
  seconds; a queue that stops changing is saved 250 ms later.

The transfer queue dialog keeps a separate table model indexed by task ID.
Contiguous removals use Qt row-removal notifications. Discontinuous removals
use a single layout change, compact the task vector once in survivor order,
and rebuild the ID index and summary counts before notifying completion.
Persistent indexes are captured after the initial layout notification and
remapped by task ID, invalidating removed tasks while preserving surviving
selection and current-task identity through the filter proxy. For R requested
task IDs, N tasks and P persistent indexes, model work is expected
O(R log R + N + P), with O(R + P) temporary storage; Qt proxy/view work is
additional. No model reset is needed for either removal path. After each row
change, the columns that fit their content measure only the rows on screen,
and none while the dialog is hidden: closing it only hides it, and the queue
keeps updating it. The summary, refreshed with each batch of changes, reads
the selection again only after it changes or loses rows, and takes the
selected tasks' state from the table model, never from the queue under its
lock.

`TransferStrip`, under the panels of the main window, shows a few of the tasks
that the connection in use has pending. It keeps only their IDs, and asks the
queue for the data of the ones it shows. A row belongs to one task until a
moment after it ends, so what is under the pointer never becomes another file.
Once no row is left it tells why the last batch failed, what of it someone has
to check, or why nothing reached the queue, and until someone dismisses that the
status bar leaves it out. What a task is called, and its icon, come from
`TransferPresentation`, for the strip and the dialog alike.

`MainWindow::followTransferActivity()` tells when the queue is at work: from the
first task that runs, while any runs or waits to be tried again
(`TransferUiController`) or a folder is still being scanned, and until nothing
has for two seconds. Queued tasks do not count, since they may wait for a paused
one, and neither does a scan that enough of them may be holding. Meanwhile
`keepComputerAwake()` asks the system not to sleep, if Settings wants it:
through a power assertion on macOS, the execution state on Windows, and the
desktop portal on Linux. Once the work is over the window can call attention, if
Settings wants that too.

`SafeLocalFile` in the core owns local download publication and descriptor-based
path operations for transfer tasks. The queue uses it to create or remove local
entries without following symbolic links in user-writable parent directories.
On POSIX, partial-file writers open with `O_NONBLOCK` so a FIFO cannot wait
for a reader before type validation. They check the opened descriptor's type,
ownership, and link count, then restore blocking mode before modifying the
file or creating its stdio stream; append and close-on-exec flags are retained.
Upload moves also use it to capture local file identity before transfer and
inspect the source during cleanup. On POSIX, existing local sources are
preserved: POSIX provides no atomic identity-conditional unlink. The completed upload
retains its `DeleteSource` phase with a warning for manual removal; retrying
after removal finishes cleanup without uploading again. The identity is
process-local; a restored cleanup without it requires manual review.
A download's cleanup left for a later run first checks that the remote source
still has the size and time of its copy.
On Windows, `SafeLocalFile_win.cpp` opens each path component relative to its
parent's handle with `NtCreateFile`, so a junction, symbolic link or mount
point below a user-writable folder is refused as a POSIX symbolic link is;
only system folders that the user cannot write may be links. It renames
through the parent handle, deletes with POSIX semantics, and refuses names that
Windows cannot store. Its move cleanup removes an unchanged source: it holds
the file open, sharing only reads, while it compares the identity and deletes
it, so no other program can change the file in between. `localNameProblem`,
which the UI applies to each name that becomes local, such as one from a
server, also refuses names with the form of Windows short names, such as
`REPORT~1.TXT`, which would open another entry; whole paths, which may reach a
folder by its short name, are not checked for them. The UI takes
junctions, like symbolic links, as links through `isLocalLink()`, and shortcut
files as plain files: Qt's `QFileInfo` describes the entry a shortcut leads
to, so copies, upload discovery and synchronization ask `isLocalFolder()`,
`isLocalFile()` and the other helpers of `LocalLinks.hpp`, and the file panels
do not resolve shortcuts.
`SyncCoordinator` resolves the selected local root before scanning and queuing
paths, so a root reached through a system link keeps one physical location.

There is one allowed nested lock order inside the manager:

```text
connFactoryMutex_ -> mtx_
```

Release manager locks before calling a remote client, invoking a callback, or
emitting a Qt signal.

The automatic cleanup of finished tasks belongs to `TransferManager`, which
applies the rule from `TransferAutoClear` every minute; the transfer queue
window only edits that rule, so the cleanup also runs while it stays closed.
Until it is changed there, the rule is the default chosen in Settings.

Dragging remote items out of the window first downloads them into a batch
folder under the staging root; names the local system refuses, symbolic links,
folders past the depth limit and unreadable ones are left out, and the status
bar says so, as after the Download button. `StagingStore` names the batches, checks one
before it is deleted, and deletes them. Only a drop of that drag on the local
panel deletes its batch, once its copy finishes without errors and only if
`stagingBatchPathForCleanup()` confirms it is a batch folder in the staging
root. Any other target, such as another application, may read the files long
after the drop, so its batch stays; the startup cleanup removes batches older
than the retention setting. Unless the user chooses one, the staging root is
`OpenSCP-Dragged` in the system's Downloads folder, which Linux can name in the
user's language; there the startup cleanup also goes through
`~/Downloads/OpenSCP-Dragged`, which releases before 1.3.0 used instead. A
root the user chose is never removed, and in it only batches with the random
suffix are deleted, since the user's own folders can be named by date like the
batches of releases before that suffix. Both deletions, and the removal of a
default staging root left empty, run outside the UI thread. Disconnecting gives
up a drag that is still downloading its batch. The panels take only drags that
carry local files; text, web links and files that exist only inside another
application, such as e-mail attachments, are refused.

A panel command acts only on what its panel shows. `QFileSystemModel` holds
every folder listed so far, and a view keeps selected what was selected in the
folders it left, so `selectedRows()` is the only way to read a selection: it
takes the rows of the folder in view, and none while a local panel has no
folder. Opening another local folder also clears the selection. That model also
sorts itself after each new file, and a view then selects entries that nobody
chose, so `keepSelectionWhenSorted()` selects the chosen ones again.

That model can drop the folder of a panel: when a list of the folder above it,
read before it existed, arrives late, or when a hidden folder changes. The view
would then show the whole disk, so `reopenLostLocalFolders()` opens the folder
again, or the closest one above it that is still there. It can also refuse to
open a folder that it remembers as missing, such as one behind a link to a disk
connected later. The path of a panel always names the folder in its list, so in
that case both go to the closest one above that opens. After a session, the
right panel opens the local folder it had before.

Copies, moves and deletions between local folders run on a pool of two
threads that `MainWindow` owns, apart from the global pool the connection and
the disconnect cleanup use. They stop at the next entry when canceled,
removing what they staged; closing the window while one runs asks first. One
that takes more than a second shows its progress, whose Cancel stops it the
same way; a file being copied finishes first. Copies keep the
date of their source, on macOS the tags of Finder and its other attributes, and,
except on Windows, the permissions of its folders, which each gets as soon as it
is created.
Closing stops nothing before the window is sure to close: connected, it
disconnects first, where the user may still choose to stay connected, and asks
about the local copies once the disconnect ends. A
drop on a local panel asks before replacing an entry, as F5 and F6 do, once
the drop is over, since a dialog during it would hold the application the
files come from. Replacing a folder replaces it whole, so it has its own
question, also after an "Overwrite all" for files. Each `LocalFsPair` carries
the answer, so an entry that shows up at the destination later is kept, and that
copy fails. One answer never covers two copies: the second of two sources with
one target, as "Makefile" and "makefile" have on a volume that ignores case,
fails instead of replacing the first. A copy also fails when it cannot read
something, such as a folder without permission or a name that Qt cannot write. A
move to another disk deletes the source only if nothing was added or changed
there since the copy read it; otherwise all of it stays. While a copy is made, a
folder has a hidden name in its destination and a file a visible one: a Samba
share would keep a file hidden afterwards.

Every local deletion goes through `removeLocalEntry()`, the last barrier if a
command is ever handed the wrong path. It refuses a path that is not absolute, a
whole disk, and the home folder or one that holds it, and a folder that cannot
be removed itself keeps all it holds. It never follows a link or enters another
disk. Except on Windows, it works from the folders it keeps open, so a link put
in the place of one meanwhile leads nowhere. Copies and moves refuse to replace
what it refuses to delete, and moves to take it elsewhere. On the server,
`RemoteOperationController` refuses to delete `/`, or to change the permissions
of everything in it.

Delete in a local panel moves to the Trash with `trashLocalEntry()`, unless the
setting `UI/localDeleteMode` is `permanent`. It has the same refusals, and one
for a folder with a disk mounted inside, which the system would take along and
emptying the Trash could empty. It never deletes: `MainWindow` hands what the
Trash did not take to `removeLocalEntry()`, after asking again. In a Flatpak or
Snap it asks the desktop portal, since Qt would use a Trash inside the sandbox.
From a Snap the portal only takes files that it can write. The test programs
replace `moveToSystemTrash`, so none of them can reach the real Trash.

Synchronization has three steps:

1. `SyncCoordinator` collects bounded local and remote snapshots.
2. `SyncComparisonEngine` creates a data-only plan.
3. The accepted actions enter `TransferManager` as one ordered batch, in one
   `enqueueTasks` call, for the session that was compared: when the
   connection closed while the dialog was open, nothing is queued.

When the scans pass 100,000 items or 100 GiB of known data, the coordinator
pauses both, the remote traversal through `RemoteOperationController::setPaused`
and the local scan on a condition variable, and asks before going on.
Accepting resumes them with what they already found; declining cancels them.

`SyncDialog` cancels superseded comparisons when options or snapshots change.
The engine checks cancellation while building and classifying the preview; the
dialog applies only the newest completed result.

The coordinator records paths that either scan could not verify. The comparison
keeps destination-only entries under unscanned source paths, and plan creation
checks that coverage again before accepting mirror deletions. Both scans mark
FIFOs, sockets and devices as entries that are never copied or deleted, and the
local scan leaves out the names that uploads refuse, as the remote scan does.
On Windows the local scan takes each entry's type, size and modification time
from the directory listing rather than with one more file system call per
entry; an error while listing a folder still leaves it unscanned.
An entry present on one side only whose name matches the other side except for
letter case or Unicode normalization is a conflict, because many destinations
treat both names as one entry. So are source entries missing from the
destination whose names match each other that way, which would be copied to
one entry. What the source has where the destination has a link, or below it,
is a conflict too: the scan leaves links out, and a copy would land in what the
link leads to.

A server that lists a link as a folder makes the files behind it look like
extras. Each deletion of a mirror names in `TransferTask::src` the outermost
folder that goes with it, and the queue first tries `removeLink()` on the
folders from that one down to the entry, once for those that it shares with the
deletion before. The link goes, and what it leads to stays.

## Application updates

`UpdateController` owns bounded, asynchronous HTTPS checks against the latest
stable GitHub release. Checks are manual or explicitly enabled by the user;
automatic checks run at most once a day, and one that fails is tried again an
hour later. Update preferences and skipped versions use the centralized
`AppSettings` keys. No credentials or saved-site data enter update requests.
Drafts, prereleases and downgrades are excluded.

`UpdateMetadata` verifies AppImage manifests with an embedded Ed25519 public key
before accepting a version, architecture, size, hash and minimum glibc baseline.
`AppImageInstaller` copies and hashes the download through descriptors, locks the
installation, preserves the previous inode, syncs staged data and atomically
publishes the replacement. The worker belongs to `UpdateController`; destruction
joins it before releasing its temporary download. No elevated helper is used.

The same signed manifest lists the Windows setup with its minimum Windows
build. `UpdateMetadata` treats an installation as the setup's only when the
setup's uninstall key, in the user's or the machine's hive, names the
executable's folder; copies and MSI installations stay manual.
`WindowsSetupInstaller` checks the downloaded setup's size and SHA-256 through
a handle that refuses writers, renames and deletion, and starts it before
closing that handle: directly for a per-user installation, elevated through
UAC for one for all users. The silent setup waits for OpenSCP's process to end,
which `MainWindowUpdates` then closes, and starts OpenSCP again when it is
done, for a per-user installation only: from a setup started elevated, Inno
Setup cannot start it as the original user. The next start deletes the
downloaded setup.

`MacUpdater` is the optional Objective-C++ bridge to Sparkle. Sparkle owns signed
feeds, archive verification, replacement and relaunch. `MainWindowUpdates`
owns prompts and the idle-work gate, persists state before installation, blocks
new file operations during the installation flow and waits for connection
cleanup before a native relaunch. AppImage users restart explicitly. Flatpak
and Snap installations delegate replacement to their package manager; other
builds open the release page. Missing signing configuration permits manual
downloads only. See [UPDATES.md](UPDATES.md) for user-facing update instructions.

## Icons

The icons in `assets/icons/` are OpenSCP's own SVG drawings, listed in the
top-level `CMakeLists.txt`. `PaletteIcon` draws each one at the size and pixel
ratio it is asked for, and in gray while it is disabled, and keeps the result
for the next time. From 24 pixels up it uses the drawing whose name ends in
`-32`, if there is one, and can put a count over it, as in the Transfers button.

They are smooth drawings made for 16 points, or for 32 in the `-32` files. Most
level and upright edges lie on half units, so that each outline falls on one
pixel of an ordinary screen. An outline is a darker tone of what it encloses,
and the light comes from above, so that both sides of an arrow look the same.
Their colors mean the same everywhere: blue is this computer and downloads,
green the server and uploads, gold folders, keys, favorites and warnings, and
red deletions and errors. What an icon paints with `currentColor` takes the text
color instead.

`FileIcons` chooses the icon of a file by its extension, the same in both
panels. `RemoteModel` is application logic, so the main window hands it the
function that chooses them. Qt's model of the local files asks for icons from
threads of its own, so the table behind them never changes once it is built.

## Style of the controls

`main.cpp` sets `AppStyle`, a proxy over the system's own style: buttons,
fields and menus stay those of the system, in its colors, light or dark. On
every system `AppStyle` draws flat tool buttons, thin lines between areas and
rows with room; dialogs use it instead of style sheets. It also leaves the room
before the buttons that close a dialog. A list asks for the look of a dialog's
sections with `kSectionListProperty`, and for that of a file panel with
`kPanelListProperty`.

On macOS, `MacAppStyle` adds what Qt draws square, out of line or not at all
there. macOS gives its taller controls only to programs built with the SDK of
macOS 26 or later, so their measures depend on that SDK too. Its tests need the
`cocoa` platform, as the `offscreen` one does not draw those controls.

Most Linux desktops have no style of their own for Qt, which gives them Fusion.
`FusionAppStyle` goes over it: it makes clear what Fusion leaves hard to see,
above all in the dark theme, and puts the titles of a list over the words of
its columns. `createAppStyle` chooses by the name of the system's style, so
Windows and KDE keep `AppStyle` alone.

`Appearance` holds the colors and fonts that widgets share with the style.

## Application icon

`AppIcon` owns the icon styles, the platform default and the embedded artwork.
`SettingsDialog` saves the chosen style under its `AppSettings` key, and
`MainWindow` applies it to the running application in `applyPreferences`; the
About dialog shows the application's current icon. The installed icons are
generated by `scripts/icons` from the same drawing and keep the platform
default, since a running application cannot change them. See
[BUILDING.md](BUILDING.md#application-icon).

## Saved data

Each kind of persisted data has one owner:

| Owner | Data |
| --- | --- |
| `AppSettings` | Application identity, settings keys, and defaults that several readers share. |
| `SavedSitesPersistence` | Current saved-site format and validation. |
| `SiteCredentialRepository` | Stable credential keys and secure storage. |
| `SecretStore` | Keychain, Secret Service/libsecret, and platform encryption. In KDE it starts the wallet first. |
| `NavigationStore` | Local history and session-scoped remote history and favorites. |
| `TransferQueuePersistence` | Versioned, atomic storage for unfinished transfers. |

On Windows, `main.cpp` makes INI the default settings format, so settings,
with the secrets that DPAPI encrypts for the user, are files under
`%APPDATA%\OpenSCP` rather than registry keys. The transfer queue lives in
`%LOCALAPPDATA%`, which roaming profiles do not copy to other computers.
`AppSettings` reads only the user's own file, without QSettings' fallback
to organization-wide and machine-wide files: the machine-wide INI file
would be under `C:\ProgramData`, which any user may write. On Linux and
macOS it keeps each settings file private to its owner. An INI file, the
format Linux uses, is created private before its first write; the property
lists of macOS are written by the system.

Use these classes instead of reading or writing their settings directly.
`SettingsDialog` writes only the values the user changed, so every other
setting keeps following its default. Saving an edited site removes the
credentials whose fields are empty, except those that could not be read when
the editor opened. Deleting a site removes everything kept only for it: its
credentials, its history and favorites, and the TLS pin of a server that no
other site uses.
Changes to persisted formats require explicit decisions about schema and
versioning, and corrupt or unsupported data must not be silently overwritten.

Only one OpenSCP process uses a data folder at a time, so two processes never
restore, run or save the same transfer queue. At startup, `SingleInstance`
locks `instance.lock` in the application's local data folder, where the queue
lives, and listens on a local socket that only the user can open; a later
launch asks that process to bring its window forward and quits. A process that
is closing stops listening, so a launch at that moment waits for the folder
instead. A lock whose process has ended is taken over, and a folder that cannot
hold a lock leaves OpenSCP unguarded.

Saved sites record their format version under `Sites/formatVersion`. A
versioned record that lacks fields takes their defaults, while incomplete
records in a store without the version come from releases before 1.0 and are
discarded. Records with a protocol this version does not know stay hidden, and
saving keeps them unchanged.

Saving rewrites the whole saved-site list, so the Site Manager applies each
change to the list as stored at that moment rather than to the copy it loaded.
The main window reads its own list again each time that it shows it, and after
saving a site, along with the Site Manager when that is open.

## Path navigation

Path navigation is split by responsibility:

- `PathNavigationModel` normalizes local and remote paths into testable segments
  and parent targets without depending on widgets, and joins those that lead to
  the home folder into one that goes by its name.
- `PathNavigationBar` preserves a conventional read-only path field while
  using the model segments for mouse and keyboard navigation, and emits
  navigation or open-dialog requests.
- `OpenPathDialog` collects a typed path and exposes recent paths and favorites;
  it does not read settings or navigate by itself.
- `FavoritesDialog` and `HistoryDialog` list the saved and recent places of
  `NavigationStore` and ask to open one; they do not navigate by themselves.
- `MainWindow` selects the local or remote presentation, performs navigation,
  and persists history and favorites through `NavigationStore`, which reports
  a save that fails once, until a save works again, so the window can say so.
  When Settings asks to start in the last folders, it saves the two local ones
  with the state of the window.

## Adding a change

`MainWindow` connects the application pieces and owns visible UI policy. The
controllers own the state and behavior behind it. Which panel actions are
enabled is decided only in `MainWindow::refreshActionStates()`, from the panel's
mode, the protocol's capabilities, and the selection.

`MainWindowLayout.cpp` builds the panels and says what they show: a `PanelHeader`
with the place, the toolbar with the path, the list, and a count of what it
holds. What is free on the disk is asked in a pool that nobody waits for, as a
network disk may never answer. The panel used last is the active one, also while
the focus is elsewhere; its header shows it, and what serves both panels, such
as searching, acts there. So does the bar for files, whose commands stand for
the action that each panel has. `refreshToolbars()` makes both bars follow the
panels, and tells what a button of the main one waits for. Opening the folder
that a local panel already shows lists it again, which is how its refresh works
and how an operation shows its result where the system gives no notice, as in
network folders.
The right panel holds one of three things, which only `updateRightPanel()`
chooses: the files of the server or of a local folder, the buttons of a
transfer-only connection, or the saved sites (`SavedSiteList`), which have no
files for the commands and so never make that panel the active one.

It builds the status bar too, where `reportAction()` keeps what was done last,
how it ended, and when, with the reason of a failure. Whoever carries out an
action describes its end with an `ActionReport`: `describe()` words the
operations on local and remote files, and `TransferUiController` adds up what
the transfers of a batch did, also when the batch goes on after a pause or in
the next connection. What is only true for a while goes through
`QStatusBar::showMessage()`, which covers the last action meanwhile.

Questions go through `UiAlerts::confirm()`: one button names the action, and the
other, which Enter and Esc choose, leaves things as they are. When a file
already exists in a transfer there are more answers, and both keys skip it. In
every alert the first line of the text is the message and the rest its details,
shown as plain text because servers word part of them.

Every size is written by `formatByteSize()`, in the units and with the decimal
sign of the user's language.

`ConnectionChoices` fills the lists that `ConnectionDialog` and `SettingsDialog`
share, so that both offer the same choices in the same words.

When deciding where new code belongs, start with the component that already
owns the data. Extract a new class when it has a clear lifetime, invariant, or
testable responsibility—not just to make another file shorter.

Build, test, and translation instructions are in
[CONTRIBUTING.md](../CONTRIBUTING.md).
