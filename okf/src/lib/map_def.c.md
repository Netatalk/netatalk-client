---
type: C Source File
title: "lib/map_def.c"
description: "The names of the ID mappings."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/map_def.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [mapping.h](mapping.h.md)
* System headers: `string.h`

# Functions

### get_mapping_name

```c
char * get_mapping_name(struct afp_volume *volume)
```

Defined at lines 34 to 37.

Called by: [print_volume_status](status.c.md#print_volume_status)

Uses file-scope variables: `afp_map_strings`

### map_string_to_num

```c
unsigned int map_string_to_num(const char *name)
```

Defined at lines 39 to 60.

Called by: [do_mount](../fuse/client.c.md#do_mount)

Uses file-scope variables: `afp_map_strings`

# File-scope variables

`afp_map_strings`
