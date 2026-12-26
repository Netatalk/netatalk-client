---
type: C Source File
title: "daemon/daemon.c"
description: "afpsld's entry point: its options, its fork, its listener and its log"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/daemon/daemon.c"
tags: ["daemon"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [daemon](../daemon.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [commands.h](commands.h.md)
* [common/daemon_socket.h](../common/daemon_socket.h.md)
* [daemon.h](daemon.h.md)
* [lib/afp_internal.h](../lib/afp_internal.h.md)
* [lib/compat.h](../lib/compat.h.md)
* [lib/dsi.h](../lib/dsi.h.md)
* [lib/utils.h](../lib/utils.h.md)
* [stateless_ipc.h](stateless_ipc.h.md)
* System headers: `errno.h`, `fcntl.h`, `getopt.h`, `signal.h`, `stdarg.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/param.h`, `sys/socket.h`, `sys/types.h`, `sys/un.h`, `time.h`, `unistd.h`, `utime.h`

# Function tables

### client

Initialized at line 223 as `struct libafpclient`. Assigns:

* `forced_ending_hook`: [daemon_forced_ending_hook](daemon.c.md#daemon_forced_ending_hook)
* `log_enabled`: [daemon_log_enabled](daemon.c.md#daemon_log_enabled)
* `log_for_client`: [daemon_log_for_client](daemon.c.md#daemon_log_for_client)
* `scan_extra_fds`: [daemon_scan_extra_fds](daemon_client.c.md#daemon_scan_extra_fds)
* `unmount_volume`: [daemon_unmount_volume](daemon.c.md#daemon_unmount_volume)

# Functions

### get_debug_mode

```c
int get_debug_mode(void)
```

Defined at lines 61 to 64.

Uses file-scope variables: `debug_mode`

### daemon_set_log_method

```c
static void daemon_set_log_method(int new_method)
```

Defined at lines 66 to 69.

Called by: [main](daemon.c.md#main)

Uses file-scope variables: `daemon_log_method`

### daemon_set_log_level

```c
static void daemon_set_log_level(int loglevel)
```

Defined at lines 71 to 74.

Calls: [loglevel_to_rank](../lib/utils.c.md#loglevel_to_rank)

Called by: [main](daemon.c.md#main)

Uses file-scope variables: `daemon_log_min_rank`

### daemon_log_enabled

```c
static int daemon_log_enabled(void *priv, int loglevel)
```

Defined at lines 87 to 90.

Test whether afpsld keeps a message at a level.

A client's message goes to the client at every level, which its own front end filters.

Parameters:
* `priv`: the client the message is for, or NULL
* `loglevel`: the message's level

Returns: 1 for a client's message, and for a level at or above the daemon's, 0 otherwise

Calls: [loglevel_to_rank](../lib/utils.c.md#loglevel_to_rank)

Called through [`libafpclient::log_enabled`](../lib/client.h.md#struct-libafpclient) by: [log_for_clientf](../lib/log.c.md#log_for_clientf)

Uses file-scope variables: `daemon_log_min_rank`

Dispatched via: [client](daemon.c.md#client)

### daemon_log_for_client

```c
static void daemon_log_for_client(void *priv, enum logtypes logtype, int loglevel, const char *message)
```

Defined at lines 100 to 148.

Add a message to its client's reply, or write it to afpsld's log.

Parameters:
* `priv`: the client the message is for, or NULL
* `logtype`: the message's type, unused
* `loglevel`: the message's level
* `message`: the message

Called through [`libafpclient::log_for_client`](../lib/client.h.md#struct-libafpclient) by: [log_for_clientf](../lib/log.c.md#log_for_clientf)

Uses file-scope variables: `daemon_log_method`

Dispatched via: [client](daemon.c.md#client)

### daemon_forced_ending_hook

```c
void daemon_forced_ending_hook(void)
```

Defined at lines 150 to 168.

Calls: [afp_unmount_volume](../lib/afp.c.md#afp_unmount_volume), [get_server_base](../lib/afp.c.md#get_server_base), [log_for_client](../lib/log.c.md#log_for_client), [remove_all_clients](daemon_client.c.md#remove_all_clients)

Called through [`libafpclient::forced_ending_hook`](../lib/client.h.md#struct-libafpclient) by: [just_end_it_now](../lib/loop.c.md#just_end_it_now)

Dispatched via: [client](daemon.c.md#client)

### daemon_unmount_volume

```c
int daemon_unmount_volume(struct afp_volume *volume)
```

Defined at lines 170 to 179.

Called through [`libafpclient::unmount_volume`](../lib/client.h.md#struct-libafpclient) by: [afp_unmount_volume](../lib/afp.c.md#afp_unmount_volume)

Dispatched via: [client](daemon.c.md#client)

### startup_listener

```c
static int startup_listener(void)
```

Defined at lines 184 to 187.

Calls: [daemon_socket_create](../common/daemon_socket.c.md#daemon_socket_create)

Called by: [main](daemon.c.md#main)

Uses file-scope variables: `commandfilename`

### close_commands

```c
void close_commands(int command_fd)
```

Defined at lines 189 to 192.

Calls: [daemon_socket_close](../common/daemon_socket.c.md#daemon_socket_close)

Called by: [daemon_stop_listener](daemon.c.md#daemon_stop_listener)

Uses file-scope variables: `commandfilename`

### daemon_stop_listener

```c
void daemon_stop_listener(void)
```

Defined at lines 201 to 210.

Unlink and close the listener, once.

An exit retires it before it answers, so a client that comes after the answer finds no daemon and starts one, where the daemon that is ending would accept it and then drop it.

Calls: [close_commands](daemon.c.md#close_commands), [rm_fd_and_signal](../lib/loop.c.md#rm_fd_and_signal)

Called by: [main](daemon.c.md#main), [process_exit](commands.c.md#process_exit)

Uses file-scope variables: `command_fd_global`

### usage

```c
static void usage(void)
```

Defined at lines 212 to 221.

Called by: [main](daemon.c.md#main)

### daemon_register_afpclient

```c
static int daemon_register_afpclient(void)
```

Defined at lines 231 to 235.

Calls: [libafpclient_register](../lib/client.c.md#libafpclient_register)

Called by: [main](daemon.c.md#main)

Uses file-scope variables: `client`

### main

```c
int main(int argc, char *argv[])
```

Defined at lines 246 to 395.

Start afpsld, the daemon that afpcmd and afpc sl talk to.

Parameters:
* `argc`: argument count
* `argv`: the options

Returns: 0 once the daemon ends or has gone into the background, or -1 for -h, an unknown option or log level, or a daemon that cannot start

Calls: [afp_main_loop](../lib/loop.c.md#afp_main_loop), [afp_set_auto_disconnect_on_unmount](../lib/afp.c.md#afp_set_auto_disconnect_on_unmount), [daemon_client_start_heartbeats](daemon_client.c.md#daemon_client_start_heartbeats), [daemon_register_afpclient](daemon.c.md#daemon_register_afpclient), [daemon_set_log_level](daemon.c.md#daemon_set_log_level), [daemon_set_log_method](daemon.c.md#daemon_set_log_method), [daemon_stop_listener](daemon.c.md#daemon_stop_listener), [init_uams](../lib/uams.c.md#init_uams), [log_for_client](../lib/log.c.md#log_for_client), [startup_listener](daemon.c.md#startup_listener), [string_to_log_level](../lib/utils.c.md#string_to_log_level), [usage](daemon.c.md#usage)

Uses file-scope variables: `command_fd_global`, `commandfilename`, `debug_mode`

# Macros

* Undocumented: `MAX_ERROR_LEN`, `STATUS_LEN`

# File-scope variables

`command_fd_global`, `commandfilename`, `daemon_log_method`, `daemon_log_min_rank`, `debug_mode`
