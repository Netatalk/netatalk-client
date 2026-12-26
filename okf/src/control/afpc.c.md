---
type: C Source File
title: "control/afpc.c"
description: "afpc's entry point: dispatch by program name, namespace and command"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/control/afpc.c"
tags: ["control"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [control](../control.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [controller_fs.h](controller_fs.h.md)
* [controller_sl.h](controller_sl.h.md)
* [discovery/client/discover.h](../discovery/client/discover.h.md)
* [netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md)
* System headers: `stdio.h`, `string.h`

# Functions

### program_basename

```c
static const char * program_basename(const char *path)
```

Defined at lines 33 to 37.

Called by: [main](afpc.c.md#main)

### usage

```c
static void usage(FILE *stream)
```

Defined at lines 39 to 56.

Called by: [main](afpc.c.md#main)

### missing_namespace

```c
static int missing_namespace(const char *command)
```

Defined at lines 68 to 91.

Called by: [main](afpc.c.md#main)

### main

```c
int main(int argc, char **argv)
```

Defined at lines 93 to 176.

Calls: [afpc_discover_command](../discovery/client/discover.c.md#afpc_discover_command), [afpc_fs_command](../fuse/client.c.md#afpc_fs_command), [afpc_mount_url_command](../fuse/client.c.md#afpc_mount_url_command), [afpc_sl_command](controller_sl.c.md#afpc_sl_command), [missing_namespace](afpc.c.md#missing_namespace), [program_basename](afpc.c.md#program_basename), [usage](afpc.c.md#usage)
