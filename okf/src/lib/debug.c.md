---
type: C Source File
title: "lib/debug.c"
description: "The names of the AFP commands."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/debug.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* System headers: `stdio.h`

# Functions

### afp_get_command_name

```c
char * afp_get_command_name(unsigned char code)
```

Defined at lines 81 to 93. Declared in [lib/afp_internal.h](afp_internal.h.md).

Called by: [afp_status_server](status.c.md#afp_status_server), [afpc_dsi_remove_from_request_queue](dsi.c.md#afpc_dsi_remove_from_request_queue), [send_frame](dsi.c.md#send_frame)

Uses file-scope variables: `afp_command_names`

# File-scope variables

`afp_command_names`
