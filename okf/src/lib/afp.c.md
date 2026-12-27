---
type: C Source File
title: "lib/afp.c"
description: "Servers and volumes: connecting, attaching, detaching, server list."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/afp.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_protocol.h](afp_protocol.h.md)
* [client.h](client.h.md)
* [codepage.h](codepage.h.md)
* [compat.h](compat.h.md)
* [did.h](did.h.md)
* [dsi.h](dsi.h.md)
* [forklist.h](forklist.h.md)
* [utils.h](utils.h.md)
* System headers: `errno.h`, `fcntl.h`, `netinet/in.h`, `netinet/tcp.h`, `poll.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/socket.h`, `sys/time.h`, `sys/types.h`, `time.h`

# Functions

### format_server_signature

```c
static void format_server_signature(const char signature[AFP_SIGNATURE_LEN], char text[AFP_SIGNATURE_LEN *2+1])
```

Defined at lines 69 to 75.

Write a server signature as hexadecimal text.

Parameters:
* `signature`: the signature
* `text`: receives two digits a byte and a NUL

Called by: [reconnect_held](afp.c.md#reconnect_held)

### open_connection

```c
static int open_connection(const struct addrinfo *address)
```

Defined at lines 85 to 108.

Start a TCP connection to an address.

The connect goes on in the background; [await_connection()](afp.c.md#await_connection) waits for it.

Parameters:
* `address`: the address

Returns: the socket, or -1 with errno set

Called by: [afp_server_connect](afp.c.md#afp_server_connect), [afp_server_probe](afp.c.md#afp_server_probe)

Mentioned in the documentation of: [await_connection](afp.c.md#await_connection)

### await_connection

```c
static int await_connection(int fd, int timeout)
```

Defined at lines 120 to 162.

Wait for a connection [open_connection()](afp.c.md#open_connection) started.

Leaves the socket blocking, with Nagle's algorithm off, as the session's reads and writes expect.

Parameters:
* `fd`: the socket
* `timeout`: seconds to wait

Returns: 0, or -1 with errno set, ETIMEDOUT when the wait ends first

Calls: [log_for_client](log.c.md#log_for_client)

Called by: [afp_server_connect](afp.c.md#afp_server_connect), [afp_server_probe](afp.c.md#afp_server_probe)

Mentioned in the documentation of: [open_connection](afp.c.md#open_connection)

### answered_unasked

```c
static int answered_unasked(int fd)
```

Defined at lines 170 to 174.

Test whether the server has answered, or closed, an unused connection.

Parameters:
* `fd`: the connection

Returns: 1 when it has

Called by: [afp_server_connect](afp.c.md#afp_server_connect)

### address_text

```c
static void address_text(const struct addrinfo *address, char text[INET6_ADDRSTRLEN])
```

Defined at lines 182 to 202.

Write an address as text for the log.

Parameters:
* `address`: the address
* `text`: receives the text

Called by: [afp_server_connect](afp.c.md#afp_server_connect), [afp_server_probe](afp.c.md#afp_server_probe)

### afp_set_auto_shutdown_on_unmount

```c
void afp_set_auto_shutdown_on_unmount(int enabled)
```

Defined at lines 216 to 219.

Set whether the front end shuts down at the last unmount.

Parameters:
* `enabled`: 1 to shut down

Called by: [main](../fuse/daemon.c.md#main)

Uses file-scope variables: `auto_shutdown_on_unmount`

### afp_get_auto_shutdown_on_unmount

```c
int afp_get_auto_shutdown_on_unmount(void)
```

Defined at lines 226 to 229.

Whether the front end shuts down at the last unmount.

Returns: 1 when it does

Called by: [ends_without_servers](../fuse/commands.c.md#ends_without_servers)

Uses file-scope variables: `auto_shutdown_on_unmount`

### afp_set_auto_disconnect_on_unmount

```c
void afp_set_auto_disconnect_on_unmount(int enabled)
```

Defined at lines 236 to 239.

Set whether a server disconnects once no volume is attached.

Parameters:
* `enabled`: 1 to disconnect

Called by: [main](../daemon/daemon.c.md#main)

Uses file-scope variables: `auto_disconnect_on_unmount`

### server_still_valid

```c
int server_still_valid(struct afp_server *server)
```

Defined at lines 256 to 271.

Whether requests may still be sent to a server.

A server is valid from [afp_server_init()](afp.c.md#afp_server_init) until [afp_server_remove()](afp.c.md#afp_server_remove) takes it off the list, through every state the connect path assigns. The server must be alive: the loop holds it across a receive, afpsld's command handlers and afpfsd's commands hold it through their lookups, and the FUSE front end joins its workers before it removes the last volume's server. The state's writers hold the list lock and store it atomically, so this check, on every request's path, takes no lock.

Parameters:
* `server`: the server, or NULL

Returns: 1 from [afp_server_init()](afp.c.md#afp_server_init) until [afp_server_remove()](afp.c.md#afp_server_remove), listed or not; 0 for NULL, a removed server, or one never set up

Called by: [process_mount](../fuse/commands.c.md#process_mount), [send_frame](dsi.c.md#send_frame)

### get_server_base

```c
struct afp_server * get_server_base(void)
```

Defined at lines 278 to 281.

The first server of the list.

Returns: the server, or NULL

Called by: [afp_main_loop](loop.c.md#afp_main_loop), [daemon_forced_ending_hook](../daemon/daemon.c.md#daemon_forced_ending_hook), [ends_without_servers](../fuse/commands.c.md#ends_without_servers), [find_connected_server_by_name_hold](../daemon/commands.c.md#find_connected_server_by_name_hold), [find_disconnected_server_hold](../daemon/commands.c.md#find_disconnected_server_hold), [find_resumable_server_hold](../daemon/commands.c.md#find_resumable_server_hold), [find_server_by_name](afp.c.md#find_server_by_name), [find_server_by_signature](afp.c.md#find_server_by_signature), [fuse_forced_ending_hook](../fuse/daemon.c.md#fuse_forced_ending_hook), [process_server_fds](loop.c.md#process_server_fds), [process_status](../daemon/commands.c.md#process_status), [process_status](../fuse/commands.c.md#process_status)

Uses file-scope variables: `server_base`

### find_server_by_signature

```c
struct afp_server * find_server_by_signature(char *signature)
```

Defined at lines 289 to 300.

Find a listed server by its signature.

Parameters:
* `signature`: AFP_SIGNATURE_LEN bytes

Returns: the server, or NULL

Calls: [get_server_base](afp.c.md#get_server_base)

### find_server_by_name

```c
struct afp_server * find_server_by_name(char *name)
```

Defined at lines 308 to 325.

Find a listed server by any of its names.

Parameters:
* `name`: the name

Returns: the server, or NULL

Calls: [get_server_base](afp.c.md#get_server_base)

Called by: [afp_server_find_by_name_hold](afp.c.md#afp_server_find_by_name_hold)

### find_server_by_pointer

```c
struct afp_server * find_server_by_pointer(struct afp_server *target)
```

Defined at lines 333 to 347.

Hold a server while the list still holds it.

Parameters:
* `target`: the server

Returns: the server, held, or NULL

Called by: [command_gate](../daemon/commands.c.md#command_gate), [process_attach](../daemon/commands.c.md#process_attach), [process_disconnect](../daemon/commands.c.md#process_disconnect), [process_getvolid](../daemon/commands.c.md#process_getvolid), [process_getvols](../daemon/commands.c.md#process_getvols)

Uses file-scope variables: `server_base`, `server_list_mutex`

### find_server_by_address

```c
struct afp_server * find_server_by_address(struct addrinfo *address)
```

Defined at lines 355 to 372.

Find a listed server by any address of an address list.

Parameters:
* `address`: the address list

Returns: the server, or NULL

Called by: [afp_server_find_by_address_hold](afp.c.md#afp_server_find_by_address_hold)

Uses file-scope variables: `server_base`

### afp_signature_is_valid

```c
int afp_signature_is_valid(const char signature[AFP_SIGNATURE_LEN])
```

Defined at lines 380 to 384.

Test whether a signature names a server: 16 bytes, not all zero.

Parameters:
* `signature`: the signature of a status reply

Returns: 1 when it does, 0 otherwise

Called by: [afp_server_has_valid_signature](afp.c.md#afp_server_has_valid_signature), [find_disconnected_server_hold](../daemon/commands.c.md#find_disconnected_server_hold), [reconnect_held](afp.c.md#reconnect_held)

### afp_server_has_valid_signature

```c
int afp_server_has_valid_signature(const struct afp_server *server)
```

Defined at lines 392 to 395.

Test whether a server's status carried a signature that names it.

Parameters:
* `server`: the server, or NULL

Returns: 1 when it did, 0 otherwise

Calls: [afp_signature_is_valid](afp.c.md#afp_signature_is_valid)

Called by: [find_disconnected_server_hold](../daemon/commands.c.md#find_disconnected_server_hold), [find_resumable_server_hold](../daemon/commands.c.md#find_resumable_server_hold), [reconnect_held](afp.c.md#reconnect_held)

### afp_server_probe

```c
int afp_server_probe(struct addrinfo *address, struct afp_server_status *status, const struct addrinfo **answered)
```

Defined at lines 408 to 444.

Read a server's status over a connection of its own.

Runs wholly on the calling thread, outside the loop.

Parameters:
* `address`: the addresses to try, in order
* `status`: what the server reports
* `answered`: receives the address that answered, or NULL

Returns: 0, or a negative errno: the connect's when no address connects, the exchange's when the connected server does not answer

Calls: [address_text](afp.c.md#address_text), [afpc_dsi_getstatus](dsi.c.md#afpc_dsi_getstatus), [await_connection](afp.c.md#await_connection), [log_for_client](log.c.md#log_for_client), [open_connection](afp.c.md#open_connection)

Called by: [find_disconnected_server_hold](../daemon/commands.c.md#find_disconnected_server_hold), [getstatus](../cmdline/getstatus.c.md#getstatus), [process_serverinfo](../daemon/commands.c.md#process_serverinfo), [reconnect_held](afp.c.md#reconnect_held)

### afp_server_adopt_status

```c
void afp_server_adopt_status(struct afp_server *server, const struct afp_server_status *status)
```

Defined at lines 452 to 469.

Take a status reply's fields into the server and identify it.

Parameters:
* `server`: the server
* `status`: what the server reported

Calls: [afp_server_identify](identify.c.md#afp_server_identify)

Called by: [afp_server_connect](afp.c.md#afp_server_connect), [getstatus](../cmdline/getstatus.c.md#getstatus), [process_serverinfo](../daemon/commands.c.md#process_serverinfo)

### afp_server_replace_address

```c
void afp_server_replace_address(struct afp_server *server, struct addrinfo *address)
```

Defined at lines 480 to 502.

Give a server the address of its next connection.

The swap runs under the server list's lock, under which the status text reads the address in use, and the old address is freed after it.

Parameters:
* `server`: the server
* `address`: the address, which the server then owns

Called by: [afp_server_restart](afp.c.md#afp_server_restart)

Uses file-scope variables: `server_list_mutex`

### afp_server_hold

```c
void afp_server_hold(struct afp_server *s)
```

Defined at lines 509 to 512.

Take a reference on a server.

Parameters:
* `s`: the server

Called by: [find_connected_server_by_name_hold](../daemon/commands.c.md#find_connected_server_by_name_hold), [find_disconnected_server_hold](../daemon/commands.c.md#find_disconnected_server_hold), [find_resumable_server_hold](../daemon/commands.c.md#find_resumable_server_hold), [fuse_forced_ending_hook](../fuse/daemon.c.md#fuse_forced_ending_hook), [process_mount](../fuse/commands.c.md#process_mount), [process_server_fds](loop.c.md#process_server_fds)

### afp_server_release

```c
void afp_server_release(struct afp_server *s)
```

Defined at lines 519 to 524.

Drop a reference on a server, freeing it with the last.

Parameters:
* `s`: the server

Calls: [afp_free_server](afp.c.md#afp_free_server)

Called by: [afp_server_full_connect](connect.c.md#afp_server_full_connect), [afp_server_remove](afp.c.md#afp_server_remove), [afpc_dsi_incoming_attention](dsi.c.md#afpc_dsi_incoming_attention), [fuse_forced_ending_hook](../fuse/daemon.c.md#fuse_forced_ending_hook), [getstatus](../cmdline/getstatus.c.md#getstatus), [process_attach](../daemon/commands.c.md#process_attach), [process_changepw](../daemon/commands.c.md#process_changepw), [process_chmod](../daemon/commands.c.md#process_chmod), [process_close](../daemon/commands.c.md#process_close), [process_command_thread](../daemon/commands.c.md#process_command_thread), [process_connect](../daemon/commands.c.md#process_connect), [process_copy](../daemon/commands.c.md#process_copy), [process_creat](../daemon/commands.c.md#process_creat), [process_desktop_code](../daemon/commands.c.md#process_desktop_code), [process_desktop_path](../daemon/commands.c.md#process_desktop_path), [process_desktop_set_comment](../daemon/commands.c.md#process_desktop_set_comment), [process_detach](../daemon/commands.c.md#process_detach), [process_disconnect](../daemon/commands.c.md#process_disconnect), [process_getvolid](../daemon/commands.c.md#process_getvolid), [process_getvols](../daemon/commands.c.md#process_getvols), [process_metadata](../daemon/commands.c.md#process_metadata), [process_mkdir](../daemon/commands.c.md#process_mkdir), [process_mount](../fuse/commands.c.md#process_mount), [process_open](../daemon/commands.c.md#process_open), [process_readdir](../daemon/commands.c.md#process_readdir), [process_rename](../daemon/commands.c.md#process_rename), [process_resume](../fuse/commands.c.md#process_resume), [process_rmdir](../daemon/commands.c.md#process_rmdir), [process_server_fds](loop.c.md#process_server_fds), [process_serverinfo](../daemon/commands.c.md#process_serverinfo), [process_stat](../daemon/commands.c.md#process_stat), [process_statfs](../daemon/commands.c.md#process_statfs), [process_suspend](../fuse/commands.c.md#process_suspend), [process_truncate](../daemon/commands.c.md#process_truncate), [process_unlink](../daemon/commands.c.md#process_unlink), [process_unmount](../fuse/commands.c.md#process_unmount), [process_utime](../daemon/commands.c.md#process_utime), [process_write](../daemon/commands.c.md#process_write), [start_fuse_thread](../fuse/commands.c.md#start_fuse_thread)

Mentioned in the documentation of: [afp_volume_find_by_mountpoint_hold](afp.c.md#afp_volume_find_by_mountpoint_hold)

### afp_server_find_by_name_hold

```c
struct afp_server * afp_server_find_by_name_hold(char *name)
```

Defined at lines 532 to 544.

Find a server by name, and hold it.

Parameters:
* `name`: the name

Returns: the server, held, or NULL

Calls: [find_server_by_name](afp.c.md#find_server_by_name)

Called by: [process_serverinfo](../daemon/commands.c.md#process_serverinfo)

Uses file-scope variables: `server_list_mutex`

### afp_server_find_by_address_hold

```c
struct afp_server * afp_server_find_by_address_hold(struct addrinfo *address)
```

Defined at lines 552 to 564.

Find a server by address, and hold it.

Parameters:
* `address`: the address list

Returns: the server, held, or NULL

Calls: [find_server_by_address](afp.c.md#find_server_by_address)

Called by: [process_serverinfo](../daemon/commands.c.md#process_serverinfo)

Uses file-scope variables: `server_list_mutex`

### afp_volume_find_by_pointer_hold

```c
struct afp_volume * afp_volume_find_by_pointer_hold(void *id)
```

Defined at lines 572 to 591.

Find a volume by its address, and hold its server.

Parameters:
* `id`: the volume's address

Returns: the volume, or NULL

Called by: [command_gate](../daemon/commands.c.md#command_gate), [process_chmod](../daemon/commands.c.md#process_chmod), [process_close](../daemon/commands.c.md#process_close), [process_copy](../daemon/commands.c.md#process_copy), [process_creat](../daemon/commands.c.md#process_creat), [process_desktop_code](../daemon/commands.c.md#process_desktop_code), [process_desktop_path](../daemon/commands.c.md#process_desktop_path), [process_desktop_set_comment](../daemon/commands.c.md#process_desktop_set_comment), [process_detach](../daemon/commands.c.md#process_detach), [process_metadata](../daemon/commands.c.md#process_metadata), [process_mkdir](../daemon/commands.c.md#process_mkdir), [process_open](../daemon/commands.c.md#process_open), [process_readdir](../daemon/commands.c.md#process_readdir), [process_rename](../daemon/commands.c.md#process_rename), [process_rmdir](../daemon/commands.c.md#process_rmdir), [process_stat](../daemon/commands.c.md#process_stat), [process_statfs](../daemon/commands.c.md#process_statfs), [process_truncate](../daemon/commands.c.md#process_truncate), [process_unlink](../daemon/commands.c.md#process_unlink), [process_utime](../daemon/commands.c.md#process_utime), [process_write](../daemon/commands.c.md#process_write)

Uses file-scope variables: `server_base`, `server_list_mutex`

### afp_volume_find_by_mountpoint_hold

```c
struct afp_volume * afp_volume_find_by_mountpoint_hold(const char *mountpoint)
```

Defined at lines 606 to 625.

Find the volume whose mount point is the one given, and hold its server.

The volume's mount point is matched whatever its mounted state. afpfsd runs each command on a thread of its own, so another client's unmount can remove the server while a command uses it; the reference keeps the server until the command releases it.

Parameters:
* `mountpoint`: the mount point

Returns: the volume, its server held until [afp_server_release()](afp.c.md#afp_server_release), or NULL when no volume has that mount point

Called by: [process_mount](../fuse/commands.c.md#process_mount), [process_resume](../fuse/commands.c.md#process_resume), [process_suspend](../fuse/commands.c.md#process_suspend), [process_unmount](../fuse/commands.c.md#process_unmount)

Uses file-scope variables: `server_base`, `server_list_mutex`

### afp_lock_server_list

```c
void afp_lock_server_list(void)
```

Defined at lines 630 to 633.

Lock the server list.

Called by: [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply), [afp_main_loop](loop.c.md#afp_main_loop), [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [disconnect_generation](loop.c.md#disconnect_generation), [find_connected_server_by_name_hold](../daemon/commands.c.md#find_connected_server_by_name_hold), [find_disconnected_server_hold](../daemon/commands.c.md#find_disconnected_server_hold), [find_resumable_server_hold](../daemon/commands.c.md#find_resumable_server_hold), [process_connect](../daemon/commands.c.md#process_connect), [process_server_fds](loop.c.md#process_server_fds), [process_status](../daemon/commands.c.md#process_status), [process_status](../fuse/commands.c.md#process_status)

Uses file-scope variables: `server_list_mutex`

### afp_unlock_server_list

```c
void afp_unlock_server_list(void)
```

Defined at lines 638 to 641.

Unlock the server list.

Called by: [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply), [afp_main_loop](loop.c.md#afp_main_loop), [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [disconnect_generation](loop.c.md#disconnect_generation), [find_connected_server_by_name_hold](../daemon/commands.c.md#find_connected_server_by_name_hold), [find_disconnected_server_hold](../daemon/commands.c.md#find_disconnected_server_hold), [find_resumable_server_hold](../daemon/commands.c.md#find_resumable_server_hold), [process_connect](../daemon/commands.c.md#process_connect), [process_server_fds](loop.c.md#process_server_fds), [process_status](../daemon/commands.c.md#process_status), [process_status](../fuse/commands.c.md#process_status)

Uses file-scope variables: `server_list_mutex`

### something_is_mounted

```c
int something_is_mounted(struct afp_server *server)
```

Defined at lines 649 to 660.

Whether any of a server's volumes is mounted or unmounting.

Parameters:
* `server`: the server

Returns: 1 when one is

Called by: [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply), [process_mount](../fuse/commands.c.md#process_mount)

### something_is_attached

```c
int something_is_attached(struct afp_server *server)
```

Defined at lines 668 to 677.

Whether any of a server's volumes is attached.

Parameters:
* `server`: the server

Returns: 1 when one is

Called by: [afp_detach_volume](afp.c.md#afp_detach_volume), [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply)

### afp_detach_volume

```c
int afp_detach_volume(struct afp_volume *volume)
```

Defined at lines 688 to 721.

Detach a volume at unmount.

Closes the forks still open. Once no volume of the server stays attached, the server logs out and is removed, unless afpsld turned that off.

Parameters:
* `volume`: the attached volume

Returns: 0, or -1 for NULL

Calls: [afp_closedt](proto_desktop.c.md#afp_closedt), [afp_server_logout](afp.c.md#afp_server_logout), [dir_cache_purge](did.c.md#dir_cache_purge), [remove_fork_list](forklist.c.md#remove_fork_list), [something_is_attached](afp.c.md#something_is_attached)

Called by: [afp_unmount_all_volumes](afp.c.md#afp_unmount_all_volumes), [afp_unmount_volume](afp.c.md#afp_unmount_volume), [open_volume](afp.c.md#open_volume), [process_detach](../daemon/commands.c.md#process_detach), [start_fuse_thread](../fuse/commands.c.md#start_fuse_thread)

Uses file-scope variables: `auto_disconnect_on_unmount`

### afp_unmount_all_volumes

```c
int afp_unmount_all_volumes(struct afp_server *server)
```

Defined at lines 729 to 741.

Detach every attached volume of a server.

Parameters:
* `server`: the server

Returns: 0, or 1 when a detach fails

Calls: [afp_detach_volume](afp.c.md#afp_detach_volume)

Called by: [process_disconnect](../daemon/commands.c.md#process_disconnect)

### afp_unmount_volume

```c
int afp_unmount_volume(struct afp_volume *volume)
```

Defined at lines 749 to 777.

Unmount a mounted volume and detach it.

Parameters:
* `volume`: the volume, or NULL

Returns: 0, or -1 for a volume not mounted or one the front end keeps

Calls: [afp_detach_volume](afp.c.md#afp_detach_volume), [log_for_client](log.c.md#log_for_client)

Called by: [afp_destroy](../fuse/fuse_fs.c.md#afp_destroy), [daemon_forced_ending_hook](../daemon/daemon.c.md#daemon_forced_ending_hook), [fuse_forced_ending_hook](../fuse/daemon.c.md#fuse_forced_ending_hook), [process_unmount](../fuse/commands.c.md#process_unmount)

Calls through [`libafpclient::unmount_volume`](client.h.md#struct-libafpclient): [daemon_unmount_volume](../daemon/daemon.c.md#daemon_unmount_volume), [fuse_unmount_volume](../fuse/daemon.c.md#fuse_unmount_volume)

### afp_free_volumes

```c
void afp_free_volumes(struct afp_volume *volumes, unsigned int count)
```

Defined at lines 786 to 795.

Free a volume list, each volume's cache and locks first.

Parameters:
* `volumes`: the list, or NULL
* `count`: its length

Calls: [dir_cache_destroy](did.c.md#dir_cache_destroy)

Called by: [afp_free_server](afp.c.md#afp_free_server), [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply)

### afp_free_server

```c
void afp_free_server(struct afp_server **sp)
```

Defined at lines 806 to 835.

Free a server and its buffers.

A request lives on its sender's stack, and every sender is done before the last hold goes, so none is queued. The saved password is cleared before its memory is freed.

Parameters:
* `sp`: the server, set to NULL

Calls: [afp_free_volumes](afp.c.md#afp_free_volumes)

Called by: [afp_server_release](afp.c.md#afp_server_release)

### afp_server_remove

```c
int afp_server_remove(struct afp_server *s)
```

Defined at lines 848 to 888.

Take a server off the list and end its connection.

The unlink marks the server destroyed under the list lock, which is the state validity reads. The connection then ends: its descriptor leaves the loop's set and every request waiting on it fails with EIO. The creation's reference is released last.

Parameters:
* `s`: the server, or NULL

Returns: 0, or -ENOENT for a server that was not listed

Calls: [afp_server_release](afp.c.md#afp_server_release), [loop_disconnect](loop.c.md#loop_disconnect)

Called by: [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [afp_server_full_connect](connect.c.md#afp_server_full_connect), [afp_server_logout](afp.c.md#afp_server_logout), [getstatus](../cmdline/getstatus.c.md#getstatus)

Uses file-scope variables: `server_base`, `server_list_mutex`

Mentioned in the documentation of: [afp_server_logout](afp.c.md#afp_server_logout), [server_still_valid](afp.c.md#server_still_valid)

### afp_server_logout

```c
int afp_server_logout(struct afp_server *s, int wait)
```

Defined at lines 898 to 902.

Log a server's session out and remove the server.

Parameters:
* `s`: the server, whose connection may be down and which may be off the list
* `wait`: the logout reply's wait, as [afp_logout()](proto_login.c.md#afp_logout) takes it

Returns: [afp_server_remove()](afp.c.md#afp_server_remove)'s result

Calls: [afp_logout](proto_login.c.md#afp_logout), [afp_server_remove](afp.c.md#afp_server_remove)

Called by: [afp_detach_volume](afp.c.md#afp_detach_volume), [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [afpc_transport_close](transport.c.md#afpc_transport_close), [afpc_transport_connect](transport.c.md#afpc_transport_connect), [getstatus](../cmdline/getstatus.c.md#getstatus), [list_authenticated_volumes](../fuse/client.c.md#list_authenticated_volumes), [process_disconnect](../daemon/commands.c.md#process_disconnect), [process_mount](../fuse/commands.c.md#process_mount)

### afp_server_init

```c
struct afp_server * afp_server_init(struct addrinfo *address)
```

Defined at lines 910 to 967.

Allocate a server for an address, neither listed nor connected.

Parameters:
* `address`: the server's address

Returns: the server, holding one reference, or NULL when memory runs out

Calls: [afp_server_connection_generation_init](afp_internal.h.md#afp_server_connection_generation_init), [afp_server_reconnect_end](afp_internal.h.md#afp_server_reconnect_end), [afp_server_set_suspended](afp_internal.h.md#afp_server_set_suspended)

Called by: [afp_server_full_connect](connect.c.md#afp_server_full_connect), [getstatus](../cmdline/getstatus.c.md#getstatus)

Uses file-scope variables: `passwd_mutex`

Mentioned in the documentation of: [server_still_valid](afp.c.md#server_still_valid)

### afp_server_fill_basic

```c
void afp_server_fill_basic(const struct afp_server *server, struct afpc_server_info *basic)
```

Defined at lines 975 to 999.

Copy a server's public details into the structure afpc reads.

Parameters:
* `server`: the server
* `basic`: receives the details

Called by: [process_serverinfo](../daemon/commands.c.md#process_serverinfo)

### make_client_identity

```c
static void make_client_identity(void)
```

Defined at lines 1013 to 1032.

Make the client's ID for session tokens, once per process.

afpd ends a session of the same ID and another time as one a restarted client left, so neither changes while the process runs.

Called by: [afp_server_take_token](afp.c.md#afp_server_take_token)

Uses file-scope variables: `client_id`, `client_id_time`

### afp_server_take_token

```c
void afp_server_take_token(struct afp_server *server)
```

Defined at lines 1042 to 1055.

Ask the server for the token a reconnect continues the session with.

A server that refuses the request, or does not continue sessions, holds no token, so a reconnect starts a new session.

Parameters:
* `server`: server with a session logged in

Calls: [afp_getsessiontoken](proto_session.c.md#afp_getsessiontoken), [afp_server_continues_sessions](identify.c.md#afp_server_continues_sessions), [make_client_identity](afp.c.md#make_client_identity)

Called by: [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [reconnect_held](afp.c.md#reconnect_held)

Uses file-scope variables: `client_id`, `client_id_time`, `client_identity_once`

### afp_server_token_ended

```c
void afp_server_token_ended(struct afp_server *server)
```

Defined at lines 1062 to 1070.

Note a DSICloseSession: the session the token names has ended.

Parameters:
* `server`: server that closed the session

Called by: [afpc_dsi_incoming_closesession](dsi.c.md#afpc_dsi_incoming_closesession)

### afp_server_login

```c
int afp_server_login(struct afp_server *server, char *mesg, unsigned int *l, unsigned int max)
```

Defined at lines 1082 to 1180.

Log in with the server's UAM, user name and password.

Parameters:
* `server`: server with a DSI session open
* `mesg`: receives why a login fails
* `l`: bytes of mesg in use
* `max`: capacity of mesg

Returns: 0, also for kFPMiscErr and kFPCallNotSupported, which it takes for a session already logged in, or 1 when the login fails

Calls: [afp_dologin](uams.c.md#afp_dologin), [afp_validate_username](utils.c.md#afp_validate_username)

Called by: [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [reconnect_held](afp.c.md#reconnect_held)

### afp_server_passwd

```c
int afp_server_passwd(struct afp_server *server, char *username, char *oldpasswd, char *newpasswd)
```

Defined at lines 1191 to 1196.

Change a user's password with the session's UAM.

Parameters:
* `server`: the server
* `username`: the user
* `oldpasswd`: the current password
* `newpasswd`: the new one

Returns: [afp_dopasswd()](uams.c.md#afp_dopasswd)'s result

Calls: [afp_dopasswd](uams.c.md#afp_dopasswd)

Called by: [process_changepw](../daemon/commands.c.md#process_changepw)

### find_volume_by_name

```c
struct afp_volume * find_volume_by_name(struct afp_server *server, char *volname)
```

Defined at lines 1207 to 1239.

Find a volume by the name a URL gives.

Parameters:
* `server`: the server
* `volname`: UTF-8 volume name

Returns: the volume, or NULL when none matches or the name does not decode whole

Calls: [convert_utf8dec_to_utf8pre](codepage.c.md#convert_utf8dec_to_utf8pre), [log_for_client](log.c.md#log_for_client)

Called by: [command_sub_attach_volume](../daemon/commands.c.md#command_sub_attach_volume), [mount_volume](../fuse/commands.c.md#mount_volume), [process_attach](../daemon/commands.c.md#process_attach), [process_getvolid](../daemon/commands.c.md#process_getvolid)

### open_volume

```c
static int open_volume(struct afp_volume *volume, struct afp_server *server, char *mesg, unsigned int *l, unsigned int max)
```

Defined at lines 1254 to 1337.

Open a volume and take its name encoding and attributes.

A volume without fixed directory IDs is detached again. A failure writes its reason to mesg.

Parameters:
* `volume`: the volume
* `server`: the volume's server
* `mesg`: receives the reason for a failure
* `l`: bytes of mesg in use
* `max`: capacity of mesg

Returns: 0 once open, or 1

Calls: [afp_detach_volume](afp.c.md#afp_detach_volume), [afp_volopen](proto_volume.c.md#afp_volopen), [dir_cache_purge](did.c.md#dir_cache_purge), [log_for_client](log.c.md#log_for_client)

Called by: [afp_connect_volume](afp.c.md#afp_connect_volume), [reconnect_held](afp.c.md#reconnect_held)

### afp_connect_volume

```c
int afp_connect_volume(struct afp_volume *volume, struct afp_server *server, char *mesg, unsigned int *l, unsigned int max)
```

Defined at lines 1349 to 1359.

Open a volume, and mark it mounted and attached.

Parameters:
* `volume`: the volume
* `server`: the volume's server
* `mesg`: receives the reason for a failure
* `l`: bytes of mesg in use
* `max`: capacity of mesg

Returns: 0 once mounted and attached, or 1

Calls: [open_volume](afp.c.md#open_volume)

Called by: [volopen](../daemon/commands.c.md#volopen), [volopen](../fuse/commands.c.md#volopen)

### afp_server_reconnects_here

```c
int afp_server_reconnects_here(const struct afp_server *server)
```

Defined at lines 1369 to 1372.

Test whether this thread runs the server's reconnect.

Parameters:
* `server`: the server

Returns: 1 when it does

Called by: [afp_server_open_session](afp.c.md#afp_server_open_session), [may_write](dsi.c.md#may_write), [send_frame](dsi.c.md#send_frame)

Uses file-scope variables: `reconnecting`

### reconnect_held

```c
static int reconnect_held(struct afp_server *s, char *mesg, unsigned int *l, unsigned int max)
```

Defined at lines 1389 to 1612.

Connect a disconnected server again, log in and reopen its volumes, for the thread that owns its reconnect.

The server must answer with the signature it had, so a changed endpoint never receives the saved credentials, and a removal or a disconnect while the reconnect runs fails it. The reconnect sends alone, and forks survive if the session continues. The caller releases the reconnect.

Parameters:
* `s`: the server
* `mesg`: receives the reason for a failure
* `l`: bytes of mesg in use
* `max`: capacity of mesg

Returns: 0 once connected, or 1 with errno set when the reconnect fails

Calls: [afp_disconnectoldsession](proto_session.c.md#afp_disconnectoldsession), [afp_logout](proto_login.c.md#afp_logout), [afp_server_connect](afp.c.md#afp_server_connect), [afp_server_has_valid_signature](afp.c.md#afp_server_has_valid_signature), [afp_server_login](afp.c.md#afp_server_login), [afp_server_next_session_generation](afp_internal.h.md#afp_server_next_session_generation), [afp_server_open_session](afp.c.md#afp_server_open_session), [afp_server_probe](afp.c.md#afp_server_probe), [afp_server_take_token](afp.c.md#afp_server_take_token), [afp_signature_is_valid](afp.c.md#afp_signature_is_valid), [afpc_dsi_flush_request_queue](dsi.c.md#afpc_dsi_flush_request_queue), [afpc_dsi_unanswered](dsi.c.md#afpc_dsi_unanswered), [forget_open_forks](forklist.c.md#forget_open_forks), [forget_unclosed_forks](forklist.c.md#forget_unclosed_forks), [format_server_signature](afp.c.md#format_server_signature), [log_for_client](log.c.md#log_for_client), [loop_disconnect](loop.c.md#loop_disconnect), [open_volume](afp.c.md#open_volume)

Called by: [afp_server_reconnect](afp.c.md#afp_server_reconnect), [afp_server_restart](afp.c.md#afp_server_restart)

Uses file-scope variables: `reconnecting`, `server_list_mutex`

Mentioned in the documentation of: [afp_server_reconnect](afp.c.md#afp_server_reconnect)

### afp_server_reconnect

```c
int afp_server_reconnect(struct afp_server *s, char *mesg, unsigned int *l, unsigned int max)
```

Defined at lines 1628 to 1645.

Connect a disconnected server again, log in and reopen its volumes.

One thread reconnects a server at a time, as [reconnect_held()](afp.c.md#reconnect_held) says. The closes kept from before go out once it ends, as no other request is sent while it runs.

Parameters:
* `s`: the server
* `mesg`: receives the reason for a failure
* `l`: bytes of mesg in use
* `max`: capacity of mesg

Returns: 0 once connected, or 1 when another thread reconnects it, and 1 with errno set when the reconnect fails

Calls: [afp_server_reconnect_end](afp_internal.h.md#afp_server_reconnect_end), [afp_server_reconnect_try_begin](afp_internal.h.md#afp_server_reconnect_try_begin), [close_unclosed_forks](forklist.c.md#close_unclosed_forks), [reconnect_held](afp.c.md#reconnect_held)

Called by: [afp_server_resume](afp.c.md#afp_server_resume), [send_frame](dsi.c.md#send_frame)

Mentioned in the documentation of: [afp_server_resume](afp.c.md#afp_server_resume)

### afp_server_suspend

```c
int afp_server_suspend(struct afp_server *s)
```

Defined at lines 1655 to 1664.

Suspend a server's session.

The suspended mark stops a request from reconnecting the server.

Parameters:
* `s`: the server

Returns: 0, or -1 when FPZzzzz is refused, not sent or not answered

Calls: [afp_server_set_suspended](afp_internal.h.md#afp_server_set_suspended), [afp_zzzzz](proto_server.c.md#afp_zzzzz), [loop_disconnect](loop.c.md#loop_disconnect)

Called by: [process_suspend](../fuse/commands.c.md#process_suspend)

### afp_server_resume

```c
int afp_server_resume(struct afp_server *s, char *mesg, unsigned int *l, unsigned int max)
```

Defined at lines 1678 to 1694.

Resume a suspended server's session with a reconnect.

A failed reconnect leaves the server suspended.

Parameters:
* `s`: the server
* `mesg`: receives the reason for a failure
* `l`: bytes of mesg in use
* `max`: capacity of mesg

Returns: -1 for a server that is not suspended, else [afp_server_reconnect()](afp.c.md#afp_server_reconnect)'s result

Calls: [afp_server_reconnect](afp.c.md#afp_server_reconnect), [afp_server_set_suspended](afp_internal.h.md#afp_server_set_suspended), [afp_server_take_suspended](afp_internal.h.md#afp_server_take_suspended)

Called by: [afp_server_resume_loud](../fuse/commands.c.md#afp_server_resume_loud)

### afp_server_set_restart_hook

```c
void afp_server_set_restart_hook(void(*hook)(struct afp_server *server))
```

Defined at lines 1705 to 1708.

Set the function [afp_server_restart()](afp.c.md#afp_server_restart) runs once the password is written, before the reconnect, for the unit tests.

Parameters:
* `hook`: the function, or NULL for none

Uses file-scope variables: `restart_hook`

### afp_server_restart

```c
int afp_server_restart(struct afp_server *s, struct addrinfo *address, const char *password, char *mesg, unsigned int *l, unsigned int max)
```

Defined at lines 1729 to 1767.

Restart a disconnected server's session at an address, with a password.

The reconnect stays this thread's from the address's swap to the password's wipe, so no other thread's reconnect reads either while they change, or logs in with a password the wipe then clears.

Parameters:
* `s`: the server
* `address`: the address list, which the server owns from then on, or which is freed
* `password`: the password the login sends
* `mesg`: receives the reason for a failure
* `l`: bytes of mesg in use
* `max`: capacity of mesg

Returns: 0 once connected, or -1 with errno: EINVAL for no server, ECONNRESET while another thread reconnects the server, or the reconnect's error

Calls: [afp_server_reconnect_end](afp_internal.h.md#afp_server_reconnect_end), [afp_server_reconnect_try_begin](afp_internal.h.md#afp_server_reconnect_try_begin), [afp_server_replace_address](afp.c.md#afp_server_replace_address), [close_unclosed_forks](forklist.c.md#close_unclosed_forks), [reconnect_held](afp.c.md#reconnect_held)

Called by: [reconnect_disconnected_server](../daemon/commands.c.md#reconnect_disconnected_server)

Uses file-scope variables: `restart_hook`

Mentioned in the documentation of: [afp_server_set_restart_hook](afp.c.md#afp_server_set_restart_hook)

### afp_server_connect

```c
int afp_server_connect(struct afp_server *server, int full)
```

Defined at lines 1782 to 1924.

Connect a server's session socket to the first address that answers.

Replies of older connections are dropped, and the old descriptor is closed once the frame being written on it ends.

Parameters:
* `server`: server to connect
* `full`: 1 to read the server's status first, 0 not

Returns: 0, or a negative errno, which errno holds too: the connect's when no address connects, -ENOENT for a server removed meanwhile, or the status read's, -ETIMEDOUT when it timed out

Calls: [add_fd_and_signal](loop.c.md#add_fd_and_signal), [address_text](afp.c.md#address_text), [afp_server_adopt_status](afp.c.md#afp_server_adopt_status), [afp_server_next_connection_generation](afp_internal.h.md#afp_server_next_connection_generation), [afpc_dsi_getstatus](dsi.c.md#afpc_dsi_getstatus), [answered_unasked](afp.c.md#answered_unasked), [await_connection](afp.c.md#await_connection), [log_for_client](log.c.md#log_for_client), [loop_close_descriptor](loop.c.md#loop_close_descriptor), [open_connection](afp.c.md#open_connection)

Called by: [afp_server_full_connect](connect.c.md#afp_server_full_connect), [afp_server_open_session](afp.c.md#afp_server_open_session), [getstatus](../cmdline/getstatus.c.md#getstatus), [reconnect_held](afp.c.md#reconnect_held)

Uses file-scope variables: `server_base`, `server_list_mutex`

### afp_server_open_session

```c
int afp_server_open_session(struct afp_server *server)
```

Defined at lines 1938 to 1965.

Open a DSI session, once more on a fresh connection when refused.

A session refused while a status's process still counts against afpd's cap opens once that process ends; another address may be another server. The fresh connection reads the address list, which only a reconnect's owner replaces, so it owns the server's reconnect too.

Parameters:
* `server`: the server, connected

Returns: [afpc_dsi_opensession()](dsi.c.md#afpc_dsi_opensession)'s result, or -EPROTO for a fresh connection at another address

Calls: [afp_server_connect](afp.c.md#afp_server_connect), [afp_server_reconnect_end](afp_internal.h.md#afp_server_reconnect_end), [afp_server_reconnect_try_begin](afp_internal.h.md#afp_server_reconnect_try_begin), [afp_server_reconnects_here](afp.c.md#afp_server_reconnects_here), [afpc_dsi_opensession](dsi.c.md#afpc_dsi_opensession)

Called by: [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [reconnect_held](afp.c.md#reconnect_held)

Uses file-scope variables: `reconnecting`

### pick_version

```c
struct afp_versions * pick_version(unsigned char *versions, unsigned char requested)
```

Defined at lines 1974 to 2008.

The highest AFP version both sides speak, at most the one asked for.

Parameters:
* `versions`: the server's version numbers, ending at a 0
* `requested`: the version asked for, or 0 for any

Returns: the version, or NULL for none in common

Called by: [afp_server_complete_connection](server.c.md#afp_server_complete_connection)

### pick_uam

```c
int pick_uam(unsigned int uam2, unsigned int uam1)
```

Defined at lines 2017 to 2028.

The highest UAM both masks hold.

Parameters:
* `uam2`: one mask
* `uam1`: the other

Returns: the UAM's bit, or -1 for none

Called by: [afp_server_complete_connection](server.c.md#afp_server_complete_connection)

### afp_list_volnames

```c
int afp_list_volnames(struct afp_server *server, char *names, int max)
```

Defined at lines 2040 to 2059.

Write a server's volume names, comma-separated.

The names stop where the buffer ends, the last of them cut short there.

Parameters:
* `server`: the server
* `names`: receives the names and a NUL
* `max`: capacity of names, 1 or more

Returns: the bytes the names take in names

Called by: [command_sub_attach_volume](../daemon/commands.c.md#command_sub_attach_volume), [mount_volume](../fuse/commands.c.md#mount_volume)

# Macros

* Undocumented: `AFP_CLIENT_ID_LEN`

# File-scope variables

`afp_versions`, `auto_disconnect_on_unmount`, `auto_shutdown_on_unmount`, `client_id`, `client_id_time`, `client_identity_once`, `passwd_mutex`, `reconnecting`, `restart_hook`, `server_base`, `server_list_mutex`
