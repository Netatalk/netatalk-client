---
type: Subsystem
title: "fuse"
description: "11 files, 144 functions."
resource: "https://github.com/Netatalk/netatalk-client/tree/main/fuse"
tags: ["fuse"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

# Files

* [fuse/client.c](fuse/client.c.md): afpc fs and mount_afpfs, the command-line clients of afpfsd
* [fuse/commands.c](fuse/commands.c.md): A mount daemon's commands, and the threads of its FUSE mounts.
* [fuse/commands.h](fuse/commands.h.md): afpfsd's registration with the library, and its log settings
* [fuse/daemon.c](fuse/daemon.c.md): The FUSE manager daemon and a mount's daemon.
* [fuse/daemon.h](fuse/daemon.h.md): afpfsd's loop, listener and mounts, as its commands use them
* [fuse/fuse_error.c](fuse/fuse_error.c.md): libfuse's error output for a mount's client, and mount error text
* [fuse/fuse_error.h](fuse/fuse_error.h.md): libfuse's captured errors and the text of mount errors
* [fuse/fuse_fs.c](fuse/fuse_fs.c.md): The FUSE operations of a mounted AFP volume.
* [fuse/fuse_fs.h](fuse/fuse_fs.h.md): The entry to a mount's FUSE loop.
* [fuse/fuse_ipc.c](fuse/fuse_ipc.c.md): afpfsd's IPC messages: whole reads and writes, and a command's check
* [fuse/fuse_ipc.h](fuse/fuse_ipc.h.md): afpfsd's IPC: its socket, commands, requests and response

# Includes headers from

* [lib](lib.md): 27 includes
* [common](common.md): 1 includes
* [control](control.md): 1 includes
* [discovery/client](discovery/client.md): 1 includes
* [include/netatalk-client](include/netatalk-client.md): 1 includes

# Calls into

* [lib](lib.md): 169 calls
* [common](common.md): 3 calls
* [discovery/client](discovery/client.md): 1 calls

# Called from

* [control](control.md): 2 calls

# Most called functions

* [afpfsd_ipc_write_all](fuse/fuse_ipc.c.md#afpfsd_ipc_write_all): 7 callers
* [resolve_mountpoint](fuse/client.c.md#resolve_mountpoint): 6 callers
* [connect_socket](fuse/client.c.md#connect_socket): 5 callers
* [send_response](fuse/daemon.c.md#send_response): 5 callers
* [usage](fuse/client.c.md#usage): 5 callers
* [afpfsd_ipc_read_all](fuse/fuse_ipc.c.md#afpfsd_ipc_read_all): 4 callers
* [append_text](fuse/daemon.c.md#append_text): 4 callers
* [fuse_stop_listener](fuse/daemon.c.md#fuse_stop_listener): 4 callers
* [get_daemon_filename](fuse/client.c.md#get_daemon_filename): 4 callers
* [release_dead_mount](fuse/daemon.c.md#release_dead_mount): 4 callers
