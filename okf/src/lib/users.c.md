---
type: C Source File
title: "lib/users.c"
description: "How a volume maps the server's user and group IDs to the client's."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/users.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [mapping.h](mapping.h.md)
* System headers: `grp.h`, `pwd.h`, `stdio.h`, `stdlib.h`, `string.h`

# Functions

### translate_uidgid_to_client

```c
int translate_uidgid_to_client(struct afp_volume *volume, unsigned int *newuid, unsigned int *newgid)
```

Defined at lines 56 to 79.

Called by: [afp_dirent_to_stat](listing.c.md#afp_dirent_to_stat), [ml_setattr](midlevel.c.md#ml_setattr)

### afp_detect_mapping

```c
int afp_detect_mapping(struct afp_volume *volume)
```

Defined at lines 91 to 179. Declared in [lib/afp_internal.h](afp_internal.h.md).

Find how a volume maps the server's user and group IDs.

A mapping already set stays. Otherwise the IDs are common when the volume has network IDs and UNIX privileges, and the server knows the user by the local ID and name; the login's IDs stand for the server's when not.

Parameters:
* `volume`: the volume, whose mapping is set

Returns: 0

Calls: [afp_getuserinfo](proto_map.c.md#afp_getuserinfo), [afp_mapid](proto_map.c.md#afp_mapid), [log_for_client](log.c.md#log_for_client)

Called by: [command_sub_attach_volume](../daemon/commands.c.md#command_sub_attach_volume), [process_mount](../fuse/commands.c.md#process_mount)
