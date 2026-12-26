---
type: C Source File
title: "fuse/daemon.c"
description: "The FUSE manager daemon and a mount's daemon."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/fuse/daemon.c"
tags: ["fuse"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [fuse](../fuse.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [commands.h](commands.h.md)
* [common/daemon_socket.h](../common/daemon_socket.h.md)
* [daemon.h](daemon.h.md)
* [fuse_ipc.h](fuse_ipc.h.md)
* [lib/afp_internal.h](../lib/afp_internal.h.md)
* [lib/dsi.h](../lib/dsi.h.md)
* [lib/utils.h](../lib/utils.h.md)
* System headers: `bsd/string.h`, `errno.h`, `fcntl.h`, `fuse.h`, `getopt.h`, `glob.h`, `limits.h`, `signal.h`, `stdio.h`, `stdlib.h`, `string.h`, `strings.h`, `sys/param.h`, `sys/socket.h`, `sys/stat.h`, `sys/time.h`, `sys/types.h`, `sys/un.h`, `sys/wait.h`, `time.h`, `unistd.h`

# Functions

### wake_signal_handler

```c
static void wake_signal_handler(int signum)
```

Defined at lines 68 to 71.

Called by: [install_fuse_wake_signal_handler](daemon.c.md#install_fuse_wake_signal_handler)

### install_fuse_wake_signal_handler

```c
static int install_fuse_wake_signal_handler(void)
```

Defined at lines 73 to 80.

Calls: [wake_signal_handler](daemon.c.md#wake_signal_handler)

Called by: [main](daemon.c.md#main)

### get_debug_mode

```c
int get_debug_mode(void)
```

Defined at lines 82 to 85.

Called by: [start_fuse_thread](commands.c.md#start_fuse_thread)

### fuse_stop_listener

```c
void fuse_stop_listener(void)
```

Defined at lines 87 to 98.

Calls: [close_commands](daemon.c.md#close_commands), [rm_fd_and_signal](../lib/loop.c.md#rm_fd_and_signal)

Called by: [ends_without_servers](commands.c.md#ends_without_servers), [fuse_forced_ending_hook](daemon.c.md#fuse_forced_ending_hook), [main](daemon.c.md#main), [run_command](commands.c.md#run_command)

### fuse_forced_ending_hook

```c
void fuse_forced_ending_hook(void)
```

Defined at lines 100 to 134.

Calls: [afp_server_hold](../lib/afp.c.md#afp_server_hold), [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_unmount_volume](../lib/afp.c.md#afp_unmount_volume), [fuse_stop_listener](daemon.c.md#fuse_stop_listener), [get_server_base](../lib/afp.c.md#get_server_base), [log_for_client](../lib/log.c.md#log_for_client), [sanitize_text](../lib/utils.c.md#sanitize_text)

Called through [`libafpclient::forced_ending_hook`](../lib/client.h.md#struct-libafpclient) by: [just_end_it_now](../lib/loop.c.md#just_end_it_now)

Dispatched via: [client](commands.c.md#client)

### fuse_unmount_volume

```c
int fuse_unmount_volume(struct afp_volume *volume)
```

Defined at lines 136 to 191.

Calls: [log_for_client](../lib/log.c.md#log_for_client), [sanitize_text](../lib/utils.c.md#sanitize_text)

Called through [`libafpclient::unmount_volume`](../lib/client.h.md#struct-libafpclient) by: [afp_unmount_volume](../lib/afp.c.md#afp_unmount_volume)

Dispatched via: [client](commands.c.md#client)

### startup_listener

```c
static int startup_listener(void)
```

Defined at lines 194 to 197.

Calls: [daemon_socket_create](../common/daemon_socket.c.md#daemon_socket_create)

Called by: [main](daemon.c.md#main), [run_manager_daemon](daemon.c.md#run_manager_daemon)

### close_commands

```c
void close_commands(int command_fd)
```

Defined at lines 199 to 202.

Calls: [daemon_socket_close](../common/daemon_socket.c.md#daemon_socket_close)

Called by: [fuse_stop_listener](daemon.c.md#fuse_stop_listener), [run_manager_daemon](daemon.c.md#run_manager_daemon)

### usage

```c
static void usage(void)
```

Defined at lines 204 to 216.

Called by: [main](daemon.c.md#main)

### remove_other_daemon

```c
static int remove_other_daemon(void)
```

Defined at lines 219 to 229.

Calls: [daemon_socket_cleanup_stale](../common/daemon_socket.c.md#daemon_socket_cleanup_stale), [log_for_client](../lib/log.c.md#log_for_client)

Called by: [main](daemon.c.md#main)

### append_text

```c
static int append_text(char *text, size_t size, int *pos, const char *src)
```

Defined at lines 258 to 285.

Called by: [connect_to_child_socket](daemon.c.md#connect_to_child_socket), [find_child_by_mountpoint](daemon.c.md#find_child_by_mountpoint), [handle_manager_command](daemon.c.md#handle_manager_command), [unmount_without_daemon](daemon.c.md#unmount_without_daemon)

### send_response

```c
static int send_response(int client_fd, char result, const void *data, size_t data_len)
```

Defined at lines 287 to 309.

Calls: [afpfsd_ipc_write_all](fuse_ipc.c.md#afpfsd_ipc_write_all)

Called by: [connect_to_child_socket](daemon.c.md#connect_to_child_socket), [find_child_by_mountpoint](daemon.c.md#find_child_by_mountpoint), [forward_child_response](daemon.c.md#forward_child_response), [handle_manager_command](daemon.c.md#handle_manager_command), [unmount_without_daemon](daemon.c.md#unmount_without_daemon)

### send_exit_to_socket

```c
static void send_exit_to_socket(const char *socket_path)
```

Defined at lines 312 to 345.

Calls: [afpfsd_ipc_write_all](fuse_ipc.c.md#afpfsd_ipc_write_all), [log_for_client](../lib/log.c.md#log_for_client)

Called by: [cleanup_all_children](daemon.c.md#cleanup_all_children)

### find_child_by_mountpoint

```c
static struct manager_child * find_child_by_mountpoint(const char *mountpoint, int client_fd)
```

Defined at lines 348 to 383.

Calls: [afp_status_header](../lib/status.c.md#afp_status_header), [append_text](daemon.c.md#append_text), [log_for_client](../lib/log.c.md#log_for_client), [sanitize_text](../lib/utils.c.md#sanitize_text), [send_response](daemon.c.md#send_response)

Called by: [handle_manager_command](daemon.c.md#handle_manager_command), [wait_for_mount_daemon](daemon.c.md#wait_for_mount_daemon)

Uses file-scope variables: `child_list`

### connect_to_child_socket

```c
static int connect_to_child_socket(const char *socket_path, const char *mountpoint, int client_fd)
```

Defined at lines 386 to 459.

Calls: [afp_status_header](../lib/status.c.md#afp_status_header), [append_text](daemon.c.md#append_text), [log_for_client](../lib/log.c.md#log_for_client), [sanitize_text](../lib/utils.c.md#sanitize_text), [send_response](daemon.c.md#send_response)

Called by: [handle_manager_command](daemon.c.md#handle_manager_command), [wait_for_mount_daemon](daemon.c.md#wait_for_mount_daemon)

### send_child_command

```c
static int send_child_command(int child_sock, unsigned char command, const void *request, size_t length)
```

Defined at lines 470 to 482.

Send a command and its request to a mount's daemon in one write.

Parameters:
* `child_sock`: connected socket of the mount's daemon
* `command`: the command byte
* `request`: the command's request
* `length`: bytes of request, up to a status request's length

Returns: 0, or -1 when the request is too long or the write fails

Calls: [afpfsd_ipc_write_all](fuse_ipc.c.md#afpfsd_ipc_write_all)

Called by: [handle_manager_command](daemon.c.md#handle_manager_command)

### forward_child_response

```c
static int forward_child_response(int child_sock, int client_fd)
```

Defined at lines 485 to 527.

Calls: [afpfsd_ipc_read_all](fuse_ipc.c.md#afpfsd_ipc_read_all), [log_for_client](../lib/log.c.md#log_for_client), [send_response](daemon.c.md#send_response)

Called by: [handle_manager_command](daemon.c.md#handle_manager_command)

### add_child

```c
static void add_child(pid_t pid, const char *socket_id, const char *mountpoint, const char *volumename)
```

Defined at lines 529 to 545.

Called by: [start_mount_daemon](daemon.c.md#start_mount_daemon)

Uses file-scope variables: `child_list`

### remove_child

```c
static void remove_child(pid_t pid)
```

Defined at lines 547 to 561.

Called by: [cleanup_all_children](daemon.c.md#cleanup_all_children), [reap_children](daemon.c.md#reap_children)

Uses file-scope variables: `child_list`

### release_mount

```c
static int release_mount(const char *path)
```

Defined at lines 572 to 597.

Detach the FUSE mount at a path.

On Linux a user unmounts through the setuid fusermount helper, lazily so a busy mount detaches at once; elsewhere a mount's owner may force it.

Parameters:
* `path`: the mount point

Returns: 0, or -1 when the mount stays

Called by: [release_dead_mount](daemon.c.md#release_dead_mount)

### mount_is_dead

```c
static int mount_is_dead(const char *path)
```

Defined at lines 613 to 652.

Test whether the mount at a path has lost its FUSE daemon.

The kernel answers ENOTCONN for a dead FUSE mount once it asks the daemon; Linux answers stat() from attributes cached for attr_timeout. A child asks, so a mount that never answers blocks only the child, which is killed, not waited for.

Parameters:
* `path`: the mount point

Returns: 1 for a dead mount, 0 otherwise

Called by: [release_dead_mount](daemon.c.md#release_dead_mount)

### release_dead_mount

```c
int release_dead_mount(const char *path)
```

Defined at lines 661 to 681.

Release the mount at a path when its daemon has ended.

Parameters:
* `path`: the mount point

Returns: 1 when a mount was released, 0 when none is dead there or the path does not answer, -1 when a dead mount stays

Calls: [log_for_client](../lib/log.c.md#log_for_client), [mount_is_dead](daemon.c.md#mount_is_dead), [release_mount](daemon.c.md#release_mount), [sanitize_text](../lib/utils.c.md#sanitize_text)

Called by: [check_mountpoint](commands.c.md#check_mountpoint), [handle_manager_command](daemon.c.md#handle_manager_command), [reap_children](daemon.c.md#reap_children), [unmount_without_daemon](daemon.c.md#unmount_without_daemon)

### reap_children

```c
static void reap_children(void)
```

Defined at lines 689 to 722.

Reap ended children; forget each daemon and release any mount it left.

Any child is reaped, so neither an unrecorded one nor an orphan that a manager running as a container's init adopts stays a zombie.

Calls: [log_for_client](../lib/log.c.md#log_for_client), [release_dead_mount](daemon.c.md#release_dead_mount), [remove_child](daemon.c.md#remove_child), [sanitize_text](../lib/utils.c.md#sanitize_text)

Called by: [run_manager_daemon](daemon.c.md#run_manager_daemon), [wait_for_children](daemon.c.md#wait_for_children), [wait_for_mount_daemon](daemon.c.md#wait_for_mount_daemon)

Uses file-scope variables: `child_list`

### wait_for_children

```c
static void wait_for_children(int limit_ms)
```

Defined at lines 732 to 742.

Wait until every recorded daemon has ended, or a time has passed.

Parameters:
* `limit_ms`: the longest wait, in milliseconds

Calls: [reap_children](daemon.c.md#reap_children)

Called by: [cleanup_all_children](daemon.c.md#cleanup_all_children)

Uses file-scope variables: `child_list`

### cleanup_all_children

```c
static void cleanup_all_children(void)
```

Defined at lines 749 to 799.

Ask every mount daemon to exit; stop the recorded ones that do not.

A recorded daemon that ends is reaped, and any mount it left released.

Calls: [remove_child](daemon.c.md#remove_child), [send_exit_to_socket](daemon.c.md#send_exit_to_socket), [wait_for_children](daemon.c.md#wait_for_children)

Called by: [run_manager_daemon](daemon.c.md#run_manager_daemon)

Uses file-scope variables: `child_list`

### start_mount_daemon

```c
static int start_mount_daemon(char *socket_id, const char *mountpoint, const char *volumename)
```

Defined at lines 811 to 845.

Start the daemon of a mount point and keep its record.

In the foreground the daemon keeps the pid that the manager waits for.

Parameters:
* `socket_id`: the socket the daemon listens on
* `mountpoint`: the mount point it serves
* `volumename`: the volume it mounts, or NULL

Returns: 0, or -1 when the fork fails

Calls: [add_child](daemon.c.md#add_child), [log_level_to_string](../lib/utils.c.md#log_level_to_string)

Called by: [handle_manager_command](daemon.c.md#handle_manager_command)

Uses file-scope variables: `current_log_level`, `current_log_method`

### unmount_without_daemon

```c
static int unmount_without_daemon(int client_fd, const char *mountpoint)
```

Defined at lines 856 to 882.

Answer an unmount of a mount point no daemon serves.

Only a dead mount is released; anything else there is not this client's.

Parameters:
* `client_fd`: connected socket of the client
* `mountpoint`: the mount point

Returns: 0, or -1 when the answer cannot be sent

Calls: [append_text](daemon.c.md#append_text), [release_dead_mount](daemon.c.md#release_dead_mount), [sanitize_text](../lib/utils.c.md#sanitize_text), [send_response](daemon.c.md#send_response)

Called by: [handle_manager_command](daemon.c.md#handle_manager_command)

### wait_for_mount_daemon

```c
static int wait_for_mount_daemon(const char *mountpoint)
```

Defined at lines 894 to 918.

Wait until a daemon of a mount point listens, or none is left.

A recorded daemon that does not listen is starting, or ending: one stops listening after its last unmount or a mount that left it no server.

Parameters:
* `mountpoint`: the mount point

Returns: 0 once no daemon of the mount point is left, 1 when one listens, -1 when one neither listens nor ends in time

Calls: [connect_to_child_socket](daemon.c.md#connect_to_child_socket), [find_child_by_mountpoint](daemon.c.md#find_child_by_mountpoint), [reap_children](daemon.c.md#reap_children)

Called by: [handle_manager_command](daemon.c.md#handle_manager_command)

### handle_manager_command

```c
static int handle_manager_command(int client_fd)
```

Defined at lines 930 to 1210.

Execute one command a client sends the FUSE manager.

Starts a daemon unless one serves the mount point, lists the mounts it spawned, forwards a mount's commands, and releases a dead daemon's mount.

Parameters:
* `client_fd`: connected socket of the client

Returns: 0, -1 when the exchange or the command fails, or -2 when the client asks the manager to exit

Calls: [afp_status_header](../lib/status.c.md#afp_status_header), [afpfsd_ipc_read_all](fuse_ipc.c.md#afpfsd_ipc_read_all), [afpfsd_ipc_write_all](fuse_ipc.c.md#afpfsd_ipc_write_all), [append_text](daemon.c.md#append_text), [connect_to_child_socket](daemon.c.md#connect_to_child_socket), [find_child_by_mountpoint](daemon.c.md#find_child_by_mountpoint), [forward_child_response](daemon.c.md#forward_child_response), [log_for_client](../lib/log.c.md#log_for_client), [release_dead_mount](daemon.c.md#release_dead_mount), [sanitize_text](../lib/utils.c.md#sanitize_text), [send_child_command](daemon.c.md#send_child_command), [send_response](daemon.c.md#send_response), [start_mount_daemon](daemon.c.md#start_mount_daemon), [unmount_without_daemon](daemon.c.md#unmount_without_daemon), [wait_for_mount_daemon](daemon.c.md#wait_for_mount_daemon)

Called by: [run_manager_daemon](daemon.c.md#run_manager_daemon)

Uses file-scope variables: `child_list`

### run_manager_daemon

```c
static int run_manager_daemon(void)
```

Defined at lines 1218 to 1288.

Run the manager, one client command at a time.

Returns: 0 once asked to exit or when its wait fails, or -1 when the listener cannot be made

Calls: [cleanup_all_children](daemon.c.md#cleanup_all_children), [close_commands](daemon.c.md#close_commands), [handle_manager_command](daemon.c.md#handle_manager_command), [log_for_client](../lib/log.c.md#log_for_client), [reap_children](daemon.c.md#reap_children), [sanitize_text](../lib/utils.c.md#sanitize_text), [startup_listener](daemon.c.md#startup_listener)

Called by: [main](daemon.c.md#main)

### go_background

```c
static int go_background(void)
```

Defined at lines 1298 to 1324.

Fork into the background, in a session of its own.

A terminal's signals then miss the daemon, and unless it logs to stdout, a pipe that $(mount_afpfs ...) reads to its end does not stay open.

Returns: 1 in the child, 0 in the parent or when the fork fails

Called by: [main](daemon.c.md#main)

Uses file-scope variables: `current_log_method`

### main

```c
int main(int argc, char *argv[])
```

Defined at lines 1334 to 1518.

Start afpfsd as the manager or as the daemon of a mount.

Parameters:
* `argc`: argument count
* `argv`: the options

Returns: 0, or -1 for a bad option, a failed start or another daemon on the socket; a background start returns 0 even if fork() fails

Calls: [afp_main_loop](../lib/loop.c.md#afp_main_loop), [afp_set_auto_shutdown_on_unmount](../lib/afp.c.md#afp_set_auto_shutdown_on_unmount), [fuse_register_afpclient](commands.c.md#fuse_register_afpclient), [fuse_set_log_level](commands.c.md#fuse_set_log_level), [fuse_set_log_method](commands.c.md#fuse_set_log_method), [fuse_stop_listener](daemon.c.md#fuse_stop_listener), [go_background](daemon.c.md#go_background), [init_uams](../lib/uams.c.md#init_uams), [install_fuse_wake_signal_handler](daemon.c.md#install_fuse_wake_signal_handler), [log_for_client](../lib/log.c.md#log_for_client), [remove_other_daemon](daemon.c.md#remove_other_daemon), [run_manager_daemon](daemon.c.md#run_manager_daemon), [startup_listener](daemon.c.md#startup_listener), [string_to_log_level](../lib/utils.c.md#string_to_log_level), [usage](daemon.c.md#usage)

Uses file-scope variables: `current_log_level`, `current_log_method`

# Types

### struct manager_child

Defined at line 232.
* `pid_t pid`
* `char socket_id`
* `char mountpoint`
* `char volumename`
* `struct manager_child * next`

# Macros

* Undocumented: `EXIT_WAIT_MS`, `FUSERMOUNT`, `MANAGER_SWEEP_USEC`, `PROBE_WAIT_MS`, `SPAWN_WAIT_LIMIT_MS`, `SPAWN_WAIT_STEP_MS`

# File-scope variables

`child_list`, `command_fd_global`, `commandfilename`, `current_log_level`, `current_log_method`, `debug_mode`
