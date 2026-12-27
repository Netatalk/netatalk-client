---
type: C Source File
title: "daemon/commands.c"
description: "The command handlers of afpsld, the stateless daemon."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/daemon/commands.c"
tags: ["daemon"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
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
* [lib/forklist.h](../lib/forklist.h.md)
* [lib/lowlevel.h](../lib/lowlevel.h.md)
* [lib/mapping.h](../lib/mapping.h.md)
* [lib/midlevel.h](../lib/midlevel.h.md)
* [lib/resource.h](../lib/resource.h.md)
* [lib/uam_registry.h](../lib/uam_registry.h.md)
* [lib/utils.h](../lib/utils.h.md)
* [stateless_ipc.h](stateless_ipc.h.md)
* System headers: `bsd/string.h`, `errno.h`, `fcntl.h`, `getopt.h`, `limits.h`, `signal.h`, `stdarg.h`, `stddef.h`, `stdio.h`, `stdlib.h`, `string.h`, `strings.h`, `sys/un.h`, `time.h`, `unistd.h`, `utime.h`

# Functions

### afpsl_ipc_command_name

```c
static const char * afpsl_ipc_command_name(unsigned char command)
```

Defined at lines 79 to 217.

The name of an afpsld command, for the log.

Parameters:
* `command`: the command

Returns: the name, or "UNKNOWN"

Called by: [process_command_thread](commands.c.md#process_command_thread)

### finish_response

```c
static void finish_response(struct daemon_client *c, int send_result, int close_requested)
```

Defined at lines 226 to 238.

Close or continue a client's connection after a response.

Parameters:
* `c`: the client
* `send_result`: [send_command()](daemon_client.c.md#send_command)'s result; a failure closes
* `close_requested`: 1 when the request asked to close

Calls: [close_client_connection](daemon_client.c.md#close_client_connection), [continue_client_connection](daemon_client.c.md#continue_client_connection), [log_for_client](../lib/log.c.md#log_for_client)

Called by: [process_attach](commands.c.md#process_attach), [process_changepw](commands.c.md#process_changepw), [process_chmod](commands.c.md#process_chmod), [process_close](commands.c.md#process_close), [process_connect](commands.c.md#process_connect), [process_copy](commands.c.md#process_copy), [process_creat](commands.c.md#process_creat), [process_desktop_code](commands.c.md#process_desktop_code), [process_desktop_set_comment](commands.c.md#process_desktop_set_comment), [process_detach](commands.c.md#process_detach), [process_disconnect](commands.c.md#process_disconnect), [process_exit](commands.c.md#process_exit), [process_getvolid](commands.c.md#process_getvolid), [process_getvols](commands.c.md#process_getvols), [process_hello](commands.c.md#process_hello), [process_mkdir](commands.c.md#process_mkdir), [process_open](commands.c.md#process_open), [process_readdir](commands.c.md#process_readdir), [process_rename](commands.c.md#process_rename), [process_rmdir](commands.c.md#process_rmdir), [process_serverinfo](commands.c.md#process_serverinfo), [process_stat](commands.c.md#process_stat), [process_statfs](commands.c.md#process_statfs), [process_status](commands.c.md#process_status), [process_truncate](commands.c.md#process_truncate), [process_unlink](commands.c.md#process_unlink), [process_utime](commands.c.md#process_utime), [process_write](commands.c.md#process_write), [send_desktop_data_response](commands.c.md#send_desktop_data_response), [send_metadata_response](commands.c.md#send_metadata_response)

### process_hello

```c
static int process_hello(struct daemon_client *c)
```

Defined at lines 251 to 279.

Answer a hello with the daemon's protocol and its features.

A client of another major version, or another magic, is answered with the error code, and its connection ends. The hello carries the deny-write mode of the client's opens, so a connection that replaces another keeps it, and asks for the heartbeats of its commands.

Parameters:
* `c`: the client, whose complete packet holds the hello

Returns: 0, or -1 for a hello of another size, which ends the connection

Calls: [finish_response](commands.c.md#finish_response), [send_command](daemon_client.c.md#send_command)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### alloc_response

```c
static void * alloc_response(size_t len, size_t fixed_len)
```

Defined at lines 288 to 297.

Allocate a response with its fixed part zeroed.

Parameters:
* `len`: bytes to allocate
* `fixed_len`: leading bytes to zero

Returns: the response, or NULL

Called by: [process_getvols](commands.c.md#process_getvols), [process_readdir](commands.c.md#process_readdir), [process_status](commands.c.md#process_status)

### register_file_handle

```c
static int register_file_handle(struct afp_file_info *fp, struct afp_volume *volume)
```

Defined at lines 306 to 322.

Give an open record a handle that names it and its volume.

Parameters:
* `fp`: the record
* `volume`: its volume

Returns: the handle, or 0 when every slot is taken

Called by: [process_open](commands.c.md#process_open)

Uses file-scope variables: `file_handle_mutex`, `file_handle_table`

### is_pseudo_file

```c
static int is_pseudo_file(const struct afp_file_info *fp)
```

Defined at lines 331 to 334.

Whether a record is a pseudo-file's, which no open-fork list holds.

Parameters:
* `fp`: the record

Returns: 1 for Finder information, a comment or the server icon, 0 for a fork

Called by: [handle_owns_record](commands.c.md#handle_owns_record)

### handle_owns_record

```c
static int handle_owns_record(struct afp_volume *volume, const struct afp_file_info *fp)
```

Defined at lines 346 to 351.

Whether a handle's record is the table's alone, as no open-fork list holds it.

Parameters:
* `volume`: the volume of the handle
* `fp`: the record

Returns: 1 for a pseudo-file's and for a record without a fork that no list holds, as a copy on the server leaves one, 0 for a listed fork's

Calls: [fork_is_listed](../lib/forklist.c.md#fork_is_listed), [is_pseudo_file](commands.c.md#is_pseudo_file)

Called by: [get_file_handle](commands.c.md#get_file_handle), [release_volume_handles](commands.c.md#release_volume_handles)

### get_file_handle

```c
static struct afp_file_info * get_file_handle(int id, struct afp_volume *volume, int take)
```

Defined at lines 367 to 393.

Find the open record a handle names on a volume.

The handle must be the volume's, and a listed fork's record must still be on its open-fork list, as a detach frees the records the library listed. The caller holds the volume's server lock, under which every close, detach and disconnect that frees a record runs, so the record stays valid for its command.

Parameters:
* `id`: the handle
* `volume`: the volume the request names
* `take`: 1 to clear the handle, for a close, or 0

Returns: the record, or NULL when the handle names none of volume's

Calls: [fork_is_listed](../lib/forklist.c.md#fork_is_listed), [handle_owns_record](commands.c.md#handle_owns_record)

Called by: [process_close](commands.c.md#process_close), [process_copy](commands.c.md#process_copy), [process_write](commands.c.md#process_write)

Uses file-scope variables: `file_handle_mutex`, `file_handle_table`

### release_volume_handles

```c
static void release_volume_handles(struct afp_volume *volume)
```

Defined at lines 404 to 422.

Forget a volume's handles before it detaches.

The detach frees the listed records, and the table alone holds a pseudo-file's and one a copy left without a fork; a handle left behind could name a later open's record.

Parameters:
* `volume`: the attached volume

Calls: [handle_owns_record](commands.c.md#handle_owns_record)

Called by: [process_detach](commands.c.md#process_detach), [process_disconnect](commands.c.md#process_disconnect)

Uses file-scope variables: `file_handle_mutex`, `file_handle_table`

### volume_server_is_connected

```c
static int volume_server_is_connected(const struct afp_volume *volume)
```

Defined at lines 430 to 435.

Whether a volume's server has a live connection.

Parameters:
* `volume`: the volume, or NULL

Returns: 1 when it has

Called by: [desktop_ensure_open](commands.c.md#desktop_ensure_open), [process_chmod](commands.c.md#process_chmod), [process_close](commands.c.md#process_close), [process_copy](commands.c.md#process_copy), [process_creat](commands.c.md#process_creat), [process_metadata](commands.c.md#process_metadata), [process_mkdir](commands.c.md#process_mkdir), [process_open](commands.c.md#process_open), [process_readdir](commands.c.md#process_readdir), [process_rename](commands.c.md#process_rename), [process_rmdir](commands.c.md#process_rmdir), [process_stat](commands.c.md#process_stat), [process_statfs](commands.c.md#process_statfs), [process_truncate](commands.c.md#process_truncate), [process_unlink](commands.c.md#process_unlink), [process_utime](commands.c.md#process_utime), [process_write](commands.c.md#process_write)

### desktop_error

```c
static int desktop_error(int ret, int comment)
```

Defined at lines 445 to 478.

Map a desktop database request's result to a negative errno.

Parameters:
* `ret`: the AFP result, or a negative errno from the send
* `comment`: 1 for a comment request, whose kFPItemNotFound is AFP_SL_DESKTOP_COMMENT_MISSING

Returns: 0, or a negative errno

Called by: [desktop_ensure_open](commands.c.md#desktop_ensure_open), [process_desktop_code](commands.c.md#process_desktop_code), [process_desktop_path](commands.c.md#process_desktop_path), [process_desktop_set_comment](commands.c.md#process_desktop_set_comment)

Mentioned in the documentation of: [desktop_ensure_open](commands.c.md#desktop_ensure_open)

### desktop_ensure_open

```c
static int desktop_ensure_open(struct afp_volume *volume)
```

Defined at lines 486 to 500.

Open a volume's desktop database, once per volume.

Parameters:
* `volume`: the volume, which keeps the reference

Returns: 0, -ENOTCONN without a live connection, or [desktop_error()](commands.c.md#desktop_error)'s errno

Calls: [afp_opendt](../lib/proto_desktop.c.md#afp_opendt), [desktop_error](commands.c.md#desktop_error), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_desktop_code](commands.c.md#process_desktop_code), [process_desktop_path](commands.c.md#process_desktop_path), [process_desktop_set_comment](commands.c.md#process_desktop_set_comment)

### volopen

```c
static int volopen(struct daemon_client *c, struct afp_volume *volume)
```

Defined at lines 509 to 521.

Open a volume, logging the message the library gives.

Parameters:
* `c`: the client the message is logged for
* `volume`: the volume to open

Returns: 0 once the volume is open, or 1

Calls: [afp_connect_volume](../lib/afp.c.md#afp_connect_volume), [log_for_client](../lib/log.c.md#log_for_client)

Called by: [command_sub_attach_volume](commands.c.md#command_sub_attach_volume)

### process_status

```c
static unsigned char process_status(struct daemon_client *c)
```

Defined at lines 530 to 617.

Answer an afpsld status request with the status text.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0 once it sends the response, or AFPSL_IPC_RESULT_ERROR to close the connection when it can build none

Calls: [afp_lock_server_list](../lib/afp.c.md#afp_lock_server_list), [afp_status_header](../lib/status.c.md#afp_status_header), [afp_status_server](../lib/status.c.md#afp_status_server), [afp_unlock_server_list](../lib/afp.c.md#afp_unlock_server_list), [alloc_response](commands.c.md#alloc_response), [finish_response](commands.c.md#finish_response), [get_server_base](../lib/afp.c.md#get_server_base), [log_for_client](../lib/log.c.md#log_for_client), [send_command](daemon_client.c.md#send_command)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_detach

```c
static unsigned char process_detach(struct daemon_client *c)
```

Defined at lines 628 to 673.

Answer an afpsld detach request by detaching a volume.

The handles of the volume's open forks go first, since the detach frees the records they name.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result and its message

Calls: [afp_detach_volume](../lib/afp.c.md#afp_detach_volume), [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [release_volume_handles](commands.c.md#release_volume_handles), [send_command](daemon_client.c.md#send_command)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_exit

```c
static unsigned char process_exit(struct daemon_client *c)
```

Defined at lines 685 to 708.

Answer an exit, and end the daemon when its client is the last.

The last client's exit closes the client pool and retires the listener before it answers, so a client that comes after the answer starts a daemon of its own, and one the listener accepted meanwhile is turned away.

Parameters:
* `c`: the client

Returns: 0

Calls: [daemon_client_last_exit](daemon_client.c.md#daemon_client_last_exit), [daemon_stop_listener](daemon.c.md#daemon_stop_listener), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [send_command](daemon_client.c.md#send_command), [signal_main_thread](../lib/loop.c.md#signal_main_thread), [trigger_exit](../lib/loop.c.md#trigger_exit)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### find_connected_server_by_name_hold

```c
static struct afp_server * find_connected_server_by_name_hold(const struct afpc_url *url)
```

Defined at lines 720 to 741.

Find a user's connected session by its server's name, held.

A server that a connect is still logging in, a status probe's, and another user's session on the server have no session the user's password change can use.

Parameters:
* `url`: the request's server name and user

Returns: the server, or NULL

Calls: [afp_lock_server_list](../lib/afp.c.md#afp_lock_server_list), [afp_server_hold](../lib/afp.c.md#afp_server_hold), [afp_unlock_server_list](../lib/afp.c.md#afp_unlock_server_list), [get_server_base](../lib/afp.c.md#get_server_base)

Called by: [process_changepw](commands.c.md#process_changepw)

### process_changepw

```c
static unsigned char process_changepw(struct daemon_client *c)
```

Defined at lines 752 to 823.

Answer an afpsld password change on the session of a server named.

The change runs on a connected session, under its server's lock, beside none of the server's commands.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result and the server's error

Calls: [afp_server_passwd](../lib/afp.c.md#afp_server_passwd), [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_validate_username](../lib/utils.c.md#afp_validate_username), [find_connected_server_by_name_hold](commands.c.md#find_connected_server_by_name_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [send_command](daemon_client.c.md#send_command)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_disconnect

```c
static unsigned char process_disconnect(struct daemon_client *c)
```

Defined at lines 837 to 885.

Answer an afpsld disconnect request by ending a server's session.

The handles of the open forks of the server's volumes go first, since the unmount frees the records they name; the logout then goes out without a wait, and the server is removed. A server that no connect has handed to a client, a probe at the address of a session freed meanwhile or a session whose connect still runs, is another thread's, and is left alone.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result

Calls: [afp_server_logout](../lib/afp.c.md#afp_server_logout), [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_unmount_all_volumes](../lib/afp.c.md#afp_unmount_all_volumes), [find_server_by_pointer](../lib/afp.c.md#find_server_by_pointer), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [release_volume_handles](commands.c.md#release_volume_handles), [send_command](daemon_client.c.md#send_command)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_getvolid

```c
static unsigned char process_getvolid(struct daemon_client *c)
```

Defined at lines 904 to 961.

Answer an afpsld getvolid request with an attached volume's ID.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result and the ID

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_validate_username](../lib/utils.c.md#afp_validate_username), [find_server_by_pointer](../lib/afp.c.md#find_server_by_pointer), [find_volume_by_name](../lib/afp.c.md#find_volume_by_name), [finish_response](commands.c.md#finish_response), [send_command](daemon_client.c.md#send_command)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_serverinfo

```c
static unsigned char process_serverinfo(struct daemon_client *c)
```

Defined at lines 973 to 1055.

Answer an afpsld serverinfo request with a server's details.

A server this daemon has a session with answers from it; another is asked for its status over a connection of its own, and no session opens.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0 once it sends the response, or AFPSL_IPC_RESULT_ERROR to close the connection for a request cut short

Calls: [afp_get_address](../lib/connect.c.md#afp_get_address), [afp_server_adopt_status](../lib/afp.c.md#afp_server_adopt_status), [afp_server_fill_basic](../lib/afp.c.md#afp_server_fill_basic), [afp_server_find_by_address_hold](../lib/afp.c.md#afp_server_find_by_address_hold), [afp_server_find_by_name_hold](../lib/afp.c.md#afp_server_find_by_name_hold), [afp_server_probe](../lib/afp.c.md#afp_server_probe), [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_validate_username](../lib/utils.c.md#afp_validate_username), [finish_response](commands.c.md#finish_response), [send_command](daemon_client.c.md#send_command)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_getvols

```c
static unsigned char process_getvols(struct daemon_client *c)
```

Defined at lines 1064 to 1162.

Answer an afpsld getvols request with a range of a server's volumes.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0 once it sends the response, or AFPSL_IPC_RESULT_ERROR to close the connection when it can build none

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_validate_username](../lib/utils.c.md#afp_validate_username), [alloc_response](commands.c.md#alloc_response), [find_server_by_pointer](../lib/afp.c.md#find_server_by_pointer), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [send_command](daemon_client.c.md#send_command)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_open

```c
static unsigned char process_open(struct daemon_client *c)
```

Defined at lines 1170 to 1256.

Answer an afpsld open request by opening a fork of a file.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result and the handle

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [ml_close](../lib/midlevel.c.md#ml_close), [ml_open](../lib/midlevel.c.md#ml_open), [register_file_handle](commands.c.md#register_file_handle), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_read

```c
static unsigned char process_read(struct daemon_client *c)
```

Defined at lines 1268 to 1366.

Answer an afpsld read request with data from an open file.

A request for more than AFPSL_IPC_MAX_READ bytes is answered with the error code before its data buffer is allocated.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0 once it sends the response, or AFPSL_IPC_RESULT_ERROR to close the connection when it can build none

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_write

```c
static unsigned char process_write(struct daemon_client *c)
```

Defined at lines 1379 to 1483.

Answer an afpsld write request by writing to an open file.

The request's data follows it on the connection and is read before anything else, so every answer leaves the connection at the next request. A request too short to name its data, or one that names more than a write carries, leaves it unread, and the connection ends with the answer.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [get_file_handle](commands.c.md#get_file_handle), [log_for_client](../lib/log.c.md#log_for_client), [ml_write](../lib/midlevel.c.md#ml_write), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_creat

```c
static unsigned char process_creat(struct daemon_client *c)
```

Defined at lines 1494 to 1569.

Answer an afpsld create request by creating a file at its path.

A file it made gets the mode the request names, as [ml_set_created_mode()](../lib/midlevel.c.md#ml_set_created_mode) gives it.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [ml_creat](../lib/midlevel.c.md#ml_creat), [ml_set_created_mode](../lib/midlevel.c.md#ml_set_created_mode), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_chmod

```c
static unsigned char process_chmod(struct daemon_client *c)
```

Defined at lines 1577 to 1649.

Answer an afpsld chmod request by setting an object's mode.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [ml_chmod](../lib/midlevel.c.md#ml_chmod), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_rename

```c
static unsigned char process_rename(struct daemon_client *c)
```

Defined at lines 1657 to 1720.

Answer an afpsld rename request by renaming or moving an object.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [ml_rename](../lib/midlevel.c.md#ml_rename), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_unlink

```c
static unsigned char process_unlink(struct daemon_client *c)
```

Defined at lines 1728 to 1799.

Answer an afpsld unlink request by deleting a file.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [ml_unlink](../lib/midlevel.c.md#ml_unlink), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_truncate

```c
static unsigned char process_truncate(struct daemon_client *c)
```

Defined at lines 1807 to 1878.

Answer an afpsld truncate request by setting a file's length.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [ml_truncate](../lib/midlevel.c.md#ml_truncate), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_utime

```c
static unsigned char process_utime(struct daemon_client *c)
```

Defined at lines 1886 to 1949.

Answer an afpsld utime request by setting an object's times.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [ml_utime](../lib/midlevel.c.md#ml_utime), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_mkdir

```c
static unsigned char process_mkdir(struct daemon_client *c)
```

Defined at lines 1957 to 2032.

Answer an afpsld mkdir request by creating a directory.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [ml_mkdir](../lib/midlevel.c.md#ml_mkdir), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_rmdir

```c
static unsigned char process_rmdir(struct daemon_client *c)
```

Defined at lines 2040 to 2114.

Answer an afpsld rmdir request by deleting an empty directory.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [ml_rmdir](../lib/midlevel.c.md#ml_rmdir), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_statfs

```c
static unsigned char process_statfs(struct daemon_client *c)
```

Defined at lines 2122 to 2200.

Answer an afpsld statfs request with a volume's size and free space.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result and the figures

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [ml_statfs](../lib/midlevel.c.md#ml_statfs), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_close

```c
static unsigned char process_close(struct daemon_client *c)
```

Defined at lines 2210 to 2253.

Answer an afpsld close request by closing an open fork.

The handle is cleared as it is taken, so a second close of it finds no fork.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [get_file_handle](commands.c.md#get_file_handle), [ml_close](../lib/midlevel.c.md#ml_close), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### same_fork

```c
static int same_fork(const struct afp_file_info *a, const struct afp_file_info *b)
```

Defined at lines 2266 to 2282.

Whether two handles name one fork of one file.

The file's node ID tells where both records carry one. A session reports it below AFP 3.0, and for a data fork on a server that announces FPCopyFile. Elsewhere the records' directory and name tell.

Parameters:
* `a`: a handle
* `b`: another

Returns: 1 when they do, or 0

Called by: [process_copy](commands.c.md#process_copy)

### process_copy

```c
static unsigned char process_copy(struct daemon_client *c)
```

Defined at lines 2295 to 2382.

Answer an afpsld copy request by copying between two open files.

The copy goes on the server when the volume's server can make it, and otherwise through the daemon, AFPSL_IPC_COPY_STEP bytes a call. A call copies at most SSIZE_MAX bytes, as its count says how many, and a copy within one file whose requested ranges overlap is refused.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result and the bytes copied

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [get_file_handle](commands.c.md#get_file_handle), [ml_copy_range_within](../lib/midlevel.c.md#ml_copy_range_within), [same_fork](commands.c.md#same_fork), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_stat

```c
static unsigned char process_stat(struct daemon_client *c)
```

Defined at lines 2390 to 2459.

Answer an afpsld stat request with a path's attributes.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result and the attributes

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [ml_getattr_fresh](../lib/midlevel.c.md#ml_getattr_fresh), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### send_metadata_response

```c
static void send_metadata_response(struct daemon_client *c, int error, const void *data, unsigned int data_size, unsigned int reported_size)
```

Defined at lines 2472 to 2497.

Send a metadata response.

Without memory for the response, the connection closes.

Parameters:
* `c`: the client
* `error`: 0, or the request's negative errno
* `data`: the bytes it returns, or NULL
* `data_size`: length of data
* `reported_size`: the size the response reports

Calls: [close_client_connection](daemon_client.c.md#close_client_connection), [finish_response](commands.c.md#finish_response), [send_command](daemon_client.c.md#send_command)

Called by: [process_metadata](commands.c.md#process_metadata)

### process_metadata

```c
static unsigned char process_metadata(struct daemon_client *c)
```

Defined at lines 2505 to 2734.

Answer an afpsld request on an attribute, FinderInfo or resource fork.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [ml_getfinderinfo](../lib/midlevel.c.md#ml_getfinderinfo), [ml_getresourcefork](../lib/midlevel.c.md#ml_getresourcefork), [ml_getxattr](../lib/midlevel.c.md#ml_getxattr), [ml_listxattr](../lib/midlevel.c.md#ml_listxattr), [ml_removefinderinfo](../lib/midlevel.c.md#ml_removefinderinfo), [ml_removeresourcefork](../lib/midlevel.c.md#ml_removeresourcefork), [ml_removexattr](../lib/midlevel.c.md#ml_removexattr), [ml_setfinderinfo](../lib/midlevel.c.md#ml_setfinderinfo), [ml_setresourcefork](../lib/midlevel.c.md#ml_setresourcefork), [ml_setxattr](../lib/midlevel.c.md#ml_setxattr), [ml_truncateresourcefork](../lib/midlevel.c.md#ml_truncateresourcefork), [send_metadata_response](commands.c.md#send_metadata_response), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### compare_readdir_names

```c
static int compare_readdir_names(const void *a, const void *b)
```

Defined at lines 2749 to 2754.

Order two listing entries by name, case folded.

Parameters:
* `a`: a struct [readdir_name](commands.c.md#struct-readdir_name)
* `b`: another

Returns: strcasecmp()'s result on their names

Called by: [process_readdir](commands.c.md#process_readdir)

### process_readdir

```c
static unsigned char process_readdir(struct daemon_client *c)
```

Defined at lines 2765 to 2957.

Answer a readdir request with a slice of the directory's listing.

Every request lists the directory whole, sorted by name case folded; the slice goes out in the stat form, with the end flag at the last entry.

Parameters:
* `c`: the client, with the request

Returns: AFPSL_IPC_RESULT_OK, or AFPSL_IPC_RESULT_ERROR

Calls: [afp_dirent_name](../lib/afp_internal.h.md#afp_dirent_name), [afp_dirent_to_stat](../lib/listing.c.md#afp_dirent_to_stat), [afp_listing_free](../lib/listing.c.md#afp_listing_free), [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [alloc_response](commands.c.md#alloc_response), [compare_readdir_names](commands.c.md#compare_readdir_names), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [ml_readdir](../lib/midlevel.c.md#ml_readdir), [send_command](daemon_client.c.md#send_command), [volume_server_is_connected](commands.c.md#volume_server_is_connected)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### server_address_matches

```c
static int server_address_matches(struct afp_server *server, struct addrinfo *address)
```

Defined at lines 2966 to 2982.

Whether a server's connection uses one of a list's addresses.

Parameters:
* `server`: the server
* `address`: the address list, or NULL

Returns: 1 when it does

Called by: [find_disconnected_server_hold](commands.c.md#find_disconnected_server_hold), [find_resumable_server_hold](commands.c.md#find_resumable_server_hold)

### server_auth_matches_reconnect

```c
static int server_auth_matches_reconnect(struct afp_server *server, const struct afpc_url *url, unsigned int uam_mask)
```

Defined at lines 2996 to 3011.

Whether a server's login is the one a restart asks for.

A server that no connect has handed to its client, a connect's status server, a probe, or a session whose first connect is still running, has no session to restart.

Parameters:
* `server`: the server
* `url`: the request, whose user names the login
* `uam_mask`: the UAMs the request allows, or 0 for any

Returns: 1 when it is, or 0

Called by: [find_disconnected_server_hold](commands.c.md#find_disconnected_server_hold)

### find_resumable_server_hold

```c
static struct afp_server * find_resumable_server_hold(void *priv, const struct afpc_url *url, unsigned int uam_mask, int *error)
```

Defined at lines 3028 to 3099.

Find the one connected session a resume names, held.

A resume without a password reuses a live session of this daemon at the URL's address, of the request's user and UAMs where it names them. A session that its connect has not handed to its client yet is not found.

Parameters:
* `priv`: the client, for log lines
* `url`: the request's server and login
* `uam_mask`: the UAMs the request allows, or 0 for any
* `error`: why none matched: ENOTCONN for none, EPROTO for a session without a valid signature, EEXIST for more than one

Returns: the server, held, or NULL

Calls: [afp_get_address](../lib/connect.c.md#afp_get_address), [afp_lock_server_list](../lib/afp.c.md#afp_lock_server_list), [afp_server_has_valid_signature](../lib/afp.c.md#afp_server_has_valid_signature), [afp_server_hold](../lib/afp.c.md#afp_server_hold), [afp_unlock_server_list](../lib/afp.c.md#afp_unlock_server_list), [get_server_base](../lib/afp.c.md#get_server_base), [server_address_matches](commands.c.md#server_address_matches)

Called by: [process_connect](commands.c.md#process_connect)

### find_disconnected_server_hold

```c
static struct afp_server * find_disconnected_server_hold(void *priv, const struct afpc_url *url, unsigned int uam_mask, struct addrinfo **resolved_address, int *error)
```

Defined at lines 3114 to 3234.

Find the one disconnected server a reconnect reaches, by signature.

Parameters:
* `priv`: the client, for log lines
* `url`: the request's server and login
* `uam_mask`: the UAMs the request allows, or 0 for any
* `resolved_address`: receives the URL's addresses on a match, or NULL
* `error`: receives why none matched, or NULL: EEXIST for several, EPROTO for a missing or differing signature, else ENOTCONN

Returns: the server, held, or NULL

Calls: [afp_get_address](../lib/connect.c.md#afp_get_address), [afp_lock_server_list](../lib/afp.c.md#afp_lock_server_list), [afp_server_has_valid_signature](../lib/afp.c.md#afp_server_has_valid_signature), [afp_server_hold](../lib/afp.c.md#afp_server_hold), [afp_server_probe](../lib/afp.c.md#afp_server_probe), [afp_signature_is_valid](../lib/afp.c.md#afp_signature_is_valid), [afp_unlock_server_list](../lib/afp.c.md#afp_unlock_server_list), [get_server_base](../lib/afp.c.md#get_server_base), [server_address_matches](commands.c.md#server_address_matches), [server_auth_matches_reconnect](commands.c.md#server_auth_matches_reconnect)

Called by: [process_connect](commands.c.md#process_connect)

### reconnect_disconnected_server

```c
static int reconnect_disconnected_server(void *priv, struct afp_server *server, const struct afpc_url *url, struct addrinfo *address)
```

Defined at lines 3252 to 3283.

Restart the session of a server that is disconnected.

The server's lock is held while its session restarts. A server that a disconnect removed meanwhile is not restarted, one that a request restarted meanwhile is left as it is, and one that another thread, which takes no lock, is reconnecting fails with ECONNRESET. The server takes the address, or it is freed.

Parameters:
* `priv`: the client, for the log
* `server`: the server
* `url`: the URL the client gave, whose password logs in
* `address`: the address the server is reached at

Returns: 0, 1 for a server a disconnect removed meanwhile, or -1 with errno the error of the reconnect

Calls: [afp_server_restart](../lib/afp.c.md#afp_server_restart), [log_for_client](../lib/log.c.md#log_for_client)

Called by: [process_connect](commands.c.md#process_connect)

### process_connect

```c
static int process_connect(struct daemon_client *c)
```

Defined at lines 3292 to 3471.

Answer an afpsld connect request: resume, reconnect or log in anew.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result, or -1 to close the client for a request cut short

Calls: [afp_lock_server_list](../lib/afp.c.md#afp_lock_server_list), [afp_server_full_connect](../lib/connect.c.md#afp_server_full_connect), [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_unlock_server_list](../lib/afp.c.md#afp_unlock_server_list), [afp_validate_username](../lib/utils.c.md#afp_validate_username), [find_disconnected_server_hold](commands.c.md#find_disconnected_server_hold), [find_resumable_server_hold](commands.c.md#find_resumable_server_hold), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [reconnect_disconnected_server](commands.c.md#reconnect_disconnected_server), [send_command](daemon_client.c.md#send_command), [signal_main_thread](../lib/loop.c.md#signal_main_thread)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_attach

```c
static int process_attach(struct daemon_client *c)
```

Defined at lines 3483 to 3572.

Answer an afpsld attach by attaching a volume of a connected server.

A volume that is attached is answered as a fresh attach is, with its id. The attach's options join the volume's, but for its deny-write mode, which is the client's own: it decides the client's later opens.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the result and the volume

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_validate_username](../lib/utils.c.md#afp_validate_username), [command_sub_attach_volume](commands.c.md#command_sub_attach_volume), [find_server_by_pointer](../lib/afp.c.md#find_server_by_pointer), [find_volume_by_name](../lib/afp.c.md#find_volume_by_name), [finish_response](commands.c.md#finish_response), [log_for_client](../lib/log.c.md#log_for_client), [send_command](daemon_client.c.md#send_command), [signal_main_thread](../lib/loop.c.md#signal_main_thread)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### send_desktop_data_response

```c
static void send_desktop_data_response(struct daemon_client *c, int error, const void *data, uint32_t size)
```

Defined at lines 3586 to 3617.

Send a desktop database response.

Data past AFPSL_IPC_MAX_RESPONSE goes as -E2BIG; without memory for the response, the connection closes.

Parameters:
* `c`: the client
* `error`: 0, or the request's negative errno
* `data`: the bytes it returns, or NULL
* `size`: length of data

Calls: [close_client_connection](daemon_client.c.md#close_client_connection), [finish_response](commands.c.md#finish_response), [send_command](daemon_client.c.md#send_command)

Called by: [process_desktop_code](commands.c.md#process_desktop_code), [process_desktop_path](commands.c.md#process_desktop_path)

### process_desktop_path

```c
static unsigned char process_desktop_path(struct daemon_client *c)
```

Defined at lines 3625 to 3682.

Answer an afpsld desktop request for an object's Finder comment.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the errno and the comment

Calls: [afp_getcomment](../lib/proto_desktop.c.md#afp_getcomment), [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [desktop_ensure_open](commands.c.md#desktop_ensure_open), [desktop_error](commands.c.md#desktop_error), [ml_getattr_fresh](../lib/midlevel.c.md#ml_getattr_fresh), [ml_resolve](../lib/midlevel.c.md#ml_resolve), [send_desktop_data_response](commands.c.md#send_desktop_data_response)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_desktop_set_comment

```c
static unsigned char process_desktop_set_comment(struct daemon_client *c)
```

Defined at lines 3690 to 3770.

Answer an afpsld desktop request that sets an object's Finder comment.

Parameters:
* `c`: the client, whose complete packet holds the request

Returns: 0, the response carrying the errno

Calls: [afp_addcomment_sized](../lib/proto_desktop.c.md#afp_addcomment_sized), [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [desktop_ensure_open](commands.c.md#desktop_ensure_open), [desktop_error](commands.c.md#desktop_error), [finish_response](commands.c.md#finish_response), [ml_getattr_fresh](../lib/midlevel.c.md#ml_getattr_fresh), [ml_resolve](../lib/midlevel.c.md#ml_resolve), [send_command](daemon_client.c.md#send_command)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### process_desktop_code

```c
static unsigned char process_desktop_code(struct daemon_client *c)
```

Defined at lines 3780 to 3897.

Answer a desktop database request.

The answer, its errno included, goes to the client from here.

Parameters:
* `c`: the client, with the request

Returns: 0

Calls: [afp_dirent_time](../lib/listing.c.md#afp_dirent_time), [afp_getappl](../lib/proto_desktop.c.md#afp_getappl), [afp_geticon](../lib/proto_desktop.c.md#afp_geticon), [afp_geticoninfo](../lib/proto_desktop.c.md#afp_geticoninfo), [afp_server_release](../lib/afp.c.md#afp_server_release), [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [desktop_ensure_open](commands.c.md#desktop_ensure_open), [desktop_error](commands.c.md#desktop_error), [finish_response](commands.c.md#finish_response), [send_command](daemon_client.c.md#send_command), [send_desktop_data_response](commands.c.md#send_desktop_data_response)

Called by: [process_command_thread](commands.c.md#process_command_thread)

### command_gate

```c
static pthread_mutex_t * command_gate(const struct daemon_client *c, struct afp_server **server)
```

Defined at lines 3911 to 3986.

Find the lock that serialises a command.

A command that addresses a volume or a server runs under the lock of that server, so commands on different servers run together, and an exit under the exits' lock. The others take none here: a password change takes its server's lock itself.

Parameters:
* `c`: the client, whose complete packet holds the command
* `server`: the server the command addresses, held, or NULL

Returns: the lock to hold while the command runs, or NULL for none

Calls: [afp_volume_find_by_pointer_hold](../lib/afp.c.md#afp_volume_find_by_pointer_hold), [find_server_by_pointer](../lib/afp.c.md#find_server_by_pointer)

Called by: [process_command_thread](commands.c.md#process_command_thread)

Uses file-scope variables: `exit_mutex`

Mentioned in the documentation of: [process_command_thread](commands.c.md#process_command_thread)

### process_command_thread

```c
static void * process_command_thread(void *other)
```

Defined at lines 3997 to 4189.

Run one command of a client on a worker thread.

The command runs under the lock [command_gate()](commands.c.md#command_gate) names, and one that fails ends the connection.

Parameters:
* `other`: the client, whose complete packet holds the command

Returns: NULL

Calls: [afp_server_release](../lib/afp.c.md#afp_server_release), [afpsl_ipc_command_name](commands.c.md#afpsl_ipc_command_name), [close_client_connection](daemon_client.c.md#close_client_connection), [command_gate](commands.c.md#command_gate), [daemon_client_command_started](daemon_client.c.md#daemon_client_command_started), [ll_set_thread_deny_write](../lib/lowlevel.c.md#ll_set_thread_deny_write), [log_for_client](../lib/log.c.md#log_for_client), [process_attach](commands.c.md#process_attach), [process_changepw](commands.c.md#process_changepw), [process_chmod](commands.c.md#process_chmod), [process_close](commands.c.md#process_close), [process_connect](commands.c.md#process_connect), [process_copy](commands.c.md#process_copy), [process_creat](commands.c.md#process_creat), [process_desktop_code](commands.c.md#process_desktop_code), [process_desktop_path](commands.c.md#process_desktop_path), [process_desktop_set_comment](commands.c.md#process_desktop_set_comment), [process_detach](commands.c.md#process_detach), [process_disconnect](commands.c.md#process_disconnect), [process_exit](commands.c.md#process_exit), [process_getvolid](commands.c.md#process_getvolid), [process_getvols](commands.c.md#process_getvols), [process_hello](commands.c.md#process_hello), [process_metadata](commands.c.md#process_metadata), [process_mkdir](commands.c.md#process_mkdir), [process_open](commands.c.md#process_open), [process_read](commands.c.md#process_read), [process_readdir](commands.c.md#process_readdir), [process_rename](commands.c.md#process_rename), [process_rmdir](commands.c.md#process_rmdir), [process_serverinfo](commands.c.md#process_serverinfo), [process_stat](commands.c.md#process_stat), [process_statfs](commands.c.md#process_statfs), [process_status](commands.c.md#process_status), [process_truncate](commands.c.md#process_truncate), [process_unlink](commands.c.md#process_unlink), [process_utime](commands.c.md#process_utime), [process_write](commands.c.md#process_write)

Called by: [process_command](commands.c.md#process_command)

### process_command

```c
int process_command(struct daemon_client *c)
```

Defined at lines 4198 to 4287.

Read a client's request, and start a thread for it once complete.

Parameters:
* `c`: the client

Returns: 0 once the thread starts, 2 while the request is incomplete, or -1 to close the client

Calls: [log_for_client](../lib/log.c.md#log_for_client), [process_command_thread](commands.c.md#process_command_thread), [rm_fd_and_signal](../lib/loop.c.md#rm_fd_and_signal)

Called by: [process_client_fds](daemon_client.c.md#process_client_fds)

### command_sub_attach_volume

```c
struct afp_volume * command_sub_attach_volume(struct daemon_client *c, struct afp_server *server, char *volname, char *volpassword, int *response_result)
```

Defined at lines 4301 to 4388.

Attach to a volume of a server.

Parameters:
* `c`: the client asking, for its log
* `server`: the server of the volume
* `volname`: the volume's name
* `volpassword`: its password, NULL or empty for none
* `response_result`: AFPSL_IPC_RESULT_OK, or _NOVOLUME, _ALREADY_ATTACHED, _VOLPASS_NEEDED or _ERROR_UNKNOWN; may be NULL

Returns: the volume, or NULL when it could not be attached

Calls: [afp_detect_mapping](../lib/users.c.md#afp_detect_mapping), [afp_list_volnames](../lib/afp.c.md#afp_list_volnames), [find_volume_by_name](../lib/afp.c.md#find_volume_by_name), [log_for_client](../lib/log.c.md#log_for_client), [volopen](commands.c.md#volopen)

Called by: [process_attach](commands.c.md#process_attach)

# Types

### struct handle_slot

Defined at line 64.
* `struct afp_file_info * fp`
* `struct afp_volume * volume`

### struct readdir_name

A listing entry under its name, for the sort.

Defined at line 2737.
* `const char * name`
* `const struct afp_dirent * e`

# Macros

* Undocumented: `MAX_OPEN_FILES`

# File-scope variables

`exit_mutex`, `file_handle_mutex`, `file_handle_table`
