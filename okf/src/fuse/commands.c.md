---
type: C Source File
title: "fuse/commands.c"
description: "A mount daemon's commands, and the threads of its FUSE mounts."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/fuse/commands.c"
tags: ["fuse"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [fuse](../fuse.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [daemon.h](daemon.h.md)
* [fuse_error.h](fuse_error.h.md)
* [fuse_fs.h](fuse_fs.h.md)
* [fuse_ipc.h](fuse_ipc.h.md)
* [lib/afp_internal.h](../lib/afp_internal.h.md)
* [lib/client.h](../lib/client.h.md)
* [lib/codepage.h](../lib/codepage.h.md)
* [lib/compat.h](../lib/compat.h.md)
* [lib/dsi.h](../lib/dsi.h.md)
* [lib/mapping.h](../lib/mapping.h.md)
* [lib/uam_registry.h](../lib/uam_registry.h.md)
* [lib/utils.h](../lib/utils.h.md)
* System headers: `errno.h`, `fcntl.h`, `fuse.h`, `getopt.h`, `signal.h`, `stdint.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/socket.h`, `sys/time.h`, `time.h`, `unistd.h`

# Function tables

### client

Initialized at line 1232 as `struct libafpclient`. Assigns:

* `forced_ending_hook`: [fuse_forced_ending_hook](daemon.c.md#fuse_forced_ending_hook)
* `log_enabled`: [fuse_log_enabled](commands.c.md#fuse_log_enabled)
* `log_for_client`: [fuse_log_for_client](commands.c.md#fuse_log_for_client)
* `scan_extra_fds`: [fuse_scan_extra_fds](commands.c.md#fuse_scan_extra_fds)
* `unmount_volume`: [fuse_unmount_volume](daemon.c.md#fuse_unmount_volume)

# Functions

### ends_without_servers

```c
static int ends_without_servers(void)
```

Defined at lines 90 to 101.

Decide, under mount_mutex, whether a daemon with no server left ends.

A mount waiting for the lock keeps the daemon; one that takes it once the daemon is ending is refused.

Returns: 1 when the daemon ends, 0 when it stays or is already ending

Calls: [afp_get_auto_shutdown_on_unmount](../lib/afp.c.md#afp_get_auto_shutdown_on_unmount), [fuse_stop_listener](daemon.c.md#fuse_stop_listener), [get_server_base](../lib/afp.c.md#get_server_base)

Called by: [run_command](commands.c.md#run_command), [start_fuse_thread](commands.c.md#start_fuse_thread)

Uses file-scope variables: `daemon_ending`, `mounts_waiting`

### fuse_client_response_len

```c
static unsigned int fuse_client_response_len(struct afpfsd_client *c)
```

Defined at lines 108 to 118.

Called by: [fuse_client_append](commands.c.md#fuse_client_append), [fuse_client_append_line](commands.c.md#fuse_client_append_line), [run_command](commands.c.md#run_command)

### fuse_client_append

```c
static void fuse_client_append(struct afpfsd_client *c, const char *text)
```

Defined at lines 120 to 134.

Calls: [fuse_client_response_len](commands.c.md#fuse_client_response_len)

Called by: [fuse_client_append_line](commands.c.md#fuse_client_append_line), [process_status](commands.c.md#process_status)

### fuse_client_append_line

```c
static void fuse_client_append_line(struct afpfsd_client *c, const char *text)
```

Defined at lines 136 to 148.

Calls: [fuse_client_append](commands.c.md#fuse_client_append), [fuse_client_response_len](commands.c.md#fuse_client_response_len)

Called by: [fuse_log_for_client](commands.c.md#fuse_log_for_client)

### fuse_set_log_method

```c
void fuse_set_log_method(int new_method)
```

Defined at lines 150 to 153.

Called by: [main](daemon.c.md#main)

Uses file-scope variables: `fuse_log_method`

### fuse_set_log_level

```c
void fuse_set_log_level(int loglevel)
```

Defined at lines 155 to 158.

Calls: [loglevel_to_rank](../lib/utils.c.md#loglevel_to_rank)

Called by: [main](daemon.c.md#main)

Uses file-scope variables: `fuse_log_min_rank`

### fuse_scan_extra_fds

```c
static int fuse_scan_extra_fds(int command_fd, fd_set *set, int *max_fd)
```

Defined at lines 172 to 208.

Accept a ready connection and start a thread to answer its command.

A client that sends its command slowly or in parts holds its own thread, not this loop; one silent for COMMAND_WAIT_S seconds lets it go.

Parameters:
* `command_fd`: the listener
* `set`: the descriptors pselect() found ready
* `max_fd`: unused: no client joins the loop's set

Returns: 1 when a connection was taken, 0 otherwise

Calls: [process_command_thread](commands.c.md#process_command_thread)

Called through [`libafpclient::scan_extra_fds`](../lib/client.h.md#struct-libafpclient) by: [afp_main_loop](../lib/loop.c.md#afp_main_loop)

Dispatched via: [client](commands.c.md#client)

### fuse_log_enabled

```c
static int fuse_log_enabled(void *priv, int loglevel)
```

Defined at lines 217 to 220.

Test whether the daemon logs a message at a level.

Parameters:
* `priv`: unused
* `loglevel`: the message's level

Returns: 1 for a level at or above the daemon's, 0 otherwise

Calls: [loglevel_to_rank](../lib/utils.c.md#loglevel_to_rank)

Called through [`libafpclient::log_enabled`](../lib/client.h.md#struct-libafpclient) by: [log_for_clientf](../lib/log.c.md#log_for_clientf)

Uses file-scope variables: `fuse_log_min_rank`

Dispatched via: [client](commands.c.md#client)

### fuse_log_for_client

```c
static void fuse_log_for_client(void *priv, enum logtypes logtype, int loglevel, const char *message)
```

Defined at lines 230 to 247.

Add a message to its client's reply, or write it to the daemon's log.

Parameters:
* `priv`: the client the message is for, or NULL
* `logtype`: the message's type, unused
* `loglevel`: the message's level
* `message`: the message

Calls: [fuse_client_append_line](commands.c.md#fuse_client_append_line)

Called through [`libafpclient::log_for_client`](../lib/client.h.md#struct-libafpclient) by: [log_for_clientf](../lib/log.c.md#log_for_clientf)

Uses file-scope variables: `fuse_log_method`

Dispatched via: [client](commands.c.md#client)

### start_fuse_thread_release

```c
static void start_fuse_thread_release(struct start_fuse_thread_arg *arg)
```

Defined at lines 267 to 272.

Let go of a mount thread's argument, which the last holder frees.

Parameters:
* `arg`: the argument

Called by: [end_fuse_thread](commands.c.md#end_fuse_thread), [process_mount](commands.c.md#process_mount)

### end_fuse_thread

```c
static int end_fuse_thread(struct start_fuse_thread_arg *arg, int result, int error)
```

Defined at lines 282 to 296.

End a mount thread's start with its result and let go of its argument.

Parameters:
* `arg`: the thread's argument
* `result`: the thread's result
* `error`: the errno that goes with it

Returns: 1 when the command has stopped waiting for the start

Calls: [start_fuse_thread_release](commands.c.md#start_fuse_thread_release)

Called by: [start_fuse_thread](commands.c.md#start_fuse_thread)

### fsname_remove_commas

```c
static void fsname_remove_commas(char *fsname)
```

Defined at lines 301 to 315.

Called by: [start_fuse_thread](commands.c.md#start_fuse_thread)

### fsname_escape_commas

```c
static char * fsname_escape_commas(char *fsnameold)
```

Defined at lines 317 to 334.

Called by: [start_fuse_thread](commands.c.md#start_fuse_thread)

### start_fuse_thread

```c
static void * start_fuse_thread(void *other)
```

Defined at lines 345 to 478.

Run a volume's FUSE mount until it ends.

[afp_init()](fuse_fs.c.md#afp_init) ends the start once the mount runs. The thread holds the server, which an external unmount removes, while it still uses the volume.

Parameters:
* `other`: the thread's argument, which the thread lets go of

Returns: NULL

Calls: [afp_detach_volume](../lib/afp.c.md#afp_detach_volume), [afp_fuse_main](fuse_fs.c.md#afp_fuse_main), [afp_server_release](../lib/afp.c.md#afp_server_release), [end_fuse_thread](commands.c.md#end_fuse_thread), [ends_without_servers](commands.c.md#ends_without_servers), [fsname_escape_commas](commands.c.md#fsname_escape_commas), [fsname_remove_commas](commands.c.md#fsname_remove_commas), [get_debug_mode](daemon.c.md#get_debug_mode), [log_for_client](../lib/log.c.md#log_for_client), [signal_main_thread](../lib/loop.c.md#signal_main_thread), [trigger_exit](../lib/loop.c.md#trigger_exit)

Called by: [process_mount](commands.c.md#process_mount)

Uses file-scope variables: `mount_mutex`

### volopen

```c
static int volopen(struct afpfsd_client *c, struct afp_volume *volume)
```

Defined at lines 480 to 492.

Calls: [afp_connect_volume](../lib/afp.c.md#afp_connect_volume), [log_for_client](../lib/log.c.md#log_for_client)

Called by: [mount_volume](commands.c.md#mount_volume)

### process_suspend

```c
static unsigned char process_suspend(struct afpfsd_client *c)
```

Defined at lines 502 to 529.

Suspend the session of a mount's server, for afpc fs suspend.

Parameters:
* `c`: the client, whose command names the mount point

Returns: AFPFSD_IPC_RESULT_OK, or AFPFSD_IPC_RESULT_ERROR for an unknown mount point or a failed suspend

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_server_suspend](../lib/afp.c.md#afp_server_suspend), [afp_volume_find_by_mountpoint_hold](../lib/afp.c.md#afp_volume_find_by_mountpoint_hold), [log_for_client](../lib/log.c.md#log_for_client)

Called by: [run_command](commands.c.md#run_command)

### afp_server_resume_loud

```c
static int afp_server_resume_loud(struct afpfsd_client *c, struct afp_server *s)
```

Defined at lines 532 to 546.

Calls: [afp_server_resume](../lib/afp.c.md#afp_server_resume), [log_for_client](../lib/log.c.md#log_for_client)

Called by: [process_resume](commands.c.md#process_resume)

### process_resume

```c
static unsigned char process_resume(struct afpfsd_client *c)
```

Defined at lines 556 to 590.

Resume the session of a mount's server, for afpc fs resume.

Parameters:
* `c`: the client, whose command names the mount point

Returns: AFPFSD_IPC_RESULT_OK, or AFPFSD_IPC_RESULT_ERROR for an unknown mount point, one that is not suspended, or a failed reconnect

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_server_resume_loud](commands.c.md#afp_server_resume_loud), [afp_volume_find_by_mountpoint_hold](../lib/afp.c.md#afp_volume_find_by_mountpoint_hold), [log_for_client](../lib/log.c.md#log_for_client)

Called by: [run_command](commands.c.md#run_command)

### process_unmount

```c
static unsigned char process_unmount(struct afpfsd_client *c)
```

Defined at lines 599 to 656.

Unmount the volume at a mount point, for afpc fs unmount.

Parameters:
* `c`: the client, whose command names the mount point

Returns: AFPFSD_IPC_RESULT_OK, or AFPFSD_IPC_RESULT_ERROR for an unknown mount point, a volume not mounted, or a failed unmount

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_unmount_volume](../lib/afp.c.md#afp_unmount_volume), [afp_volume_find_by_mountpoint_hold](../lib/afp.c.md#afp_volume_find_by_mountpoint_hold), [log_for_client](../lib/log.c.md#log_for_client)

Called by: [run_command](commands.c.md#run_command)

Uses file-scope variables: `mount_mutex`

### process_ping

```c
static unsigned char process_ping(struct afpfsd_client *c)
```

Defined at lines 658 to 663.

Calls: [log_for_client](../lib/log.c.md#log_for_client)

Called by: [run_command](commands.c.md#run_command)

### process_exit

```c
static unsigned char process_exit(struct afpfsd_client *c)
```

Defined at lines 665 to 670.

Calls: [log_for_client](../lib/log.c.md#log_for_client)

Called by: [run_command](commands.c.md#run_command)

### process_status

```c
static unsigned char process_status(struct afpfsd_client *c)
```

Defined at lines 679 to 716.

Answer a status command with the status of every server.

Parameters:
* `c`: the client, whose command is whole

Returns: AFPFSD_IPC_RESULT_OK, or AFPFSD_IPC_RESULT_ERROR when the header cannot be written

Calls: [afp_lock_server_list](../lib/afp.c.md#afp_lock_server_list), [afp_status_header](../lib/status.c.md#afp_status_header), [afp_status_server](../lib/status.c.md#afp_status_server), [afp_unlock_server_list](../lib/afp.c.md#afp_unlock_server_list), [fuse_client_append](commands.c.md#fuse_client_append), [get_server_base](../lib/afp.c.md#get_server_base)

Called by: [run_command](commands.c.md#run_command)

### check_mountpoint

```c
static int check_mountpoint(struct afpfsd_client *c, const char *mountpoint)
```

Defined at lines 728 to 788.

Check that a mount point and the FUSE device can take a mount.

libfuse serves /dev/fd/N, a mounted /dev/fuse descriptor, as is: the device need not exist. A dead daemon's mount there, foreground or not, is released.

Parameters:
* `c`: the client, told why a check fails
* `mountpoint`: the mount point

Returns: 0, or -1 once the client has been told why

Calls: [log_for_client](../lib/log.c.md#log_for_client), [release_dead_mount](daemon.c.md#release_dead_mount)

Called by: [process_mount](commands.c.md#process_mount)

### process_mount

```c
static int process_mount(struct afpfsd_client *c)
```

Defined at lines 797 to 1003.

Connect to a mount command's server and mount its volume.

Parameters:
* `c`: the client, whose command is whole

Returns: AFPFSD_IPC_RESULT_OK, also for a mount still starting when its wait ends, or AFPFSD_IPC_RESULT_ERROR

Calls: [afp_detect_mapping](../lib/users.c.md#afp_detect_mapping), [afp_server_full_connect](../lib/connect.c.md#afp_server_full_connect), [afp_server_hold](../lib/afp.c.md#afp_server_hold), [afp_server_logout](../lib/afp.c.md#afp_server_logout), [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_validate_username](../lib/utils.c.md#afp_validate_username), [afp_volume_find_by_mountpoint_hold](../lib/afp.c.md#afp_volume_find_by_mountpoint_hold), [check_mountpoint](commands.c.md#check_mountpoint), [fuse_result_to_string](fuse_error.c.md#fuse_result_to_string), [log_for_client](../lib/log.c.md#log_for_client), [mount_errno_to_string](fuse_error.c.md#mount_errno_to_string), [mount_volume](commands.c.md#mount_volume), [report_fuse_errors](fuse_error.c.md#report_fuse_errors), [server_still_valid](../lib/afp.c.md#server_still_valid), [signal_main_thread](../lib/loop.c.md#signal_main_thread), [something_is_mounted](../lib/afp.c.md#something_is_mounted), [start_fuse_thread](commands.c.md#start_fuse_thread), [start_fuse_thread_release](commands.c.md#start_fuse_thread_release)

Called by: [run_command](commands.c.md#run_command)

### run_command

```c
static void run_command(struct afpfsd_client *c)
```

Defined at lines 1011 to 1100.

Run a client's whole command and write its answer.

Parameters:
* `c`: the client

Calls: [afpfsd_ipc_write_all](fuse_ipc.c.md#afpfsd_ipc_write_all), [ends_without_servers](commands.c.md#ends_without_servers), [fuse_client_response_len](commands.c.md#fuse_client_response_len), [fuse_stop_listener](daemon.c.md#fuse_stop_listener), [log_for_client](../lib/log.c.md#log_for_client), [process_exit](commands.c.md#process_exit), [process_mount](commands.c.md#process_mount), [process_ping](commands.c.md#process_ping), [process_resume](commands.c.md#process_resume), [process_status](commands.c.md#process_status), [process_suspend](commands.c.md#process_suspend), [process_unmount](commands.c.md#process_unmount), [signal_main_thread](../lib/loop.c.md#signal_main_thread), [trigger_exit](../lib/loop.c.md#trigger_exit)

Called by: [process_command_thread](commands.c.md#process_command_thread)

Uses file-scope variables: `daemon_ending`, `mount_mutex`, `mounts_waiting`

### command_length

```c
static size_t command_length(unsigned char command)
```

Defined at lines 1108 to 1129.

Give a command's length: its command byte and its request.

Parameters:
* `command`: the command byte

Returns: the length, 1 for a command without a request or an unknown one

Called by: [read_command](commands.c.md#read_command)

### read_command

```c
static int read_command(struct afpfsd_client *c)
```

Defined at lines 1139 to 1150.

Read a client's command until it is whole.

Parameters:
* `c`: the client

Returns: 0 once the command is whole, -1 when the connection ends or fails first, or for a command [afpfsd_ipc_command_valid()](fuse_ipc.c.md#afpfsd_ipc_command_valid) refuses

Calls: [afpfsd_ipc_command_valid](fuse_ipc.c.md#afpfsd_ipc_command_valid), [afpfsd_ipc_read_all](fuse_ipc.c.md#afpfsd_ipc_read_all), [command_length](commands.c.md#command_length)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_command_thread

```c
static void * process_command_thread(void *other)
```

Defined at lines 1158 to 1169.

Read a client's command, run it, and end the connection.

Parameters:
* `other`: the struct [afpfsd_client](commands.c.md#struct-afpfsd_client), which the thread frees

Returns: NULL

Calls: [read_command](commands.c.md#read_command), [run_command](commands.c.md#run_command)

Called by: [fuse_scan_extra_fds](commands.c.md#fuse_scan_extra_fds)

### mount_volume

```c
static struct afp_volume * mount_volume(struct afpfsd_client *c, struct afp_server *server, char *volname, char *volpassword)
```

Defined at lines 1172 to 1229.

Calls: [afp_list_volnames](../lib/afp.c.md#afp_list_volnames), [find_volume_by_name](../lib/afp.c.md#find_volume_by_name), [log_for_client](../lib/log.c.md#log_for_client), [volopen](commands.c.md#volopen)

Called by: [process_mount](commands.c.md#process_mount)

### fuse_register_afpclient

```c
int fuse_register_afpclient(void)
```

Defined at lines 1240 to 1244.

Calls: [libafpclient_register](../lib/client.c.md#libafpclient_register)

Called by: [main](daemon.c.md#main)

# Types

### struct afpfsd_client

Defined at line 66.
* `char incoming_string`
* `char client_string`
* `int fd`

### struct start_fuse_thread_arg

Defined at line 249.
* `struct afp_volume * volume`
* `int fuse_result`
* `int fuse_errno`
* `int changeuid`
* `char fuse_options`
* `int holders`
* `int abandoned`

# Macros

* Undocumented: `AFPFSD_CLIENT_INCOMING_BUF`, `FUSE_DEVICE`, `fsoption_buf_len`, `mountstring_len`

# File-scope variables

`daemon_ending`, `fuse_log_method`, `fuse_log_min_rank`, `mount_mutex`, `mounts_waiting`
