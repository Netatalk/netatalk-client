---
type: C Source File
title: "daemon/daemon_client.c"
description: "afpsld's client connections: pool, hand-over, answers and heartbeats"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/daemon/daemon_client.c"
tags: ["daemon"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [daemon](../daemon.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [commands.h](commands.h.md)
* [daemon.h](daemon.h.md)
* [daemon_client.h](daemon_client.h.md)
* [lib/afp_internal.h](../lib/afp_internal.h.md)
* [lib/client.h](../lib/client.h.md)
* [lib/codepage.h](../lib/codepage.h.md)
* [lib/compat.h](../lib/compat.h.md)
* [lib/dsi.h](../lib/dsi.h.md)
* [lib/mapping.h](../lib/mapping.h.md)
* [lib/uam_registry.h](../lib/uam_registry.h.md)
* [lib/utils.h](../lib/utils.h.md)
* [stateless_ipc.h](stateless_ipc.h.md)
* System headers: `errno.h`, `fcntl.h`, `getopt.h`, `signal.h`, `stdarg.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/socket.h`, `sys/time.h`, `sys/un.h`, `time.h`, `unistd.h`, `utime.h`

# Functions

### reset_client_request

```c
static void reset_client_request(struct daemon_client *c)
```

Defined at lines 56 to 66.

Called by: [close_client_connection](daemon_client.c.md#close_client_connection), [continue_client_connection](daemon_client.c.md#continue_client_connection), [remove_all_clients](daemon_client.c.md#remove_all_clients), [remove_client](daemon_client.c.md#remove_client)

### remove_client

```c
int remove_client(struct daemon_client **toremove)
```

Defined at lines 68 to 97.

Calls: [reset_client_request](daemon_client.c.md#reset_client_request)

Called by: [close_client_connection](daemon_client.c.md#close_client_connection), [continue_client_connection](daemon_client.c.md#continue_client_connection), [daemon_scan_extra_fds](daemon_client.c.md#daemon_scan_extra_fds)

Uses file-scope variables: `client_pool`, `client_pool_mutex`

### remove_all_clients

```c
void remove_all_clients(void)
```

Defined at lines 99 to 114.

Calls: [reset_client_request](daemon_client.c.md#reset_client_request)

Called by: [daemon_forced_ending_hook](daemon.c.md#daemon_forced_ending_hook)

Uses file-scope variables: `client_pool`, `client_pool_mutex`

### continue_client_connection

```c
int continue_client_connection(struct daemon_client *c)
```

Defined at lines 117 to 128.

Calls: [add_fd_and_signal](../lib/loop.c.md#add_fd_and_signal), [remove_client](daemon_client.c.md#remove_client), [reset_client_request](daemon_client.c.md#reset_client_request)

Called by: [finish_response](commands.c.md#finish_response)

### close_client_connection

```c
int close_client_connection(struct daemon_client *c)
```

Defined at lines 139 to 153.

End a client's connection and free its slot.

The slot is free before the connection closes, so an exit the client sends once it has seen the close does not count it.

Parameters:
* `c`: the client

Returns: 0, or -1 for no client

Calls: [remove_client](daemon_client.c.md#remove_client), [reset_client_request](daemon_client.c.md#reset_client_request), [rm_fd_and_signal](../lib/loop.c.md#rm_fd_and_signal)

Called by: [finish_response](commands.c.md#finish_response), [process_command_thread](commands.c.md#process_command_thread), [send_desktop_data_response](commands.c.md#send_desktop_data_response), [send_metadata_response](commands.c.md#send_metadata_response)

### add_client

```c
static int add_client(int fd)
```

Defined at lines 166 to 194.

Take a connection the listener accepted into the client pool.

Parameters:
* `fd`: the connection

Returns: 0, -1 when every slot is taken, or -2 once the last client's exit has closed the pool

Called by: [daemon_scan_extra_fds](daemon_client.c.md#daemon_scan_extra_fds)

Uses file-scope variables: `client_pool`, `client_pool_mutex`, `pool_closed`

### process_client_fds

```c
static int process_client_fds(fd_set *set, int max_fd, struct daemon_client **found)
```

Defined at lines 202 to 239.

Calls: [process_command](commands.c.md#process_command)

Called by: [daemon_scan_extra_fds](daemon_client.c.md#daemon_scan_extra_fds)

Uses file-scope variables: `client_pool`, `client_pool_mutex`

### daemon_scan_extra_fds

```c
int daemon_scan_extra_fds(int command_fd, fd_set *set, int *max_fd)
```

Defined at lines 253 to 325.

Accept a connection on the listener, or read from the client whose connection is ready.

Parameters:
* `command_fd`: the listener
* `set`: the ready descriptors; a client's leaves it once read
* `max_fd`: one past the highest descriptor to watch

Returns: 0 after an accept, a refused one among them, 1 while a client's request is partly read, or -1 once its command has started or the client has gone

Calls: [add_client](daemon_client.c.md#add_client), [add_fd_and_signal](../lib/loop.c.md#add_fd_and_signal), [log_for_client](../lib/log.c.md#log_for_client), [process_client_fds](daemon_client.c.md#process_client_fds), [remove_client](daemon_client.c.md#remove_client), [rm_fd_and_signal](../lib/loop.c.md#rm_fd_and_signal)

Called through [`libafpclient::scan_extra_fds`](../lib/client.h.md#struct-libafpclient) by: [afp_main_loop](../lib/loop.c.md#afp_main_loop)

Dispatched via: [client](daemon.c.md#client)

### send_command

```c
int send_command(struct daemon_client *c, unsigned int len, const char *data)
```

Defined at lines 327 to 401.

Calls: [log_for_client](../lib/log.c.md#log_for_client)

Called by: [process_attach](commands.c.md#process_attach), [process_changepw](commands.c.md#process_changepw), [process_chmod](commands.c.md#process_chmod), [process_close](commands.c.md#process_close), [process_connect](commands.c.md#process_connect), [process_copy](commands.c.md#process_copy), [process_creat](commands.c.md#process_creat), [process_desktop_code](commands.c.md#process_desktop_code), [process_desktop_set_comment](commands.c.md#process_desktop_set_comment), [process_detach](commands.c.md#process_detach), [process_disconnect](commands.c.md#process_disconnect), [process_exit](commands.c.md#process_exit), [process_getvolid](commands.c.md#process_getvolid), [process_getvols](commands.c.md#process_getvols), [process_hello](commands.c.md#process_hello), [process_mkdir](commands.c.md#process_mkdir), [process_open](commands.c.md#process_open), [process_readdir](commands.c.md#process_readdir), [process_rename](commands.c.md#process_rename), [process_rmdir](commands.c.md#process_rmdir), [process_serverinfo](commands.c.md#process_serverinfo), [process_stat](commands.c.md#process_stat), [process_statfs](commands.c.md#process_statfs), [process_status](commands.c.md#process_status), [process_truncate](commands.c.md#process_truncate), [process_unlink](commands.c.md#process_unlink), [process_utime](commands.c.md#process_utime), [process_write](commands.c.md#process_write), [send_desktop_data_response](commands.c.md#send_desktop_data_response), [send_metadata_response](commands.c.md#send_metadata_response)

Uses file-scope variables: `client_pool_mutex`

Mentioned in the documentation of: [finish_response](commands.c.md#finish_response)

### daemon_client_command_started

```c
void daemon_client_command_started(struct daemon_client *c)
```

Defined at lines 409 to 414.

Count a client's command as running, so that its client gets the heartbeats its hello asked for until the answer.

Parameters:
* `c`: the client, whose command thread has started

Called by: [process_command_thread](commands.c.md#process_command_thread)

Uses file-scope variables: `client_pool_mutex`

### send_heartbeats

```c
static void send_heartbeats(void)
```

Defined at lines 422 to 452.

Tell each client whose command runs that it still does.

A send never waits. A frame the socket takes in part ends the connection, as the rest of it would garble the answer.

Called by: [heartbeat_thread](daemon_client.c.md#heartbeat_thread)

Uses file-scope variables: `client_pool`, `client_pool_mutex`

### heartbeat_thread

```c
static void * heartbeat_thread(void *arg)
```

Defined at lines 460 to 470.

Send the heartbeats every AFPSL_IPC_HEARTBEAT_SECONDS.

Parameters:
* `arg`: unused

Returns: NULL once a sleep fails other than by a signal

Calls: [send_heartbeats](daemon_client.c.md#send_heartbeats)

Called by: [daemon_client_start_heartbeats](daemon_client.c.md#daemon_client_start_heartbeats)

### daemon_client_start_heartbeats

```c
int daemon_client_start_heartbeats(void)
```

Defined at lines 477 to 487.

Start the thread that sends the heartbeats of running commands.

Returns: 0, or -1 when the thread cannot start

Calls: [heartbeat_thread](daemon_client.c.md#heartbeat_thread)

Called by: [main](daemon.c.md#main)

### daemon_client_last_exit

```c
int daemon_client_last_exit(void)
```

Defined at lines 497 to 513.

Say whether an exit's client is the daemon's last, which closes the pool to the connections the listener accepts after.

Exits run one at a time, so the last one counts itself alone.

Returns: 1 for the last client, or 0

Called by: [process_exit](commands.c.md#process_exit)

Uses file-scope variables: `client_pool`, `client_pool_mutex`, `pool_closed`

# File-scope variables

`client_pool`, `client_pool_mutex`, `pool_closed`
