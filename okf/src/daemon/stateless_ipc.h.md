---
type: C Header File
title: "daemon/stateless_ipc.h"
description: "afpsld's IPC protocol: its commands, results, requests and answers"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/daemon/stateless_ipc.h"
tags: ["daemon"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [daemon](../daemon.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [lib/afp_protocol.h](../lib/afp_protocol.h.md)
* [netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md)
* System headers: `limits.h`, `stdint.h`

# Included by

* [daemon/commands.c](commands.c.md)
* [daemon/daemon.c](daemon.c.md)
* [daemon/daemon_client.c](daemon_client.c.md)
* [daemon/daemon_client.h](daemon_client.h.md)
* [daemon/stateless.c](stateless.c.md)

# Types

### struct afpsl_ipc_attach_request

Defined at line 184.
* `struct afpsl_ipc_request_header header`
* `afpc_server_t serverid`
* `struct afpc_url url`
* `unsigned int volume_options`

### struct afpsl_ipc_attach_response

Defined at line 191.
* `struct afpsl_ipc_response_header header`
* `afpc_volume_t volumeid`

### struct afpsl_ipc_changepw_request

Defined at line 480.
* `struct afpsl_ipc_request_header header`
* `struct afpc_url url`
* `char oldpasswd`
* `char newpasswd`

### struct afpsl_ipc_changepw_response

Defined at line 487.
* `struct afpsl_ipc_response_header header`
* `int afp_error`

### struct afpsl_ipc_chmod_request

Defined at line 361.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `mode_t mode`
* `uint32_t path_len`
* `char path`

### struct afpsl_ipc_chmod_response

Defined at line 369.
* `struct afpsl_ipc_response_header header`

### struct afpsl_ipc_close_request

Defined at line 339.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `unsigned int fileid`

### struct afpsl_ipc_close_response

Defined at line 345.
* `struct afpsl_ipc_response_header header`

### struct afpsl_ipc_connect_request

Defined at line 206.
* `struct afpsl_ipc_request_header header`
* `struct afpc_url url`
* `unsigned int uam_mask`
* `unsigned int flags`

### struct afpsl_ipc_connect_response

Defined at line 213.
* `struct afpsl_ipc_response_header header`
* `afpc_server_t serverid`
* `char loginmesg`
* `int connect_error`

### struct afpsl_ipc_copy_request

Defined at line 323.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `unsigned int source_fileid`
* `unsigned int target_fileid`
* `unsigned long long source_offset`
* `unsigned long long target_offset`
* `unsigned long long length`
* `unsigned int flags`

### struct afpsl_ipc_copy_response

Defined at line 334.
* `struct afpsl_ipc_response_header header`
* `unsigned long long copied`

### struct afpsl_ipc_creat_request

Defined at line 349.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `mode_t mode`
* `uint32_t path_len`
* `char path`

### struct afpsl_ipc_creat_response

Defined at line 357.
* `struct afpsl_ipc_response_header header`

### struct afpsl_ipc_desktop_appl_response

Defined at line 561.
* `struct afpsl_ipc_response_header header`
* `int error`
* `uint16_t file_bitmap`
* `uint16_t pad`
* `uint32_t tag`
* `uint32_t directory_id`
* `uint32_t file_id`
* `int64_t creation_date`
* `int64_t modification_date`
* `uint64_t data_fork_size`
* `uint64_t resource_fork_size`
* `char pathname`

### struct afpsl_ipc_desktop_code_request

Defined at line 525.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `uint32_t creator`
* `uint32_t type`
* `uint16_t index`
* `uint8_t icon_type`
* `uint8_t pad`
* `uint32_t size`

### struct afpsl_ipc_desktop_data_response

Defined at line 536.
* `struct afpsl_ipc_response_header header`
* `int error`
* `uint32_t size`
* `char data`

### struct afpsl_ipc_desktop_icon_info_response

Defined at line 551.
* `struct afpsl_ipc_response_header header`
* `int error`
* `uint32_t tag`
* `uint32_t type`
* `uint16_t size`
* `uint8_t icon_type`
* `uint8_t pad`

### struct afpsl_ipc_desktop_path_request

Defined at line 510.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `uint32_t path_len`
* `char path`

### struct afpsl_ipc_desktop_set_comment_request

Defined at line 517.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `uint32_t path_len`
* `uint32_t text_len`
* `char data`

### struct afpsl_ipc_desktop_set_comment_response

Defined at line 543.
* `struct afpsl_ipc_response_header header`
* `int error`
* `uint32_t written`
* `uint8_t truncated`
* `uint8_t pad`

### struct afpsl_ipc_detach_request

Defined at line 196.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`

### struct afpsl_ipc_detach_response

Defined at line 201.
* `struct afpsl_ipc_response_header header`
* `char detach_message`

### struct afpsl_ipc_disconnect_request

Defined at line 220.
* `struct afpsl_ipc_request_header header`
* `afpc_server_t serverid`

### struct afpsl_ipc_disconnect_response

Defined at line 225.
* `struct afpsl_ipc_response_header header`

### struct afpsl_ipc_exit_request

Defined at line 476.
* `struct afpsl_ipc_request_header header`

### struct afpsl_ipc_getvolid_request

Defined at line 229.
* `struct afpsl_ipc_request_header header`
* `afpc_server_t serverid`
* `struct afpc_url url`

### struct afpsl_ipc_getvolid_response

Defined at line 235.
* `struct afpsl_ipc_response_header header`
* `afpc_volume_t volumeid`

### struct afpsl_ipc_getvols_request

Defined at line 255.
* `struct afpsl_ipc_request_header header`
* `afpc_server_t serverid`
* `struct afpc_url url`
* `int start`
* `int count`

### struct afpsl_ipc_getvols_response

Defined at line 263.
* `struct afpsl_ipc_response_header header`
* `unsigned int num`
* `char endlist`

### struct afpsl_ipc_hello_request

Defined at line 166.
* `struct afpsl_ipc_request_header header`
* `uint32_t magic`
* `uint16_t major`
* `uint16_t minor`
* `uint32_t features`

### struct afpsl_ipc_hello_response

Defined at line 174.
* `struct afpsl_ipc_response_header header`
* `uint32_t magic`
* `uint16_t major`
* `uint16_t minor`
* `uint32_t features`

### struct afpsl_ipc_log_footer

Defined at line 64.
* `uint32_t magic`
* `uint32_t log_len`

### struct afpsl_ipc_log_record

Defined at line 59.
* `int32_t level`
* `uint32_t message_len`

### struct afpsl_ipc_metadata_request

Defined at line 492.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `unsigned long long offset`
* `unsigned int size`
* `int flags`
* `uint32_t path_len`
* `uint32_t name_len`
* `char data`

### struct afpsl_ipc_metadata_response

Defined at line 503.
* `struct afpsl_ipc_response_header header`
* `int error`
* `unsigned int size`
* `char data`

### struct afpsl_ipc_mkdir_request

Defined at line 408.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `mode_t mode`
* `uint32_t path_len`
* `char path`

### struct afpsl_ipc_mkdir_response

Defined at line 416.
* `struct afpsl_ipc_response_header header`

### struct afpsl_ipc_open_request

Defined at line 281.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `int mode`
* `uint32_t path_len`
* `char path`

### struct afpsl_ipc_open_response

Defined at line 289.
* `struct afpsl_ipc_response_header header`
* `unsigned int fileid`

### struct afpsl_ipc_read_request

Defined at line 294.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `unsigned int fileid`
* `unsigned long long start`
* `unsigned int length`
* `unsigned int resource`

### struct afpsl_ipc_read_response

Defined at line 303.
* `struct afpsl_ipc_response_header header`
* `unsigned int received`
* `unsigned int eof`

### struct afpsl_ipc_readdir_request

Defined at line 240.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `int start`
* `int count`
* `uint32_t path_len`
* `char path`

### struct afpsl_ipc_readdir_response

Defined at line 249.
* `struct afpsl_ipc_response_header header`
* `unsigned int numfiles`
* `char eod`

### struct afpsl_ipc_rename_request

Defined at line 373.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `uint32_t path_from_len`
* `uint32_t path_to_len`
* `char paths`

### struct afpsl_ipc_rename_response

Defined at line 381.
* `struct afpsl_ipc_response_header header`

### struct afpsl_ipc_request_header

Defined at line 148.
* `char command`
* `unsigned int len`
* `unsigned int close`

### struct afpsl_ipc_response_header

Defined at line 143.
* `char result`
* `unsigned int len`

### struct afpsl_ipc_rmdir_request

Defined at line 420.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `uint32_t path_len`
* `char path`

### struct afpsl_ipc_rmdir_response

Defined at line 427.
* `struct afpsl_ipc_response_header header`

### struct afpsl_ipc_server_request

Defined at line 161.
* `struct afpsl_ipc_request_header header`
* `afpc_server_t serverid`

### struct afpsl_ipc_serverinfo_request

Defined at line 455.
* `struct afpsl_ipc_request_header header`
* `struct afpc_url url`

### struct afpsl_ipc_serverinfo_response

Defined at line 460.
* `struct afpsl_ipc_response_header header`
* `struct afpc_server_info server_basic`

### struct afpsl_ipc_stat_request

Defined at line 269.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `uint32_t path_len`
* `char path`

### struct afpsl_ipc_stat_response

Defined at line 276.
* `struct afpsl_ipc_response_header header`
* `struct stat stat`

### struct afpsl_ipc_statfs_request

Defined at line 431.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `uint32_t path_len`
* `char path`

### struct afpsl_ipc_statfs_response

Defined at line 438.
* `struct afpsl_ipc_response_header header`
* `struct statvfs stat`

### struct afpsl_ipc_status_request

Defined at line 465.
* `struct afpsl_ipc_request_header header`
* `char volumename`
* `char servername`
* `char mountpoint`

### struct afpsl_ipc_status_response

Defined at line 472.
* `struct afpsl_ipc_response_header header`

### struct afpsl_ipc_truncate_request

Defined at line 396.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `unsigned long long offset`
* `uint32_t path_len`
* `char path`

### struct afpsl_ipc_truncate_response

Defined at line 404.
* `struct afpsl_ipc_response_header header`

### struct afpsl_ipc_unlink_request

Defined at line 385.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `uint32_t path_len`
* `char path`

### struct afpsl_ipc_unlink_response

Defined at line 392.
* `struct afpsl_ipc_response_header header`

### struct afpsl_ipc_utime_request

Defined at line 443.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `struct utimbuf times`
* `uint32_t path_len`
* `char path`

### struct afpsl_ipc_utime_response

Defined at line 451.
* `struct afpsl_ipc_response_header header`

### struct afpsl_ipc_volume_request

Defined at line 156.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`

### struct afpsl_ipc_write_request

Defined at line 309.
* `struct afpsl_ipc_request_header header`
* `afpc_volume_t volumeid`
* `unsigned int fileid`
* `unsigned long long offset`
* `unsigned int size`
* `unsigned int resource`

### struct afpsl_ipc_write_response

Defined at line 318.
* `struct afpsl_ipc_response_header header`
* `unsigned int written`

# Macros

* Undocumented: `AFPSL_IPC_COMMAND_ATTACH`, `AFPSL_IPC_COMMAND_CHANGEPW`, `AFPSL_IPC_COMMAND_CHMOD`, `AFPSL_IPC_COMMAND_CLOSE`, `AFPSL_IPC_COMMAND_CONNECT`, `AFPSL_IPC_COMMAND_COPY`, `AFPSL_IPC_COMMAND_CREAT`, `AFPSL_IPC_COMMAND_DESKTOP_GET_APPL`, `AFPSL_IPC_COMMAND_DESKTOP_GET_COMMENT`, `AFPSL_IPC_COMMAND_DESKTOP_GET_ICON`, `AFPSL_IPC_COMMAND_DESKTOP_GET_ICON_INFO`, `AFPSL_IPC_COMMAND_DESKTOP_SET_COMMENT`, `AFPSL_IPC_COMMAND_DETACH`, `AFPSL_IPC_COMMAND_DISCONNECT`, `AFPSL_IPC_COMMAND_EXIT`, `AFPSL_IPC_COMMAND_GETFINDERINFO`, `AFPSL_IPC_COMMAND_GETRESOURCEFORK`, `AFPSL_IPC_COMMAND_GETVOLID`, `AFPSL_IPC_COMMAND_GETVOLS`, `AFPSL_IPC_COMMAND_GETXATTR`, `AFPSL_IPC_COMMAND_GET_MOUNTPOINT`, `AFPSL_IPC_COMMAND_HELLO`, `AFPSL_IPC_COMMAND_LISTXATTR`, `AFPSL_IPC_COMMAND_MKDIR`, `AFPSL_IPC_COMMAND_OPEN`, `AFPSL_IPC_COMMAND_READ`, `AFPSL_IPC_COMMAND_READDIR`, `AFPSL_IPC_COMMAND_REMOVEFINDERINFO`, `AFPSL_IPC_COMMAND_REMOVERESOURCEFORK`, `AFPSL_IPC_COMMAND_REMOVEXATTR`, `AFPSL_IPC_COMMAND_RENAME`, `AFPSL_IPC_COMMAND_RMDIR`, `AFPSL_IPC_COMMAND_SERVERINFO`, `AFPSL_IPC_COMMAND_SETFINDERINFO`, `AFPSL_IPC_COMMAND_SETRESOURCEFORK`, `AFPSL_IPC_COMMAND_SETXATTR`, `AFPSL_IPC_COMMAND_STAT`, `AFPSL_IPC_COMMAND_STATFS`, `AFPSL_IPC_COMMAND_STATUS`, `AFPSL_IPC_COMMAND_TRUNCATE`, `AFPSL_IPC_COMMAND_TRUNCATERESOURCEFORK`, `AFPSL_IPC_COMMAND_UNLINK`, `AFPSL_IPC_COMMAND_UTIME`, `AFPSL_IPC_COMMAND_WRITE`, `AFPSL_IPC_CONNECT_RESUME_EXISTING`, `AFPSL_IPC_COPY_STEP`, `AFPSL_IPC_FEATURES`, `AFPSL_IPC_FEATURE_COPY`, `AFPSL_IPC_FEATURE_DENY_WRITE`, `AFPSL_IPC_HEARTBEAT_SECONDS`, `AFPSL_IPC_HELLO_DENY_WRITE`, `AFPSL_IPC_HELLO_HEARTBEAT`, `AFPSL_IPC_LOG_BUFFER_SIZE`, `AFPSL_IPC_LOG_MAGIC`, `AFPSL_IPC_MAX_READ`, `AFPSL_IPC_MAX_RESPONSE`, `AFPSL_IPC_MAX_WRITE`, `AFPSL_IPC_PROTOCOL_MAGIC`, `AFPSL_IPC_PROTOCOL_MAJOR`, `AFPSL_IPC_PROTOCOL_MINOR`, `AFPSL_IPC_RESULT_ACCESS`, `AFPSL_IPC_RESULT_ALREADY_ATTACHED`, `AFPSL_IPC_RESULT_ALREADY_CONNECTED`, `AFPSL_IPC_RESULT_ALREADY_MOUNTED`, `AFPSL_IPC_RESULT_BUSY`, `AFPSL_IPC_RESULT_DAEMON_ERROR`, `AFPSL_IPC_RESULT_ENOENT`, `AFPSL_IPC_RESULT_ENOTEMPTY`, `AFPSL_IPC_RESULT_ERROR`, `AFPSL_IPC_RESULT_ERROR_UNKNOWN`, `AFPSL_IPC_RESULT_EXIST`, `AFPSL_IPC_RESULT_MOUNTPOINT_NOEXIST`, `AFPSL_IPC_RESULT_MOUNTPOINT_PERM`, `AFPSL_IPC_RESULT_NOAUTHENT`, `AFPSL_IPC_RESULT_NOSERVER`, `AFPSL_IPC_RESULT_NOTATTACHED`, `AFPSL_IPC_RESULT_NOTCONNECTED`, `AFPSL_IPC_RESULT_NOTSUPPORTED`, `AFPSL_IPC_RESULT_NOVOLUME`, `AFPSL_IPC_RESULT_OK`, `AFPSL_IPC_RESULT_TIMEDOUT`, `AFPSL_IPC_RESULT_TRYING`, `AFPSL_IPC_RESULT_VOLPASS_NEEDED`, `AFPSL_IPC_RESULT_WARNING`, `AFPSL_IPC_RESULT_WORKING`, `AFPSL_IPC_SILENCE_SECONDS`, `AFPSL_IPC_SOCKET_PATH`
