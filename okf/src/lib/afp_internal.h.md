---
type: C Header File
title: "lib/afp_internal.h"
description: "libafpclient's internal servers, volumes, forks, and their calls"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/afp_internal.h"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_protocol.h](afp_protocol.h.md)
* [client.h](client.h.md)
* [compat.h](compat.h.md)
* [netatalk-client/types.h](../include/netatalk-client/types.h.md)
* [netatalk-client/url.h](../include/netatalk-client/url.h.md)
* [xattr.h](xattr.h.md)
* System headers: `arpa/inet.h`, `netdb.h`, `netinet/in.h`, `pthread.h`, `pwd.h`, `stdint.h`, `sys/stat.h`, `sys/statvfs.h`, `sys/types.h`, `time.h`, `unistd.h`

# Included by

* [cmdline/getstatus.c](../cmdline/getstatus.c.md)
* [daemon/commands.c](../daemon/commands.c.md)
* [daemon/daemon.c](../daemon/daemon.c.md)
* [daemon/daemon.h](../daemon/daemon.h.md)
* [daemon/daemon_client.c](../daemon/daemon_client.c.md)
* [daemon/stateless.c](../daemon/stateless.c.md)
* [fuse/client.c](../fuse/client.c.md)
* [fuse/commands.c](../fuse/commands.c.md)
* [fuse/daemon.c](../fuse/daemon.c.md)
* [fuse/fuse_fs.c](../fuse/fuse_fs.c.md)
* [lib/afp.c](afp.c.md)
* [lib/afp_url.c](afp_url.c.md)
* [lib/client.c](client.c.md)
* [lib/connect.c](connect.c.md)
* [lib/did.c](did.c.md)
* [lib/dsi.c](dsi.c.md)
* [lib/dsi.h](dsi.h.md)
* [lib/forklist.c](forklist.c.md)
* [lib/identify.c](identify.c.md)
* [lib/listing.c](listing.c.md)
* [lib/loop.c](loop.c.md)
* [lib/lowlevel.c](lowlevel.c.md)
* [lib/map_def.c](map_def.c.md)
* [lib/mapping.h](mapping.h.md)
* [lib/midlevel.c](midlevel.c.md)
* [lib/midlevel.h](midlevel.h.md)
* [lib/proto_attr.c](proto_attr.c.md)
* [lib/proto_desktop.c](proto_desktop.c.md)
* [lib/proto_directory.c](proto_directory.c.md)
* [lib/proto_files.c](proto_files.c.md)
* [lib/proto_fork.c](proto_fork.c.md)
* [lib/proto_login.c](proto_login.c.md)
* [lib/proto_map.c](proto_map.c.md)
* [lib/proto_reply.c](proto_reply.c.md)
* [lib/proto_replyblock.c](proto_replyblock.c.md)
* [lib/proto_server.c](proto_server.c.md)
* [lib/proto_session.c](proto_session.c.md)
* [lib/proto_volume.c](proto_volume.c.md)
* [lib/resource.c](resource.c.md)
* [lib/server.c](server.c.md)
* [lib/status.c](status.c.md)
* [lib/transport.c](transport.c.md)
* [lib/uams.c](uams.c.md)
* [lib/uams_clrtxt.c](uams_clrtxt.c.md)
* [lib/uams_dhx.c](uams_dhx.c.md)
* [lib/uams_dhx2.c](uams_dhx2.c.md)
* [lib/uams_randnum.c](uams_randnum.c.md)
* [lib/uams_srp.c](uams_srp.c.md)
* [lib/users.c](users.c.md)
* [lib/utils.c](utils.c.md)
* [lib/utils.h](utils.h.md)

# Functions

### afp_ns_from_sec

```c
static int64_t afp_ns_from_sec(time_t sec)
```

Defined at lines 54 to 68.

A time in seconds as the record's nanoseconds, saturated.

Called by: [copy_into_destination](midlevel.c.md#copy_into_destination), [ml_dirent_to_stat](midlevel.c.md#ml_dirent_to_stat), [ml_setattr](midlevel.c.md#ml_setattr), [parse_date](proto_replyblock.c.md#parse_date)

### afp_sec_from_ns

```c
static time_t afp_sec_from_ns(int64_t ns)
```

Defined at lines 71 to 74.

The record's nanoseconds as whole seconds, toward zero.

Called by: [afp_dirent_time](listing.c.md#afp_dirent_time), [set_params](proto_files.c.md#set_params)

### afp_server_reconnect_try_begin

```c
static int afp_server_reconnect_try_begin(struct afp_server *server)
```

Defined at lines 420 to 427.

Called by: [afp_server_open_session](afp.c.md#afp_server_open_session), [afp_server_reconnect](afp.c.md#afp_server_reconnect), [afp_server_restart](afp.c.md#afp_server_restart)

### afp_server_reconnect_end

```c
static void afp_server_reconnect_end(struct afp_server *server)
```

Defined at lines 429 to 432.

Called by: [afp_server_init](afp.c.md#afp_server_init), [afp_server_open_session](afp.c.md#afp_server_open_session), [afp_server_reconnect](afp.c.md#afp_server_reconnect), [afp_server_restart](afp.c.md#afp_server_restart)

### afp_server_reconnect_is_in_progress

```c
static int afp_server_reconnect_is_in_progress(const struct afp_server *server)
```

Defined at lines 434 to 439.

Called by: [close_fork](forklist.c.md#close_fork), [may_write](dsi.c.md#may_write), [send_frame](dsi.c.md#send_frame)

### afp_server_set_suspended

```c
static void afp_server_set_suspended(struct afp_server *server, int suspended)
```

Defined at lines 441 to 446.

Called by: [afp_server_init](afp.c.md#afp_server_init), [afp_server_resume](afp.c.md#afp_server_resume), [afp_server_suspend](afp.c.md#afp_server_suspend)

### afp_server_is_suspended

```c
static int afp_server_is_suspended(const struct afp_server *server)
```

Defined at lines 448 to 451.

Called by: [send_frame](dsi.c.md#send_frame)

### afp_server_take_suspended

```c
static int afp_server_take_suspended(struct afp_server *server)
```

Defined at lines 454 to 457.

Clear a server's suspended mark and return whether it was set.

Called by: [afp_server_resume](afp.c.md#afp_server_resume)

### afp_server_connection_generation

```c
static unsigned int afp_server_connection_generation(const struct afp_server *server)
```

Defined at lines 459 to 464.

Called by: [afpc_dsi_incoming_attention](dsi.c.md#afpc_dsi_incoming_attention), [afpc_dsi_read](dsi.c.md#afpc_dsi_read), [afpc_dsi_recv](dsi.c.md#afpc_dsi_recv), [afpc_dsi_recv_frame](dsi.c.md#afpc_dsi_recv_frame), [disconnect_generation](loop.c.md#disconnect_generation), [loop_disconnect](loop.c.md#loop_disconnect), [send_frame](dsi.c.md#send_frame), [take_request_id](dsi.c.md#take_request_id)

### afp_server_next_connection_generation

```c
static unsigned int afp_server_next_connection_generation(struct afp_server *server)
```

Defined at lines 466 to 471.

Called by: [afp_server_connect](afp.c.md#afp_server_connect)

### afp_server_connection_generation_init

```c
static void afp_server_connection_generation_init(struct afp_server *server)
```

Defined at lines 473 to 478.

Called by: [afp_server_init](afp.c.md#afp_server_init)

### afp_server_session_generation

```c
static unsigned int afp_server_session_generation(const struct afp_server *server)
```

Defined at lines 481 to 485.

The number of new AFP sessions the server's reconnects started.

Called by: [add_opened_fork](forklist.c.md#add_opened_fork), [afp_openfork_reply](proto_fork.c.md#afp_openfork_reply), [keep_unclosed_fork](forklist.c.md#keep_unclosed_fork), [may_write](dsi.c.md#may_write), [send_frame](dsi.c.md#send_frame)

### afp_server_next_session_generation

```c
static void afp_server_next_session_generation(struct afp_server *server)
```

Defined at lines 488 to 492.

Count a new AFP session a reconnect starts.

Called by: [reconnect_held](afp.c.md#reconnect_held)

### afp_dirent_name

```c
static const char * afp_dirent_name(const struct afp_listing *l, const struct afp_dirent *e)
```

Defined at lines 925 to 929.

An entry's NUL-terminated name in the UNIX form, in the pool.

Called by: [afp_listing_append](listing.c.md#afp_listing_append), [afp_listing_drop_unnamed](listing.c.md#afp_listing_drop_unnamed), [appledouble_readdir](resource.c.md#appledouble_readdir), [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [fuse_readdir](../fuse/fuse_fs.c.md#fuse_readdir), [process_readdir](../daemon/commands.c.md#process_readdir), [repeated_names](../fuse/fuse_fs.c.md#repeated_names)

# Types

### struct afp_appl

An FPGetAPPL answer: the application's tag, parameters and name.

Defined at line 516.
* `uint16_t bitmap`
* `uint32_t tag`
* `struct afp_dirent file`
* `char name`

### struct afp_comment

Defined at line 494.
* `unsigned int maxsize`
* `unsigned int size`
* `char * data`

### struct afp_connection_request

Defined at line 558.
* `unsigned int uam_mask`
* `struct afpc_url url`

### struct afp_dirent

One file's or directory's parameters, as a reply carries them.

Defined at line 77.
* `uint64_t size`
* `uint64_t resourcesize`
* `int64_t create_ns`: nanoseconds since 1970
* `int64_t mod_ns`: nanoseconds since 1970
* `uint32_t valid`: members carried, as isdir's bitmap bits
* `uint32_t cnid`
* `uint32_t parent_did`
* `struct afpc_unix_privileges unixprivs`
* `uint32_t name_off`: the name's offset in the listing's pool
* `uint16_t attributes`
* `uint16_t offspring`
* `uint8_t isdir`
* `uint8_t kind`: AFP_META_NONE, or a pseudo-file's kind.
* `char finderinfo`

### struct afp_file_info

An open fork: the file it names and the open's client state.

Defined at line 108.
* `struct afp_file_info * largelist_next`
* `unsigned long long size`
* `unsigned int did`
* `unsigned int cnid`: The node ID from the open or AFP 2's query, 0 without one.
* `unsigned int resource`
* `unsigned short forkid`
* `unsigned int session`: The generation of the session that gave forkid.
* `unsigned char sync`
* `unsigned char writable`
* `unsigned char fork_access`: The AFP access mode its fork opened with, deny modes included.
* `unsigned char dirty`
* `unsigned char created`: This record's open created the file.
* `unsigned char stale`: The open found the directory cache's record of the file stale.
* `char name`: The file's name, the directory cache's key.
* `char basename`: The file's name in the volume's wire form.

### struct afp_icon

Defined at line 500.
* `unsigned int maxsize`
* `unsigned int size`
* `char * data`

### struct afp_icon_info

Defined at line 508.
* `uint32_t tag`
* `uint32_t filetype`
* `uint16_t size`
* `uint8_t icontype`

### struct afp_listing

A directory listing; a zeroed one is empty.

Defined at line 98.
* `struct afp_dirent * entries`
* `uint32_t count`
* `uint32_t capacity`
* `char * pool`
* `uint32_t pool_used`
* `uint32_t pool_cap`

### struct afp_rx_buffer

Defined at line 43.
* `unsigned int size`
* `unsigned int maxsize`
* `char * data`
* `int errorcode`

### struct afp_server

Defined at line 279.
* `unsigned int quantum`
* `unsigned int tx_delay`
* `int dsi_default_timeout`
* `struct addrinfo * address`
* `struct addrinfo * used_address`
* `int fd`
* `uint64_t runt_packets`
* `uint64_t incoming_dsi`
* `uint64_t rx_bytes`
* `uint64_t tx_bytes`
* `uint64_t requests_pending`
* `uint64_t commands`
* `struct afp_server stats`
* `char server_name`
* `char server_name_utf8`
* `char server_name_printable`
* `char requested_hostname`
* `int requested_port`
* `char machine_type`
* `struct afpc_server_version server_version`
* `char icon`
* `char signature`
* `unsigned short flags`
* `int connect_state`
* `enum afpc_server_type server_type`
* `time_t connect_time`
* `time_t time_offset`
* `unsigned int supported_uams`
* `unsigned int using_uam`
* `char username`
* `char password`
* `struct afp_token token`
* `char token_ended`: the server ended the session the token names
* `char reconnect_in_progress`
* `char suspended`
* `unsigned char requested_version`
* `unsigned char versions`
* `struct afp_versions * using_version`
* `unsigned char num_volumes`
* `struct afp_volume * volumes`
* `void * dsi`
* `unsigned int exit_flag`
* `pthread_mutex_t requestid_mutex`
* `pthread_mutex_t request_queue_mutex`
* `pthread_cond_t request_queue_cond`
* `unsigned short lastrequestid`
* `unsigned short expectedrequestid`
* `struct dsi_request * command_requests`
* `unsigned int connection_generation`
* `unsigned int session_generation`
* `struct afp_unclosed_fork * unclosed_forks`
* `unsigned int num_unclosed_forks`
* `pthread_mutex_t unclosed_forks_mutex`
* `unsigned int replay_cache_size`
* `unsigned char supports_replay_cache`
* `char loginmesg`
* `char * incoming_buffer`
* `int data_read`
* `int bufsize`
* `size_t discard_remaining`
* `size_t stream_read`
* `unsigned int rx_generation`
* `int rx_lowat`
* `pthread_mutex_t send_mutex`
* `pthread_mutex_t op_mutex`
* `int daemon_session`
* `struct passwd passwd`
* `char passwd_name`
* `unsigned int server_uid`
* `unsigned int server_gid`
* `int server_gid_valid`
* `struct afp_server * next`
* `int refcount`
* `unsigned int attention_quantum`

### struct afp_server_status

Defined at line 564.
* `char server_name`
* `char server_name_utf8`
* `char server_name_printable`
* `char machine_type`
* `char signature`
* `char icon`
* `unsigned char versions`
* `unsigned int supported_uams`
* `unsigned short flags`

### struct afp_token

Defined at line 36.
* `unsigned int length`
* `char data`

### struct afp_unclosed_fork

Defined at line 141.
* `unsigned short forkid`
* `unsigned int session`

### struct afp_versions

Defined at line 265.
* `char * av_name`
* `int av_number`

### struct afp_volume

Defined at line 215.
* `unsigned short volid`
* `char flags`
* `unsigned short attributes`
* `unsigned short signature`
* `time_t creation_date`
* `time_t modification_date`
* `time_t backup_date`
* `struct statvfs stat`
* `unsigned char mounted`
* `unsigned char attached`
* `char mountpoint`
* `struct afp_server * server`
* `char volume_name`
* `char volume_name_printable`
* `unsigned char path_encoding`
* `unsigned short dtrefnum`
* `unsigned char no_desktop`: whether FPOpenDT answered kFPCallNotSupported
* `char volpassword`
* `unsigned int extra_flags`
* `time_t mount_time`
* `struct dir_cache cache`
* `struct afp_file_info * open_forks`
* `unsigned int writable_forks`
* `pthread_mutex_t open_forks_mutex`
* `pthread_rwlock_t open_lock`
* `pthread_cond_t startup_condition_cond`
* `pthread_mutex_t startup_mutex`: guards starting, with the condition
* `int starting`: 1 until the mount runs or its thread ends
* `void * priv`
* `pthread_t thread`
* `int mapping`

### struct afpc_server_version

Defined at line 271.
* `unsigned int major`
* `unsigned int minor`
* `unsigned int patch`

### struct dir_cache

Defined at line 164.
* `pthread_rwlock_t lock`
* `struct dir_cache_entry ** by_name`
* `struct dir_cache_entry ** by_cnid`
* `struct dir_cache_entry ** by_parent`
* `uint32_t buckets`
* `uint32_t count`
* `uint32_t max_entries`
* `uint32_t clock_hand`
* `uint64_t listings`
* `uint64_t changes`
* `uint64_t last_removal`
* `uint64_t removals`
* `uint64_t cnid_removals`
* `uint64_t dropped_change`
* `uint64_t cnid_changes`
* `time_t(* clock`: Called through by [dir_cache_get_xattr](did.c.md#dir_cache_get_xattr), [dir_cache_insert_dir](did.c.md#dir_cache_insert_dir), [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_insert_negative](did.c.md#dir_cache_insert_negative), [dir_cache_listed_empty](did.c.md#dir_cache_listed_empty), [dir_cache_lookup](did.c.md#dir_cache_lookup), [dir_cache_made_dir](did.c.md#dir_cache_made_dir), [dir_cache_rename](did.c.md#dir_cache_rename), [dir_cache_set_xattr](did.c.md#dir_cache_set_xattr), [dir_cache_upsert](did.c.md#dir_cache_upsert), [resolve_path](did.c.md#resolve_path).
* `time_t(* wall`: Called through by [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_upsert](did.c.md#dir_cache_upsert).
* `struct dir_cache_counts stats`

### struct dir_cache_counts

Defined at line 149.
* `unsigned long hits`
* `unsigned long misses`
* `unsigned long negative_hits`
* `unsigned long stat_hits`
* `unsigned long fetches`
* `unsigned long inserts`
* `unsigned long evictions`
* `unsigned long invalidations`

### struct ml_target

Defined at line 134.
* `unsigned int did`
* `char name`
* `char afp_name`

# Macros

* Undocumented: `AD_DATE_DELTA`, `AFP_DEFAULT_ATTENTION_QUANTUM`, `AFP_MAX_SUPPORTED_VERSION`, `AFP_NS_PER_SEC`, `AFP_VOLUME_ATTACHED`, `AFP_VOLUME_DETACHED`, `AFP_VOLUME_DETACHING`, `AFP_VOLUME_MOUNTED`, `AFP_VOLUME_UNMOUNTED`, `AFP_VOLUME_UNMOUNTING`, `DIR_CACHE_CNID_SLOTS`, `SERVER_MAX_VERSIONS`, `SERVER_STATE_CONNECTED`, `SERVER_STATE_CONNECTING`, `SERVER_STATE_DESTROYED`, `SERVER_STATE_DISCONNECTED`, `VOLUME_EXTRA_FLAGS_DENY_WRITE`, `VOLUME_EXTRA_FLAGS_FLUSH_ON_CLOSE`, `VOLUME_EXTRA_FLAGS_IGNORE_UNIXPRIVS`, `VOLUME_EXTRA_FLAGS_NO_LOCKING`, `VOLUME_EXTRA_FLAGS_READONLY`, `VOLUME_EXTRA_FLAGS_SHOW_APPLEDOUBLE`, `VOLUME_EXTRA_FLAGS_VOL_SUPPORTS_UNIX`, `volume_is_readonly`
