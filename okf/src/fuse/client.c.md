---
type: C Source File
title: "fuse/client.c"
description: "afpc fs and mount_afpfs, the command-line clients of afpfsd"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/fuse/client.c"
tags: ["fuse"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [fuse](../fuse.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [controller_fs.h](../control/controller_fs.h.md)
* [discovery/client/discover.h](../discovery/client/discover.h.md)
* [fuse_ipc.h](fuse_ipc.h.md)
* [lib/afp_internal.h](../lib/afp_internal.h.md)
* [lib/client.h](../lib/client.h.md)
* [lib/compat.h](../lib/compat.h.md)
* [lib/mapping.h](../lib/mapping.h.md)
* [lib/uam_registry.h](../lib/uam_registry.h.md)
* [lib/utils.h](../lib/utils.h.md)
* System headers: `bsd/string.h`, `errno.h`, `getopt.h`, `grp.h`, `libgen.h`, `limits.h`, `poll.h`, `signal.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/param.h`, `sys/socket.h`, `sys/stat.h`, `sys/types.h`, `sys/un.h`, `sys/wait.h`, `time.h`, `unistd.h`

# Function tables

### client

Initialized at line 117 as `struct libafpclient`. Assigns:

* `log_enabled`: [client_log_enabled](client.c.md#client_log_enabled)
* `log_for_client`: [stdout_log_for_client](../lib/log.c.md#stdout_log_for_client)

# Functions

### clear_outgoing_mount_url_path

```c
static void clear_outgoing_mount_url_path(void)
```

Defined at lines 92 to 103.

Calls: [afpc_path_clear](../lib/path.c.md#afpc_path_clear)

Called by: [afpc_fs_run](client.c.md#afpc_fs_run), [handle_mount_afpfs](client.c.md#handle_mount_afpfs)

Uses file-scope variables: `outgoing_buffer`, `outgoing_len`

### client_log_enabled

```c
static int client_log_enabled(void *priv, int loglevel)
```

Defined at lines 112 to 115.

Test whether afpc prints a message at a level.

Parameters:
* `priv`: unused
* `loglevel`: the message's level

Returns: 1 for a level at or above afpc's, 0 otherwise

Calls: [loglevel_to_rank](../lib/utils.c.md#loglevel_to_rank)

Called through [`libafpclient::log_enabled`](../lib/client.h.md#struct-libafpclient) by: [log_for_clientf](../lib/log.c.md#log_for_clientf)

Uses file-scope variables: `client_log_min_rank`

Dispatched via: [client](client.c.md#client)

### sigchld_handler

```c
static void sigchld_handler(int sig)
```

Defined at lines 131 to 140.

Called by: [start_manager_daemon](client.c.md#start_manager_daemon)

### exec_afpfsd

```c
static _Noreturn void exec_afpfsd(char *argv[])
```

Defined at lines 147 to 199.

Exec afpfsd in this process.

Parameters:
* `argv`: afpfsd's arguments, its name first

Called by: [start_foreground_daemon](client.c.md#start_foreground_daemon), [start_manager_daemon](client.c.md#start_manager_daemon)

Uses file-scope variables: `thisbin`

### start_manager_daemon

```c
static int start_manager_daemon(void)
```

Defined at lines 206 to 242.

Start the manager, which goes into the background as it starts.

Returns: 0

Calls: [exec_afpfsd](client.c.md#exec_afpfsd), [sigchld_handler](client.c.md#sigchld_handler)

Called by: [manager_connect](client.c.md#manager_connect)

Uses file-scope variables: `changegid`, `changeuid`, `gid`, `uid`

### connect_socket

```c
static int connect_socket(const char *path)
```

Defined at lines 254 to 281.

Connect to the socket of a daemon.

Parameters:
* `path`: the socket

Returns: the connected socket, or -1 with errno set

Called by: [connect_starting_socket](client.c.md#connect_starting_socket), [daemon_connect](client.c.md#daemon_connect), [manager_connect](client.c.md#manager_connect), [start_foreground_daemon](client.c.md#start_foreground_daemon), [unmount_foreground](client.c.md#unmount_foreground)

### connect_starting_socket

```c
static int connect_starting_socket(const char *path)
```

Defined at lines 290 to 302.

Connect to the socket of a daemon that is starting.

Parameters:
* `path`: the socket

Returns: the connected socket, or -1 with errno set when the daemon does not listen within CONNECT_RETRY_LIMIT_MS

Calls: [connect_socket](client.c.md#connect_socket)

Called by: [daemon_connect](client.c.md#daemon_connect), [manager_connect](client.c.md#manager_connect), [start_foreground_daemon](client.c.md#start_foreground_daemon)

### manager_connect

```c
static int manager_connect(void)
```

Defined at lines 309 to 328.

Connect to the manager, starting it when none listens.

Returns: the connected socket, or -1

Calls: [connect_socket](client.c.md#connect_socket), [connect_starting_socket](client.c.md#connect_starting_socket), [get_daemon_filename](client.c.md#get_daemon_filename), [start_manager_daemon](client.c.md#start_manager_daemon)

Called by: [daemon_connect](client.c.md#daemon_connect), [start_afpfsd](client.c.md#start_afpfsd)

### start_afpfsd

```c
static int start_afpfsd(const char *mountpoint, const char *volumename)
```

Defined at lines 339 to 384.

Ask the manager to start the daemon of a mount point.

The manager starts none when one already serves the mount point.

Parameters:
* `mountpoint`: the mount point
* `volumename`: the volume the mount names, or NULL

Returns: 0 once the manager has answered yes, or -1

Calls: [afpfsd_ipc_read_all](fuse_ipc.c.md#afpfsd_ipc_read_all), [afpfsd_ipc_write_all](fuse_ipc.c.md#afpfsd_ipc_write_all), [get_daemon_filename](client.c.md#get_daemon_filename), [manager_connect](client.c.md#manager_connect), [wait_readable](client.c.md#wait_readable)

Called by: [daemon_connect](client.c.md#daemon_connect)

### get_daemon_filename

```c
static void get_daemon_filename(char *filename, size_t size, const char *mountpoint)
```

Defined at lines 389 to 406.

Called by: [daemon_connect](client.c.md#daemon_connect), [manager_connect](client.c.md#manager_connect), [start_afpfsd](client.c.md#start_afpfsd), [start_foreground_daemon](client.c.md#start_foreground_daemon)

Uses file-scope variables: `uid`

### daemon_connect

```c
static int daemon_connect(const char *mountpoint, const char *volumename, unsigned char command)
```

Defined at lines 420 to 450.

Connect to the daemon a command goes to.

With no daemon listening at the mount point, a mount has the manager start one, and another command goes to the manager, where an unmount releases a dead mount.

Parameters:
* `mountpoint`: the mount point, or NULL
* `volumename`: the volume a mount names, or NULL
* `command`: the command byte

Returns: the connected socket, or -1

Calls: [connect_socket](client.c.md#connect_socket), [connect_starting_socket](client.c.md#connect_starting_socket), [get_daemon_filename](client.c.md#get_daemon_filename), [manager_connect](client.c.md#manager_connect), [start_afpfsd](client.c.md#start_afpfsd)

Called by: [afpc_fs_run](client.c.md#afpc_fs_run)

### stop_foreground

```c
static void stop_foreground(int sig)
```

Defined at lines 459 to 470.

Take a signal that ends a mount in the foreground.

[wait_foreground_daemon()](client.c.md#wait_foreground_daemon) acts on the first, asking the daemon to unmount.

Parameters:
* `sig`: the signal, SIGINT, SIGQUIT, SIGTERM or SIGHUP

Called by: [start_foreground_daemon](client.c.md#start_foreground_daemon)

Uses file-scope variables: `foreground_child`, `foreground_stops`

### wake_for_child

```c
static void wake_for_child(int sig)
```

Defined at lines 477 to 480.

Take SIGCHLD, which wakes the wait for a daemon in the foreground.

Parameters:
* `sig`: the signal

Called by: [start_foreground_daemon](client.c.md#start_foreground_daemon)

### daemon_listens

```c
static int daemon_listens(int fd)
```

Defined at lines 489 to 500.

Wait for a foreground daemon's byte on its ready pipe.

Parameters:
* `fd`: the pipe's read end

Returns: 1 once the daemon listens, 0 when it ended without listening or did not listen within CONNECT_RETRY_LIMIT_MS

Called by: [start_foreground_daemon](client.c.md#start_foreground_daemon)

### start_foreground_daemon

```c
static int start_foreground_daemon(const char *mountpoint)
```

Defined at lines 511 to 596.

Start a mount point's daemon as a child of afpc and connect to it.

The daemon inherits afpc's descriptors, the one a /dev/fd/N mount point names among them, and logs where afpc writes.

Parameters:
* `mountpoint`: the mount point

Returns: the connected socket, or -1 once any daemon it started has ended

Calls: [connect_socket](client.c.md#connect_socket), [connect_starting_socket](client.c.md#connect_starting_socket), [daemon_listens](client.c.md#daemon_listens), [exec_afpfsd](client.c.md#exec_afpfsd), [get_daemon_filename](client.c.md#get_daemon_filename), [stop_foreground](client.c.md#stop_foreground), [wake_for_child](client.c.md#wake_for_child)

Called by: [afpc_fs_run](client.c.md#afpc_fs_run)

Uses file-scope variables: `foreground_child`, `foreground_mountpoint`, `foreground_socket`

### unmount_foreground

```c
static int unmount_foreground(void)
```

Defined at lines 606 to 629.

Ask the daemon of a mount in the foreground to unmount it.

The daemon unmounts as at afpc fs unmount; with libfuse 3 outside macOS it logs out and ends with its last server.

Returns: 1 once the daemon has unmounted, 0 when it has not

Calls: [connect_socket](client.c.md#connect_socket), [read_response](client.c.md#read_response), [send_command](client.c.md#send_command)

Called by: [wait_foreground_daemon](client.c.md#wait_foreground_daemon)

Uses file-scope variables: `foreground_mountpoint`, `foreground_socket`

### wait_foreground_daemon

```c
static int wait_foreground_daemon(int result)
```

Defined at lines 641 to 696.

Wait for the daemon of a mount in the foreground to end.

The daemon ends with its mount, which afpc's first end signal unmounts with libfuse 3 outside macOS. Signals are held until the wait, so none is lost.

Parameters:
* `result`: the mount's result

Returns: the mount's result when it failed, else 0 for a daemon that exited with status 0, or 1

Calls: [unmount_foreground](client.c.md#unmount_foreground)

Called by: [afpc_fs_run](client.c.md#afpc_fs_run)

Uses file-scope variables: `foreground_child`, `foreground_stops`

Mentioned in the documentation of: [stop_foreground](client.c.md#stop_foreground)

### usage

```c
static void usage(void)
```

Defined at lines 702 to 740.

Print the usage of afpc fs.

Called by: [do_mount](client.c.md#do_mount), [do_resume](client.c.md#do_resume), [do_suspend](client.c.md#do_suspend), [do_unmount](client.c.md#do_unmount), [prepare_buffer](client.c.md#prepare_buffer)

### get_password

```c
static char * get_password(const char *prompt)
```

Defined at lines 743 to 793.

Called by: [handle_mount_afpfs](client.c.md#handle_mount_afpfs)

### copy_secret

```c
static int copy_secret(char *dst, size_t dstlen, const char *src, size_t max_chars, const char *name)
```

Defined at lines 795 to 820.

Called by: [handle_mount_afpfs](client.c.md#handle_mount_afpfs)

### send_command

```c
static int send_command(int sock, char *msg, int len)
```

Defined at lines 822 to 825.

Calls: [afpfsd_ipc_write_all](fuse_ipc.c.md#afpfsd_ipc_write_all)

Called by: [afpc_fs_run](client.c.md#afpc_fs_run), [unmount_foreground](client.c.md#unmount_foreground)

### do_exit

```c
static int do_exit(int argc, char **argv)
```

Defined at lines 827 to 832.

Called by: [prepare_buffer](client.c.md#prepare_buffer)

Uses file-scope variables: `outgoing_buffer`, `outgoing_len`

### resolve_mountpoint

```c
static int resolve_mountpoint(const char *path, char *resolved, size_t size)
```

Defined at lines 846 to 907.

Resolve a mount point to the one path its daemon is known by.

Only the parent is resolved, so a dead or hung mount at the mount point is not looked at; a name that is a symbolic link, . or .. is resolved whole.

Parameters:
* `path`: the mount point as given
* `resolved`: receives the absolute mount point
* `size`: bytes of resolved

Returns: 0, or -1 for a path that does not fit or a working directory that cannot be read

Called by: [do_mount](client.c.md#do_mount), [do_resume](client.c.md#do_resume), [do_status](client.c.md#do_status), [do_suspend](client.c.md#do_suspend), [do_unmount](client.c.md#do_unmount), [handle_mount_afpfs](client.c.md#handle_mount_afpfs)

### do_status

```c
static int do_status(int argc, char **argv)
```

Defined at lines 909 to 945.

Calls: [resolve_mountpoint](client.c.md#resolve_mountpoint)

Called by: [prepare_buffer](client.c.md#prepare_buffer)

Uses file-scope variables: `outgoing_buffer`, `outgoing_len`

### do_resume

```c
static int do_resume(int argc, char **argv)
```

Defined at lines 947 to 967.

Calls: [resolve_mountpoint](client.c.md#resolve_mountpoint), [usage](client.c.md#usage)

Called by: [prepare_buffer](client.c.md#prepare_buffer)

Uses file-scope variables: `outgoing_buffer`, `outgoing_len`

### do_suspend

```c
static int do_suspend(int argc, char **argv)
```

Defined at lines 969 to 989.

Calls: [resolve_mountpoint](client.c.md#resolve_mountpoint), [usage](client.c.md#usage)

Called by: [prepare_buffer](client.c.md#prepare_buffer)

Uses file-scope variables: `outgoing_buffer`, `outgoing_len`

### do_unmount

```c
static int do_unmount(int argc, char **argv)
```

Defined at lines 991 to 1011.

Calls: [resolve_mountpoint](client.c.md#resolve_mountpoint), [usage](client.c.md#usage)

Called by: [prepare_buffer](client.c.md#prepare_buffer)

Uses file-scope variables: `outgoing_buffer`, `outgoing_len`

### parse_locking

```c
static int parse_locking(const char *value, int *enabled)
```

Defined at lines 1020 to 1032.

Read the value of the locking option.

Parameters:
* `value`: yes or no
* `enabled`: 1 for yes, 0 for no

Returns: 0, or -1 after saying so for any other value

Called by: [do_mount](client.c.md#do_mount), [handle_mount_afpfs](client.c.md#handle_mount_afpfs)

### do_mount

```c
static int do_mount(int argc, char **argv)
```

Defined at lines 1044 to 1337.

Build the mount request of afpc fs mount from its command line.

Prompts for a password given as "-", or left empty with a user name.

Parameters:
* `argc`: argument count
* `argv`: the arguments, the word mount first

Returns: 0 with the request in outgoing_buffer, or -1 for bad arguments or a failed lookup or prompt

Calls: [afp_parse_version](../lib/utils.c.md#afp_parse_version), [afp_validate_username](../lib/utils.c.md#afp_validate_username), [afpc_discover_resolve_service](../discovery/client/discover.c.md#afpc_discover_resolve_service), [default_uams_mask](../lib/uams.c.md#default_uams_mask), [map_string_to_num](../lib/map_def.c.md#map_string_to_num), [parse_locking](client.c.md#parse_locking), [resolve_mountpoint](client.c.md#resolve_mountpoint), [uam_string_to_bitmap](../lib/uams_def.c.md#uam_string_to_bitmap), [usage](client.c.md#usage)

Called by: [prepare_buffer](client.c.md#prepare_buffer)

Uses file-scope variables: `foreground_mount`, `list_volumes_only`, `outgoing_buffer`, `outgoing_len`

### list_authenticated_volumes

```c
static int list_authenticated_volumes(const struct afpfsd_ipc_mount_request *request)
```

Defined at lines 1346 to 1385.

Log in to a service's server and print the volumes it offers.

Parameters:
* `request`: the mount request, whose URL names the server and the login

Returns: 0, or -1 when the client cannot start or the login fails

Calls: [afp_main_quick_startup](../lib/loop.c.md#afp_main_quick_startup), [afp_server_full_connect](../lib/connect.c.md#afp_server_full_connect), [afp_server_logout](../lib/afp.c.md#afp_server_logout), [init_uams](../lib/uams.c.md#init_uams)

Called by: [afpc_fs_run](client.c.md#afpc_fs_run)

### mount_afpfs_usage

```c
static void mount_afpfs_usage(void)
```

Defined at lines 1390 to 1396.

Print mount_afpfs's usage.

Called by: [handle_mount_afpfs](client.c.md#handle_mount_afpfs)

### handle_mount_afpfs

```c
static int handle_mount_afpfs(int argc, char *argv[])
```

Defined at lines 1408 to 1649.

Build the mount request of mount_afpfs from its command line.

Takes an AFP URL and a mount point after -o options; attr_timeout, entry_timeout and negative_timeout go to libfuse, which parses them.

Parameters:
* `argc`: argument count
* `argv`: mount_afpfs's arguments

Returns: 0 with the request in outgoing_buffer, -1 for bad arguments

Calls: [afp_default_url](../lib/afp_url.c.md#afp_default_url), [afp_parse_url](../lib/afp_url.c.md#afp_parse_url), [clear_outgoing_mount_url_path](client.c.md#clear_outgoing_mount_url_path), [copy_secret](client.c.md#copy_secret), [default_uams_mask](../lib/uams.c.md#default_uams_mask), [get_password](client.c.md#get_password), [mount_afpfs_usage](client.c.md#mount_afpfs_usage), [parse_locking](client.c.md#parse_locking), [resolve_mountpoint](client.c.md#resolve_mountpoint)

Called by: [afpc_fs_run](client.c.md#afpc_fs_run)

Uses file-scope variables: `changegid`, `changeuid`, `gid`, `outgoing_buffer`, `outgoing_len`, `uid`

### prepare_buffer

```c
static int prepare_buffer(int argc, char *argv[])
```

Defined at lines 1651 to 1674.

Calls: [do_exit](client.c.md#do_exit), [do_mount](client.c.md#do_mount), [do_resume](client.c.md#do_resume), [do_status](client.c.md#do_status), [do_suspend](client.c.md#do_suspend), [do_unmount](client.c.md#do_unmount), [usage](client.c.md#usage)

Called by: [afpc_fs_run](client.c.md#afpc_fs_run)

### wait_readable

```c
static int wait_readable(int sock)
```

Defined at lines 1677 to 1733.

Called by: [read_response_bytes](client.c.md#read_response_bytes), [start_afpfsd](client.c.md#start_afpfsd)

### read_response_bytes

```c
static int read_response_bytes(int sock, void *buffer, size_t length)
```

Defined at lines 1735 to 1759.

Calls: [wait_readable](client.c.md#wait_readable)

Called by: [read_response](client.c.md#read_response)

### read_response

```c
static int read_response(int sock)
```

Defined at lines 1761 to 1784.

Calls: [read_response_bytes](client.c.md#read_response_bytes)

Called by: [afpc_fs_run](client.c.md#afpc_fs_run), [unmount_foreground](client.c.md#unmount_foreground)

### afpc_fs_run

```c
static int afpc_fs_run(int argc, char *argv[], int url_mode)
```

Defined at lines 1799 to 1886.

Run an afpc fs command, or the mount of mount_afpfs.

A mount with foreground runs its daemon as a child of afpc and returns once the daemon has ended.

Parameters:
* `argc`: argument count
* `argv`: the arguments
* `url_mode`: 1 for mount_afpfs's URL form

Returns: the command's result (0 for success), 1 when a foreground mount's daemon did not exit with status 0, 2 for unusable arguments, or -1 when no daemon answers

Calls: [clear_outgoing_mount_url_path](client.c.md#clear_outgoing_mount_url_path), [daemon_connect](client.c.md#daemon_connect), [handle_mount_afpfs](client.c.md#handle_mount_afpfs), [libafpclient_register](../lib/client.c.md#libafpclient_register), [list_authenticated_volumes](client.c.md#list_authenticated_volumes), [prepare_buffer](client.c.md#prepare_buffer), [read_response](client.c.md#read_response), [send_command](client.c.md#send_command), [start_foreground_daemon](client.c.md#start_foreground_daemon), [wait_foreground_daemon](client.c.md#wait_foreground_daemon)

Called by: [afpc_fs_command](client.c.md#afpc_fs_command), [afpc_mount_url_command](client.c.md#afpc_mount_url_command)

Uses file-scope variables: `foreground_mount`, `list_volumes_only`, `outgoing_buffer`, `outgoing_len`, `thisbin`, `uid`

### afpc_fs_command

```c
int afpc_fs_command(char *program_path, int argc, char **argv)
```

Defined at lines 1888 to 1899. Declared in [control/controller_fs.h](../control/controller_fs.h.md).

Calls: [afpc_fs_run](client.c.md#afpc_fs_run)

Called by: [main](../control/afpc.c.md#main)

### afpc_mount_url_command

```c
int afpc_mount_url_command(int argc, char **argv)
```

Defined at lines 1901 to 1904. Declared in [control/controller_fs.h](../control/controller_fs.h.md).

Calls: [afpc_fs_run](client.c.md#afpc_fs_run)

Called by: [main](../control/afpc.c.md#main)

# Macros

* Undocumented: `AFPFSD_FILENAME`, `CONNECT_RETRY_LIMIT_MS`, `CONNECT_RETRY_MS`, `DEFAULT_MOUNT_FLAGS`, `MAX_OUTGOING_LENGTH`, `default_uam`

# File-scope variables

`changegid`, `changeuid`, `client_log_min_rank`, `foreground_child`, `foreground_mount`, `foreground_mountpoint`, `foreground_socket`, `foreground_stops`, `gid`, `list_volumes_only`, `outgoing_buffer`, `outgoing_len`, `thisbin`, `uid`
