---
type: C Source File
title: "fuse/fuse_ipc.c"
description: "afpfsd's IPC messages: whole reads and writes, and a command's check"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/fuse/fuse_ipc.c"
tags: ["fuse"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [fuse](../fuse.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [fuse_ipc.h](fuse_ipc.h.md)
* [lib/mapping.h](../lib/mapping.h.md)
* System headers: `errno.h`, `string.h`, `unistd.h`

# Functions

### afpfsd_ipc_write_all

```c
int afpfsd_ipc_write_all(int fd, const void *buffer, size_t length)
```

Defined at lines 37 to 57.

Write a whole IPC message, retrying interrupted writes.

Parameters:
* `fd`: the connection
* `buffer`: the message
* `length`: its bytes

Returns: 0, or -1 when a write fails or writes nothing

Called by: [handle_manager_command](daemon.c.md#handle_manager_command), [run_command](commands.c.md#run_command), [send_child_command](daemon.c.md#send_child_command), [send_command](client.c.md#send_command), [send_exit_to_socket](daemon.c.md#send_exit_to_socket), [send_response](daemon.c.md#send_response), [start_afpfsd](client.c.md#start_afpfsd)

### afpfsd_ipc_read_all

```c
int afpfsd_ipc_read_all(int fd, void *buffer, size_t length)
```

Defined at lines 67 to 87.

Read a whole IPC message, retrying interrupted reads.

Parameters:
* `fd`: the connection
* `buffer`: receives the message
* `length`: its bytes

Returns: 0, or -1 when a read fails or the connection ends first

Called by: [forward_child_response](daemon.c.md#forward_child_response), [handle_manager_command](daemon.c.md#handle_manager_command), [read_command](commands.c.md#read_command), [start_afpfsd](client.c.md#start_afpfsd)

### afpfsd_ipc_command_valid

```c
int afpfsd_ipc_command_valid(const char *command)
```

Defined at lines 98 to 145.

Test whether a mount daemon's whole command holds values it can use.

Each text field of the request ends within its size, and a mount's mapping is one of AFP_MAPPING_*.

Parameters:
* `command`: the command byte, then the whole request

Returns: 1 for a command the daemon can use, 0 otherwise

Called by: [read_command](commands.c.md#read_command)

Mentioned in the documentation of: [read_command](commands.c.md#read_command)
