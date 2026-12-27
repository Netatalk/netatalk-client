---
type: C Source File
title: "lib/uams_def.c"
description: "The names of the UAMs: text to bitmap, bitmap to text, short forms."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/uams_def.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* System headers: `stdlib.h`, `string.h`

# Functions

### resolve_uam_shorthand

```c
const char * resolve_uam_shorthand(const char *name)
```

Defined at lines 58 to 67. Declared in [lib/uam_registry.h](uam_registry.h.md).

Called by: [find_uam_by_name](uams.c.md#find_uam_by_name), [uam_string_to_bitmap](uams_def.c.md#uam_string_to_bitmap)

Uses file-scope variables: `uam_aliases`

### uam_string_to_bitmap

```c
int uam_string_to_bitmap(const char *name)
```

Defined at lines 69 to 79. Declared in [lib/uam_registry.h](uam_registry.h.md).

Calls: [resolve_uam_shorthand](uams_def.c.md#resolve_uam_shorthand)

Called by: [afp_sl_uam_by_name](../daemon/stateless.c.md#afp_sl_uam_by_name), [check_uamname](afp_url.c.md#check_uamname), [do_mount](../fuse/client.c.md#do_mount), [parse_status_uams](dsi.c.md#parse_status_uams), [register_uam](uams.c.md#register_uam)

Uses file-scope variables: `afp_strings`

### uam_bitmap_to_string

```c
char * uam_bitmap_to_string(unsigned int bitmap)
```

Defined at lines 81 to 95. Declared in [lib/afp_internal.h](afp_internal.h.md).

Called by: [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [afp_status_server](status.c.md#afp_status_server), [afpc_transport_uam_name](transport.c.md#afpc_transport_uam_name), [getstatus](../cmdline/getstatus.c.md#getstatus)

Uses file-scope variables: `afp_strings`

# Types

### struct uam_alias

Defined at line 38.
* `const char * shorthand`
* `const char * full_name`

# File-scope variables

`afp_strings`, `uam_aliases`
