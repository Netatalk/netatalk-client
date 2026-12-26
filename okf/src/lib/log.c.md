---
type: C Source File
title: "lib/log.c"
description: "Log calls that hand the client's logger trimmed, escaped messages."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/log.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [client.h](client.h.md)
* [compat.h](compat.h.md)
* [utils.h](utils.h.md)
* System headers: `stdarg.h`, `stdio.h`, `string.h`

# Functions

### log_for_client

```c
void log_for_client(void *priv, enum logtypes logtype, int loglevel, const char *message)
```

Defined at lines 40 to 46. Declared in [lib/client.h](client.h.md).

Pass a message the client keeps to its logger, trimmed and escaped.

Parameters:
* `priv`: the client's context for the message, or NULL
* `logtype`: the message's type
* `loglevel`: the message's level
* `message`: the message, or NULL

Calls: [log_for_clientf](log.c.md#log_for_clientf)

Called by: [add_fd_and_signal](loop.c.md#add_fd_and_signal), [afp_copyfile](proto_files.c.md#afp_copyfile), [afp_delete](proto_files.c.md#afp_delete), [afp_destroy](../fuse/fuse_fs.c.md#afp_destroy), [afp_detect_mapping](users.c.md#afp_detect_mapping), [afp_dologin](uams.c.md#afp_dologin), [afp_dopasswd](uams.c.md#afp_dopasswd), [afp_get_address](connect.c.md#afp_get_address), [afp_getappl_reply](proto_desktop.c.md#afp_getappl_reply), [afp_getcomment_reply](proto_desktop.c.md#afp_getcomment_reply), [afp_getextattr](proto_attr.c.md#afp_getextattr), [afp_getextattr_reply](proto_attr.c.md#afp_getextattr_reply), [afp_geticoninfo_reply](proto_desktop.c.md#afp_geticoninfo_reply), [afp_getsrvrmsg_reply](proto_server.c.md#afp_getsrvrmsg_reply), [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply), [afp_getvolparms_reply](proto_volume.c.md#afp_getvolparms_reply), [afp_init](../fuse/fuse_fs.c.md#afp_init), [afp_listextattr](proto_attr.c.md#afp_listextattr), [afp_listextattrs_reply](proto_attr.c.md#afp_listextattrs_reply), [afp_login](proto_login.c.md#afp_login), [afp_login_reply](proto_login.c.md#afp_login_reply), [afp_logincont](proto_login.c.md#afp_logincont), [afp_loginext](proto_login.c.md#afp_loginext), [afp_main_loop](loop.c.md#afp_main_loop), [afp_opendt_reply](proto_desktop.c.md#afp_opendt_reply), [afp_openfork_reply](proto_fork.c.md#afp_openfork_reply), [afp_removeextattr](proto_attr.c.md#afp_removeextattr), [afp_reply](proto_reply.c.md#afp_reply), [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [afp_server_connect](afp.c.md#afp_server_connect), [afp_server_full_connect](connect.c.md#afp_server_full_connect), [afp_server_identify](identify.c.md#afp_server_identify), [afp_server_probe](afp.c.md#afp_server_probe), [afp_server_resume_loud](../fuse/commands.c.md#afp_server_resume_loud), [afp_setextattr](proto_attr.c.md#afp_setextattr), [afp_unmount_volume](afp.c.md#afp_unmount_volume), [afpc_dsi_command_reply](dsi.c.md#afpc_dsi_command_reply), [afpc_dsi_flush_request_queue](dsi.c.md#afpc_dsi_flush_request_queue), [afpc_dsi_incoming_attention](dsi.c.md#afpc_dsi_incoming_attention), [afpc_dsi_opensession_reply](dsi.c.md#afpc_dsi_opensession_reply), [afpc_dsi_recv_frame](dsi.c.md#afpc_dsi_recv_frame), [afpc_dsi_remove_from_request_queue](dsi.c.md#afpc_dsi_remove_from_request_queue), [afpc_dsi_write_frame](dsi.c.md#afpc_dsi_write_frame), [await_connection](afp.c.md#await_connection), [check_mountpoint](../fuse/commands.c.md#check_mountpoint), [command_sub_attach_volume](../daemon/commands.c.md#command_sub_attach_volume), [connect_to_child_socket](../fuse/daemon.c.md#connect_to_child_socket), [copy_into_destination](midlevel.c.md#copy_into_destination), [daemon_forced_ending_hook](../daemon/daemon.c.md#daemon_forced_ending_hook), [daemon_scan_extra_fds](../daemon/daemon_client.c.md#daemon_scan_extra_fds), [dhx2_login](uams_dhx2.c.md#dhx2_login), [find_child_by_mountpoint](../fuse/daemon.c.md#find_child_by_mountpoint), [find_volume_by_name](afp.c.md#find_volume_by_name), [finish_response](../daemon/commands.c.md#finish_response), [flush_dirty_forks_for_file](forklist.c.md#flush_dirty_forks_for_file), [forward_child_response](../fuse/daemon.c.md#forward_child_response), [fuse_chmod](../fuse/fuse_fs.c.md#fuse_chmod), [fuse_chown](../fuse/fuse_fs.c.md#fuse_chown), [fuse_copy_file_range](../fuse/fuse_fs.c.md#fuse_copy_file_range), [fuse_create](../fuse/fuse_fs.c.md#fuse_create), [fuse_forced_ending_hook](../fuse/daemon.c.md#fuse_forced_ending_hook), [fuse_fsync](../fuse/fuse_fs.c.md#fuse_fsync), [fuse_getattr](../fuse/fuse_fs.c.md#fuse_getattr), [fuse_getxattr](../fuse/fuse_fs.c.md#fuse_getxattr), [fuse_listxattr](../fuse/fuse_fs.c.md#fuse_listxattr), [fuse_mkdir](../fuse/fuse_fs.c.md#fuse_mkdir), [fuse_mknod](../fuse/fuse_fs.c.md#fuse_mknod), [fuse_open](../fuse/fuse_fs.c.md#fuse_open), [fuse_read](../fuse/fuse_fs.c.md#fuse_read), [fuse_readdir](../fuse/fuse_fs.c.md#fuse_readdir), [fuse_readlink](../fuse/fuse_fs.c.md#fuse_readlink), [fuse_release](../fuse/fuse_fs.c.md#fuse_release), [fuse_removexattr](../fuse/fuse_fs.c.md#fuse_removexattr), [fuse_rename](../fuse/fuse_fs.c.md#fuse_rename), [fuse_rmdir](../fuse/fuse_fs.c.md#fuse_rmdir), [fuse_setxattr](../fuse/fuse_fs.c.md#fuse_setxattr), [fuse_symlink](../fuse/fuse_fs.c.md#fuse_symlink), [fuse_truncate](../fuse/fuse_fs.c.md#fuse_truncate), [fuse_unlink](../fuse/fuse_fs.c.md#fuse_unlink), [fuse_unmount_volume](../fuse/daemon.c.md#fuse_unmount_volume), [fuse_utimens](../fuse/fuse_fs.c.md#fuse_utimens), [fuse_write](../fuse/fuse_fs.c.md#fuse_write), [handle_manager_command](../fuse/daemon.c.md#handle_manager_command), [ll_read](lowlevel.c.md#ll_read), [ll_write](lowlevel.c.md#ll_write), [main](../daemon/daemon.c.md#main), [main](../fuse/daemon.c.md#main), [mount_volume](../fuse/commands.c.md#mount_volume), [open_volume](afp.c.md#open_volume), [process_attach](../daemon/commands.c.md#process_attach), [process_changepw](../daemon/commands.c.md#process_changepw), [process_chmod](../daemon/commands.c.md#process_chmod), [process_command](../daemon/commands.c.md#process_command), [process_command_thread](../daemon/commands.c.md#process_command_thread), [process_connect](../daemon/commands.c.md#process_connect), [process_creat](../daemon/commands.c.md#process_creat), [process_disconnect](../daemon/commands.c.md#process_disconnect), [process_exit](../daemon/commands.c.md#process_exit), [process_exit](../fuse/commands.c.md#process_exit), [process_getvols](../daemon/commands.c.md#process_getvols), [process_mkdir](../daemon/commands.c.md#process_mkdir), [process_mount](../fuse/commands.c.md#process_mount), [process_open](../daemon/commands.c.md#process_open), [process_ping](../fuse/commands.c.md#process_ping), [process_readdir](../daemon/commands.c.md#process_readdir), [process_rename](../daemon/commands.c.md#process_rename), [process_resume](../fuse/commands.c.md#process_resume), [process_rmdir](../daemon/commands.c.md#process_rmdir), [process_server_fds](loop.c.md#process_server_fds), [process_stat](../daemon/commands.c.md#process_stat), [process_statfs](../daemon/commands.c.md#process_statfs), [process_status](../daemon/commands.c.md#process_status), [process_suspend](../fuse/commands.c.md#process_suspend), [process_truncate](../daemon/commands.c.md#process_truncate), [process_unlink](../daemon/commands.c.md#process_unlink), [process_unmount](../fuse/commands.c.md#process_unmount), [process_utime](../daemon/commands.c.md#process_utime), [process_write](../daemon/commands.c.md#process_write), [randnum2_login](uams_randnum.c.md#randnum2_login), [randnum_login](uams_randnum.c.md#randnum_login), [reap_children](../fuse/daemon.c.md#reap_children), [reconnect_disconnected_server](../daemon/commands.c.md#reconnect_disconnected_server), [reconnect_held](afp.c.md#reconnect_held), [register_uam](uams.c.md#register_uam), [release_dead_mount](../fuse/daemon.c.md#release_dead_mount), [remove_other_daemon](../fuse/daemon.c.md#remove_other_daemon), [rename_object](midlevel.c.md#rename_object), [report_fuse_errors](../fuse/fuse_error.c.md#report_fuse_errors), [rm_invalid_fds](loop.c.md#rm_invalid_fds), [run_command](../fuse/commands.c.md#run_command), [run_manager_daemon](../fuse/daemon.c.md#run_manager_daemon), [send_command](../daemon/daemon_client.c.md#send_command), [send_exit_to_socket](../fuse/daemon.c.md#send_exit_to_socket), [send_frame](dsi.c.md#send_frame), [set_created_mode](midlevel.c.md#set_created_mode), [signal_main_thread](loop.c.md#signal_main_thread), [srp_login](uams_srp.c.md#srp_login), [start_fuse_thread](../fuse/commands.c.md#start_fuse_thread), [volopen](../daemon/commands.c.md#volopen), [volopen](../fuse/commands.c.md#volopen)

### log_for_clientf

```c
void log_for_clientf(void *priv, enum logtypes logtype, int loglevel, const char *format,...)
```

Defined at lines 60 to 91. Declared in [lib/client.h](client.h.md).

Format and pass on a message the client keeps, trimmed and escaped.

The client is asked first, so a message it does not keep is neither formatted nor copied.

Parameters:
* `priv`: the client's context for the message, or NULL
* `logtype`: the message's type
* `loglevel`: the message's level
* `format`: a literal printf format, or NULL
* `...`: the format's arguments

Calls: [sanitize_text](utils.c.md#sanitize_text)

Called by: [log_for_client](log.c.md#log_for_client)

Calls through [`libafpclient::log_enabled`](client.h.md#struct-libafpclient): [client_log_enabled](../fuse/client.c.md#client_log_enabled), [daemon_log_enabled](../daemon/daemon.c.md#daemon_log_enabled), [fuse_log_enabled](../fuse/commands.c.md#fuse_log_enabled), [getstatus_log_enabled](../cmdline/getstatus.c.md#getstatus_log_enabled)

Calls through [`libafpclient::log_for_client`](client.h.md#struct-libafpclient): [daemon_log_for_client](../daemon/daemon.c.md#daemon_log_for_client), [fuse_log_for_client](../fuse/commands.c.md#fuse_log_for_client), [stdout_log_for_client](log.c.md#stdout_log_for_client), [transport_log](transport.c.md#transport_log)

### stdout_log_for_client

```c
void stdout_log_for_client(void *priv, enum logtypes logtype, int loglevel, const char *message)
```

Defined at lines 101 to 112. Declared in [lib/client.h](client.h.md).

Print a message as a line on standard output.

Parameters:
* `priv`: unused
* `logtype`: unused
* `loglevel`: unused
* `message`: the message, or NULL

Called through [`libafpclient::log_for_client`](client.h.md#struct-libafpclient) by: [log_for_clientf](log.c.md#log_for_clientf)

Dispatched via: [client](../fuse/client.c.md#client), [getstatus_client](../cmdline/getstatus.c.md#getstatus_client), [null_afpclient](client.c.md#null_afpclient)

# Macros

* Undocumented: `AFPCLIENT_NO_LOG_MACRO`
