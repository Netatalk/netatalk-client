---
type: C Source File
title: "lib/status.c"
description: "The status text of a server, its session, and its attached volumes."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/status.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [did.h](did.h.md)
* [dsi.h](dsi.h.md)
* [mapping.h](mapping.h.md)
* System headers: `inttypes.h`, `stdio.h`, `string.h`, `sys/socket.h`

# Functions

### afp_status_header

```c
int afp_status_header(char *text, int *len)
```

Defined at lines 39 to 62. Declared in [lib/afp_internal.h](afp_internal.h.md).

Write the status text's first lines, the client's version and UAMs.

Parameters:
* `text`: receives the lines
* `len`: capacity of text, then the room left after them

Returns: the bytes written, or -1 when the lines do not fit

Calls: [get_uam_names_list](uams.c.md#get_uam_names_list)

Called by: [connect_to_child_socket](../fuse/daemon.c.md#connect_to_child_socket), [find_child_by_mountpoint](../fuse/daemon.c.md#find_child_by_mountpoint), [handle_manager_command](../fuse/daemon.c.md#handle_manager_command), [process_status](../daemon/commands.c.md#process_status), [process_status](../fuse/commands.c.md#process_status)

### status_advance

```c
static void status_advance(int *pos, int len, int written)
```

Defined at lines 75 to 82.

Move the write position past the line snprintf() wrote.

A line that did not fit is cut at the buffer's end, and *pos stops at the terminator's place, so a later snprintf() has one byte, for its terminator, and writes nothing; it never sees a negative size.

Parameters:
* `pos`: the write position, below len on return
* `len`: capacity of the buffer
* `written`: what snprintf() returned for the line

Called by: [afp_status_server](status.c.md#afp_status_server), [print_volume_status](status.c.md#print_volume_status)

### print_volume_status

```c
static void print_volume_status(struct afp_volume *v, struct afp_server *s, char *text, int *pos_p, int *len)
```

Defined at lines 93 to 126.

Append a volume's lines to a server's status text.

Parameters:
* `v`: the volume
* `s`: its server
* `text`: the buffer
* `pos_p`: the write position
* `len`: capacity of text

Calls: [dir_cache_counts](did.c.md#dir_cache_counts), [get_mapping_name](map_def.c.md#get_mapping_name), [status_advance](status.c.md#status_advance)

Called by: [afp_status_server](status.c.md#afp_status_server)

### afp_status_server

```c
int afp_status_server(struct afp_server *s, char *text, int *len)
```

Defined at lines 140 to 301. Declared in [lib/afp_internal.h](afp_internal.h.md).

Write a server's status text.

Lists the connection, session, transfer counts, and request counts by command, then the attached volumes; every line stops at len.

Parameters:
* `s`: server to describe, or NULL
* `text`: receives the text
* `len`: capacity of text on entry, what remains of it on return

Returns: the bytes written

Calls: [afp_get_command_name](debug.c.md#afp_get_command_name), [print_volume_status](status.c.md#print_volume_status), [status_advance](status.c.md#status_advance), [uam_bitmap_to_string](uams_def.c.md#uam_bitmap_to_string)

Called by: [process_status](../daemon/commands.c.md#process_status), [process_status](../fuse/commands.c.md#process_status)
