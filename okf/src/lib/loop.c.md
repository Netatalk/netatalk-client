---
type: C Source File
title: "lib/loop.c"
description: "The event loop: the servers' and clients' descriptors and signals."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/loop.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [compat.h](compat.h.md)
* [dsi.h](dsi.h.md)
* [utils.h](utils.h.md)
* System headers: `errno.h`, `fcntl.h`, `getopt.h`, `signal.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/time.h`, `time.h`, `unistd.h`

# Functions

### trigger_exit

```c
void trigger_exit(void)
```

Defined at lines 60 to 65.

Ask the loop to end, unless its ending has gone further.

The ending thread raises the state to 2 once it has run, so a later request leaves it there: lowered to 1, the loop would wait on a thread that has ended.

Called by: [process_exit](../daemon/commands.c.md#process_exit), [run_command](../fuse/commands.c.md#run_command), [start_fuse_thread](../fuse/commands.c.md#start_fuse_thread)

Uses file-scope variables: `exit_program`

### termination_handler

```c
void termination_handler(int signum)
```

Defined at lines 74 to 85.

Note a signal the loop catches.

SIGINT and SIGTERM end the loop; the wake-up only interrupts its wait.

Parameters:
* `signum`: the signal

Called by: [afp_main_loop](loop.c.md#afp_main_loop)

Uses file-scope variables: `exit_program`

### close_ended_descriptors

```c
static void close_ended_descriptors(void)
```

Defined at lines 104 to 113.

Close the descriptors left for the loop to close.

The caller holds rds_mutex.

Called by: [afp_main_loop](loop.c.md#afp_main_loop)

Uses file-scope variables: `closing`, `closing_count`

### add_fd

```c
static void add_fd(int fd)
```

Defined at lines 120 to 130.

Put a descriptor in the loop's set.

Parameters:
* `fd`: the descriptor

Called by: [add_fd_and_signal](loop.c.md#add_fd_and_signal), [afp_main_loop](loop.c.md#afp_main_loop)

Uses file-scope variables: `max_fd`, `rds`, `rds_mutex`

### rm_fd

```c
static void rm_fd(int fd)
```

Defined at lines 140 to 150.

Take a descriptor out of the loop's set.

The bound drops to one past the highest descriptor left, 0 for an empty set.

Parameters:
* `fd`: the descriptor

Called by: [rm_fd_and_signal](loop.c.md#rm_fd_and_signal), [rm_invalid_fds](loop.c.md#rm_invalid_fds)

Uses file-scope variables: `max_fd`, `rds`, `rds_mutex`

### rm_invalid_fds

```c
static int rm_invalid_fds(void)
```

Defined at lines 157 to 182.

Take the descriptors that are closed out of the loop's set.

Returns: how many it took out

Calls: [log_for_client](log.c.md#log_for_client), [rm_fd](loop.c.md#rm_fd)

Called by: [afp_main_loop](loop.c.md#afp_main_loop)

Uses file-scope variables: `max_fd`, `rds`, `rds_mutex`

### signal_main_thread

```c
void signal_main_thread(void)
```

Defined at lines 184 to 209. Declared in [lib/client.h](client.h.md).

Calls: [log_for_client](log.c.md#log_for_client)

Called by: [add_fd_and_signal](loop.c.md#add_fd_and_signal), [just_end_it_now](loop.c.md#just_end_it_now), [loop_close_descriptor](loop.c.md#loop_close_descriptor), [process_attach](../daemon/commands.c.md#process_attach), [process_connect](../daemon/commands.c.md#process_connect), [process_exit](../daemon/commands.c.md#process_exit), [process_mount](../fuse/commands.c.md#process_mount), [rm_fd_and_signal](loop.c.md#rm_fd_and_signal), [run_command](../fuse/commands.c.md#run_command), [start_fuse_thread](../fuse/commands.c.md#start_fuse_thread)

Uses file-scope variables: `main_thread`, `main_thread_valid`

### just_end_it_now

```c
void * just_end_it_now(void *other)
```

Defined at lines 212 to 227. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [signal_main_thread](loop.c.md#signal_main_thread)

Called by: [start_ending_thread](loop.c.md#start_ending_thread)

Calls through [`libafpclient::forced_ending_hook`](client.h.md#struct-libafpclient): [daemon_forced_ending_hook](../daemon/daemon.c.md#daemon_forced_ending_hook), [fuse_forced_ending_hook](../fuse/daemon.c.md#fuse_forced_ending_hook)

Uses file-scope variables: `ending`, `exit_program`

### start_ending_thread

```c
static void start_ending_thread(void)
```

Defined at lines 235 to 244.

Start the thread that ends the program, once.

Calls: [just_end_it_now](loop.c.md#just_end_it_now)

Called by: [afp_main_loop](loop.c.md#afp_main_loop), [deal_with_server_signals](loop.c.md#deal_with_server_signals)

Uses file-scope variables: `ending_thread`, `ending_thread_valid`

### add_fd_and_signal

```c
void add_fd_and_signal(int fd)
```

Defined at lines 246 to 273. Declared in [lib/afp_internal.h](afp_internal.h.md).

Calls: [add_fd](loop.c.md#add_fd), [log_for_client](log.c.md#log_for_client), [signal_main_thread](loop.c.md#signal_main_thread)

Called by: [afp_server_connect](afp.c.md#afp_server_connect), [continue_client_connection](../daemon/daemon_client.c.md#continue_client_connection), [daemon_scan_extra_fds](../daemon/daemon_client.c.md#daemon_scan_extra_fds)

Uses file-scope variables: `firsttime`, `max_fd`, `rds`

### rm_fd_and_signal

```c
void rm_fd_and_signal(int fd)
```

Defined at lines 275 to 279. Declared in [daemon/daemon.h](../daemon/daemon.h.md).

Calls: [rm_fd](loop.c.md#rm_fd), [signal_main_thread](loop.c.md#signal_main_thread)

Called by: [close_client_connection](../daemon/daemon_client.c.md#close_client_connection), [daemon_scan_extra_fds](../daemon/daemon_client.c.md#daemon_scan_extra_fds), [daemon_stop_listener](../daemon/daemon.c.md#daemon_stop_listener), [fuse_stop_listener](../fuse/daemon.c.md#fuse_stop_listener), [loop_close_descriptor](loop.c.md#loop_close_descriptor), [process_command](../daemon/commands.c.md#process_command)

### loop_close_descriptor

```c
void loop_close_descriptor(struct afp_server *s, int fd)
```

Defined at lines 293 to 308. Declared in [lib/afp_internal.h](afp_internal.h.md).

Close a descriptor taken from a server's connection.

Its callers call it as soon as they take the descriptor, which a peer's close may have made ready: it leaves the loop's set, so no pass of the loop but the one under way sees it with no server holding it. It is shut, and closed once a sender's frame on it ends; a running loop closes it, so a receive that loaded it reads the end, not the next connection's bytes.

Parameters:
* `s`: the server the descriptor was taken from
* `fd`: the descriptor

Calls: [afpc_dsi_end_sends](dsi.c.md#afpc_dsi_end_sends), [rm_fd_and_signal](loop.c.md#rm_fd_and_signal), [signal_main_thread](loop.c.md#signal_main_thread)

Called by: [afp_server_connect](afp.c.md#afp_server_connect), [disconnect_generation](loop.c.md#disconnect_generation)

Uses file-scope variables: `closing`, `closing_count`, `main_thread_valid`, `rds_mutex`

### disconnect_generation

```c
static void disconnect_generation(struct afp_server *s, unsigned int generation)
```

Defined at lines 319 to 350.

End a server's connection of a generation, from any thread.

A newer connection keeps its descriptor and state. Waiting requests of this or an older one fail with EIO even with no descriptor: nothing answers them.

Parameters:
* `s`: the server
* `generation`: the connection's generation

Calls: [afp_lock_server_list](afp.c.md#afp_lock_server_list), [afp_server_connection_generation](afp_internal.h.md#afp_server_connection_generation), [afp_unlock_server_list](afp.c.md#afp_unlock_server_list), [afpc_dsi_fail_request_queue](dsi.c.md#afpc_dsi_fail_request_queue), [loop_close_descriptor](loop.c.md#loop_close_descriptor)

Called by: [loop_disconnect](loop.c.md#loop_disconnect), [process_server_fds](loop.c.md#process_server_fds)

### loop_disconnect

```c
void loop_disconnect(struct afp_server *s)
```

Defined at lines 357 to 360. Declared in [lib/afp_internal.h](afp_internal.h.md).

End a server's current connection, from any thread.

Parameters:
* `s`: the server

Calls: [afp_server_connection_generation](afp_internal.h.md#afp_server_connection_generation), [disconnect_generation](loop.c.md#disconnect_generation)

Called by: [afp_server_remove](afp.c.md#afp_server_remove), [afp_server_suspend](afp.c.md#afp_server_suspend), [afpc_dsi_incoming_attention](dsi.c.md#afpc_dsi_incoming_attention), [afpc_dsi_incoming_closesession](dsi.c.md#afpc_dsi_incoming_closesession), [reconnect_held](afp.c.md#reconnect_held)

### process_server_fds

```c
static int process_server_fds(fd_set *set, int **onfd)
```

Defined at lines 373 to 426.

Receive from the first listed server whose descriptor is ready.

A server whose stream ends is disconnected and stays listed, so a later request can reconnect it.

Parameters:
* `set`: the ready descriptors
* `onfd`: receives the address of the served server's descriptor

Returns: 1 when a server was served, 0 when none was ready or its stream ended

Calls: [afp_lock_server_list](afp.c.md#afp_lock_server_list), [afp_server_hold](afp.c.md#afp_server_hold), [afp_server_release](afp.c.md#afp_server_release), [afp_unlock_server_list](afp.c.md#afp_unlock_server_list), [afpc_dsi_recv](dsi.c.md#afpc_dsi_recv), [disconnect_generation](loop.c.md#disconnect_generation), [get_server_base](afp.c.md#get_server_base), [log_for_client](log.c.md#log_for_client)

Called by: [afp_main_loop](loop.c.md#afp_main_loop)

### deal_with_server_signals

```c
static void deal_with_server_signals(void)
```

Defined at lines 428 to 433.

Calls: [start_ending_thread](loop.c.md#start_ending_thread)

Called by: [afp_main_loop](loop.c.md#afp_main_loop)

Uses file-scope variables: `exit_program`

### afp_wait_for_started_loop

```c
void afp_wait_for_started_loop(void)
```

Defined at lines 438 to 453. Declared in [lib/afp_internal.h](afp_internal.h.md).

Wait until the event loop has started.

Called by: [afp_main_quick_startup](loop.c.md#afp_main_quick_startup), [send_frame](dsi.c.md#send_frame)

Uses file-scope variables: `loop_started`, `loop_started_condition`, `loop_started_mutex`

### afp_main_quick_startup_thread

```c
static void * afp_main_quick_startup_thread(void *other)
```

Defined at lines 455 to 459.

Calls: [afp_main_loop](loop.c.md#afp_main_loop)

Called by: [afp_main_quick_startup](loop.c.md#afp_main_quick_startup)

### afp_main_quick_startup

```c
int afp_main_quick_startup(pthread_t *thread)
```

Defined at lines 471 to 486. Declared in [lib/afp_internal.h](afp_internal.h.md).

Start the loop on a thread of its own, and return once it runs.

The loop's start clears its descriptor set: the replies of a connection made before it would go unread.

Parameters:
* `thread`: receives the loop's thread, or NULL

Returns: 0, or -1 when the thread cannot start

Calls: [afp_main_quick_startup_thread](loop.c.md#afp_main_quick_startup_thread), [afp_wait_for_started_loop](loop.c.md#afp_wait_for_started_loop)

Called by: [ensure_transport_initialized](transport.c.md#ensure_transport_initialized), [list_authenticated_volumes](../fuse/client.c.md#list_authenticated_volumes), [main](../cmdline/getstatus.c.md#main)

### afp_main_loop

```c
int afp_main_loop(int command_fd)
```

Defined at lines 498 to 791. Declared in [lib/afp_internal.h](afp_internal.h.md).

Run the event loop until the program ends.

Reads every server's replies and, given a command socket, serves its clients.

Parameters:
* `command_fd`: the command socket, or -1

Returns: -1 once the loop ends

Calls: [add_fd](loop.c.md#add_fd), [afp_lock_server_list](afp.c.md#afp_lock_server_list), [afp_unlock_server_list](afp.c.md#afp_unlock_server_list), [afpc_dsi_sendtickle](dsi.c.md#afpc_dsi_sendtickle), [close_ended_descriptors](loop.c.md#close_ended_descriptors), [deal_with_server_signals](loop.c.md#deal_with_server_signals), [get_server_base](afp.c.md#get_server_base), [log_for_client](log.c.md#log_for_client), [process_server_fds](loop.c.md#process_server_fds), [rm_invalid_fds](loop.c.md#rm_invalid_fds), [start_ending_thread](loop.c.md#start_ending_thread), [termination_handler](loop.c.md#termination_handler)

Called by: [afp_main_quick_startup_thread](loop.c.md#afp_main_quick_startup_thread), [main](../daemon/daemon.c.md#main), [main](../fuse/daemon.c.md#main)

Calls through [`libafpclient::loop_started`](client.h.md#struct-libafpclient): no table assigns this field

Calls through [`libafpclient::scan_extra_fds`](client.h.md#struct-libafpclient): [daemon_scan_extra_fds](../daemon/daemon_client.c.md#daemon_scan_extra_fds), [fuse_scan_extra_fds](../fuse/commands.c.md#fuse_scan_extra_fds)

Uses file-scope variables: `ending_thread`, `ending_thread_valid`, `exit_program`, `loop_started`, `loop_started_condition`, `loop_started_mutex`, `main_thread`, `main_thread_valid`, `max_fd`, `rds`, `rds_mutex`

# Macros

* Undocumented: `SIGNAL_TO_USE`, `max`

# File-scope variables

`closing`, `closing_count`, `ending`, `ending_thread`, `ending_thread_valid`, `exit_program`, `firsttime`, `loop_started`, `loop_started_condition`, `loop_started_mutex`, `main_thread`, `main_thread_valid`, `max_fd`, `rds`, `rds_mutex`
