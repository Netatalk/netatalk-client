---
type: C Source File
title: "lib/utils.c"
description: "String, path and log level helpers."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/utils.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_protocol.h](afp_protocol.h.md)
* [unicode.h](unicode.h.md)
* [utils.h](utils.h.md)
* System headers: `errno.h`, `limits.h`, `stdio.h`, `stdlib.h`, `string.h`

# Functions

### afp_parse_version

```c
int afp_parse_version(const char *text, int *version_out)
```

Defined at lines 44 to 79.

Called by: [do_mount](../fuse/client.c.md#do_mount), [main](../cmdline/cmdline_main.c.md#main)

### afp_validate_utf8_name

```c
int afp_validate_utf8_name(const char *name, size_t max_characters, size_t *byte_len_out)
```

Defined at lines 81 to 175.

Called by: [afp_dopasswd](uams.c.md#afp_dopasswd), [afp_login_build_payload](proto_login.c.md#afp_login_build_payload), [afp_loginext_build_payload](proto_login.c.md#afp_loginext_build_payload), [afp_validate_username](utils.c.md#afp_validate_username)

### afp_validate_username

```c
int afp_validate_username(const char *username, size_t *byte_len_out)
```

Defined at lines 177 to 181.

Calls: [afp_validate_utf8_name](utils.c.md#afp_validate_utf8_name)

Called by: [afp_login_initial](proto_login.c.md#afp_login_initial), [afp_loginext_build_payload](proto_login.c.md#afp_loginext_build_payload), [afp_server_complete_connection](server.c.md#afp_server_complete_connection), [afp_server_full_connect](connect.c.md#afp_server_full_connect), [afp_server_login](afp.c.md#afp_server_login), [afp_sl_changepw](../daemon/stateless.c.md#afp_sl_changepw), [afp_sl_connect_with_flags](../daemon/stateless.c.md#afp_sl_connect_with_flags), [afpc_transport_connect](transport.c.md#afpc_transport_connect), [cmdline_afp_setup](../cmdline/cmdline_afp.c.md#cmdline_afp_setup), [do_mount](../fuse/client.c.md#do_mount), [main](../cmdline/cmdline_main.c.md#main), [parse_url](afp_url.c.md#parse_url), [process_attach](../daemon/commands.c.md#process_attach), [process_changepw](../daemon/commands.c.md#process_changepw), [process_connect](../daemon/commands.c.md#process_connect), [process_getvolid](../daemon/commands.c.md#process_getvolid), [process_getvols](../daemon/commands.c.md#process_getvols), [process_mount](../fuse/commands.c.md#process_mount), [process_serverinfo](../daemon/commands.c.md#process_serverinfo)

### afp_validate_legacy_username

```c
int afp_validate_legacy_username(const char *username, size_t *byte_len_out)
```

Defined at lines 183 to 204.

Called by: [afp_dopasswd](uams.c.md#afp_dopasswd)

### utf8_to_string

```c
unsigned short utf8_to_string(char *dest, char *buf, unsigned short maxlen)
```

Defined at lines 206 to 209.

Calls: [copy_from_pascal_two](utils.c.md#copy_from_pascal_two)

### unixpath_to_afppath

```c
unsigned char unixpath_to_afppath(const struct afp_volume *volume, char *buf)
```

Defined at lines 222 to 258.

Turn a request's Unix path into its AFP form, in place.

A slash between components becomes the NUL AFP puts there, and a colon in a name becomes a slash.

Parameters:
* `volume`: the volume, whose encoding the path is in
* `buf`: the path, at any alignment: its encoding byte, the UTF-8 form's hint, its length and its bytes

Returns: 0

Called by: [afp_addcomment_sized](proto_desktop.c.md#afp_addcomment_sized), [afp_copyfile](proto_files.c.md#afp_copyfile), [afp_createdir](proto_directory.c.md#afp_createdir), [afp_createfile](proto_files.c.md#afp_createfile), [afp_delete](proto_files.c.md#afp_delete), [afp_enumerate](proto_directory.c.md#afp_enumerate), [afp_enumerateext](proto_directory.c.md#afp_enumerateext), [afp_enumerateext2](proto_directory.c.md#afp_enumerateext2), [afp_exchangefiles](proto_directory.c.md#afp_exchangefiles), [afp_getcomment](proto_desktop.c.md#afp_getcomment), [afp_getextattr](proto_attr.c.md#afp_getextattr), [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [afp_listextattr](proto_attr.c.md#afp_listextattr), [afp_moveandrename](proto_directory.c.md#afp_moveandrename), [afp_openfork](proto_fork.c.md#afp_openfork), [afp_removeextattr](proto_attr.c.md#afp_removeextattr), [afp_rename](proto_directory.c.md#afp_rename), [afp_setextattr](proto_attr.c.md#afp_setextattr), [set_params](proto_files.c.md#set_params)

### copy_from_pascal

```c
unsigned char copy_from_pascal(char *dest, const char *pascal, unsigned int max_len)
```

Defined at lines 269 to 291.

Copy a Pascal string into a C string.

Parameters:
* `dest`: receives the string, cut to max_len - 1 bytes, and a NUL
* `pascal`: the Pascal string, its length byte first
* `max_len`: capacity of dest

Returns: the length byte, or 0 for no string or no capacity

Called by: [afp_getsrvrmsg_reply](proto_server.c.md#afp_getsrvrmsg_reply), [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply), [afp_mapid_reply](proto_map.c.md#afp_mapid_reply), [afpc_dsi_parse_status](dsi.c.md#afpc_dsi_parse_status), [parse_status_uams](dsi.c.md#parse_status_uams), [parse_status_versions](dsi.c.md#parse_status_versions)

### copy_from_pascal_two

```c
unsigned short copy_from_pascal_two(char *dest, char *pascal, unsigned int max_len)
```

Defined at lines 303 to 326.

Copy a string that a two-byte length leads, at any alignment.

Parameters:
* `dest`: receives the string, NUL-terminated and cut to fit; left as it is for a NULL source or no room
* `pascal`: the big-endian length, then the string's bytes
* `max_len`: bytes of dest

Returns: the length the source gives, so the caller can step past the string; 0 for an empty string, a NULL source or no room

Called by: [afp_getsrvrmsg_reply](proto_server.c.md#afp_getsrvrmsg_reply), [afp_mapid_reply](proto_map.c.md#afp_mapid_reply), [utf8_to_string](utils.c.md#utf8_to_string)

### copy_to_pascal

```c
unsigned char copy_to_pascal(char *dest, const char *src)
```

Defined at lines 328 to 334.

Called by: [afp_changepassword](proto_login.c.md#afp_changepassword), [afp_mapname](proto_map.c.md#afp_mapname), [afp_volopen](proto_volume.c.md#afp_volopen), [cleartxt_passwd](uams_clrtxt.c.md#cleartxt_passwd), [dhx2_passwd](uams_dhx2.c.md#dhx2_passwd), [dhx_passwd](uams_dhx.c.md#dhx_passwd), [randnum_passwd](uams_randnum.c.md#randnum_passwd)

### copy_to_pascal_two

```c
unsigned short copy_to_pascal_two(char *dest, const char *src)
```

Defined at lines 336 to 352.

### sizeof_path_header

```c
unsigned char sizeof_path_header(const struct afp_volume *volume)
```

Defined at lines 354 to 365.

Called by: [afp_addcomment_sized](proto_desktop.c.md#afp_addcomment_sized), [afp_copyfile](proto_files.c.md#afp_copyfile), [afp_createdir](proto_directory.c.md#afp_createdir), [afp_createfile](proto_files.c.md#afp_createfile), [afp_delete](proto_files.c.md#afp_delete), [afp_enumerate](proto_directory.c.md#afp_enumerate), [afp_enumerateext](proto_directory.c.md#afp_enumerateext), [afp_enumerateext2](proto_directory.c.md#afp_enumerateext2), [afp_exchangefiles](proto_directory.c.md#afp_exchangefiles), [afp_getcomment](proto_desktop.c.md#afp_getcomment), [afp_getextattr](proto_attr.c.md#afp_getextattr), [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [afp_listextattr](proto_attr.c.md#afp_listextattr), [afp_moveandrename](proto_directory.c.md#afp_moveandrename), [afp_openfork](proto_fork.c.md#afp_openfork), [afp_removeextattr](proto_attr.c.md#afp_removeextattr), [afp_rename](proto_directory.c.md#afp_rename), [afp_setextattr](proto_attr.c.md#afp_setextattr), [set_params](proto_files.c.md#set_params)

### copy_path

```c
void copy_path(const struct afp_volume *volume, char *dest, const char *pathname, size_t len)
```

Defined at lines 368 to 405.

Called by: [afp_addcomment_sized](proto_desktop.c.md#afp_addcomment_sized), [afp_copyfile](proto_files.c.md#afp_copyfile), [afp_createdir](proto_directory.c.md#afp_createdir), [afp_createfile](proto_files.c.md#afp_createfile), [afp_delete](proto_files.c.md#afp_delete), [afp_enumerate](proto_directory.c.md#afp_enumerate), [afp_enumerateext](proto_directory.c.md#afp_enumerateext), [afp_enumerateext2](proto_directory.c.md#afp_enumerateext2), [afp_exchangefiles](proto_directory.c.md#afp_exchangefiles), [afp_getcomment](proto_desktop.c.md#afp_getcomment), [afp_getextattr](proto_attr.c.md#afp_getextattr), [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [afp_listextattr](proto_attr.c.md#afp_listextattr), [afp_moveandrename](proto_directory.c.md#afp_moveandrename), [afp_openfork](proto_fork.c.md#afp_openfork), [afp_removeextattr](proto_attr.c.md#afp_removeextattr), [afp_rename](proto_directory.c.md#afp_rename), [afp_setextattr](proto_attr.c.md#afp_setextattr), [set_params](proto_files.c.md#set_params)

### invalid_filename

```c
int invalid_filename(const struct afp_volume *volume, const char *filename)
```

Defined at lines 407 to 464.

Calls: [mbStrLen](unicode.c.md#mbstrlen)

Called by: [ll_wire_name](lowlevel.c.md#ll_wire_name)

### sanitize_text

```c
void sanitize_text(const char *text, char *sanitized, size_t size)
```

Defined at lines 466 to 515.

Called by: [connect_to_child_socket](../fuse/daemon.c.md#connect_to_child_socket), [find_child_by_mountpoint](../fuse/daemon.c.md#find_child_by_mountpoint), [fuse_forced_ending_hook](../fuse/daemon.c.md#fuse_forced_ending_hook), [fuse_unmount_volume](../fuse/daemon.c.md#fuse_unmount_volume), [handle_manager_command](../fuse/daemon.c.md#handle_manager_command), [log_for_clientf](log.c.md#log_for_clientf), [reap_children](../fuse/daemon.c.md#reap_children), [release_dead_mount](../fuse/daemon.c.md#release_dead_mount), [run_manager_daemon](../fuse/daemon.c.md#run_manager_daemon), [stateless_log_message](../daemon/stateless.c.md#stateless_log_message), [unmount_without_daemon](../fuse/daemon.c.md#unmount_without_daemon)

### log_level_to_string

```c
const char * log_level_to_string(int level)
```

Defined at lines 517 to 538.

Called by: [start_mount_daemon](../fuse/daemon.c.md#start_mount_daemon)

### string_to_log_level

```c
int string_to_log_level(const char *str, int *level_out)
```

Defined at lines 540 to 564.

Called by: [main](../cmdline/getstatus.c.md#main), [main](../daemon/daemon.c.md#main), [main](../fuse/daemon.c.md#main)

### loglevel_to_rank

```c
int loglevel_to_rank(int loglevel)
```

Defined at lines 566 to 587.

Called by: [client_log_enabled](../fuse/client.c.md#client_log_enabled), [daemon_log_enabled](../daemon/daemon.c.md#daemon_log_enabled), [daemon_set_log_level](../daemon/daemon.c.md#daemon_set_log_level), [fuse_log_enabled](../fuse/commands.c.md#fuse_log_enabled), [fuse_set_log_level](../fuse/commands.c.md#fuse_set_log_level), [getstatus_log_enabled](../cmdline/getstatus.c.md#getstatus_log_enabled), [main](../cmdline/getstatus.c.md#main)

# Types

### struct afp_path_header_long

Defined at line 33.
* `unsigned char type`
* `unsigned char len`

### struct afp_path_header_unicode

Defined at line 38.
* `uint8_t type`
* `uint32_t hint`
* `uint16_t unicode`
