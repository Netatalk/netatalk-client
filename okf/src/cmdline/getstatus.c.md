---
type: C Source File
title: "cmdline/getstatus.c"
description: "afpgetstatus, which prints the status an AFP server reports"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/cmdline/getstatus.c"
tags: ["cmdline"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [cmdline](../cmdline.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [lib/afp_internal.h](../lib/afp_internal.h.md)
* [lib/afp_protocol.h](../lib/afp_protocol.h.md)
* [lib/compat.h](../lib/compat.h.md)
* [lib/uam_registry.h](../lib/uam_registry.h.md)
* [lib/utils.h](../lib/utils.h.md)
* System headers: `errno.h`, `getopt.h`, `netdb.h`, `netinet/in.h`, `pthread.h`, `signal.h`, `stdbool.h`, `stdint.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/socket.h`, `sys/types.h`, `syslog.h`, `unistd.h`

# Function tables

### getstatus_client

Initialized at line 59 as `struct libafpclient`. Assigns:

* `log_enabled`: [getstatus_log_enabled](getstatus.c.md#getstatus_log_enabled)
* `log_for_client`: [stdout_log_for_client](../lib/log.c.md#stdout_log_for_client)

# Functions

### getstatus_log_enabled

```c
static int getstatus_log_enabled(void *priv, int loglevel)
```

Defined at lines 54 to 57.

Test whether afpgetstatus prints a message at a level.

Parameters:
* `priv`: unused
* `loglevel`: the message's level

Returns: 1 for a level at or above the one asked for, 0 otherwise

Calls: [loglevel_to_rank](../lib/utils.c.md#loglevel_to_rank)

Called through [`libafpclient::log_enabled`](../lib/client.h.md#struct-libafpclient) by: [log_for_clientf](../lib/log.c.md#log_for_clientf)

Uses file-scope variables: `log_min_rank`

Dispatched via: [getstatus_client](getstatus.c.md#getstatus_client)

### parse_afp_flags

```c
char ** parse_afp_flags(uint16_t flags, int *count)
```

Defined at lines 87 to 117.

Called by: [getstatus](getstatus.c.md#getstatus)

Uses file-scope variables: `flag_descriptions`

### draw_icon

```c
void draw_icon(int offset, char icon[])
```

Defined at lines 119 to 145.

Called by: [getstatus](getstatus.c.md#getstatus)

### getstatus

```c
static int getstatus(char *address_string, unsigned int port)
```

Defined at lines 155 to 321.

Print a server's status, and the volumes a guest sees there.

Parameters:
* `address_string`: the server's name or address
* `port`: the server's port

Returns: 0, or -1 when the server cannot be reached or the guest login fails

Calls: [afp_server_adopt_status](../lib/afp.c.md#afp_server_adopt_status), [afp_server_complete_connection](../lib/server.c.md#afp_server_complete_connection), [afp_server_connect](../lib/afp.c.md#afp_server_connect), [afp_server_init](../lib/afp.c.md#afp_server_init), [afp_server_logout](../lib/afp.c.md#afp_server_logout), [afp_server_probe](../lib/afp.c.md#afp_server_probe), [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_server_remove](../lib/afp.c.md#afp_server_remove), [draw_icon](getstatus.c.md#draw_icon), [parse_afp_flags](getstatus.c.md#parse_afp_flags), [uam_bitmap_to_string](../lib/uams_def.c.md#uam_bitmap_to_string)

Called by: [main](getstatus.c.md#main)

Uses file-scope variables: `show_icon`

### usage

```c
static void usage(void)
```

Defined at lines 323 to 332.

Called by: [main](getstatus.c.md#main)

### bail_out

```c
static void bail_out(int signum)
```

Defined at lines 334 to 338.

Called by: [main](getstatus.c.md#main)

### main

```c
int main(int argc, char *argv[])
```

Defined at lines 348 to 479.

Print the status of the server a URL or a name gives.

Parameters:
* `argc`: argument count
* `argv`: the options and the server

Returns: 0, or -1 when the arguments cannot be used or the server cannot be read

Calls: [afp_default_url](../lib/afp_url.c.md#afp_default_url), [afp_main_quick_startup](../lib/loop.c.md#afp_main_quick_startup), [afp_parse_url](../lib/afp_url.c.md#afp_parse_url), [bail_out](getstatus.c.md#bail_out), [getstatus](getstatus.c.md#getstatus), [init_uams](../lib/uams.c.md#init_uams), [libafpclient_register](../lib/client.c.md#libafpclient_register), [loglevel_to_rank](../lib/utils.c.md#loglevel_to_rank), [string_to_log_level](../lib/utils.c.md#string_to_log_level), [usage](getstatus.c.md#usage)

Uses file-scope variables: `getstatus_client`, `log_min_rank`, `show_icon`

# Macros

* Undocumented: `FLAG_COUNT`

# File-scope variables

`flag_descriptions`, `log_min_rank`, `show_icon`
