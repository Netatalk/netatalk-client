---
type: C Source File
title: "control/controller_sl.c"
description: "The sl namespace of afpc: afpsld's status and exit commands."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/control/controller_sl.c"
tags: ["control"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [control](../control.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [controller_sl.h](controller_sl.h.md)
* [netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md)
* System headers: `errno.h`, `stdio.h`, `string.h`

# Functions

### sl_log_rank

```c
static int sl_log_rank(int loglevel)
```

Defined at lines 37 to 58.

Called by: [sl_log_callback](controller_sl.c.md#sl_log_callback)

### sl_log_callback

```c
static void sl_log_callback(void *user_data, int loglevel, const char *message)
```

Defined at lines 60 to 69.

Calls: [sl_log_rank](controller_sl.c.md#sl_log_rank)

Called by: [afpc_sl_command](controller_sl.c.md#afpc_sl_command)

### sl_usage

```c
static void sl_usage(FILE *stream)
```

Defined at lines 71 to 76.

Called by: [afpc_sl_command](controller_sl.c.md#afpc_sl_command)

### afpc_sl_command

```c
int afpc_sl_command(int argc, char **argv)
```

Defined at lines 78 to 118.

Calls: [afp_sl_exit](../daemon/stateless.c.md#afp_sl_exit), [afp_sl_set_log_callback](../daemon/stateless.c.md#afp_sl_set_log_callback), [afp_sl_status](../daemon/stateless.c.md#afp_sl_status), [sl_log_callback](controller_sl.c.md#sl_log_callback), [sl_usage](controller_sl.c.md#sl_usage)

Called by: [main](afpc.c.md#main)

# Macros

* Undocumented: `AFPC_SL_STATUS_BUFFER_SIZE`
