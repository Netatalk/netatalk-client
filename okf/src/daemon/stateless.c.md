---
type: C Source File
title: "daemon/stateless.c"
description: "libafpsl's calls to afpsld, and its URL, UAM and log helpers"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/daemon/stateless.c"
tags: ["daemon"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [daemon](../daemon.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [lib/afp_internal.h](../lib/afp_internal.h.md)
* [lib/client.h](../lib/client.h.md)
* [lib/mapping.h](../lib/mapping.h.md)
* [lib/uam_registry.h](../lib/uam_registry.h.md)
* [lib/utils.h](../lib/utils.h.md)
* [netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md)
* [stateless_internal.h](stateless_internal.h.md)
* [stateless_ipc.h](stateless_ipc.h.md)
* System headers: `bsd/string.h`, `errno.h`, `fcntl.h`, `getopt.h`, `limits.h`, `stddef.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/param.h`, `sys/shm.h`, `sys/socket.h`, `sys/stat.h`, `sys/types.h`, `sys/un.h`, `sys/wait.h`, `syslog.h`, `time.h`, `unistd.h`

# Functions

### close_connection

```c
static void close_connection(void)
```

Defined at lines 76 to 82.

Called by: [afp_sl_detach](stateless.c.md#afp_sl_detach), [afp_sl_disconnect](stateless.c.md#afp_sl_disconnect), [afp_sl_read](stateless.c.md#afp_sl_read), [afp_sl_readdir](stateless.c.md#afp_sl_readdir), [afp_sl_write](stateless.c.md#afp_sl_write), [connect_daemon_once](stateless.c.md#connect_daemon_once), [desktop_read_data](stateless.c.md#desktop_read_data), [metadata_call](stateless.c.md#metadata_call), [read_answer](stateless.c.md#read_answer), [send_command](stateless.c.md#send_command), [send_to_daemon](stateless.c.md#send_to_daemon)

Uses file-scope variables: `connection`

### default_log_callback

```c
static void default_log_callback(void *user_data, int loglevel, const char *message)
```

Defined at lines 84 to 90.

### report_exec_failure

```c
static void report_exec_failure(int fd, int child_errno)
```

Defined at lines 102 to 111.

Called by: [start_afpsld](stateless.c.md#start_afpsld)

### wire_path_length

```c
static int wire_path_length(const char *path, size_t *len)
```

Defined at lines 113 to 116.

Calls: [afpc_path_validate](../lib/path.c.md#afpc_path_validate)

Called by: [afp_sl_chmod](stateless.c.md#afp_sl_chmod), [afp_sl_creat](stateless.c.md#afp_sl_creat), [afp_sl_desktop_get_comment](stateless.c.md#afp_sl_desktop_get_comment), [afp_sl_desktop_set_comment](stateless.c.md#afp_sl_desktop_set_comment), [afp_sl_mkdir](stateless.c.md#afp_sl_mkdir), [afp_sl_open](stateless.c.md#afp_sl_open), [afp_sl_readdir](stateless.c.md#afp_sl_readdir), [afp_sl_rename](stateless.c.md#afp_sl_rename), [afp_sl_rmdir](stateless.c.md#afp_sl_rmdir), [afp_sl_stat](stateless.c.md#afp_sl_stat), [afp_sl_statfs](stateless.c.md#afp_sl_statfs), [afp_sl_truncate](stateless.c.md#afp_sl_truncate), [afp_sl_unlink](stateless.c.md#afp_sl_unlink), [afp_sl_utime](stateless.c.md#afp_sl_utime), [metadata_call](stateless.c.md#metadata_call)

### copy_url_for_ipc

```c
static void copy_url_for_ipc(struct afpc_url *dest, const struct afpc_url *src)
```

Defined at lines 122 to 127.

Called by: [afp_sl_attach](stateless.c.md#afp_sl_attach), [afp_sl_changepw](stateless.c.md#afp_sl_changepw), [afp_sl_connect_with_flags](stateless.c.md#afp_sl_connect_with_flags), [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [afp_sl_getvols](stateless.c.md#afp_sl_getvols), [afp_sl_serverinfo](stateless.c.md#afp_sl_serverinfo)

### stateless_log_message

```c
static void stateless_log_message(int loglevel, const char *message)
```

Defined at lines 129 to 137.

Calls: [sanitize_text](../lib/utils.c.md#sanitize_text)

Called by: [afp_sl_dispatch_response_logs](stateless.c.md#afp_sl_dispatch_response_logs), [afp_sl_read](stateless.c.md#afp_sl_read), [afp_sl_read_framed_response](stateless.c.md#afp_sl_read_framed_response), [afp_sl_write](stateless.c.md#afp_sl_write), [connect_daemon_once](stateless.c.md#connect_daemon_once), [daemon_connect](stateless.c.md#daemon_connect), [ipc_handshake](stateless.c.md#ipc_handshake), [send_to_daemon](stateless.c.md#send_to_daemon), [start_afpsld](stateless.c.md#start_afpsld), [stateless_log_command_errno](stateless.c.md#stateless_log_command_errno), [stateless_log_errno](stateless.c.md#stateless_log_errno)

Uses file-scope variables: `log_callback`, `log_callback_data`

### stateless_log_errno

```c
static void stateless_log_errno(int loglevel, const char *context, int error_number)
```

Defined at lines 139 to 146.

Calls: [stateless_log_message](stateless.c.md#stateless_log_message)

Called by: [afp_sl_read_framed_response](stateless.c.md#afp_sl_read_framed_response), [connect_daemon_once](stateless.c.md#connect_daemon_once), [start_afpsld](stateless.c.md#start_afpsld)

### stateless_log_command_errno

```c
static void stateless_log_command_errno(int loglevel, unsigned int command, int error_number)
```

Defined at lines 148 to 156.

Calls: [stateless_log_message](stateless.c.md#stateless_log_message)

Called by: [send_command](stateless.c.md#send_command)

### afp_sl_set_log_callback

```c
void afp_sl_set_log_callback(afp_sl_log_callback callback, void *user_data)
```

Defined at lines 158 to 162. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Called by: [afpc_sl_command](../control/controller_sl.c.md#afpc_sl_command), [cmdline_afp_setup_logging](../cmdline/cmdline_afp.c.md#cmdline_afp_setup_logging)

Uses file-scope variables: `log_callback`, `log_callback_data`

### afp_sl_default_uams

```c
unsigned int afp_sl_default_uams(void)
```

Defined at lines 164 to 167. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [default_uams_mask](../lib/uams.c.md#default_uams_mask)

Called by: [afp_sl_uam_by_name](stateless.c.md#afp_sl_uam_by_name), [get_uam_mask_for_url](../cmdline/cmdline_afp.c.md#get_uam_mask_for_url)

### afp_sl_uam_by_name

```c
unsigned int afp_sl_uam_by_name(const char *name)
```

Defined at lines 169 to 179. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_default_uams](stateless.c.md#afp_sl_default_uams), [uam_string_to_bitmap](../lib/uams_def.c.md#uam_string_to_bitmap)

Called by: [get_uam_mask_for_url](../cmdline/cmdline_afp.c.md#get_uam_mask_for_url)

### afp_sl_url_init

```c
void afp_sl_url_init(struct afpc_url *url)
```

Defined at lines 181 to 184.

Calls: [afp_default_url](../lib/afp_url.c.md#afp_default_url)

Called by: [cmdline_afp_setup](../cmdline/cmdline_afp.c.md#cmdline_afp_setup), [main](../cmdline/cmdline_main.c.md#main)

### afp_sl_url_clear

```c
void afp_sl_url_clear(struct afpc_url *url)
```

Defined at lines 186 to 194.

Calls: [afpc_path_clear](../lib/path.c.md#afpc_path_clear)

Called by: [afp_sl_url_copy](stateless.c.md#afp_sl_url_copy), [cmdline_afp_exit](../cmdline/cmdline_afp.c.md#cmdline_afp_exit), [cmdline_afp_setup](../cmdline/cmdline_afp.c.md#cmdline_afp_setup), [main](../cmdline/cmdline_main.c.md#main)

### afp_sl_url_set_path

```c
int afp_sl_url_set_path(struct afpc_url *url, const char *path)
```

Defined at lines 196 to 203.

Calls: [afpc_path_set](../lib/path.c.md#afpc_path_set)

### afp_sl_url_copy

```c
int afp_sl_url_copy(struct afpc_url *dest, const struct afpc_url *src)
```

Defined at lines 205 to 227.

Calls: [afp_sl_url_clear](stateless.c.md#afp_sl_url_clear), [afpc_path_copy](../lib/path.c.md#afpc_path_copy)

### afp_sl_url_parse

```c
int afp_sl_url_parse(struct afpc_url *url, const char *text)
```

Defined at lines 229 to 232.

Calls: [afp_parse_url_quiet](../lib/afp_url.c.md#afp_parse_url_quiet)

Called by: [cmdline_afp_setup](../cmdline/cmdline_afp.c.md#cmdline_afp_setup), [main](../cmdline/cmdline_main.c.md#main)

### afp_sl_response_content_length

```c
int afp_sl_response_content_length(const char *response, size_t len, size_t *content_len)
```

Defined at lines 234 to 253.

Called by: [afp_sl_dispatch_response_logs](stateless.c.md#afp_sl_dispatch_response_logs), [afp_sl_readdir](stateless.c.md#afp_sl_readdir), [metadata_call](stateless.c.md#metadata_call), [read_response_tail](stateless.c.md#read_response_tail)

### afp_sl_dispatch_response_logs

```c
int afp_sl_dispatch_response_logs(const char *response, size_t len)
```

Defined at lines 255 to 297.

Calls: [afp_sl_response_content_length](stateless.c.md#afp_sl_response_content_length), [stateless_log_message](stateless.c.md#stateless_log_message)

Called by: [metadata_call](stateless.c.md#metadata_call), [read_answer](stateless.c.md#read_answer), [read_response_tail](stateless.c.md#read_response_tail)

### read_response_tail

```c
static int read_response_tail(unsigned int total_len, size_t prefix_len, char **tail, size_t *content_len)
```

Defined at lines 299 to 324.

Calls: [afp_sl_dispatch_response_logs](stateless.c.md#afp_sl_dispatch_response_logs), [afp_sl_response_content_length](stateless.c.md#afp_sl_response_content_length), [read_bytes_with_timeout](stateless.c.md#read_bytes_with_timeout)

Called by: [afp_sl_read](stateless.c.md#afp_sl_read), [afp_sl_write](stateless.c.md#afp_sl_write), [desktop_read_data](stateless.c.md#desktop_read_data)

Uses file-scope variables: `connection`

### start_afpsld

```c
static int start_afpsld(void)
```

Defined at lines 326 to 398.

Calls: [report_exec_failure](stateless.c.md#report_exec_failure), [stateless_log_errno](stateless.c.md#stateless_log_errno), [stateless_log_message](stateless.c.md#stateless_log_message)

Called by: [connect_daemon_once](stateless.c.md#connect_daemon_once)

### connect_daemon_once

```c
static int connect_daemon_once(unsigned int daemon_uid)
```

Defined at lines 407 to 480.

Connect to the user's afpsld, starting it when none listens, and agree the protocol, unless a connection is open.

Parameters:
* `daemon_uid`: the user whose daemon to reach

Returns: 0, [ipc_handshake()](stateless.c.md#ipc_handshake)'s error, or -1 after logging why

Calls: [close_connection](stateless.c.md#close_connection), [ipc_handshake](stateless.c.md#ipc_handshake), [start_afpsld](stateless.c.md#start_afpsld), [stateless_log_errno](stateless.c.md#stateless_log_errno), [stateless_log_message](stateless.c.md#stateless_log_message)

Called by: [daemon_connect](stateless.c.md#daemon_connect)

Uses file-scope variables: `connection`

### daemon_connect

```c
int daemon_connect(unsigned int daemon_uid)
```

Defined at lines 494 to 509.

Reach the user's afpsld and agree the protocol, unless connected.

A daemon whose last client's exit has closed its pool closes a connection it accepts after; the second try finds or starts its successor. One that closes the second too has no room for a client, or predates the hello.

Parameters:
* `daemon_uid`: the user whose daemon to reach

Returns: 0, or a negative errno after logging why: [ipc_handshake()](stateless.c.md#ipc_handshake)'s error, or -ECONNREFUSED when no daemon can be reached

Calls: [connect_daemon_once](stateless.c.md#connect_daemon_once), [stateless_log_message](stateless.c.md#stateless_log_message)

Called by: [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection)

### afp_sl_read_framed_response

```c
int afp_sl_read_framed_response(int fd, char *data, size_t capacity, size_t *response_len)
```

Defined at lines 525 to 635.

Read one complete length-prefixed response from afpsld.

The frames that say the command still runs are skipped. Each read has its own wait, so a command may run as long as those frames come.

Parameters:
* `fd`: the connection to the daemon
* `data`: receives the response
* `capacity`: bytes of data
* `response_len`: the response's length

Returns: 0, or -1 when the daemon sends nothing for AFPSL_IPC_SILENCE_SECONDS, which sets errno to ETIMEDOUT, or when the answer does not fit, is malformed, or the connection fails

Calls: [stateless_log_errno](stateless.c.md#stateless_log_errno), [stateless_log_message](stateless.c.md#stateless_log_message)

Called by: [read_answer](stateless.c.md#read_answer)

### read_answer

```c
static int read_answer(void)
```

Defined at lines 638 to 666.

Calls: [afp_sl_dispatch_response_logs](stateless.c.md#afp_sl_dispatch_response_logs), [afp_sl_read_framed_response](stateless.c.md#afp_sl_read_framed_response), [close_connection](stateless.c.md#close_connection)

Called by: [afp_sl_attach](stateless.c.md#afp_sl_attach), [afp_sl_connect_with_flags](stateless.c.md#afp_sl_connect_with_flags), [afp_sl_detach](stateless.c.md#afp_sl_detach), [afp_sl_exit](stateless.c.md#afp_sl_exit), [afp_sl_getvols](stateless.c.md#afp_sl_getvols), [afp_sl_readdir](stateless.c.md#afp_sl_readdir), [afp_sl_status](stateless.c.md#afp_sl_status), [ipc_handshake](stateless.c.md#ipc_handshake), [send_to_daemon](stateless.c.md#send_to_daemon)

Uses file-scope variables: `connection`

### ipc_handshake

```c
static int ipc_handshake(void)
```

Defined at lines 680 to 730.

Agree the protocol with the daemon on a new connection.

A daemon of another protocol answers -EPROTONOSUPPORT, apart from the -EPROTO with which a session refuses a server's changed identity.

Returns: 0, -ETIMEDOUT when no answer comes within the wait, -ECONNRESET when the connection fails before a whole answer, -EPROTONOSUPPORT when the daemon answers in another protocol, or -ENOTSUP for a process that asked for the deny-write mode from a daemon without it

Calls: [read_answer](stateless.c.md#read_answer), [send_command](stateless.c.md#send_command), [stateless_log_message](stateless.c.md#stateless_log_message)

Called by: [connect_daemon_once](stateless.c.md#connect_daemon_once)

Uses file-scope variables: `connection`, `deny_write_requested`

Mentioned in the documentation of: [connect_daemon_once](stateless.c.md#connect_daemon_once), [daemon_connect](stateless.c.md#daemon_connect)

### write_bytes

```c
static int write_bytes(int fd, const char *buf, size_t len)
```

Defined at lines 733 to 753.

Called by: [afp_sl_write](stateless.c.md#afp_sl_write), [send_command](stateless.c.md#send_command)

### read_bytes_with_timeout

```c
static int read_bytes_with_timeout(int fd, char *buf, size_t len)
```

Defined at lines 756 to 792.

Called by: [afp_sl_disconnect](stateless.c.md#afp_sl_disconnect), [afp_sl_read_answer_start](stateless.c.md#afp_sl_read_answer_start), [metadata_call](stateless.c.md#metadata_call), [read_response_tail](stateless.c.md#read_response_tail)

### afp_sl_read_answer_start

```c
int afp_sl_read_answer_start(int fd, char *buf, size_t len)
```

Defined at lines 805 to 829.

Read the first len bytes of the daemon's answer to a command.

The frames that say the command still runs come before the answer, and are skipped.

Parameters:
* `fd`: the connection to the daemon
* `buf`: receives the bytes, a response header's worth at least
* `len`: bytes to read

Returns: 0, or -1 when a read fails or waits AFPSL_IPC_SILENCE_SECONDS

Calls: [read_bytes_with_timeout](stateless.c.md#read_bytes_with_timeout)

Called by: [afp_sl_read](stateless.c.md#afp_sl_read), [afp_sl_write](stateless.c.md#afp_sl_write), [desktop_read_data](stateless.c.md#desktop_read_data), [metadata_call](stateless.c.md#metadata_call)

### send_command

```c
static int send_command(unsigned int len, const char *data, unsigned int num)
```

Defined at lines 831 to 841.

Calls: [close_connection](stateless.c.md#close_connection), [stateless_log_command_errno](stateless.c.md#stateless_log_command_errno), [write_bytes](stateless.c.md#write_bytes)

Called by: [afp_sl_attach](stateless.c.md#afp_sl_attach), [afp_sl_connect_with_flags](stateless.c.md#afp_sl_connect_with_flags), [afp_sl_detach](stateless.c.md#afp_sl_detach), [afp_sl_exit](stateless.c.md#afp_sl_exit), [afp_sl_getvols](stateless.c.md#afp_sl_getvols), [afp_sl_read](stateless.c.md#afp_sl_read), [afp_sl_readdir](stateless.c.md#afp_sl_readdir), [afp_sl_status](stateless.c.md#afp_sl_status), [afp_sl_write](stateless.c.md#afp_sl_write), [desktop_send_data_request](stateless.c.md#desktop_send_data_request), [ipc_handshake](stateless.c.md#ipc_handshake), [metadata_call](stateless.c.md#metadata_call), [send_to_daemon](stateless.c.md#send_to_daemon)

Uses file-scope variables: `connection`

### send_to_daemon

```c
static int send_to_daemon(char *request, int req_len, char *reply, int reply_len)
```

Defined at lines 843 to 872.

Calls: [close_connection](stateless.c.md#close_connection), [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [read_answer](stateless.c.md#read_answer), [send_command](stateless.c.md#send_command), [stateless_log_message](stateless.c.md#stateless_log_message)

Called by: [afp_sl_changepw](stateless.c.md#afp_sl_changepw), [afp_sl_chmod](stateless.c.md#afp_sl_chmod), [afp_sl_close](stateless.c.md#afp_sl_close), [afp_sl_copy](stateless.c.md#afp_sl_copy), [afp_sl_creat](stateless.c.md#afp_sl_creat), [afp_sl_desktop_get_appl](stateless.c.md#afp_sl_desktop_get_appl), [afp_sl_desktop_get_icon_info](stateless.c.md#afp_sl_desktop_get_icon_info), [afp_sl_desktop_set_comment](stateless.c.md#afp_sl_desktop_set_comment), [afp_sl_disconnect](stateless.c.md#afp_sl_disconnect), [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [afp_sl_mkdir](stateless.c.md#afp_sl_mkdir), [afp_sl_open](stateless.c.md#afp_sl_open), [afp_sl_rename](stateless.c.md#afp_sl_rename), [afp_sl_rmdir](stateless.c.md#afp_sl_rmdir), [afp_sl_serverinfo](stateless.c.md#afp_sl_serverinfo), [afp_sl_stat](stateless.c.md#afp_sl_stat), [afp_sl_statfs](stateless.c.md#afp_sl_statfs), [afp_sl_truncate](stateless.c.md#afp_sl_truncate), [afp_sl_unlink](stateless.c.md#afp_sl_unlink), [afp_sl_utime](stateless.c.md#afp_sl_utime)

Uses file-scope variables: `connection`

### afp_sl_exit

```c
int afp_sl_exit(void)
```

Defined at lines 874 to 894. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [read_answer](stateless.c.md#read_answer), [send_command](stateless.c.md#send_command), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [afpc_sl_command](../control/controller_sl.c.md#afpc_sl_command), [com_disconnect](../cmdline/cmdline_afp.c.md#com_disconnect), [recover_session](../cmdline/cmdline_afp.c.md#recover_session)

### afp_sl_status

```c
int afp_sl_status(const char *volumename, const char *servername, char *text, unsigned int *remaining)
```

Defined at lines 902 to 945. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [read_answer](stateless.c.md#read_answer), [send_command](stateless.c.md#send_command), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [afpc_sl_command](../control/controller_sl.c.md#afpc_sl_command), [com_status](../cmdline/cmdline_afp.c.md#com_status)

Uses file-scope variables: `connection`

### afp_sl_getvolid

```c
int afp_sl_getvolid(afpc_server_t serverid, struct afpc_url *url, afpc_volume_t *volid)
```

Defined at lines 955 to 1011. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_resume](stateless.c.md#afp_sl_resume), [copy_url_for_ipc](stateless.c.md#copy_url_for_ipc), [default_uams_mask](../lib/uams.c.md#default_uams_mask), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [afp_sl_chmod](stateless.c.md#afp_sl_chmod), [afp_sl_creat](stateless.c.md#afp_sl_creat), [afp_sl_detach](stateless.c.md#afp_sl_detach), [afp_sl_mkdir](stateless.c.md#afp_sl_mkdir), [afp_sl_open](stateless.c.md#afp_sl_open), [afp_sl_readdir](stateless.c.md#afp_sl_readdir), [afp_sl_rename](stateless.c.md#afp_sl_rename), [afp_sl_rmdir](stateless.c.md#afp_sl_rmdir), [afp_sl_stat](stateless.c.md#afp_sl_stat), [afp_sl_statfs](stateless.c.md#afp_sl_statfs), [afp_sl_truncate](stateless.c.md#afp_sl_truncate), [afp_sl_unlink](stateless.c.md#afp_sl_unlink), [afp_sl_utime](stateless.c.md#afp_sl_utime)

### afp_sl_stat

```c
int afp_sl_stat(afpc_volume_t *volid, const char *path, struct afpc_url *url, struct stat *stat)
```

Defined at lines 1013 to 1074. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [cmdline_batch_transfer](../cmdline/cmdline_afp.c.md#cmdline_batch_transfer), [cmdline_server_startup](../cmdline/cmdline_afp.c.md#cmdline_server_startup), [com_cd](../cmdline/cmdline_afp.c.md#com_cd), [com_chmod](../cmdline/cmdline_afp.c.md#com_chmod), [com_copy](../cmdline/cmdline_afp.c.md#com_copy), [com_delete](../cmdline/cmdline_afp.c.md#com_delete), [com_get](../cmdline/cmdline_afp.c.md#com_get), [com_get_file](../cmdline/cmdline_afp.c.md#com_get_file), [com_rmdir](../cmdline/cmdline_afp.c.md#com_rmdir), [copy_remote_file](../cmdline/cmdline_afp.c.md#copy_remote_file), [copy_remote_tree](../cmdline/cmdline_afp.c.md#copy_remote_tree), [download_directory](../cmdline/cmdline_afp.c.md#download_directory), [make_remote_directory](../cmdline/cmdline_afp.c.md#make_remote_directory), [remote_path_within](../cmdline/cmdline_afp.c.md#remote_path_within), [retrieve_file](../cmdline/cmdline_afp.c.md#retrieve_file)

### afp_sl_open

```c
int afp_sl_open(afpc_volume_t *volid, const char *path, struct afpc_url *url, unsigned int *fileid, unsigned int mode)
```

Defined at lines 1076 to 1138. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [copy_remote_file](../cmdline/cmdline_afp.c.md#copy_remote_file), [open_created_file](../cmdline/cmdline_afp.c.md#open_created_file), [retrieve_file](../cmdline/cmdline_afp.c.md#retrieve_file)

Mentioned in the documentation of: [afp_sl_read](stateless.c.md#afp_sl_read), [afp_sl_write](stateless.c.md#afp_sl_write), [open_created_file](../cmdline/cmdline_afp.c.md#open_created_file)

### afp_sl_read

```c
int afp_sl_read(afpc_volume_t *volid, unsigned int fileid, unsigned int resource, unsigned long long start, unsigned int length, unsigned int *received, unsigned int *eof, char *data)
```

Defined at lines 1157 to 1231. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Read from an open file through the daemon.

A length past the daemon's limit reads that much, and received says how much.

Parameters:
* `volid`: the volume of the file
* `fileid`: the handle that [afp_sl_open()](stateless.c.md#afp_sl_open) gave
* `resource`: unused
* `start`: byte offset to read from
* `length`: bytes to read
* `received`: the bytes read
* `eof`: 1 when the read reached the end of the file
* `data`: receives the bytes, length of them at most

Returns: 0, or a negative errno

Calls: [afp_sl_read_answer_start](stateless.c.md#afp_sl_read_answer_start), [close_connection](stateless.c.md#close_connection), [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [read_response_tail](stateless.c.md#read_response_tail), [send_command](stateless.c.md#send_command), [server_result_to_errno](stateless.c.md#server_result_to_errno), [stateless_log_message](stateless.c.md#stateless_log_message)

Called by: [retrieve_file](../cmdline/cmdline_afp.c.md#retrieve_file)

Uses file-scope variables: `connection`

### afp_sl_write

```c
int afp_sl_write(afpc_volume_t *volid, unsigned int fileid, unsigned int resource, unsigned long long offset, unsigned int size, unsigned int *written, const char *data)
```

Defined at lines 1247 to 1322. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Write to an open file through the daemon.

A size past the daemon's limit writes that much, and written says how much.

Parameters:
* `volid`: the volume of the file
* `fileid`: the handle that [afp_sl_open()](stateless.c.md#afp_sl_open) gave
* `resource`: unused
* `offset`: byte offset to write at
* `size`: length of data
* `written`: the bytes written
* `data`: the bytes to write

Returns: 0, or a negative errno

Calls: [afp_sl_read_answer_start](stateless.c.md#afp_sl_read_answer_start), [close_connection](stateless.c.md#close_connection), [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [read_response_tail](stateless.c.md#read_response_tail), [send_command](stateless.c.md#send_command), [server_result_to_errno](stateless.c.md#server_result_to_errno), [stateless_log_message](stateless.c.md#stateless_log_message), [write_bytes](stateless.c.md#write_bytes)

Called by: [upload_file](../cmdline/cmdline_afp.c.md#upload_file)

Uses file-scope variables: `connection`

### metadata_call

```c
static int metadata_call(unsigned int command, afpc_volume_t *volid, const char *path, const char *name, void *value, size_t size, unsigned long long offset, int flags, int send_value)
```

Defined at lines 1324 to 1456.

Calls: [afp_sl_dispatch_response_logs](stateless.c.md#afp_sl_dispatch_response_logs), [afp_sl_read_answer_start](stateless.c.md#afp_sl_read_answer_start), [afp_sl_response_content_length](stateless.c.md#afp_sl_response_content_length), [close_connection](stateless.c.md#close_connection), [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [read_bytes_with_timeout](stateless.c.md#read_bytes_with_timeout), [send_command](stateless.c.md#send_command), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [afp_sl_getfinderinfo](stateless.c.md#afp_sl_getfinderinfo), [afp_sl_getresourcefork](stateless.c.md#afp_sl_getresourcefork), [afp_sl_getxattr](stateless.c.md#afp_sl_getxattr), [afp_sl_listxattr](stateless.c.md#afp_sl_listxattr), [afp_sl_removefinderinfo](stateless.c.md#afp_sl_removefinderinfo), [afp_sl_removeresourcefork](stateless.c.md#afp_sl_removeresourcefork), [afp_sl_removexattr](stateless.c.md#afp_sl_removexattr), [afp_sl_setfinderinfo](stateless.c.md#afp_sl_setfinderinfo), [afp_sl_setresourcefork](stateless.c.md#afp_sl_setresourcefork), [afp_sl_setxattr](stateless.c.md#afp_sl_setxattr), [afp_sl_truncateresourcefork](stateless.c.md#afp_sl_truncateresourcefork)

Uses file-scope variables: `connection`

### afp_sl_getxattr

```c
int afp_sl_getxattr(afpc_volume_t *volid, const char *path, const char *name, void *value, size_t size)
```

Defined at lines 1458 to 1463. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [metadata_call](stateless.c.md#metadata_call)

Called by: [remote_xattr_get](../cmdline/cmdline_afp.c.md#remote_xattr_get), [transfer_remote_get](metadata.c.md#transfer_remote_get)

### afp_sl_setxattr

```c
int afp_sl_setxattr(afpc_volume_t *volid, const char *path, const char *name, void *value, size_t size, int flags)
```

Defined at lines 1465 to 1486. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [metadata_call](stateless.c.md#metadata_call)

Called by: [com_xattr](../cmdline/cmdline_afp.c.md#com_xattr), [transfer_local_xattrs_to_remote](metadata.c.md#transfer_local_xattrs_to_remote), [transfer_remote_xattrs_to_remote](metadata.c.md#transfer_remote_xattrs_to_remote)

### afp_sl_listxattr

```c
int afp_sl_listxattr(afpc_volume_t *volid, const char *path, char *list, size_t size)
```

Defined at lines 1488 to 1493. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [metadata_call](stateless.c.md#metadata_call)

Called by: [remote_xattr_list](../cmdline/cmdline_afp.c.md#remote_xattr_list), [transfer_remote_list](metadata.c.md#transfer_remote_list)

### afp_sl_removexattr

```c
int afp_sl_removexattr(afpc_volume_t *volid, const char *path, const char *name)
```

Defined at lines 1495 to 1499. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [metadata_call](stateless.c.md#metadata_call)

Called by: [afp_sl_metadata_clear](metadata.c.md#afp_sl_metadata_clear), [com_xattr](../cmdline/cmdline_afp.c.md#com_xattr)

### afp_sl_getfinderinfo

```c
int afp_sl_getfinderinfo(afpc_volume_t *volid, const char *path, void *value, size_t size)
```

Defined at lines 1501 to 1506. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [metadata_call](stateless.c.md#metadata_call)

Called by: [afp_sl_metadata_copy_remote_to_local](metadata.c.md#afp_sl_metadata_copy_remote_to_local), [afp_sl_metadata_copy_remote_to_remote](metadata.c.md#afp_sl_metadata_copy_remote_to_remote), [com_finderinfo](../cmdline/cmdline_afp.c.md#com_finderinfo)

### afp_sl_setfinderinfo

```c
int afp_sl_setfinderinfo(afpc_volume_t *volid, const char *path, const void *value, size_t size)
```

Defined at lines 1508 to 1514. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [metadata_call](stateless.c.md#metadata_call)

Called by: [afp_sl_metadata_copy_local_to_remote](metadata.c.md#afp_sl_metadata_copy_local_to_remote), [afp_sl_metadata_copy_remote_to_remote](metadata.c.md#afp_sl_metadata_copy_remote_to_remote), [com_finderinfo](../cmdline/cmdline_afp.c.md#com_finderinfo)

### afp_sl_removefinderinfo

```c
int afp_sl_removefinderinfo(afpc_volume_t *volid, const char *path)
```

Defined at lines 1516 to 1520. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [metadata_call](stateless.c.md#metadata_call)

Called by: [afp_sl_metadata_clear](metadata.c.md#afp_sl_metadata_clear), [com_finderinfo](../cmdline/cmdline_afp.c.md#com_finderinfo)

### afp_sl_getresourcefork

```c
int afp_sl_getresourcefork(afpc_volume_t *volid, const char *path, void *value, size_t size, unsigned long long offset)
```

Defined at lines 1522 to 1527. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [metadata_call](stateless.c.md#metadata_call)

Called by: [afp_sl_metadata_copy_remote_to_local](metadata.c.md#afp_sl_metadata_copy_remote_to_local), [afp_sl_metadata_copy_remote_to_remote](metadata.c.md#afp_sl_metadata_copy_remote_to_remote), [com_resourcefork](../cmdline/cmdline_afp.c.md#com_resourcefork)

### afp_sl_setresourcefork

```c
int afp_sl_setresourcefork(afpc_volume_t *volid, const char *path, const void *value, size_t size, unsigned long long offset)
```

Defined at lines 1529 to 1539. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [metadata_call](stateless.c.md#metadata_call)

Called by: [afp_sl_metadata_copy_local_to_remote](metadata.c.md#afp_sl_metadata_copy_local_to_remote), [afp_sl_metadata_copy_remote_to_remote](metadata.c.md#afp_sl_metadata_copy_remote_to_remote), [com_resourcefork](../cmdline/cmdline_afp.c.md#com_resourcefork)

### afp_sl_truncateresourcefork

```c
int afp_sl_truncateresourcefork(afpc_volume_t *volid, const char *path, unsigned long long size)
```

Defined at lines 1541 to 1550. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [metadata_call](stateless.c.md#metadata_call)

Called by: [com_resourcefork](../cmdline/cmdline_afp.c.md#com_resourcefork)

### afp_sl_removeresourcefork

```c
int afp_sl_removeresourcefork(afpc_volume_t *volid, const char *path)
```

Defined at lines 1552 to 1556. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [metadata_call](stateless.c.md#metadata_call)

Called by: [afp_sl_metadata_clear](metadata.c.md#afp_sl_metadata_clear), [com_resourcefork](../cmdline/cmdline_afp.c.md#com_resourcefork)

### desktop_read_data

```c
static int desktop_read_data(struct afpsl_ipc_desktop_data_response *response, void *value, size_t capacity)
```

Defined at lines 1558 to 1602.

Calls: [afp_sl_read_answer_start](stateless.c.md#afp_sl_read_answer_start), [close_connection](stateless.c.md#close_connection), [read_response_tail](stateless.c.md#read_response_tail)

Called by: [desktop_send_data_request](stateless.c.md#desktop_send_data_request)

Uses file-scope variables: `connection`

### desktop_send_data_request

```c
static int desktop_send_data_request(const void *request, size_t request_len, void *value, size_t size)
```

Defined at lines 1604 to 1621.

Calls: [desktop_read_data](stateless.c.md#desktop_read_data), [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [send_command](stateless.c.md#send_command)

Called by: [afp_sl_desktop_get_comment](stateless.c.md#afp_sl_desktop_get_comment), [afp_sl_desktop_get_icon](stateless.c.md#afp_sl_desktop_get_icon)

### afp_sl_desktop_get_comment

```c
int afp_sl_desktop_get_comment(afpc_volume_t *volid, const char *path, void *value, size_t size)
```

Defined at lines 1623 to 1656. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [desktop_send_data_request](stateless.c.md#desktop_send_data_request), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [com_comment](../cmdline/cmdline_afp.c.md#com_comment)

### afp_sl_desktop_set_comment

```c
int afp_sl_desktop_set_comment(afpc_volume_t *volid, const char *path, const void *text, size_t size, size_t *written, int *truncated)
```

Defined at lines 1658 to 1737. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [com_comment](../cmdline/cmdline_afp.c.md#com_comment)

### desktop_code_request

```c
static void desktop_code_request(struct afpsl_ipc_desktop_code_request *request, unsigned int command, afpc_volume_t *volid, uint32_t creator, uint32_t type, uint16_t index, uint8_t icon_type, uint32_t size)
```

Defined at lines 1739 to 1754.

Called by: [afp_sl_desktop_get_appl](stateless.c.md#afp_sl_desktop_get_appl), [afp_sl_desktop_get_icon](stateless.c.md#afp_sl_desktop_get_icon), [afp_sl_desktop_get_icon_info](stateless.c.md#afp_sl_desktop_get_icon_info)

### afp_sl_desktop_get_icon_info

```c
int afp_sl_desktop_get_icon_info(afpc_volume_t *volid, uint32_t creator, uint16_t index, struct afp_sl_desktop_icon_info *info)
```

Defined at lines 1756 to 1790. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [desktop_code_request](stateless.c.md#desktop_code_request), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [com_icon](../cmdline/cmdline_afp.c.md#com_icon)

### afp_sl_desktop_get_icon

```c
int afp_sl_desktop_get_icon(afpc_volume_t *volid, uint32_t creator, uint32_t type, uint8_t icon_type, void *value, size_t size)
```

Defined at lines 1792 to 1805. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [desktop_code_request](stateless.c.md#desktop_code_request), [desktop_send_data_request](stateless.c.md#desktop_send_data_request)

Called by: [com_icon](../cmdline/cmdline_afp.c.md#com_icon)

### afp_sl_desktop_get_appl

```c
int afp_sl_desktop_get_appl(afpc_volume_t *volid, uint32_t creator, uint16_t index, struct afp_sl_desktop_appl *appl)
```

Defined at lines 1807 to 1846. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [desktop_code_request](stateless.c.md#desktop_code_request), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [com_appl](../cmdline/cmdline_afp.c.md#com_appl)

### afp_sl_recovery_for_error

```c
enum afp_sl_recovery_action afp_sl_recovery_for_error(int result)
```

Defined at lines 1848 to 1861. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Called by: [is_recoverable_session_error](../cmdline/cmdline_afp.c.md#is_recoverable_session_error)

### server_result_to_errno

```c
static int server_result_to_errno(int result)
```

Defined at lines 1869 to 1923.

Give the errno of an answer's result.

Parameters:
* `result`: an AFPSL_IPC_RESULT_ code

Returns: 0, also for an answer that counts as success, or a negative errno

Called by: [afp_sl_attach](stateless.c.md#afp_sl_attach), [afp_sl_changepw](stateless.c.md#afp_sl_changepw), [afp_sl_chmod](stateless.c.md#afp_sl_chmod), [afp_sl_close](stateless.c.md#afp_sl_close), [afp_sl_connect_with_flags](stateless.c.md#afp_sl_connect_with_flags), [afp_sl_copy](stateless.c.md#afp_sl_copy), [afp_sl_creat](stateless.c.md#afp_sl_creat), [afp_sl_desktop_get_appl](stateless.c.md#afp_sl_desktop_get_appl), [afp_sl_desktop_get_icon_info](stateless.c.md#afp_sl_desktop_get_icon_info), [afp_sl_desktop_set_comment](stateless.c.md#afp_sl_desktop_set_comment), [afp_sl_detach](stateless.c.md#afp_sl_detach), [afp_sl_disconnect](stateless.c.md#afp_sl_disconnect), [afp_sl_exit](stateless.c.md#afp_sl_exit), [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [afp_sl_getvols](stateless.c.md#afp_sl_getvols), [afp_sl_mkdir](stateless.c.md#afp_sl_mkdir), [afp_sl_open](stateless.c.md#afp_sl_open), [afp_sl_read](stateless.c.md#afp_sl_read), [afp_sl_readdir](stateless.c.md#afp_sl_readdir), [afp_sl_rename](stateless.c.md#afp_sl_rename), [afp_sl_rmdir](stateless.c.md#afp_sl_rmdir), [afp_sl_serverinfo](stateless.c.md#afp_sl_serverinfo), [afp_sl_stat](stateless.c.md#afp_sl_stat), [afp_sl_statfs](stateless.c.md#afp_sl_statfs), [afp_sl_status](stateless.c.md#afp_sl_status), [afp_sl_truncate](stateless.c.md#afp_sl_truncate), [afp_sl_unlink](stateless.c.md#afp_sl_unlink), [afp_sl_utime](stateless.c.md#afp_sl_utime), [afp_sl_write](stateless.c.md#afp_sl_write)

### afp_sl_creat

```c
int afp_sl_creat(afpc_volume_t *volid, const char *path, struct afpc_url *url, mode_t mode)
```

Defined at lines 1925 to 1981. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [com_touch](../cmdline/cmdline_afp.c.md#com_touch), [copy_remote_file](../cmdline/cmdline_afp.c.md#copy_remote_file), [upload_file](../cmdline/cmdline_afp.c.md#upload_file)

### afp_sl_chmod

```c
int afp_sl_chmod(afpc_volume_t *volid, const char *path, struct afpc_url *url, mode_t mode)
```

Defined at lines 1983 to 2039. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [apply_remote_posix_metadata](../cmdline/cmdline_afp.c.md#apply_remote_posix_metadata), [chmod_remote_tree](../cmdline/cmdline_afp.c.md#chmod_remote_tree), [com_chmod](../cmdline/cmdline_afp.c.md#com_chmod)

### afp_sl_rename

```c
int afp_sl_rename(afpc_volume_t *volid, const char *path_from, const char *path_to, struct afpc_url *url)
```

Defined at lines 2041 to 2104. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [com_rename](../cmdline/cmdline_afp.c.md#com_rename)

### afp_sl_unlink

```c
int afp_sl_unlink(afpc_volume_t *volid, const char *path, struct afpc_url *url)
```

Defined at lines 2106 to 2160. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [com_delete](../cmdline/cmdline_afp.c.md#com_delete), [delete_directory](../cmdline/cmdline_afp.c.md#delete_directory), [open_created_file](../cmdline/cmdline_afp.c.md#open_created_file)

### afp_sl_truncate

```c
int afp_sl_truncate(afpc_volume_t *volid, const char *path, struct afpc_url *url, unsigned long long offset)
```

Defined at lines 2162 to 2219. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [upload_file](../cmdline/cmdline_afp.c.md#upload_file)

### afp_sl_utime

```c
int afp_sl_utime(afpc_volume_t *volid, const char *path, struct afpc_url *url, struct utimbuf *times)
```

Defined at lines 2221 to 2277. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [apply_remote_posix_metadata](../cmdline/cmdline_afp.c.md#apply_remote_posix_metadata), [com_touch](../cmdline/cmdline_afp.c.md#com_touch)

### afp_sl_mkdir

```c
int afp_sl_mkdir(afpc_volume_t *volid, const char *path, struct afpc_url *url, mode_t mode)
```

Defined at lines 2279 to 2335. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [com_mkdir](../cmdline/cmdline_afp.c.md#com_mkdir), [make_remote_directory](../cmdline/cmdline_afp.c.md#make_remote_directory)

### afp_sl_rmdir

```c
int afp_sl_rmdir(afpc_volume_t *volid, const char *path, struct afpc_url *url)
```

Defined at lines 2337 to 2391. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [com_rmdir](../cmdline/cmdline_afp.c.md#com_rmdir), [delete_directory](../cmdline/cmdline_afp.c.md#delete_directory)

### afp_sl_statfs

```c
int afp_sl_statfs(afpc_volume_t *volid, const char *path, struct afpc_url *url, struct statvfs *stat)
```

Defined at lines 2393 to 2453. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [com_statvfs](../cmdline/cmdline_afp.c.md#com_statvfs)

### afp_sl_close

```c
int afp_sl_close(afpc_volume_t *volid, unsigned int fileid)
```

Defined at lines 2455 to 2473. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [copy_remote_file](../cmdline/cmdline_afp.c.md#copy_remote_file), [retrieve_file](../cmdline/cmdline_afp.c.md#retrieve_file), [upload_file](../cmdline/cmdline_afp.c.md#upload_file)

### afp_sl_copy

```c
int afp_sl_copy(afpc_volume_t *volid, unsigned int source_fileid, unsigned long long source_offset, unsigned int target_fileid, unsigned long long target_offset, unsigned long long length, unsigned int flags, unsigned long long *copied)
```

Defined at lines 2490 to 2540. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Copy between two open files of a volume through the daemon.

A length of 0 sends nothing, so it asks whether the daemon copies.

Parameters:
* `volid`: the volume of the files
* `source_fileid`: the handle of the source
* `source_offset`: byte offset to copy from
* `target_fileid`: the handle of the target
* `target_offset`: byte offset to copy to
* `length`: bytes to copy
* `flags`: zero or afp_sl_copy_flag
* `copied`: the bytes copied, or NULL

Returns: 0, or a negative errno, -ENOTSUP for a daemon that does not copy

Calls: [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [com_copy](../cmdline/cmdline_afp.c.md#com_copy), [copy_remote_file](../cmdline/cmdline_afp.c.md#copy_remote_file)

Uses file-scope variables: `connection`

### afp_sl_readdir

```c
int afp_sl_readdir(afpc_volume_t *volid, const char *path, struct afpc_url *url, int start, int count, unsigned int *numfiles, struct afpc_file_info **fpb, int *eod)
```

Defined at lines 2542 to 2763. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [afp_sl_response_content_length](stateless.c.md#afp_sl_response_content_length), [close_connection](stateless.c.md#close_connection), [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [read_answer](stateless.c.md#read_answer), [send_command](stateless.c.md#send_command), [server_result_to_errno](stateless.c.md#server_result_to_errno), [wire_path_length](stateless.c.md#wire_path_length)

Called by: [afp_remote_file_generator](../cmdline/cmdline_afp.c.md#afp_remote_file_generator), [com_dir](../cmdline/cmdline_afp.c.md#com_dir), [remote_readdir_all](../cmdline/cmdline_afp.c.md#remote_readdir_all)

Uses file-scope variables: `connection`

### afp_sl_getvols

```c
int afp_sl_getvols(afpc_server_t serverid, struct afpc_url *url, unsigned int start, unsigned int count, unsigned int *numvols, struct afpc_volume_info *vols)
```

Defined at lines 2765 to 2811. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [copy_url_for_ipc](stateless.c.md#copy_url_for_ipc), [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [read_answer](stateless.c.md#read_answer), [send_command](stateless.c.md#send_command), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [afp_remote_file_generator](../cmdline/cmdline_afp.c.md#afp_remote_file_generator), [pick_volume](../cmdline/cmdline_afp.c.md#pick_volume)

Uses file-scope variables: `connection`

### afp_sl_connect_with_flags

```c
static int afp_sl_connect_with_flags(struct afpc_url *url, unsigned int uam_mask, unsigned int flags, afpc_server_t *id, char *loginmesg)
```

Defined at lines 2813 to 2871.

Calls: [afp_validate_username](../lib/utils.c.md#afp_validate_username), [copy_url_for_ipc](stateless.c.md#copy_url_for_ipc), [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [read_answer](stateless.c.md#read_answer), [send_command](stateless.c.md#send_command), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [afp_sl_connect](stateless.c.md#afp_sl_connect), [afp_sl_resume](stateless.c.md#afp_sl_resume)

Uses file-scope variables: `connection`

### afp_sl_connect

```c
int afp_sl_connect(struct afpc_url *url, unsigned int uam_mask, afpc_server_t *id, char *loginmesg)
```

Defined at lines 2873 to 2878. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_connect_with_flags](stateless.c.md#afp_sl_connect_with_flags)

Called by: [cmdline_server_startup](../cmdline/cmdline_afp.c.md#cmdline_server_startup), [recover_session](../cmdline/cmdline_afp.c.md#recover_session)

### afp_sl_resume

```c
int afp_sl_resume(struct afpc_url *url, unsigned int uam_mask, afpc_server_t *id, char *loginmesg)
```

Defined at lines 2880 to 2887. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_connect_with_flags](stateless.c.md#afp_sl_connect_with_flags)

Called by: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [recover_session](../cmdline/cmdline_afp.c.md#recover_session)

### afp_sl_attach

```c
int afp_sl_attach(afpc_server_t serverid, struct afpc_url *url, unsigned int volume_options, afpc_volume_t *volumeid, enum afp_sl_attach_status *status)
```

Defined at lines 2900 to 2966. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Attach a volume of a connected server through the daemon.

Parameters:
* `serverid`: the server the volume belongs to
* `url`: names the volume and its password
* `volume_options`: zero or afp_sl_volume_option flags
* `volumeid`: the attached volume, or NULL
* `status`: whether a volume password is needed, or NULL

Returns: 0, or a negative errno, -ENOTSUP for AFP_SL_VOLUME_DENY_WRITE asked of a daemon that does not honour it

Calls: [copy_url_for_ipc](stateless.c.md#copy_url_for_ipc), [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [read_answer](stateless.c.md#read_answer), [send_command](stateless.c.md#send_command), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [attach_volume_with_password_prompt](../cmdline/cmdline_afp.c.md#attach_volume_with_password_prompt)

Uses file-scope variables: `connection`, `deny_write_requested`

### afp_sl_detach

```c
int afp_sl_detach(afpc_volume_t *volumeid, struct afpc_url *url)
```

Defined at lines 2968 to 3009. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getvolid](stateless.c.md#afp_sl_getvolid), [close_connection](stateless.c.md#close_connection), [ensure_daemon_connection](stateless.c.md#ensure_daemon_connection), [read_answer](stateless.c.md#read_answer), [send_command](stateless.c.md#send_command), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [com_disconnect](../cmdline/cmdline_afp.c.md#com_disconnect), [com_exit](../cmdline/cmdline_afp.c.md#com_exit)

### afp_sl_changepw

```c
int afp_sl_changepw(struct afpc_url *url, const char *old_password, const char *new_password, enum afp_sl_password_change_status *status)
```

Defined at lines 3011 to 3111. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_validate_username](../lib/utils.c.md#afp_validate_username), [copy_url_for_ipc](stateless.c.md#copy_url_for_ipc), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [com_pass](../cmdline/cmdline_afp.c.md#com_pass)

### ensure_daemon_connection

```c
static int ensure_daemon_connection(void)
```

Defined at lines 3113 to 3117.

Calls: [daemon_connect](stateless.c.md#daemon_connect)

Called by: [afp_sl_attach](stateless.c.md#afp_sl_attach), [afp_sl_connect_with_flags](stateless.c.md#afp_sl_connect_with_flags), [afp_sl_copy](stateless.c.md#afp_sl_copy), [afp_sl_detach](stateless.c.md#afp_sl_detach), [afp_sl_exit](stateless.c.md#afp_sl_exit), [afp_sl_getvols](stateless.c.md#afp_sl_getvols), [afp_sl_read](stateless.c.md#afp_sl_read), [afp_sl_readdir](stateless.c.md#afp_sl_readdir), [afp_sl_status](stateless.c.md#afp_sl_status), [afp_sl_write](stateless.c.md#afp_sl_write), [desktop_send_data_request](stateless.c.md#desktop_send_data_request), [metadata_call](stateless.c.md#metadata_call), [send_to_daemon](stateless.c.md#send_to_daemon)

### afp_sl_serverinfo

```c
int afp_sl_serverinfo(struct afpc_url *url, struct afpc_server_info *basic)
```

Defined at lines 3119 to 3142. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [copy_url_for_ipc](stateless.c.md#copy_url_for_ipc), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [cmdline_server_startup](../cmdline/cmdline_afp.c.md#cmdline_server_startup)

### afp_sl_disconnect

```c
int afp_sl_disconnect(afpc_server_t *id)
```

Defined at lines 3154 to 3187. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Disconnect a session and end the connection to the daemon.

The call returns once the daemon has closed the connection, so an exit sent next, which takes no lock of the disconnect's, counts this connection gone.

Parameters:
* `id`: the session, set to NULL once it is disconnected

Returns: 0, or a negative errno

Calls: [close_connection](stateless.c.md#close_connection), [read_bytes_with_timeout](stateless.c.md#read_bytes_with_timeout), [send_to_daemon](stateless.c.md#send_to_daemon), [server_result_to_errno](stateless.c.md#server_result_to_errno)

Called by: [com_disconnect](../cmdline/cmdline_afp.c.md#com_disconnect), [recover_session](../cmdline/cmdline_afp.c.md#recover_session)

Uses file-scope variables: `connection`

# Types

### struct stateless_connection

Defined at line 62.
* `int fd`
* `unsigned int len`
* `char data`
* `uint32_t features`

# Macros

* Undocumented: `AFPSLD_FILENAME`, `MSG_NOSIGNAL`, `default_uam`

# File-scope variables

`connection`, `deny_write_requested`, `log_callback`, `log_callback_data`
