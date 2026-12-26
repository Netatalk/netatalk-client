---
type: C Header File
title: "fuse/fuse_ipc.h"
description: "afpfsd's IPC: its socket, commands, requests and response"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/fuse/fuse_ipc.h"
tags: ["fuse"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [fuse](../fuse.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [netatalk-client/types.h](../include/netatalk-client/types.h.md)
* System headers: `limits.h`, `stddef.h`, `string.h`

# Included by

* [fuse/client.c](client.c.md)
* [fuse/commands.c](commands.c.md)
* [fuse/daemon.c](daemon.c.md)
* [fuse/fuse_ipc.c](fuse_ipc.c.md)

# Types

### struct afpfsd_ipc_mount_request

Defined at line 52.
* `struct afpc_url url`
* `unsigned int uam_mask`
* `char mountpoint`
* `unsigned int volume_options`
* `unsigned int map`
* `int changeuid`
* `char fuse_options`

### struct afpfsd_ipc_response

Defined at line 76.
* `char result`
* `unsigned int len`

### struct afpfsd_ipc_resume_request

Defined at line 40.
* `char mountpoint`

### struct afpfsd_ipc_spawn_mount_request

Defined at line 70.
* `char mountpoint`
* `char socket_id`
* `char volumename`

### struct afpfsd_ipc_status_request

Defined at line 64.
* `char volumename`
* `char servername`
* `char mountpoint`

### struct afpfsd_ipc_suspend_request

Defined at line 44.
* `char mountpoint`

### struct afpfsd_ipc_unmount_request

Defined at line 48.
* `char mountpoint`

# Macros

* Undocumented: `AFPFSD_IPC_COMMAND_EXIT`, `AFPFSD_IPC_COMMAND_MOUNT`, `AFPFSD_IPC_COMMAND_PING`, `AFPFSD_IPC_COMMAND_RESUME`, `AFPFSD_IPC_COMMAND_SPAWN_MOUNT`, `AFPFSD_IPC_COMMAND_STATUS`, `AFPFSD_IPC_COMMAND_SUSPEND`, `AFPFSD_IPC_COMMAND_UNMOUNT`, `AFPFSD_IPC_FIELD_ENDS`, `AFPFSD_IPC_FUSE_OPTIONS_LEN`, `AFPFSD_IPC_MAX_RESPONSE`, `AFPFSD_IPC_MOUNTPOINT_LEN`, `AFPFSD_IPC_RESULT_ERROR`, `AFPFSD_IPC_RESULT_OK`, `AFPFSD_IPC_SOCKET_PATH`
