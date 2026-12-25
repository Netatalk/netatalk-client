# Developer Documentation for Netatalk Client

AFP (Apple Filing Protocol) originated on the Mac as Apple's network
filesystem protocol. Today it is a cross-platform protocol with multiple
independent client and server implementations, including Netatalk on the
server side and this Netatalk Client project on the client side. A client
has to establish a network connection to an AFP server, attach to a volume,
and keep that session state alive while file operations are in progress.

Netatalk Client is split into a stateful protocol library, a stateless
adapter layer, and two different front-ends. `libafpclient` is the core
library that knows how to speak DSI and AFP, but it expects a long-lived
process that can live with its event loop, threads, signals, and connection
state.

`libafpsl` is the stateless API in `afpsl.h`. It lets short-lived tools and
other applications issue one operation at a time without embedding
`libafpclient`'s event loop. Under the hood, `libafpsl` talks over a Unix
socket to `afpsld`, the stateless daemon implemented in `daemon/`. `afpsld`
owns the persistent AFP server and volume state, calls the `libafpclient`
midlevel API, and returns one response to each stateless request. This is
the layer used by `afpcmd`, and it can be built without FUSE.

The user-facing clients then choose how to present AFP files to callers:

- The FUSE client in `fuse/` mounts an AFP volume as a local filesystem.
  Applications operate on files under the mountpoint, and filesystem calls
  are translated into AFP operations. The AFP server decides how to store
  file metadata for this path; `afpcmd` metadata mode is not involved.
- `afpcmd` is an ftp-style file-transfer client built from `cmdline/` on top
  of `libafpsl` and `afpsld`. It copies data between the AFP server and a
  path on the ordinary local filesystem, not a FUSE mount. Its `-M` /
  `--metadata` option only selects the local on-disk representation for
  metadata preserved during these transfers.

Both front-ends ultimately use the same AFP protocol machinery, but they
answer different questions. FUSE asks "how do I make this remote volume look
like a local filesystem?" `afpcmd` asks "how do I copy this remote object to
or from a regular local path?"

Images for this page go in `docs/developer/images/`. Link each by a relative
path with the alt text that markdownlint requires, as in
`![Request ring](developer/images/request-ring.svg)`. If a build folder
already exists when `docs/developer/` first appears, run
`meson setup --reconfigure build`.

## Architectural Diagram

    ┌──────────────────────────────────────────────────────────────┐
    │                    Client Applications                       │
    ├─────────────────────────────┬────────────────────────────────┤
    │   afpcmd, GUI clients       │   afpc fs, mount_afpfs         │
    └───────┬─────────────────────┴─────────┬──────────────────────┘
            │                               │
            │ libafpsl.so (afpsl.h)         │ (direct spawn/mount)
            │ Stateless API                 │
            ↓                               ↓
        ┌──────────────────┐          ┌─────────────────────┐
        │   afpsld         │          │   afpfsd            │
        │   (Stateless)    │          │   (FUSE)            │
        ├──────────────────┤          ├─────────────────────┤
        │ • CONNECT        │          │ • MOUNT/UNMOUNT     │
        │ • File I/O       │          │ • FUSE operations   │
        │ • Dir ops        │          │ • xattr callbacks   │
        │ • Metadata copy  │          │ • Multi-mount mgmt  │
        │   modes: FI, RF, │          │                     │
        │   xattrs         │          │                     │
        │                  │          │ Requires libfuse    │
        └───────┬──────────┘          └───────┬─────────────┘
                │                             │
                │  Calls midlevel API         │  Calls midlevel API
                └─────────────┬───────────────┘
                              ↓
                ┌──────────────────────────────────┐
                │      libafpclient.so             │
                ├──────────────────────────────────┤
                │  • midlevel (afp.h, midlevel.h)  │
                │  • metadata ops                  │
                │  • lowlevel                      │
                │  • proto_* (AFP protocol)        │
                │  • Engine (DSI, event loop)      │
                └──────────────┬───────────────────┘
                               ↓
                       ┌───────────────┐
                       │  AFP Server   │
                       └───────────────┘

## libafpclient

This shared library (libafpclient.so) implements the DSI and AFP communication
engine used by the bundled daemons and tools. Stateful consumers use its opaque
transport interface from `<netatalk-client/transport.h>`; concrete headers
under `lib/` remain implementation details.

Applications that prefer daemon-managed connections should use the stateless
libafpsl interface from `<netatalk-client/afpsl.h>`.

A key point to know when building libafpclients is that libafpclient will
spawn threads and override signals.  Asynchronous events need to be
hooked into a loop provided by libafpclient.  You cannot write your own
select() loop!

The major subcomponents of libafpclient are all in the lib/ directory.

They are:

### Logging

`log_for_client()` is the private shared logging entry point. Callers pass it a complete message string; it trims
trailing newlines, escapes control characters, and forwards the sanitized text to the registered client logger.
If the message pointer is null, it is logged as `(null)`. A client that sets `log_enabled` in its
`struct libafpclient` is asked first, once, with the message's `priv` and level; a message it refuses is neither
formatted nor copied. A client that leaves it NULL gets the messages of every level.

Inside the netatalk-client build, `log_for_client()` is also available as a checked printf-style convenience macro.
Internal callers may use literal format strings:

    log_for_client(priv, AFPFSD, LOG_WARNING, "Could not open %s", path);

Do not pass runtime or remote-controlled text as the format string. If a message is already composed, log it through a
literal `%s` format:

    log_for_client(priv, AFPFSD, LOG_ERR, "%s", message);

The underlying function remains the plain-message API. Internal code that deliberately needs
to call that function directly can use the parenthesized form `(log_for_client)(priv, AFPFSD, level, message)` to bypass
the internal macro, but that should stay rare and explicit.

### Midlevel

This is an internal API that simplifies the AFP functions and does some simplification
of the protocol, such as calling multiple AFP functions to perform a basic
task. It is not an application-facing interface.

Typically, a midlevel function will:

- translate filenames for you
- handle metainformation (resource forks, special files)
- call the lowlevel function

### Lowlevel

This is an API that handles many AFP functions, while taking care of some
AFP details, such as behaviour differences between AFP versions and
situations where servers don't adhere to the exact protocol.

An example of this is when listing a directory; ll_readdir() will
figure out what AFP version is being used, and either call protocols
afp_enumerateext() for AFP 2.x or afp_enumerateext2 for 3.x (which can
handle larger file lists).

These are implemented in lib/midlevel.c.  The API is exposed in midlevel.h.

You should generally not use these functions.

### Protocol

This is the raw API that exposes individual AFP functions, such as afp_listextattr().

Most calls are primitives: one call sends one AFP command and returns its reply. A sequence whose later commands
need nothing from the earlier replies, or block no other command, is a pipelined operation: a type of its own in
`proto_pipeline.c`, built on the primitives' request builders.

A pipelined operation's ask sends its request and returns. Its caller keeps the request's record, a
`struct afp_call`, and waits for the reply (`afp_call_wait()`) or gives it up (`afp_call_give_up()`); it gives
up every call it holds before the record's storage goes. The callers decide how far ahead to ask, when to stop
and what an answer means: the directory cache's walk sends lookups of up to eight names in their directories
together, and the low level, outside the volume's root and from AFP 3.1 on, asks a listing's first page with the
directory's count, then the later pages ahead.

Netatalk's afpd runs a session's requests one at a time, in the order sent (`afp_server_runs_requests_in_order()`).
To such a server, a pipelined operation may send a command that needs an earlier command's effect, but not its
reply, before that reply. Every other server gets each request after the reply before it.

In the low level, `afp_createfile_open_ask()` sends a create with the open of the file it makes, and
`afp_calls_wait()` waits for both. In the mid level, `afp_setfiledirparms_read()` sends a created file's mode with
the read that shows it. For a server copy, `afp_close_delete_copy()` sends the destination's close with its delete
and the copy, and `afp_setfiledirparms_open()` the copy's mode with its reopen. The other three each send their
requests in order and wait for all of them.

The primitives are implemented in the lib/proto_*.c files, and both kinds are declared in
lib/afp_internal.h. Besides the protocol layer, only the session layer (lib/afp.c and its accessors in
lib/afp_internal.h), the event loop, the status text's request lines and the public transport's raw command call
the DSI layer below it. The reads ahead, the writes behind, the rings and the deferred sender call only its
completion port. The fork list and the mid level use two of its helpers, `afpc_dsi_fork()` and
`afpc_dsi_unanswered()`.

You should almost never use this set of functions.

### DSI

lib/dsi.c frames the requests of a session's connection and hands the server's replies to their parsers. Its
call interface, lib/dsi_call.h, carries every request that gets a reply: `afpc_dsi_call_send()` puts a request
on the wire, and `afpc_dsi_call_wait()`, `afpc_dsi_call_done()` and `afpc_dsi_call_give_up()` wait for its
reply, test for it and give it up. The primitives' waited sends in lib/dsi.h, `afpc_dsi_send()` and its two
siblings, are one such send and its wait, with the record on the caller's stack; `afpc_dsi_send_no_reply()`
sends with none.

Each connection has one ring of request slots, `DSI_RING_MAX` (128) of them, made with the server. Every request
that gets a reply takes a slot, a logout sent without a wait among them; a tickle takes none. The ring holds as
many requests as the server's replay cache has places, as its DSIOpenSession reply names them, 128 at most, so
the client never has more requests out than a replay could cover; where the server names none, the ring holds
128. A send that finds every place taken waits for one, every thread's sends alike, with no timer: only a
reply, the place of a send refused before it left, or the connection's end frees a place. A reply ends its
request's wait at once, in whatever order replies come; its slot frees once the server is done with every
request sent before it too, never when its caller collects the reply. Turns, request IDs and the frames on
the wire follow one order.

A send returns 0 once its frame left whole. A frame that did not leave whole, or was refused before it left,
returns `AFP_NEVER_LEFT`, or -EINVAL for a server removed or never set up and for a frame too long for the DSI
length field. `afpc_dsi_unanswered()` counts `AFP_NEVER_LEFT` as no answer, as it counts every result but 0 and
the AFP results from -5000 down, and `close_fork()` keeps a close that never left. A request sent and not
answered ends with -EIO when its connection ends, or ETIMEDOUT at the connection's deadline.

A frame of up to 1 MiB and its head leaves in one send, or two where ending its hold sends nothing; a longer frame
takes a send for each MiB past the head, so the oldest request's frame of a larger quantum restarts the reply clock
at least every MiB; and any frame takes more where the socket takes it in parts. One of more than 64 KiB holds back
the partial segment each of its sends leaves at its end, until the hold ends. Linux, illumos and Solaris set
`TCP_CORK`, and FreeBSD and OpenBSD `TCP_NOPUSH`, each cleared after the frame's last send, as the clear sends what
it held; macOS sets `TCP_NOPUSH`, and NetBSD and DragonFly clear `TCP_NODELAY` for Nagle's rule, each undone before
the frame's last piece, its 1 to 65,536 bytes past the last 64 KiB boundary short of its end, counted from its
start, which then leave in a send of their own and send it all. Under `TCP_NOPUSH` a blocking send waits for room
of the send low-water mark, so a connection whose send buffer, read at its connect, lacks that room beside a held
tail holds no frame.

A connection has one deadline, which the event loop derives at each walk and never stores: the time of its
reply clock's last restart, plus a length. Once the session end has shut the connection's write side after its
logout, the length is `DSI_REPLY_WAIT` (120 seconds), whatever the ring holds. Otherwise a ring with no request
out has no deadline, and the length is the oldest request's own wait: `DSI_REPLY_WAIT`, or none for FPCopyFile,
FPSyncFork, FPFlushFork and FPMoveAndRename, whose work on the server's disks takes as long as it takes; once
the server's session end or suspend has begun, `DSI_REPLY_WAIT` whatever the oldest request is. The clock
restarts at a request written into a ring with none out, at each return of a send that took bytes of the oldest
request's frame, at the end of every receive pass that took bytes of a reply, when a session end or a suspend
begins, at the logout's half-close, and when a connecting connection gives a request up. The server's own frames,
its tickles and attentions, restart nothing, and neither does a frame written behind the oldest. A thread that
waits for a reply waits with no timer.

At its deadline, a connection that is connecting gives its oldest request up with ETIMEDOUT, while that
request's caller still waits for it, and restarts the clock. Every other expiry ends the connection, and every
request out on it fails with ETIMEDOUT. The loop tickles a connected connection that is not half-closed once
its last frame is `DSI_TICKLE_WAIT` (30 seconds) old. The public transport's raw command takes its caller's
timeout as its wait, up to 65,535 seconds: 0 is `DSI_REPLY_WAIT`, and a negative timeout no limit.

### Read ahead and write behind

A FUSE mount on AFP 3 or later reads ahead of a program that reads a file in order, and writes behind one that
writes. Each server keeps two rings in lib/rings.c, fixed arrays reused by number: up to `AFP_RING_ENTRIES` (128)
read-ahead windows and as many write-behind entries. Every request of a reader, a writer and the deferred sender
takes a slot of the connection's one request ring: one ordered stream to the server.

![Many readers and writers, two rings of windows and write-behind entries per server, and the connection's request
ring, feeding one stream to afpd](developer/images/three-rings.png)

A window is a fork's run of reads asked ahead: `readahead` places, 32 by default, each asking one quantum. A
reader opens one at a read of 64 KiB or more, after 64 KiB read in a row, or at a read at the start of a file of
`prefetch` quanta or fewer. The deferred sender then asks ahead; the event loop receives each reply straight into
its place's quantum, taken from the server's spare list, and the reader gives the quantum back once it has read
it. A window closes at a read elsewhere, at a write's answer that meets its asked bytes, at a change of the file
that an open, a stat or a listing records, at a reconnect, at the file's end, and at the close.

A write-behind entry holds up to `writebehind` writes on their way, 32 by default, and a held run of one quantum. A
`write(2)` returns once its bytes are sent or held; a failure answered afterwards fails the fork's later
`write(2)`, `fsync(2)` and `close(2)`. FUSE's FLUSH, at each `close(2)`, lands what the fork holds. A `readahead`
or `writebehind` of 0 turns that one off.

The work no program waits for, a window's asks and an entry's held run, goes through the server's completion port
in lib/dsi.c: a first-in, first-out queue of posts, one in each window, each entry and the server, that needs no
allocation. One deferred sender per mount, lib/sender.c, takes the posts in order and does that work, with no
timer. The figure below follows one window's reads and one entry's writes over time, down to each request's
round trip.

![The lives of the server, its connection, the deferred sender, an open fork, its windows and its write-behind
entry on one time axis, with a window's places and an entry's writes magnified](developer/images/data-lifecycle.png)

The policies sit in the low level, in the data lane: lib/ahead.c, lib/behind.c and lib/sender.c. The rings, the
spare quanta and lib/turn.h's send turn, which keeps a fork's sends in order, sit in the shared lane.

![Where each part sits in libafpclient's layers and lanes, and the calls between
them](developer/images/data-and-layers-2.png)

Other topics

- startup
- metainformation
- scheduling

### Pages kept across opens

A read-only data fork's open, not stale and settled, answers the kernel with `keep_cache` where its reply's date
and length equal the stamp a release recorded for the inode (`fuse/fuse_kept.c`); any other open of the inode
forgets the record. An open settles where the server's clock had passed its date's second before the open was
asked. A read-only fork's release records its open's stamp where its open was not stale and settled, no fork
was counted in the inode's slot at the open, and no writer's open or release, stale open or set moved the slot's
generation since. A set of the access time alone, which FreeBSD sends at a read's close, moves nothing.
The server's time is FPGetSrvrParms' at the login plus the monotonic time since, less 1 s per 1,000 s; a resume
clears it, so nothing settles after it. A mount sets `VOLUME_EXTRA_FLAGS_KEEPCACHE` unless `keepcache=0`, and
without it no open keeps.

### Writes past the page cache

`set_handle_flags()` answers a write-only open or create with `direct_io`, so the kernel hands the caller's pages
to afpfsd and copies none into its cache. On Linux an append is left out, as the kernel sends an asynchronous
one's pieces together and they would land in any order; so are `O_SYNC` and `O_DSYNC`, which the kernel does not
flush there. FreeBSD tells the client the access mode alone, and sends one piece at a time.
`direct_writes_hold()` reads the running kernel's release, as the FUSE protocol's version does not tell: Linux
drops the cached range after such a write(2) from 6.19, and FreeBSD before 14.5 and 15.1 can crash in one. An
io_uring or aio write is dropped before its replies, so a reader beside one can see the old bytes until the
kernel asks for the file's attributes again. FreeBSD sends each create as read-write, so only its opens of
existing files write so. A write of 1 MiB whose buffer does not start on a page reaches afpfsd as two requests.

## AFP Protocol Compliance

### AFP 3.3 (OS X 10.6)

#### Replay Cache Support

AFP 3.3 **mandates** support for the AFP Replay Cache mechanism, which ensures reliable operation across
network interruptions and reconnections.

1. **Persistent Request IDs**: Request IDs are no longer reset to 0 on reconnection when the server
   supports replay cache. They wrap around from 65535 to 1 (avoiding 0).

2. **Server Capability Detection**: During `DSIOpenSession`, the client now parses the
   `kServerReplayCacheSize` option from the server's reply to detect replay cache support.

3. **Dynamic Behavior**:
   - If server advertises replay cache support → persistent request IDs enabled
   - If server doesn't support replay cache → legacy behavior (reset to 0 on reconnect)

4. **Requests Within the Cache**: A connection to a server that names a replay cache never has more requests
   out than the cache has places, as the DSI section above describes. A request given up keeps its place until
   its reply comes. The status text counts the sends that waited, as `waited for a place`.

----

## Two-Daemon Architecture

The project uses two separate daemon binaries with distinct purposes:

### afpsld - AFP Stateless Daemon

**Location**: `daemon/`

**Purpose**: Handles remote AFP file operations via the stateless API

**Dependencies**: libafpclient.so only (NO FUSE required)

**Socket**: `/tmp/afp_sl-<uid>`

**Operations**:

- Connection management (CONNECT, ATTACH, DETACH)
- File operations (OPEN, READ, WRITE, CLOSE, STAT)
- Directory operations (READDIR, MKDIR, RMDIR)
- File manipulation (CREAT, UNLINK, RENAME, CHMOD, TRUNCATE)
- Volume information (STATFS)

**Architecture**:

- Listens on a user-specific Unix domain socket
- Spawns a thread for each incoming request
- Maintains global state for all connected servers and attached volumes
- Threads are detached and clean up automatically after responding

### afpfsd - AFP FUSE Daemon

**Location**: `fuse/`

**Purpose**: Mounts AFP volumes as local filesystems using FUSE

**Dependencies**: libafpclient.so + libfuse

**Socket**: `/tmp/afp_server-<uid>-<mountpoint-hash>`

**Operations**:

- FUSE mount management (MOUNT, UNMOUNT, STATUS)
- Local FUSE filesystem operations
- Manager daemon coordinates multiple mounts

This daemon uses a multi-daemon model where a manager process spawns individual mount-specific daemon processes
for fault isolation (see Multi-Mount Architecture section).

## Multi-Mount Architecture for FUSE

**Design Choice**: The Netatalk Client FUSE client uses a manager daemon architecture
where each mount gets its own isolated daemon process,
providing fault isolation and simpler state management for multiple mounts.

Compared to a single shared daemon with per-mount multi threading or multiplexing, this design offers:

**Benefits**:

- **Fault Isolation**: One mount crashing doesn't affect others
- **Resource Isolation**: Independent memory spaces and CPU usage
- **Security Compartmentalization**: Credential isolation per mount

**Trade-offs**:

- ~2-3 MB memory overhead per additional mount
- Slightly slower multi-mount startup (each daemon forks independently)
- More socket files in /tmp

### Multi-Daemon Model Overview

    ┌─────────────────────────────────────────────────────────────┐
    │ mount_afpfs afp://server/vol1 /mnt/vol1                     │
    │ mount_afpfs afp://server/vol2 /mnt/vol2                     │
    │ mount_afpfs afp://server/vol3 /mnt/vol3                     │
    └─────────────────────────────────────────────────────────────┘
                ↓ Each mount asks the manager for its daemon
    ┌─────────────────────────────────────────────────────────────┐
    │ afpfsd --manager (PID: 1000) [socket: afpfsd-501]           │
    │   ├── Tracks child PIDs: [2001, 2002, 2003]                 │
    │   ├── Spawns mount-specific daemons on demand               │
    │   └── Handles coordinated shutdown (exit command)           │
    └─────────────────────────────────────────────────────────────┘
            ↓ Spawns independent mount daemons
    ┌──────────────────────────────┬──────────────────────────────┬──────────────────────────────┐
    │ afpfsd --socket-id ... (2001)│ afpfsd --socket-id ... (2002)│ afpfsd --socket-id ... (2003)│
    │ [socket: afpfsd-501-bdb4...] │ [socket: afpfsd-501-8f3e...] │ [socket: afpfsd-501-c7d2...] │
    │   /mnt/vol1 FUSE mount       │   /mnt/vol2 FUSE mount       │   /mnt/vol3 FUSE mount       │
    └──────────────────────────────┴──────────────────────────────┴──────────────────────────────┘

### Mount Flow

1. `mount_afpfs afp://server/vol1 /mnt/vol1`
2. Client computes mount socket ID via hash of `/mnt/vol1` → `afpfsd-501-bdb4a5c2`
3. Client tries to connect to mount socket → doesn't exist
4. Client connects to manager socket `afpfsd-501`
5. If manager doesn't exist, client spawns it: `afpfsd --manager`
6. Client sends `AFP_SERVER_COMMAND_SPAWN_MOUNT` with socket ID and mountpoint
7. Manager forks child process: `afpfsd --socket-id afpfsd-501-bdb4a5c2`
8. Mount daemon listens on its unique socket and performs FUSE mount
9. Client receives success, sends actual mount request to mount daemon socket

### Coordinated Shutdown

    afpc fs exit

1. Client connects to manager socket `afpfsd-501` (NULL mountpoint)
2. Sends `AFP_SERVER_COMMAND_EXIT`
3. Manager daemon:
   - Stops listening, and keeps the client's socket for its answer
   - Sends the exit command once to every daemon of its user: each daemon it started from its record, every
     other daemon socket from a scan of its user's sockets. It reads no answer: a mount daemon that reads the
     command lands what its open files hold (`afp_server_exit_drain()`), ends its sessions, unmounts and
     exits, with status 1 where the server did not acknowledge every written byte
   - Gives a daemon it started that cannot be told yet, its socket not made, gone or refusing, until two
     seconds into the exit to send its ready byte or to end. At the byte it connects again; one still refused
     at the two seconds gets one more connect, and one refused then is logged as giving no answer and sent
     SIGKILL
   - Passes over an unrecorded socket that refuses, mostly a stale name a dead daemon left, but for Linux's
     full listen queue (EAGAIN), which gets one more connect at the two seconds and is logged if refused again
   - Waits, with no timer, for the end of every daemon it started: each SIGCHLD wakes it through a self-pipe,
     and the reap releases a mount that a daemon left. A daemon it did not start, a foreground mount's, is
     told and not waited for
   - At SIGINT or SIGTERM during the exit, sends SIGKILL to the daemons it started that still run
   - Answers from the exit statuses of the daemons it started, reaped since the exit began: OK where each exited
     0 and left no mount, else an error naming by mount point each daemon that ended otherwise and how, each
     dead mount the reap could not release and each daemon a termination killed, as stopped; past the answer's
     16 KiB, a count of those it does not name
   - Exits manager daemon

Result: `afpc fs exit` returns once every daemon the manager started has ended, or at a termination, and names each
one that did not end cleanly. A daemon killed at the two seconds does not log its session out; a foreground mount's
daemon ends on its own, and shows lost bytes in its log and its exit status.

**Key Functions**:

- `get_daemon_filename(char *name, size_t size, const char *mountpoint)` in `fuse/client.c`
  - mountpoint != NULL: hashes path → unique socket per mount (e.g., `afpfsd-501-bdb4a5c2`)
  - mountpoint == NULL: returns manager socket (e.g., `afpfsd-501`)
  - Used on all platforms (no `#ifdef` branching)

- `start_manager_daemon()` in `fuse/client.c`
  - Forks and execs: `afpfsd --manager`
  - Only runs if manager socket doesn't exist

- `start_afpfsd(const char *mountpoint)` in `fuse/client.c`
  - Connects to manager socket (starts manager if needed)
  - Sends `AFP_SERVER_COMMAND_SPAWN_MOUNT` request
  - Manager spawns mount daemon with unique socket ID

- `run_manager_daemon()` in `fuse/manager.c`
  - Listens on shared socket (e.g., `afpfsd-501`)
  - Handles `SPAWN_MOUNT`, `EXIT`, `PING` commands
  - Tracks child daemon PIDs in linked list
  - Reaps ended children with `waitpid(..., WNOHANG)` before each wait, which every SIGCHLD wakes through a
    self-pipe

- `main()` in `fuse/daemon.c`
  - Detects `--manager` flag → calls `run_manager_daemon()`
  - Detects `--socket-id` flag → runs mount daemon on that socket
  - No flag: backward compatible mode (shared socket, deprecated)

### Socket Naming

All socket files are created in `/tmp/`:

- **Manager socket**: `/tmp/afp_server-<uid>` (e.g., `/tmp/afp_server-501`)
- **Mount sockets**: `/tmp/afp_server-<uid>-<hash>` (e.g., `/tmp/afp_server-501-bdb4a5c2`)
  - Hash is computed via djb2 algorithm on mountpoint absolute path
  - Ensures unique socket per mountpoint

### Command Routing

afpc routes each command by its mount point:

- A status, suspend, resume, or unmount that names a mount point goes to that mount point's daemon
- When no daemon listens there, the command goes to the manager, where an unmount releases a mount whose daemon
  ended
- `exit`, and a status without a mount point, go to the manager's socket, `/tmp/afp_server-<uid>`
  (`get_daemon_filename(NULL)`)
- `afpc fs mount --foreground` runs the mount's daemon as afpc's child
- The manager's status does not list a foreground daemon, but `exit` ends it

----

## Stateless Client Library and Daemon Architecture

### Stateless Client Library (libafpsl)

Netatalk Client provides a stateless client library (`libafpsl.so`) for applications that need to perform AFP operations
without managing persistent connections or event loops.
Unlike libafpclient which requires a long-lived stateful process with its own event loop,
the stateless library delegates connection management to a daemon process.

**Key characteristics:**

- **No event loops**: Applications don't need to integrate with libafpclient's signal handlers or select() loops
- **Daemon-managed state**: Server and volume connections persist in the daemon, not the client process
- **One-shot operations**: Each API call sends a request to the daemon via Unix socket and receives a response
- **Process isolation**: Client process crashes don't affect active AFP connections managed by the daemon
- **Consumer-owned logging**: Applications can route library and daemon messages into their own logging framework

Register a logger before making stateless calls:

    static void app_log(void *context, int level, const char *message)
    {
        /* level is one of the syslog LOG_* values. */
    }

    afp_sl_set_log_callback(app_log, application_context);

The callback runs synchronously on the calling thread. Passing a null callback disables log delivery. Registration is
process-global, matching the stateless library's process-global connection state.

The library also provides metadata-only replacement helpers for local-to-AFP, AFP-to-local, and AFP-to-AFP copies.
Callers select the local on-disk representation on each operation with `enum afp_metadata_mode`;
this is the implementation behind `afpcmd -M` / `--metadata` for file transfers involving an ordinary local path.
It does not control FUSE mounts or the AFP server's own metadata storage.
Supported modes are auto, Netatalk AppleDouble, filesystem xattrs, macOS AppleDouble, and none.
The destination must already exist.
These helpers clear represented destination metadata before copying FinderInfo, ResourceFork, and eligible generic
xattrs. They deliberately do not copy the data fork, POSIX mode, or timestamps.
In auto mode, generic xattrs use filesystem xattrs when available and Netatalk AppleDouble EA sidecars otherwise.
FinderInfo and ResourceFork use native filesystem xattrs on macOS, and macOS AppleDouble sidecars on other systems
unless Netatalk mode is selected explicitly.

The stateless API returns zero on success and negative errno values on failure. Metadata read and list calls instead
return a nonnegative byte count on success. Generic xattr values are limited to 4096 bytes,
xattr name lists to `AFP_SL_XATTR_LIST_MAX`, and resource forks to `INT_MAX`. Resource fork data is read and written in
4096-byte chunks. Positioned writes do not shorten an existing fork, except that a zero-length write at offset
zero clears it; call `afp_sl_truncateresourcefork()` to set its final length explicitly. `afp_sl_setxattr()` accepts
`AFP_SL_XATTR_CREATE` or `AFP_SL_XATTR_REPLACE` (the portable equivalents of
the system `XATTR_CREATE` and `XATTR_REPLACE` flags), but not both. `afp_sl_attach()` reports a volume-password challenge
through its optional status output while returning `-EACCES`. Consumers can classify session recovery with
`afp_sl_recovery_for_error()`. `afp_sl_changepw()` likewise uses a typed status output for password-policy details while
keeping its return value in the errno domain.

Metadata replacement is not atomic. A failure can leave partially copied destination metadata. Unsupported metadata and
values or lists above current protocol limits are reported through the optional `enum afp_metadata_warning` bitmask so
non-interactive consumers can apply their own policy without parsing library output.

**Use cases:**

- Command-line utilities (afpcmd)
- GUI applications that need asynchronous AFP operations
- Scripts and automation tools
- Applications on systems without FUSE support

### Stateless Protocol Communication

The stateless library communicates with afpsld using a request/response protocol over Unix sockets:

Every daemon response ends with a structured log trailer. Each record preserves its syslog severity, and libafpsl
delivers the records through the registered callback after validating the complete response. This applies to fixed and
streaming operations, including reads, writes, metadata calls, and directory listings.

**Connection model:**

1. **Short-lived Unix socket connections**: Most operations open a new connection to afpsld,
   send one request, receive one response, and close
2. **Persistent server/volume state**: Even though socket connections are ephemeral,
   the server and volume state persists in afpsld's memory
3. **Server ID handles**: When a server is connected, afpsld returns an opaque `afpc_server_t`
   that identifies the authenticated AFP session. Follow-up attach requests must present this handle;
   afpsld does not implicitly rediscover authenticated sessions by server name.
4. **Volume ID handles**: When a volume is attached, afpsld returns an opaque `afpc_volume_t`
   that remains valid across separate socket connections as long as the daemon runs
5. **Explicit session resume**: `afp_sl_resume()` can return an existing connected `afpc_server_t` without
   reauthentication, but only when the caller supplies no password and the daemon can identify one matching session.
   Resume authenticates the caller's access to the per-user daemon's existing session state, not the AFP user identity.
   Normal `afp_sl_connect()` always performs AFP authentication.
6. **Connection reuse for CONNECT/ATTACH**: The CONNECT operation keeps the socket open (`close=0` flag)
   to allow the subsequent ATTACH to use the same connection

**Request flow:**

    Client Process           afpsld Daemon              AFP Server
        |                        |                          |
        |--CONNECT (close=0)---->|                          |
        |                        |----TCP connect---------->|
        |<---server_id-----------|                          |
        |                        |                          |
        |--ATTACH server_id----->|                          |
        |                        |----FPOpenVol------------>|
        |<---volumeid------------|                          |
        |  [connection closes]   |                          |
        |                        |                          |
        |--READDIR (close=1)---->|                          |
        |  (new socket)          |----FPEnumerate---------->|
        |<---file list-----------|                          |
        |  [connection closes]   |                          |

**Threading model:**

- afpsld accepts connections on the main thread
- Each accepted connection spawns a new detached thread
- Thread processes one command and sends response
- Thread exits and cleans up automatically
- Server/volume state persists in global data structures protected by locks

### Benefits of the Two-Daemon Approach

**Separation of concerns:**

- Stateless operations (afpsld) completely independent of FUSE
- FUSE mounting (afpfsd) can evolve independently
- Each daemon optimized for its specific use case

**Build flexibility:**

- Can build afpsld + libafpsl without FUSE dependency
- Systems without FUSE can still use AFP file operations
- Minimal dependencies for embedded or constrained environments

**Process isolation:**

- Stateless operations don't affect FUSE mounts
- FUSE mount crashes don't affect stateless operations
- Each daemon can be restarted independently

**Clear naming:**

- afpsld = AFP stateless daemon (file operations)
- afpfsd = AFP FUSE daemon (filesystem mounting)
- No conflict with Netatalk's `afpd` server

----

## Zeroconf Discovery Architecture

Zeroconf browsing is a frontend concern implemented by two layered internal
static libraries in `discovery/`. `libafpc-discovery` normalizes the provider
API and is used by every discovery frontend. `libafpc-client-discovery` builds
the bounded discovery command and exact service resolver once from
`discovery/client/discover.c`. Discovery happens before an AFP session
or mount request exists.

    afpcmd                        afpc / mount_afpfs
      |                                      |
      +---------- afpc-discovery ------------+
                      |
              +-------+---------+
              | normalized core |
              +-------+---------+
                Avahi or DNS-SD
                      |
              selected endpoint
                      |
          existing afpsld / afpfsd
                      |
           authenticate -> volumes

The public-to-the-tree API in `discovery/discovery.h` normalizes service add,
update, remove, resolve, and snapshot operations. Native providers live behind
`discovery/backend.h`: DNS-SD is preferred on macOS, Avahi is preferred on
other supported Unix systems, and a stub preserves normal builds when neither
provider is available. Service identity is the instance, registration type,
domain, and interface tuple. Resolved targets, advertised ports, address
families, IPv6 scope, and raw TXT data remain separate endpoint data.
The default provider session listens for both `_afpovertcp._tcp` and
`_device-info._tcp`; the bounded discovery frontend correlates matching
instance/domain/interface tuples and extracts the companion `model` TXT value.

The frontends deliberately have different UX responsibilities:

- `afpcmd --browse` maintains the live interactive service list and
  consolidates advertisements sharing an instance, type, and domain.
  Selection resolves every active interface member and prefers a
  non-loopback endpoint before using the existing stateless connection flow.
- `afpc discover` provides bounded human, verbose, and JSON snapshots
  from the client-discovery archive. The normal table provides human-readable
  information, while verbose and JSON output retain per-interface diagnostics.
  Verbose output also retains every device-info advertisement as an
  independent diagnostic entry.

Fake providers in `test/unit/` make event ordering, output, interface selection,
and ambiguity handling deterministic without requiring multicast networking
in the unit test suite.

## afpcmd Implementation Using Stateless Library

### Overview

The afpcmd command-line utility has been refactored to use the stateless client library (libafpsl)
instead of directly calling the midlevel API. This change provides several benefits:

- **No event loop management**: afpcmd no longer needs to integrate with libafpclient's event loop
- **Simpler connection handling**: Connection state managed by afpsld daemon
- **Daemon-based architecture**: Aligns with modern client design patterns
- **Better fault isolation**: AFP connections survive afpcmd crashes

### Architecture Transition

**Before (stateful direct API):**

    afpcmd process
    ├── Calls midlevel API (ml_*) directly
    ├── Manages struct afp_server and afp_volume locally
    ├── Runs afp_main_loop() in background thread
    ├── Integrates with signal handlers
    └── Must live for duration of all operations

**After (stateless daemon API):**

    afpcmd process                afpsld daemon
    ├── Calls stateless API       ├── Manages global server/volume state
    │   (afp_sl_*)                ├── Runs afp_main_loop()
    ├── Opens/closes Unix socket  ├── Calls midlevel API (ml_*)
    ├── No event loop             └── Spawns threads per request
    ├── No signal handlers
    └── Can exit/restart freely

### Connection Management

afpcmd maintains minimal connection state:

- `afpc_server_t server_id` - Opaque handle returned by afpsld after CONNECT
- `afpc_volume_t vol_id` - Opaque handle returned by afpsld after ATTACH
- `int connected` - Boolean flag indicating whether a volume is attached
- `char curdir[]` - Current working directory path (client-side tracking)

**Connection flow:**

1. User runs: `afpcmd afp://user:pass@server/volume`
2. afpcmd calls `afp_sl_connect()` → afpsld connects to AFP server
3. afpcmd calls `afp_sl_attach(server_id, ...)` → afpsld opens volume on that authenticated session
4. afpcmd receives `afpc_volume_t` handle and sets `connected = 1`
5. All subsequent commands pass this volume handle to `afp_sl_*` functions
6. afpsld uses the volume handle to look up the volume in its global state

Volume listing and volume attachment are bound to `server_id`; callers should not rely on URL-only lookup to rediscover
an authenticated session.

Long-lived clients that need cross-process reuse, such as KIO workers, should first call `afp_sl_resume()` with no
password. This resumes the per-user daemon's existing host session rather than reauthenticating AFP user identity. If no
matching daemon session exists, they should retrieve credentials from their own credential cache or prompt the user, then
call `afp_sl_connect()` to authenticate.

**Disconnect flow:**

1. User runs: `disconnect` or `quit`
2. afpcmd calls `afp_sl_detach()` → afpsld closes volume
3. afpcmd sets `vol_id = NULL` and `connected = 0`

### Command Implementation

afpcmd commands map to stateless library operations:

| Command | Stateless API | Description |
| ------- | ------------- | ----------- |
| connect | afp_sl_connect() + afp_sl_attach() | Authenticate and attach to volume |
| disconnect | afp_sl_detach() | Detach from volume |
| ls/dir | afp_sl_readdir() | List directory contents |
| get | afp_sl_stat() + afp_sl_open() + afp_sl_read() + afp_sl_close() | Download files |
| put | afp_sl_creat() + afp_sl_open() + afp_sl_write() + afp_sl_close(), then afp_sl_truncate() of a file the create found | Upload files |
| rm | afp_sl_unlink() | Delete files |
| mkdir | afp_sl_mkdir() | Create directories |
| rmdir | afp_sl_rmdir() | Remove directories |
| mv | afp_sl_rename() | Rename/move files |
| chmod | afp_sl_chmod() | Change permissions |
| stat | afp_sl_stat() | Get file attributes |
| df | afp_sl_statfs() | Volume statistics |

### Example: File Download (get command)

**High-level flow:**

1. User runs: `get remote_file.txt local_file.txt`
2. afpcmd calls `afp_sl_stat(vol_id, path, basename, &stat)` to get file size
3. afpcmd calls `afp_sl_open(vol_id, path, basename, &fileid, O_RDONLY)`
4. afpcmd loops calling `afp_sl_read(vol_id, fileid, fork=0, offset, size, &received, &eof, buffer)`
5. Each chunk is written to local file
6. afpcmd calls `afp_sl_close(vol_id, fileid)` when complete

**What happens in afpsld:**

- Each afp_sl_* call creates a new Unix socket connection to afpsld
- afpsld finds the volume using volumeid (pointer lookup)
- afpsld calls corresponding midlevel API (ml_stat, ml_open, ml_read, ml_close)
- Response is sent back to afpcmd
- Connection closes (except for CONNECT which stays open for ATTACH)
