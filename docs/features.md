# Compatibility details for Netatalk Client

## A. Login methods

The following UAMs are implemented, in order of preference and security (most secure last):

- No User Authent
- Cleartxt Passwrd
- **Randnum Exchange**
- **2-Way Randnum Exchange**
- **DHCAST128**
- **DHX2**
- **SRP**

Note that UAMs in bold are the encrypted ones, and will be built
only when the libgcrypt library is available.
By default, Mac OS X 10.5 and later only support encrypted UAMs,
while modern macOS only supports DHX2.
SRP is supported by Time Capsule, also known as "account based authentication".

'status' will show you what UAMs are compiled in and what is being used.

## B. Connect, disconnect

After a dropped connection, a FUSE mount continues its session through a
session token, and open files stay open. A file whose write was on its way
when the connection dropped fails its later writes, fsync(2) and close(2)
with an I/O error. The server must announce reconnects or be Netatalk on AFP
3 or later. Any other server gives a new session, as does one that dropped
the session or does not hand it over within two minutes. In a new session, a
file kept open fails its reads and writes with an I/O error until the
application opens it again, and the bytes written to it that the server had
not acknowledged are lost.

A call made while a mount reconnects waits for the reconnect and goes on
where it reconnected. Where it did not, a write that fits among the bytes the
mount holds returns, and reports at a later write, fsync(2) or close(2) of
the file; any other call fails with an I/O error. A call the mount can answer
from its cache answers at once. None of these waits has a time limit of its
own; a request still fails after two minutes without a reply, as below,
except while the server syncs, renames or copies a file, which takes as long
as its disks take.

Server disconnect and reconnect can be done with the FUSE client,
with the afpc fs suspend and resume commands. A suspend, an unmount and an
exit first send the bytes written to open files that the server does not
have yet. A suspend fails at once beside another suspend, or beside the
unmount of the last volume of its server, and that unmount fails at once
beside a suspend; an unmount by umount(8), or an eject, waits for the
suspend to end, then unmounts. afpc fs unmount exits with status 1 where it
unmounted with written bytes lost, and a mount's daemon exits 1 where its
unmount or the exit found written bytes lost, or a signal ended it. afpc fs
exit answers once the daemons the manager started have ended, and names
each one that did not end cleanly.

A FUSE mount that speaks AFP 3 reads ahead of a program that reads a file in
order, and writes behind one that writes: the readahead, writebehind and
prefetch mount options, which afpc(1) and mount_afpfs(1) describe, set how
far, and a readahead or writebehind of 0 turns that one off. A SIGTERM or
SIGINT, as a shutdown sends, ends a mount's daemon without sending what its
open files hold: unmount first.

## C. UID and GID mapping

One area of complication is around UID and GID mappings.  These may differ
between the client and server.  There are two modes that are enabled in
Netatalk Client:

### Common user directory

This is where both the client and server have
identical UIDs and GIDs.  This is the case where you have an NIS server
between them, or some other common directory.

### Login IDs

This is where all the files appear as the user that logged in.  This would
typically be used where the databases are separate, and one user expects to
be able to read/write all the files he sees.  This can get confusing, since
any files that aren't his will appear to be owned by him, but writing to
them will result in an EACCES. A chown to any owner or group but the
logged-in user's changes nothing, as the server's ids are unknown: it
fails with EPERM, which macOS's combined setattr ignores.

### Named mapping

This is where the name (not uid) of the owner is mapped correctly.  This is
not implemented.

### Mapping from file

This is where a file is read that translates client and server ids.  This is
not implemented.

Netatalk Client attempts to detect the mapping type automatically; do 'afpc fs
status' (for FUSE mounts) or 'status' within afpcmd to see what it guessed.

## D. Meta information

### Server icon

A readonly copy of the server icon can be found in /.servericon.

### Resource forks

Depending on the AFP server type and version, Classic Mac OS resource forks
may be stored as filesystem extended attributes or in AppleDouble sidecar files.
The exact manner of storage is determined by the client and operating system.

### Desktop functions

#### a) Comments

The only desktop function that's actually implemented is comments.  For file
/dir/foo, they can be found in /dir/.AppleDouble/file.comment

Permissions for the comment are the same as the data fork. A comment
holds at most 199 bytes. Netatalk reads back the first 128, so a write or
a truncation of a longer comment keeps only those and the bytes written.
A file without a comment has an empty one, which the listing leaves out.

1. Catalog searching
2. Icon searching
3. APPL
4. Finder info

1 through 3 are not really suitable as a filesystem.  But you could get access
to them if you wrote your own client.

Finder info for files and directories for /dir/foo can be found in
/dir/.AppleDouble/foo.finderinfo.

## E. ACLs and extended attributes

### ACLs

ACLs have not been implemented.

### Extended Attributes (AFP 3.2+)

Extended attributes (EAs) are supported for servers that support AFP 3.2 or later (including netatalk
3.0+). This allows preservation of macOS metadata like Finder tags, quarantine flags, and other file
attributes.

#### Supported Operations

- **List EAs**: View all extended attributes attached to a file
- **Read EAs**: Retrieve the value of a specific extended attribute
- **Write EAs**: Set or modify extended attributes on files
- **Remove EAs**: Delete extended attributes from files

#### Platform-Specific Behavior

##### Linux

On Linux, extended attributes in the `user.` namespace work fully across all operations.
Linux requires the `user.` namespace prefix for user-defined attributes:

    # Set an EA (automatically adds "user." prefix for AFP protocol)
    setfattr -n user.myattr -v "myvalue" /mnt/afp/file.txt

    # Read an EA
    getfattr -n user.myattr /mnt/afp/file.txt

    # List all EAs
    getfattr -d /mnt/afp/file.txt

    # Copy files with EAs preserved
    cp -a source.txt /mnt/afp/          # GNU cp with -a flag
    rsync -aX source.txt /mnt/afp/      # rsync with -X flag

##### macOS

On macOS, EA read, write, and list operations work correctly.

    # List EAs
    xattr -l /Volumes/afp/file.txt

    # Read EA
    xattr -p com.apple.metadata:kMDLabel /Volumes/afp/file.txt

    # Write EA
    xattr -w user.test "value" /Volumes/afp/file.txt

    # Copying files with EAs
    cp file.txt /Volumes/afp/

##### FreeBSD

On FreeBSD, all EA operations in the `user` namespace work correctly with `setextattr` and `getextattr` commands:

    # Set an EA
    setextattr user myattr "myvalue" /mnt/afp/file.txt

    # Read an EA
    getextattr user myattr /mnt/afp/file.txt

    # List all EAs
    lsextattr user /mnt/afp/file.txt

    # Remove an EA
    rmextattr user myattr /mnt/afp/file.txt

**Important**: FreeBSD's native `cp` command does **not** preserve extended attributes, even with the `-p` flag.
This is a known limitation of FreeBSD's base system
(see [FreeBSD bug #240146](https://bugs.freebsd.org/bugzilla/show_bug.cgi?id=240146)).

To copy files with extended attributes preserved on FreeBSD:

    # Use rsync with -X flag
    rsync -aX source.txt /mnt/afp/

#### EA Filtering

Netatalk Client automatically filters internal server metadata to prevent corruption:

- `org.netatalk.Metadata` - Internal netatalk server metadata (always filtered)

On Linux and the BSDs the mount lists every AFP attribute under the `user.` namespace. A name in the kernel's own
namespaces, `security.`, `system.` and `trusted.`, never reaches the server: where the kernel passes the call on,
reading one finds no attribute and setting one fails with "Operation not supported". Among them are the
`security.capability` that Linux can ask for before every write and the POSIX ACLs under `system.`, so a copy to the
mount keeps neither: `cp -a` reports an ACL as not supported, and `rsync -aX` as root reports capabilities.

All other extended attributes, including macOS system attributes like `com.apple.*`,
are transmitted to and stored on the server as expected.

#### Server Requirements

- Server must support AFP 3.2 or later
- For netatalk: version 3.0 or later with `ea = sys` configuration (native filesystem xattrs)

## F. Internationalization

For servers that support it, UTF8 usernames, server names, volume names and files are supported.

Older clients (Mac OS 9) that don't use filenames of type long.  Other
charsets for files (MacRomanian, etc) are not supported properly.  Servernames
are supported.

## G. Networks

IPv6: As of v0.8.2, we have support for IPv6.
IPv4: Yes, of course.
Appletalk: There is no support for Appletalk.

There's no concept of multiple protocols, eg. doing getstatus with one protocol,
then connecting with another, which is what some Apple clients do.

`afpc discover` browses `_afpovertcp._tcp` and companion
`_device-info._tcp` services advertised through Bonjour/DNS-SD or Avahi. It
associates matching advertisements, extracts the device model, and resolves the
AFP target host, port, interface, and addresses. Human-readable, verbose, and
JSON output modes are available.

`afpcmd --browse` shows a live service picker with stable selection numbers.
The picker contains advertised services and quit only; a known host
is supplied as an AFP URL on the command line. After service selection,
`afpcmd` prompts for a username and hidden password; an empty username requests
guest access. FUSE mounts can use an exact advertised name with `afpc fs
mount --service`; `--volume` selects a volume to mount, while omitting it lists
the volumes available after authentication. Service lookup is non-interactive
and there is no mount browser.

## H. Server-specific information

Netatalk Client detects the server type by parsing the Machine Type field in
getstatus.  The command line 'afpgetstatus' will show this without you having
to log in.  'status' will show you this also.

The detection is done in order to deal with some details.

### Mac OS 8 and earlier

Netatalk Client has never been used with Mac OS 8 and earlier versions, so there's no data.

### Mac OS 9

This speaks AFP 2.1 or 2.2, which presents certain restrictions, such as:

- smaller limits on file and disk sizes
  - a file holds at most 2 GiB less one byte: a write or a length past
    that fails with EFBIG, and a read of a file longer than 2 GiB fails
    at 2 GiB with EOVERFLOW
  - 'df' will report a max of 4GB.
- no support for Unix privileges; all files are reported as 0600, directories
  as 0700, and the `.AppleDouble` view's pseudo-files as regular files of
  their object's mode.
- a folder shows the dates the server reports, as a file does, and the
  volume's root the time of the mount.
- a folder of 65 535 entries or more fails to list with EOVERFLOW, as the
  protocol's index stops there; an AFP 3.0 session has the same limit, and
  `afpcmd` reports a directory it could not read.

Out of the classic Mac OS charsets, only MacRoman is supported presently.

### Mac OS X

Various versions of the Mac OS X personal file sharing have been tested,
including 10.2, 10.3, 10.4, 10.5, and 10.7.
Note the restrictions on UAMs above.

### Airport Extreme

The airport extreme with firmware 7.1 and 7.2.1 has been tested, and has two
oddities:

- Unix permissions aren't handled at all

- the device has a software bug which can let an authenticated user freeze the
  device.  I won't describe the problem in any more detail.  Apple has
  acknowledged the problem, but hasn't yet released updated firmware.

Note that the Airport can serve up SMB and AFP disks; Netatalk Client only handles
AFP.

### Time Capsule

The Time Capsule is a network backup device meant to handle Time Machine
backups over AFP.  It supports the SRP, DHX2, and DHCAST128 UAMs.

It can also be used as a general purpose AFP file server,
which has been tested with Netatalk Client.
It has one notable quirk: it can take up to 20 seconds
for the server to respond when the hard drive is spun down.
Once connected, Netatalk Client fails a request only after two minutes
without a reply from the server, which allows for this.

Tested against AirPort Time Capsule A1470 with firmware 7.9.1.

### Netatalk

Netatalk Client was forked from afpfs-ng with the intention of
being developed as a companion client to the Netatalk AFP server project.

You must use Netatalk 2.0.4 or later because earlier versions of the server has
broken Unix privilege support, notably when setting the execute bit.

On 64-bit Linux, a copy of a whole file into a new file with
`copy_file_range(2)`, as `cp` makes, is one `FPCopyFile` on the server. The
server's `FPGetSrvrInfo` flags must announce that command, as Netatalk's do.
The data fork must hold 1 MiB or more. Before Netatalk 4.5, the two forks
together must hold at most 1 GiB.

Such a copy carries the source's resource fork, extended attributes, Finder
information, and creation date. The new file keeps its mode and takes the
time of the copy as its modification time. Netatalk 2 creates the copy with
the source's mode, which can refuse the client's reopen of it for writing.
The client then removes that copy, and the copy goes through the client into
a new file. On an Apple server's volume with Unix privileges, a source that
its owner cannot both read and write goes through the client. That server's
copy may keep the source's mode.

Before 4.5, afpd drops a session whose command runs past
its idle limit, 2 minutes by default, so the 1 GiB holds on a server that
copies faster than about 9 MB/s. A file of 4 GiB or more goes to the server
only with libfuse 3.18 or later, on a kernel with FUSE's 64-bit copy. A copy
of any other size, or of part of a file, moves only the data, through the
client.

### NAS devices by LaCie, Synology, and other vendors

Historically, most NAS devices with AFP support have bundled Netatalk 2.x or 3.x,
so they are expected to work with Netatalk Client.

## I. FUSE-specific bugs

There are no facilities for automounting home directories, which is something
that people ask for frequently.  This requires having integration into open
directory.

## J.Other

Deliberately left blank.

## K. References

Not all references are easy to find. The useful ones are:

- Apple Filing Protocol Reference, Version 3.4, 2012-12-13
- Apple Filing Protocol Programming Guide, Version 3.4, 2012-12-13
- AppleTalk Filing Protocol, Versions 2.1 and version 2.2, Apple Computer Inc, 1999
- Inside Macintosh, Macintosh Toolbox Essentials, 1992
