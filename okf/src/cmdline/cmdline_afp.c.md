---
type: C Source File
title: "cmdline/cmdline_afp.c"
description: "afpcmd's commands, run on a server and its volumes through libafpsl"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/cmdline/cmdline_afp.c"
tags: ["cmdline"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [cmdline](../cmdline.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [cmdline_afp.h](cmdline_afp.h.md)
* [lib/utils.h](../lib/utils.h.md)
* [netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md)
* System headers: `bsd/string.h`, `ctype.h`, `dirent.h`, `errno.h`, `fcntl.h`, `inttypes.h`, `libgen.h`, `limits.h`, `readline/readline.h`, `stdint.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/ioctl.h`, `sys/stat.h`, `sys/time.h`, `sys/types.h`, `syslog.h`, `termios.h`, `time.h`, `unistd.h`

# Functions

### cmdline_secure_clear

```c
static void cmdline_secure_clear(void *data, size_t size)
```

Defined at lines 102 to 109.

Called by: [attach_volume_with_password_prompt](cmdline_afp.c.md#attach_volume_with_password_prompt), [cmdline_get_volpass](cmdline_afp.c.md#cmdline_get_volpass), [cmdline_getpass](cmdline_afp.c.md#cmdline_getpass), [com_disconnect](cmdline_afp.c.md#com_disconnect), [com_exit](cmdline_afp.c.md#com_exit), [com_pass](cmdline_afp.c.md#com_pass), [recover_session](cmdline_afp.c.md#recover_session)

### cmdline_log_rank

```c
static int cmdline_log_rank(int loglevel)
```

Defined at lines 111 to 132.

Called by: [cmdline_set_log_level](cmdline_afp.c.md#cmdline_set_log_level), [cmdline_stateless_log](cmdline_afp.c.md#cmdline_stateless_log)

### cmdline_sanitize_text

```c
static void cmdline_sanitize_text(const char *text, char *sanitized, size_t size)
```

Defined at lines 134 to 174.

Called by: [display_text](cmdline_afp.c.md#display_text)

### current_directory

```c
static const char * current_directory(void)
```

Defined at lines 189 to 192.

Called by: [afp_remote_file_generator](cmdline_afp.c.md#afp_remote_file_generator), [com_cd](cmdline_afp.c.md#com_cd), [com_dir](cmdline_afp.c.md#com_dir), [com_pwd](cmdline_afp.c.md#com_pwd), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [recover_session](cmdline_afp.c.md#recover_session)

Uses file-scope variables: `curdir`

### set_current_directory

```c
static int set_current_directory(const char *path)
```

Defined at lines 194 to 201.

Calls: [afpc_path_set](../lib/path.c.md#afpc_path_set)

Called by: [attach_named_volume](cmdline_afp.c.md#attach_named_volume), [cmdline_afp_setup](cmdline_afp.c.md#cmdline_afp_setup), [cmdline_server_startup](cmdline_afp.c.md#cmdline_server_startup), [com_cd](cmdline_afp.c.md#com_cd), [com_exit](cmdline_afp.c.md#com_exit), [recover_session](cmdline_afp.c.md#recover_session)

Uses file-scope variables: `curdir`

### duplicate_remote_path

```c
static char * duplicate_remote_path(const char *path)
```

Defined at lines 203 to 216.

Calls: [afpc_path_set](../lib/path.c.md#afpc_path_set)

Called by: [afp_remote_file_generator](cmdline_afp.c.md#afp_remote_file_generator), [cmdline_batch_transfer](cmdline_afp.c.md#cmdline_batch_transfer), [com_cd](cmdline_afp.c.md#com_cd), [com_dir](cmdline_afp.c.md#com_dir), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [join_remote_path](cmdline_afp.c.md#join_remote_path)

### join_remote_path

```c
static char * join_remote_path(const char *parent, const char *name)
```

Defined at lines 218 to 236.

Calls: [afpc_path_join](../lib/path.c.md#afpc_path_join), [duplicate_remote_path](cmdline_afp.c.md#duplicate_remote_path)

Called by: [chmod_remote_tree](cmdline_afp.c.md#chmod_remote_tree), [cmdline_batch_transfer](cmdline_afp.c.md#cmdline_batch_transfer), [copy_remote_tree](cmdline_afp.c.md#copy_remote_tree), [delete_directory](cmdline_afp.c.md#delete_directory), [download_directory](cmdline_afp.c.md#download_directory), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [join_source_name](cmdline_afp.c.md#join_source_name), [upload_directory](cmdline_afp.c.md#upload_directory)

### join_local_path

```c
static char * join_local_path(const char *parent, const char *name)
```

Defined at lines 238 to 247.

Calls: [afpc_path_join](../lib/path.c.md#afpc_path_join)

Called by: [cmdline_batch_transfer](cmdline_afp.c.md#cmdline_batch_transfer), [download_directory](cmdline_afp.c.md#download_directory), [upload_directory](cmdline_afp.c.md#upload_directory)

### display_text

```c
static const char * display_text(const char *text, char *buf, size_t size)
```

Defined at lines 249 to 253.

Calls: [cmdline_sanitize_text](cmdline_afp.c.md#cmdline_sanitize_text)

Called by: [chmod_remote_tree](cmdline_afp.c.md#chmod_remote_tree), [com_appl](cmdline_afp.c.md#com_appl), [com_chmod](cmdline_afp.c.md#com_chmod), [com_get](cmdline_afp.c.md#com_get), [com_get_file](cmdline_afp.c.md#com_get_file), [com_put](cmdline_afp.c.md#com_put), [download_directory](cmdline_afp.c.md#download_directory), [local_display](cmdline_afp.c.md#local_display), [remote_display](cmdline_afp.c.md#remote_display)

### remote_display

```c
static const char * remote_display(const char *path)
```

Defined at lines 264 to 268.

A remote path or name for a message, its controls escaped.

The text lives in a static buffer until the next call, so a recursive copy's frames stay small; afpcmd runs every command on one thread.

Parameters:
* `path`: the remote path or name

Returns: the escaped text

Calls: [display_text](cmdline_afp.c.md#display_text)

Called by: [com_copy](cmdline_afp.c.md#com_copy), [copy_remote_file](cmdline_afp.c.md#copy_remote_file), [copy_remote_tree](cmdline_afp.c.md#copy_remote_tree), [make_remote_directory](cmdline_afp.c.md#make_remote_directory), [upload_file](cmdline_afp.c.md#upload_file)

Mentioned in the documentation of: [local_display](cmdline_afp.c.md#local_display)

### local_display

```c
static const char * local_display(const char *path)
```

Defined at lines 279 to 283.

A local path for a message, its controls escaped.

The text lives in a static buffer until the next call, as [remote_display()](cmdline_afp.c.md#remote_display)'s does.

Parameters:
* `path`: the local path

Returns: the escaped text

Calls: [display_text](cmdline_afp.c.md#display_text)

Called by: [upload_directory](cmdline_afp.c.md#upload_directory), [upload_file](cmdline_afp.c.md#upload_file)

### metadata_sidecar_entry

```c
static int metadata_sidecar_entry(const char *name)
```

Defined at lines 288 to 304.

Called by: [upload_directory](cmdline_afp.c.md#upload_directory)

Uses file-scope variables: `transfer_metadata_mode`

### command_recursive_option

```c
static int command_recursive_option(char **arg)
```

Defined at lines 309 to 330.

Called by: [com_chmod](cmdline_afp.c.md#com_chmod), [com_copy](cmdline_afp.c.md#com_copy), [com_delete](cmdline_afp.c.md#com_delete), [com_get](cmdline_afp.c.md#com_get), [com_put](cmdline_afp.c.md#com_put)

### get_uam_mask_for_url

```c
static unsigned int get_uam_mask_for_url(void)
```

Defined at lines 336 to 343.

Calls: [afp_sl_default_uams](../daemon/stateless.c.md#afp_sl_default_uams), [afp_sl_uam_by_name](../daemon/stateless.c.md#afp_sl_uam_by_name)

Called by: [cmdline_server_startup](cmdline_afp.c.md#cmdline_server_startup), [recover_session](cmdline_afp.c.md#recover_session)

Uses file-scope variables: `url`

### is_recoverable_session_error

```c
static int is_recoverable_session_error(int ret)
```

Defined at lines 345 to 348.

Calls: [afp_sl_recovery_for_error](../daemon/stateless.c.md#afp_sl_recovery_for_error)

Called by: [attach_named_volume](cmdline_afp.c.md#attach_named_volume), [com_cd](cmdline_afp.c.md#com_cd), [com_dir](cmdline_afp.c.md#com_dir), [pick_volume](cmdline_afp.c.md#pick_volume)

### report_reconnect_identity_failure

```c
static void report_reconnect_identity_failure(void)
```

Defined at lines 350 to 354.

Called by: [recover_session](cmdline_afp.c.md#recover_session)

### recover_session

```c
static int recover_session(int restore_volume, int restore_dir)
```

Defined at lines 364 to 482.

Reconnect the session the daemon lost, and attach its volume and directory again.

Parameters:
* `restore_volume`: 1 to attach the volume even when none was
* `restore_dir`: 1 to return to the working directory

Returns: 0, or -1 when the session or its volume is not restored

Calls: [afp_sl_connect](../daemon/stateless.c.md#afp_sl_connect), [afp_sl_disconnect](../daemon/stateless.c.md#afp_sl_disconnect), [afp_sl_exit](../daemon/stateless.c.md#afp_sl_exit), [afp_sl_resume](../daemon/stateless.c.md#afp_sl_resume), [attach_volume_with_password_prompt](cmdline_afp.c.md#attach_volume_with_password_prompt), [cmdline_secure_clear](cmdline_afp.c.md#cmdline_secure_clear), [current_directory](cmdline_afp.c.md#current_directory), [get_uam_mask_for_url](cmdline_afp.c.md#get_uam_mask_for_url), [report_reconnect_identity_failure](cmdline_afp.c.md#report_reconnect_identity_failure), [set_current_directory](cmdline_afp.c.md#set_current_directory)

Called by: [attach_named_volume](cmdline_afp.c.md#attach_named_volume), [com_cd](cmdline_afp.c.md#com_cd), [com_dir](cmdline_afp.c.md#com_dir), [pick_volume](cmdline_afp.c.md#pick_volume)

Uses file-scope variables: `attach_options`, `connect_servername`, `connected`, `server_id`, `url`, `vol_id`

### escape_paths_alloc

```c
static int escape_paths_alloc(char **outgoing1, char **outgoing2, const char *incoming)
```

Defined at lines 486 to 578.

Called by: [com_cd](cmdline_afp.c.md#com_cd), [com_chmod](cmdline_afp.c.md#com_chmod), [com_copy](cmdline_afp.c.md#com_copy), [com_delete](cmdline_afp.c.md#com_delete), [com_dir](cmdline_afp.c.md#com_dir), [com_get](cmdline_afp.c.md#com_get), [com_get_file](cmdline_afp.c.md#com_get_file), [com_mkdir](cmdline_afp.c.md#com_mkdir), [com_put](cmdline_afp.c.md#com_put), [com_rename](cmdline_afp.c.md#com_rename), [com_rmdir](cmdline_afp.c.md#com_rmdir), [com_touch](cmdline_afp.c.md#com_touch), [com_view](cmdline_afp.c.md#com_view)

### tvdiff

```c
static unsigned int tvdiff(struct timeval *starttv, struct timeval *endtv)
```

Defined at lines 580 to 586.

Called by: [printdiff](cmdline_afp.c.md#printdiff)

### printdiff

```c
static void printdiff(struct timeval *starttv, struct timeval *endtv, unsigned long long *amount_written)
```

Defined at lines 588 to 601.

Calls: [tvdiff](cmdline_afp.c.md#tvdiff)

Called by: [retrieve_file](cmdline_afp.c.md#retrieve_file)

### cmdline_getpass

```c
static int cmdline_getpass(void)
```

Defined at lines 603 to 635.

Calls: [cmdline_secure_clear](cmdline_afp.c.md#cmdline_secure_clear)

Called by: [cmdline_afp_setup](cmdline_afp.c.md#cmdline_afp_setup)

Uses file-scope variables: `url`

### cmdline_get_volpass

```c
static int cmdline_get_volpass(void)
```

Defined at lines 637 to 650.

Calls: [cmdline_secure_clear](cmdline_afp.c.md#cmdline_secure_clear)

Called by: [attach_volume_with_password_prompt](cmdline_afp.c.md#attach_volume_with_password_prompt)

Uses file-scope variables: `url`

### attach_volume_with_password_prompt

```c
static int attach_volume_with_password_prompt(afpc_server_t attach_server_id, afpc_volume_t *vol_id_ptr, unsigned int volume_options)
```

Defined at lines 652 to 680.

Calls: [afp_sl_attach](../daemon/stateless.c.md#afp_sl_attach), [cmdline_get_volpass](cmdline_afp.c.md#cmdline_get_volpass), [cmdline_secure_clear](cmdline_afp.c.md#cmdline_secure_clear)

Called by: [attach_named_volume](cmdline_afp.c.md#attach_named_volume), [cmdline_server_startup](cmdline_afp.c.md#cmdline_server_startup), [recover_session](cmdline_afp.c.md#recover_session)

Uses file-scope variables: `url`

### get_server_path_alloc

```c
static char * get_server_path_alloc(const char *filename)
```

Defined at lines 683 to 694.

Calls: [current_directory](cmdline_afp.c.md#current_directory), [duplicate_remote_path](cmdline_afp.c.md#duplicate_remote_path), [join_remote_path](cmdline_afp.c.md#join_remote_path)

Called by: [afp_remote_file_generator](cmdline_afp.c.md#afp_remote_file_generator), [com_cd](cmdline_afp.c.md#com_cd), [com_chmod](cmdline_afp.c.md#com_chmod), [com_comment](cmdline_afp.c.md#com_comment), [com_copy](cmdline_afp.c.md#com_copy), [com_delete](cmdline_afp.c.md#com_delete), [com_dir](cmdline_afp.c.md#com_dir), [com_finderinfo](cmdline_afp.c.md#com_finderinfo), [com_get](cmdline_afp.c.md#com_get), [com_get_file](cmdline_afp.c.md#com_get_file), [com_mkdir](cmdline_afp.c.md#com_mkdir), [com_put](cmdline_afp.c.md#com_put), [com_rename](cmdline_afp.c.md#com_rename), [com_resourcefork](cmdline_afp.c.md#com_resourcefork), [com_rmdir](cmdline_afp.c.md#com_rmdir), [com_statvfs](cmdline_afp.c.md#com_statvfs), [com_touch](cmdline_afp.c.md#com_touch), [com_xattr](cmdline_afp.c.md#com_xattr), [retrieve_file](cmdline_afp.c.md#retrieve_file)

### metadata_warn

```c
static void metadata_warn(unsigned int warnings)
```

Defined at lines 696 to 703.

Called by: [copy_local_metadata_to_remote](cmdline_afp.c.md#copy_local_metadata_to_remote), [copy_remote_metadata](cmdline_afp.c.md#copy_remote_metadata), [copy_remote_metadata_to_local](cmdline_afp.c.md#copy_remote_metadata_to_local)

Uses file-scope variables: `metadata_warning_emitted`

### metadata_list_next

```c
static int metadata_list_next(const char *list, size_t size, size_t *pos, const char **name)
```

Defined at lines 705 to 723.

Called by: [com_xattr](cmdline_afp.c.md#com_xattr)

### remote_xattr_list

```c
static int remote_xattr_list(const char *path, char **list, size_t *size)
```

Defined at lines 725 to 755.

Calls: [afp_sl_listxattr](../daemon/stateless.c.md#afp_sl_listxattr)

Called by: [com_xattr](cmdline_afp.c.md#com_xattr)

Uses file-scope variables: `vol_id`

### remote_xattr_get

```c
static int remote_xattr_get(const char *path, const char *name, void **value, size_t *size)
```

Defined at lines 757 to 792.

Calls: [afp_sl_getxattr](../daemon/stateless.c.md#afp_sl_getxattr)

Called by: [com_xattr](cmdline_afp.c.md#com_xattr)

Uses file-scope variables: `vol_id`

### remote_readdir_all

```c
static int remote_readdir_all(const char *path, struct afpc_file_info **files, unsigned int *count)
```

Defined at lines 802 to 864.

Read a whole directory through the daemon, a page at a time.

Parameters:
* `path`: path of the directory on the volume
* `files`: receives the entries, which the caller frees
* `count`: receives how many

Returns: 0, or a negative errno

Calls: [afp_sl_readdir](../daemon/stateless.c.md#afp_sl_readdir)

Called by: [chmod_remote_tree](cmdline_afp.c.md#chmod_remote_tree), [copy_remote_tree](cmdline_afp.c.md#copy_remote_tree), [delete_directory](cmdline_afp.c.md#delete_directory), [download_directory](cmdline_afp.c.md#download_directory)

Uses file-scope variables: `vol_id`

### apply_remote_posix_metadata

```c
static int apply_remote_posix_metadata(const char *path, const struct stat *st)
```

Defined at lines 866 to 880.

Calls: [afp_sl_chmod](../daemon/stateless.c.md#afp_sl_chmod), [afp_sl_utime](../daemon/stateless.c.md#afp_sl_utime)

Called by: [copy_local_metadata_to_remote](cmdline_afp.c.md#copy_local_metadata_to_remote), [copy_remote_metadata](cmdline_afp.c.md#copy_remote_metadata)

Uses file-scope variables: `vol_id`

### copy_local_metadata_to_remote

```c
static int copy_local_metadata_to_remote(const char *local_path, const char *remote_path, const struct stat *st)
```

Defined at lines 882 to 904.

Calls: [afp_sl_metadata_copy_local_to_remote](../daemon/metadata.c.md#afp_sl_metadata_copy_local_to_remote), [apply_remote_posix_metadata](cmdline_afp.c.md#apply_remote_posix_metadata), [metadata_warn](cmdline_afp.c.md#metadata_warn)

Called by: [upload_directory](cmdline_afp.c.md#upload_directory), [upload_file](cmdline_afp.c.md#upload_file)

Uses file-scope variables: `transfer_metadata_mode`, `vol_id`

### copy_remote_metadata_to_local

```c
static int copy_remote_metadata_to_local(const char *remote_path, const char *local_path, const struct stat *st)
```

Defined at lines 906 to 937.

Calls: [afp_sl_metadata_copy_remote_to_local](../daemon/metadata.c.md#afp_sl_metadata_copy_remote_to_local), [metadata_warn](cmdline_afp.c.md#metadata_warn)

Called by: [cmdline_batch_transfer](cmdline_afp.c.md#cmdline_batch_transfer), [com_get_file](cmdline_afp.c.md#com_get_file), [download_directory](cmdline_afp.c.md#download_directory)

Uses file-scope variables: `transfer_metadata_mode`, `vol_id`

### copy_remote_metadata

```c
static int copy_remote_metadata(const char *source, const char *target, const struct stat *st)
```

Defined at lines 939 to 957.

Calls: [afp_sl_metadata_copy_remote_to_remote](../daemon/metadata.c.md#afp_sl_metadata_copy_remote_to_remote), [apply_remote_posix_metadata](cmdline_afp.c.md#apply_remote_posix_metadata), [metadata_warn](cmdline_afp.c.md#metadata_warn)

Called by: [copy_remote_file](cmdline_afp.c.md#copy_remote_file), [copy_remote_tree](cmdline_afp.c.md#copy_remote_tree)

Uses file-scope variables: `transfer_metadata_mode`, `vol_id`

### print_file_details_basic

```c
static void print_file_details_basic(struct afpc_file_info *p, int size_width)
```

Defined at lines 959 to 1014.

Called by: [com_dir](cmdline_afp.c.md#com_dir)

### prompt_next_directory_page

```c
static enum directory_prompt_result prompt_next_directory_page(unsigned int shown)
```

Defined at lines 1016 to 1088.

Called by: [com_dir](cmdline_afp.c.md#com_dir)

### directory_entries_per_screen

```c
static unsigned int directory_entries_per_screen(void)
```

Defined at lines 1090 to 1104.

Called by: [com_dir](cmdline_afp.c.md#com_dir)

### attach_named_volume

```c
static int attach_named_volume(const char *volume_name)
```

Defined at lines 1113 to 1159.

Attach a volume of the connected server by its name, and start at its root.

Parameters:
* `volume_name`: the volume's name

Returns: 0, or -1 after printing why

Calls: [attach_volume_with_password_prompt](cmdline_afp.c.md#attach_volume_with_password_prompt), [is_recoverable_session_error](cmdline_afp.c.md#is_recoverable_session_error), [recover_session](cmdline_afp.c.md#recover_session), [set_current_directory](cmdline_afp.c.md#set_current_directory)

Called by: [com_cd](cmdline_afp.c.md#com_cd), [pick_volume](cmdline_afp.c.md#pick_volume)

Uses file-scope variables: `attach_options`, `server_id`, `stale_daemon_hint`, `url`, `vol_id`

### parse_volume_slot

```c
static int parse_volume_slot(const char *line, unsigned int numvols, unsigned int *index)
```

Defined at lines 1161 to 1190.

Called by: [pick_volume](cmdline_afp.c.md#pick_volume)

### render_volume_picker

```c
static void render_volume_picker(const struct afpc_volume_info *vols, unsigned int numvols)
```

Defined at lines 1192 to 1202.

Called by: [pick_volume](cmdline_afp.c.md#pick_volume)

Uses file-scope variables: `url`

### pick_volume

```c
static int pick_volume(void)
```

Defined at lines 1204 to 1269.

Calls: [afp_sl_getvols](../daemon/stateless.c.md#afp_sl_getvols), [attach_named_volume](cmdline_afp.c.md#attach_named_volume), [cmdline_afp_exit](cmdline_afp.c.md#cmdline_afp_exit), [is_recoverable_session_error](cmdline_afp.c.md#is_recoverable_session_error), [parse_volume_slot](cmdline_afp.c.md#parse_volume_slot), [recover_session](cmdline_afp.c.md#recover_session), [render_volume_picker](cmdline_afp.c.md#render_volume_picker)

Called by: [cmdline_server_startup](cmdline_afp.c.md#cmdline_server_startup), [com_cd](cmdline_afp.c.md#com_cd), [com_dir](cmdline_afp.c.md#com_dir), [com_exit](cmdline_afp.c.md#com_exit)

Uses file-scope variables: `quit_requested`, `server_id`, `url`

### com_pass

```c
int com_pass(char *unused)
```

Defined at lines 1271 to 1373.

Calls: [afp_sl_changepw](../daemon/stateless.c.md#afp_sl_changepw), [cmdline_secure_clear](cmdline_afp.c.md#cmdline_secure_clear)

Uses file-scope variables: `connected`, `url`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_dir

```c
int com_dir(char *arg)
```

Defined at lines 1375 to 1555.

Calls: [afp_sl_readdir](../daemon/stateless.c.md#afp_sl_readdir), [current_directory](cmdline_afp.c.md#current_directory), [directory_entries_per_screen](cmdline_afp.c.md#directory_entries_per_screen), [duplicate_remote_path](cmdline_afp.c.md#duplicate_remote_path), [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [is_recoverable_session_error](cmdline_afp.c.md#is_recoverable_session_error), [pick_volume](cmdline_afp.c.md#pick_volume), [print_file_details_basic](cmdline_afp.c.md#print_file_details_basic), [prompt_next_directory_page](cmdline_afp.c.md#prompt_next_directory_page), [recover_session](cmdline_afp.c.md#recover_session)

Uses file-scope variables: `connected`, `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_touch

```c
int com_touch(char *arg)
```

Defined at lines 1557 to 1604.

Calls: [afp_sl_creat](../daemon/stateless.c.md#afp_sl_creat), [afp_sl_utime](../daemon/stateless.c.md#afp_sl_utime), [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### chmod_remote_tree

```c
static int chmod_remote_tree(const char *server_path, mode_t mode)
```

Defined at lines 1606 to 1670.

Calls: [afp_sl_chmod](../daemon/stateless.c.md#afp_sl_chmod), [display_text](cmdline_afp.c.md#display_text), [join_remote_path](cmdline_afp.c.md#join_remote_path), [remote_readdir_all](cmdline_afp.c.md#remote_readdir_all)

Called by: [com_chmod](cmdline_afp.c.md#com_chmod)

Uses file-scope variables: `vol_id`

### com_chmod

```c
int com_chmod(char *arg)
```

Defined at lines 1672 to 1752.

Calls: [afp_sl_chmod](../daemon/stateless.c.md#afp_sl_chmod), [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [chmod_remote_tree](cmdline_afp.c.md#chmod_remote_tree), [command_recursive_option](cmdline_afp.c.md#command_recursive_option), [display_text](cmdline_afp.c.md#display_text), [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### open_created_file

```c
static int open_created_file(const char *path, int created, int truncate, unsigned int *fileid)
```

Defined at lines 1766 to 1777.

Open a file after its create, removing one the create made on failure.

An open without an answer may still open the file, which then stays, as does one that a deny conflict refuses: another client holds it open.

Parameters:
* `path`: path of the file on the volume
* `created`: whether the caller's create made the file
* `truncate`: whether to empty a file the create found
* `fileid`: receives the handle

Returns: 0, or [afp_sl_open()](../daemon/stateless.c.md#afp_sl_open)'s negative errno

Calls: [afp_sl_open](../daemon/stateless.c.md#afp_sl_open), [afp_sl_unlink](../daemon/stateless.c.md#afp_sl_unlink)

Called by: [copy_remote_file](cmdline_afp.c.md#copy_remote_file), [upload_file](cmdline_afp.c.md#upload_file)

Uses file-scope variables: `vol_id`

### upload_file

```c
static int upload_file(const char *local_filename, const char *server_fullname, unsigned long long *bytes_transferred)
```

Defined at lines 1790 to 1964.

Upload a local file to its path on the volume.

A file at the path is overwritten and ends where a transfer that succeeds does; a failed one leaves what it wrote. Metadata follows the transfer mode.

Parameters:
* `local_filename`: path of the local file
* `server_fullname`: path of the file on the volume
* `bytes_transferred`: bytes written, or NULL

Returns: 0, or a negative value after printing why

Calls: [afp_sl_close](../daemon/stateless.c.md#afp_sl_close), [afp_sl_creat](../daemon/stateless.c.md#afp_sl_creat), [afp_sl_truncate](../daemon/stateless.c.md#afp_sl_truncate), [afp_sl_write](../daemon/stateless.c.md#afp_sl_write), [copy_local_metadata_to_remote](cmdline_afp.c.md#copy_local_metadata_to_remote), [local_display](cmdline_afp.c.md#local_display), [open_created_file](cmdline_afp.c.md#open_created_file), [remote_display](cmdline_afp.c.md#remote_display)

Called by: [cmdline_batch_transfer](cmdline_afp.c.md#cmdline_batch_transfer), [com_put](cmdline_afp.c.md#com_put), [upload_directory](cmdline_afp.c.md#upload_directory)

Uses file-scope variables: `verbose_mode`, `vol_id`

### make_remote_directory

```c
static int make_remote_directory(const char *path, mode_t mode)
```

Defined at lines 1976 to 2002.

Make a remote directory, or take the directory at its path.

One it makes gives its owner full access until the metadata copy, unless -M none, gives it the mode.

Parameters:
* `path`: path of the directory on the volume
* `mode`: the mode the copy is to give it

Returns: 0, or -1 after printing why

Calls: [afp_sl_mkdir](../daemon/stateless.c.md#afp_sl_mkdir), [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [remote_display](cmdline_afp.c.md#remote_display)

Called by: [copy_remote_tree](cmdline_afp.c.md#copy_remote_tree), [upload_directory](cmdline_afp.c.md#upload_directory)

Uses file-scope variables: `vol_id`

### upload_directory

```c
static int upload_directory(const char *local_dirname, const char *server_parent_path, unsigned long long *total_bytes)
```

Defined at lines 2015 to 2141.

Upload a local directory tree to its path on the volume.

A directory it creates gives its owner full access until the metadata copy, unless -M none, gives it the local mode; a file there fails it.

Parameters:
* `local_dirname`: path of the local directory
* `server_parent_path`: path of the directory on the volume
* `total_bytes`: bytes written, or NULL

Returns: 0, or -1 after printing why

Calls: [copy_local_metadata_to_remote](cmdline_afp.c.md#copy_local_metadata_to_remote), [join_local_path](cmdline_afp.c.md#join_local_path), [join_remote_path](cmdline_afp.c.md#join_remote_path), [local_display](cmdline_afp.c.md#local_display), [make_remote_directory](cmdline_afp.c.md#make_remote_directory), [metadata_sidecar_entry](cmdline_afp.c.md#metadata_sidecar_entry), [upload_file](cmdline_afp.c.md#upload_file)

Called by: [cmdline_batch_transfer](cmdline_afp.c.md#cmdline_batch_transfer), [com_put](cmdline_afp.c.md#com_put)

### com_put

```c
int com_put(char *arg)
```

Defined at lines 2143 to 2208.

Calls: [command_recursive_option](cmdline_afp.c.md#command_recursive_option), [display_text](cmdline_afp.c.md#display_text), [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [upload_directory](cmdline_afp.c.md#upload_directory), [upload_file](cmdline_afp.c.md#upload_file)

Uses file-scope variables: `metadata_warning_emitted`, `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### retrieve_file

```c
static int retrieve_file(const char *arg, int fd, struct stat *stat, unsigned long long *amount_written)
```

Defined at lines 2210 to 2304.

Calls: [afp_sl_close](../daemon/stateless.c.md#afp_sl_close), [afp_sl_open](../daemon/stateless.c.md#afp_sl_open), [afp_sl_read](../daemon/stateless.c.md#afp_sl_read), [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [printdiff](cmdline_afp.c.md#printdiff), [write_all_fd](cmdline_afp.c.md#write_all_fd)

Called by: [cmdline_batch_transfer](cmdline_afp.c.md#cmdline_batch_transfer), [com_get_file](cmdline_afp.c.md#com_get_file), [com_view](cmdline_afp.c.md#com_view), [download_directory](cmdline_afp.c.md#download_directory)

Uses file-scope variables: `verbose_mode`, `vol_id`

### download_directory

```c
static int download_directory(const char *server_path, const char *local_path, unsigned long long *total_bytes)
```

Defined at lines 2306 to 2456.

Calls: [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [copy_remote_metadata_to_local](cmdline_afp.c.md#copy_remote_metadata_to_local), [display_text](cmdline_afp.c.md#display_text), [join_local_path](cmdline_afp.c.md#join_local_path), [join_remote_path](cmdline_afp.c.md#join_remote_path), [remote_readdir_all](cmdline_afp.c.md#remote_readdir_all), [retrieve_file](cmdline_afp.c.md#retrieve_file)

Called by: [cmdline_batch_transfer](cmdline_afp.c.md#cmdline_batch_transfer), [com_get](cmdline_afp.c.md#com_get)

Uses file-scope variables: `verbose_mode`, `vol_id`

### com_get_file

```c
static int com_get_file(char *arg, unsigned long long *total)
```

Defined at lines 2458 to 2534.

Calls: [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [copy_remote_metadata_to_local](cmdline_afp.c.md#copy_remote_metadata_to_local), [display_text](cmdline_afp.c.md#display_text), [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [retrieve_file](cmdline_afp.c.md#retrieve_file)

Called by: [com_get](cmdline_afp.c.md#com_get)

Uses file-scope variables: `verbose_mode`, `vol_id`

### com_get

```c
int com_get(char *arg)
```

Defined at lines 2536 to 2602.

Calls: [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [com_get_file](cmdline_afp.c.md#com_get_file), [command_recursive_option](cmdline_afp.c.md#command_recursive_option), [display_text](cmdline_afp.c.md#display_text), [download_directory](cmdline_afp.c.md#download_directory), [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc)

Uses file-scope variables: `metadata_warning_emitted`, `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_view

```c
int com_view(char *arg)
```

Defined at lines 2605 to 2628.

Calls: [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [retrieve_file](cmdline_afp.c.md#retrieve_file)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_rename

```c
int com_rename(char *arg)
```

Defined at lines 2630 to 2676.

Calls: [afp_sl_rename](../daemon/stateless.c.md#afp_sl_rename), [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### free_command_words

```c
static void free_command_words(char **words, int count)
```

Defined at lines 2678 to 2689.

Called by: [com_appl](cmdline_afp.c.md#com_appl), [com_comment](cmdline_afp.c.md#com_comment), [com_finderinfo](cmdline_afp.c.md#com_finderinfo), [com_icon](cmdline_afp.c.md#com_icon), [com_resourcefork](cmdline_afp.c.md#com_resourcefork), [com_xattr](cmdline_afp.c.md#com_xattr), [parse_command_words_alloc](cmdline_afp.c.md#parse_command_words_alloc)

### parse_command_words_alloc

```c
static int parse_command_words_alloc(const char *input, char ***words, int max_words)
```

Defined at lines 2691 to 2777.

Calls: [free_command_words](cmdline_afp.c.md#free_command_words)

Called by: [com_appl](cmdline_afp.c.md#com_appl), [com_comment](cmdline_afp.c.md#com_comment), [com_finderinfo](cmdline_afp.c.md#com_finderinfo), [com_icon](cmdline_afp.c.md#com_icon), [com_resourcefork](cmdline_afp.c.md#com_resourcefork), [com_xattr](cmdline_afp.c.md#com_xattr)

### write_all_fd

```c
static int write_all_fd(int fd, const void *data, size_t size)
```

Defined at lines 2779 to 2799.

Called by: [com_resourcefork](cmdline_afp.c.md#com_resourcefork), [retrieve_file](cmdline_afp.c.md#retrieve_file), [write_binary_file](cmdline_afp.c.md#write_binary_file), [write_icon_file_exclusive](cmdline_afp.c.md#write_icon_file_exclusive)

### read_binary_file

```c
static int read_binary_file(const char *path, void **data, size_t *size, size_t maximum)
```

Defined at lines 2801 to 2856.

Called by: [com_finderinfo](cmdline_afp.c.md#com_finderinfo), [com_xattr](cmdline_afp.c.md#com_xattr)

### write_binary_file

```c
static int write_binary_file(const char *path, const void *data, size_t size)
```

Defined at lines 2858 to 2874.

Calls: [write_all_fd](cmdline_afp.c.md#write_all_fd)

Called by: [com_finderinfo](cmdline_afp.c.md#com_finderinfo), [com_xattr](cmdline_afp.c.md#com_xattr)

### print_bounded_hex

```c
static void print_bounded_hex(const void *data, size_t shown, size_t total)
```

Defined at lines 2876 to 2893.

Called by: [com_finderinfo](cmdline_afp.c.md#com_finderinfo), [com_resourcefork](cmdline_afp.c.md#com_resourcefork), [com_xattr](cmdline_afp.c.md#com_xattr)

### metadata_command_error

```c
static int metadata_command_error(const char *operation, int ret)
```

Defined at lines 2895 to 2904.

Called by: [com_finderinfo](cmdline_afp.c.md#com_finderinfo), [com_resourcefork](cmdline_afp.c.md#com_resourcefork), [com_xattr](cmdline_afp.c.md#com_xattr), [desktop_command_error](cmdline_afp.c.md#desktop_command_error)

### parse_finder_code

```c
static int parse_finder_code(const char *text, uint32_t *code)
```

Defined at lines 2906 to 2957.

Called by: [com_appl](cmdline_afp.c.md#com_appl), [com_icon](cmdline_afp.c.md#com_icon)

### format_finder_code

```c
static void format_finder_code(uint32_t code, char *text, size_t text_size)
```

Defined at lines 2959 to 2988.

Called by: [com_appl](cmdline_afp.c.md#com_appl), [com_icon](cmdline_afp.c.md#com_icon)

### parse_decimal_u16

```c
static int parse_decimal_u16(const char *text, uint16_t *value)
```

Defined at lines 2990 to 3008.

Called by: [com_appl](cmdline_afp.c.md#com_appl), [com_icon](cmdline_afp.c.md#com_icon)

### desktop_command_error

```c
static int desktop_command_error(const char *operation, int ret)
```

Defined at lines 3010 to 3019.

Calls: [metadata_command_error](cmdline_afp.c.md#metadata_command_error)

Called by: [com_appl](cmdline_afp.c.md#com_appl), [com_comment](cmdline_afp.c.md#com_comment), [com_icon](cmdline_afp.c.md#com_icon)

### write_icon_file_exclusive

```c
static int write_icon_file_exclusive(const char *path, const void *data, size_t size)
```

Defined at lines 3021 to 3043.

Calls: [write_all_fd](cmdline_afp.c.md#write_all_fd)

Called by: [com_icon](cmdline_afp.c.md#com_icon)

### com_comment

```c
int com_comment(char *arg)
```

Defined at lines 3045 to 3118.

Calls: [afp_sl_desktop_get_comment](../daemon/stateless.c.md#afp_sl_desktop_get_comment), [afp_sl_desktop_set_comment](../daemon/stateless.c.md#afp_sl_desktop_set_comment), [desktop_command_error](cmdline_afp.c.md#desktop_command_error), [free_command_words](cmdline_afp.c.md#free_command_words), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [parse_command_words_alloc](cmdline_afp.c.md#parse_command_words_alloc)

Uses file-scope variables: `verbose_mode`, `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_icon

```c
int com_icon(char *arg)
```

Defined at lines 3120 to 3249.

Calls: [afp_sl_desktop_get_icon](../daemon/stateless.c.md#afp_sl_desktop_get_icon), [afp_sl_desktop_get_icon_info](../daemon/stateless.c.md#afp_sl_desktop_get_icon_info), [desktop_command_error](cmdline_afp.c.md#desktop_command_error), [format_finder_code](cmdline_afp.c.md#format_finder_code), [free_command_words](cmdline_afp.c.md#free_command_words), [parse_command_words_alloc](cmdline_afp.c.md#parse_command_words_alloc), [parse_decimal_u16](cmdline_afp.c.md#parse_decimal_u16), [parse_finder_code](cmdline_afp.c.md#parse_finder_code), [write_icon_file_exclusive](cmdline_afp.c.md#write_icon_file_exclusive)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_appl

```c
int com_appl(char *arg)
```

Defined at lines 3251 to 3321.

Calls: [afp_sl_desktop_get_appl](../daemon/stateless.c.md#afp_sl_desktop_get_appl), [desktop_command_error](cmdline_afp.c.md#desktop_command_error), [display_text](cmdline_afp.c.md#display_text), [format_finder_code](cmdline_afp.c.md#format_finder_code), [free_command_words](cmdline_afp.c.md#free_command_words), [parse_command_words_alloc](cmdline_afp.c.md#parse_command_words_alloc), [parse_decimal_u16](cmdline_afp.c.md#parse_decimal_u16), [parse_finder_code](cmdline_afp.c.md#parse_finder_code)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_xattr

```c
int com_xattr(char *arg)
```

Defined at lines 3323 to 3411.

Calls: [afp_sl_removexattr](../daemon/stateless.c.md#afp_sl_removexattr), [afp_sl_setxattr](../daemon/stateless.c.md#afp_sl_setxattr), [free_command_words](cmdline_afp.c.md#free_command_words), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [metadata_command_error](cmdline_afp.c.md#metadata_command_error), [metadata_list_next](cmdline_afp.c.md#metadata_list_next), [parse_command_words_alloc](cmdline_afp.c.md#parse_command_words_alloc), [print_bounded_hex](cmdline_afp.c.md#print_bounded_hex), [read_binary_file](cmdline_afp.c.md#read_binary_file), [remote_xattr_get](cmdline_afp.c.md#remote_xattr_get), [remote_xattr_list](cmdline_afp.c.md#remote_xattr_list), [write_binary_file](cmdline_afp.c.md#write_binary_file)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_finderinfo

```c
int com_finderinfo(char *arg)
```

Defined at lines 3413 to 3479.

Calls: [afp_sl_getfinderinfo](../daemon/stateless.c.md#afp_sl_getfinderinfo), [afp_sl_removefinderinfo](../daemon/stateless.c.md#afp_sl_removefinderinfo), [afp_sl_setfinderinfo](../daemon/stateless.c.md#afp_sl_setfinderinfo), [free_command_words](cmdline_afp.c.md#free_command_words), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [metadata_command_error](cmdline_afp.c.md#metadata_command_error), [parse_command_words_alloc](cmdline_afp.c.md#parse_command_words_alloc), [print_bounded_hex](cmdline_afp.c.md#print_bounded_hex), [read_binary_file](cmdline_afp.c.md#read_binary_file), [write_binary_file](cmdline_afp.c.md#write_binary_file)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_resourcefork

```c
int com_resourcefork(char *arg)
```

Defined at lines 3481 to 3634.

Calls: [afp_sl_getresourcefork](../daemon/stateless.c.md#afp_sl_getresourcefork), [afp_sl_removeresourcefork](../daemon/stateless.c.md#afp_sl_removeresourcefork), [afp_sl_setresourcefork](../daemon/stateless.c.md#afp_sl_setresourcefork), [afp_sl_truncateresourcefork](../daemon/stateless.c.md#afp_sl_truncateresourcefork), [free_command_words](cmdline_afp.c.md#free_command_words), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [metadata_command_error](cmdline_afp.c.md#metadata_command_error), [parse_command_words_alloc](cmdline_afp.c.md#parse_command_words_alloc), [print_bounded_hex](cmdline_afp.c.md#print_bounded_hex), [write_all_fd](cmdline_afp.c.md#write_all_fd)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### copy_remote_file

```c
static int copy_remote_file(const char *source, const char *target, const struct stat *source_stat)
```

Defined at lines 3647 to 3761.

Copy a file within the volume to a path.

The open empties a target file that exists, and a target that is the source is refused.

Parameters:
* `source`: path of the source file
* `target`: path of the copy
* `source_stat`: the source's attributes

Returns: 0, or -1 after printing why

Calls: [afp_sl_close](../daemon/stateless.c.md#afp_sl_close), [afp_sl_copy](../daemon/stateless.c.md#afp_sl_copy), [afp_sl_creat](../daemon/stateless.c.md#afp_sl_creat), [afp_sl_open](../daemon/stateless.c.md#afp_sl_open), [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [copy_remote_metadata](cmdline_afp.c.md#copy_remote_metadata), [open_created_file](cmdline_afp.c.md#open_created_file), [remote_display](cmdline_afp.c.md#remote_display)

Called by: [com_copy](cmdline_afp.c.md#com_copy), [copy_remote_tree](cmdline_afp.c.md#copy_remote_tree)

Uses file-scope variables: `transfer_metadata_mode`, `vol_id`

### copy_remote_tree

```c
static int copy_remote_tree(const char *source, const char *target, const struct stat *source_stat)
```

Defined at lines 3774 to 3840.

Copy a directory tree within the volume.

A copy the call creates gives its owner full access while its entries go in; the metadata copy, unless -M none, then gives it the source's mode.

Parameters:
* `source`: path of the source directory
* `target`: path of the copy
* `source_stat`: the source's attributes

Returns: 0, or -1

Calls: [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [copy_remote_file](cmdline_afp.c.md#copy_remote_file), [copy_remote_metadata](cmdline_afp.c.md#copy_remote_metadata), [join_remote_path](cmdline_afp.c.md#join_remote_path), [make_remote_directory](cmdline_afp.c.md#make_remote_directory), [remote_display](cmdline_afp.c.md#remote_display), [remote_readdir_all](cmdline_afp.c.md#remote_readdir_all)

Called by: [com_copy](cmdline_afp.c.md#com_copy)

Uses file-scope variables: `vol_id`

### remote_path_within

```c
static int remote_path_within(const char *path, const struct stat *dir)
```

Defined at lines 3853 to 3883.

Whether a remote path is a directory or lies in it, by its node.

The path's bytes can name the directory another way: another Unicode normalization or case, or an empty component.

Parameters:
* `path`: the path, which need not exist
* `dir`: the directory's attributes

Returns: 1 when path or a directory above it is dir, 0 when none is, or -1 without memory

Calls: [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat)

Called by: [com_copy](cmdline_afp.c.md#com_copy)

Uses file-scope variables: `vol_id`

### join_source_name

```c
static char * join_source_name(const char *target, const char *source)
```

Defined at lines 3892 to 3910.

The path of a source's name in a target directory.

Parameters:
* `target`: path of the target directory
* `source`: the source's path as the command gave it

Returns: the path, which the caller frees, or NULL after printing why

Calls: [join_remote_path](cmdline_afp.c.md#join_remote_path)

Called by: [com_copy](cmdline_afp.c.md#com_copy)

### com_copy

```c
int com_copy(char *arg)
```

Defined at lines 3921 to 4038.

Copy a file or, with -r, a directory tree within the volume.

A target that names a directory receives the source under its own name, and the open empties a target file that exists.

Parameters:
* `arg`: the command's arguments: [-r] source and target

Returns: 0, or a negative value

Calls: [afp_sl_copy](../daemon/stateless.c.md#afp_sl_copy), [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [command_recursive_option](cmdline_afp.c.md#command_recursive_option), [copy_remote_file](cmdline_afp.c.md#copy_remote_file), [copy_remote_tree](cmdline_afp.c.md#copy_remote_tree), [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [join_source_name](cmdline_afp.c.md#join_source_name), [remote_display](cmdline_afp.c.md#remote_display), [remote_path_within](cmdline_afp.c.md#remote_path_within)

Uses file-scope variables: `metadata_warning_emitted`, `stale_daemon_hint`, `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### delete_directory

```c
static int delete_directory(const char *server_path)
```

Defined at lines 4046 to 4102.

Remove a directory and what it holds.

Parameters:
* `server_path`: path of the directory on the volume

Returns: 0, or -1 after printing why

Calls: [afp_sl_rmdir](../daemon/stateless.c.md#afp_sl_rmdir), [afp_sl_unlink](../daemon/stateless.c.md#afp_sl_unlink), [join_remote_path](cmdline_afp.c.md#join_remote_path), [remote_readdir_all](cmdline_afp.c.md#remote_readdir_all)

Called by: [com_delete](cmdline_afp.c.md#com_delete)

Uses file-scope variables: `vol_id`

### com_delete

```c
int com_delete(char *arg)
```

Defined at lines 4104 to 4168.

Calls: [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [afp_sl_unlink](../daemon/stateless.c.md#afp_sl_unlink), [command_recursive_option](cmdline_afp.c.md#command_recursive_option), [delete_directory](cmdline_afp.c.md#delete_directory), [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_mkdir

```c
int com_mkdir(char *arg)
```

Defined at lines 4170 to 4214.

Calls: [afp_sl_mkdir](../daemon/stateless.c.md#afp_sl_mkdir), [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_rmdir

```c
int com_rmdir(char *arg)
```

Defined at lines 4216 to 4279.

Calls: [afp_sl_rmdir](../daemon/stateless.c.md#afp_sl_rmdir), [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_status

```c
int com_status(char *unused)
```

Defined at lines 4281 to 4296.

Calls: [afp_sl_status](../daemon/stateless.c.md#afp_sl_status)

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_statvfs

```c
int com_statvfs(char *unused)
```

Defined at lines 4298 to 4352.

Calls: [afp_sl_statfs](../daemon/stateless.c.md#afp_sl_statfs), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_lcd

```c
int com_lcd(char *path)
```

Defined at lines 4355 to 4375.

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_cd

```c
int com_cd(char *arg)
```

Defined at lines 4378 to 4517.

Calls: [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [attach_named_volume](cmdline_afp.c.md#attach_named_volume), [current_directory](cmdline_afp.c.md#current_directory), [duplicate_remote_path](cmdline_afp.c.md#duplicate_remote_path), [escape_paths_alloc](cmdline_afp.c.md#escape_paths_alloc), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [is_recoverable_session_error](cmdline_afp.c.md#is_recoverable_session_error), [pick_volume](cmdline_afp.c.md#pick_volume), [recover_session](cmdline_afp.c.md#recover_session), [set_current_directory](cmdline_afp.c.md#set_current_directory)

Uses file-scope variables: `connected`, `curdir`, `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_disconnect

```c
int com_disconnect(char *unused)
```

Defined at lines 4520 to 4544.

Calls: [afp_sl_detach](../daemon/stateless.c.md#afp_sl_detach), [afp_sl_disconnect](../daemon/stateless.c.md#afp_sl_disconnect), [afp_sl_exit](../daemon/stateless.c.md#afp_sl_exit), [cmdline_secure_clear](cmdline_afp.c.md#cmdline_secure_clear)

Called by: [com_close](cmdline_main.c.md#com_close)

Uses file-scope variables: `connected`, `server_id`, `url`, `vol_id`

### com_exit

```c
int com_exit(char *unused)
```

Defined at lines 4547 to 4568.

Calls: [afp_sl_detach](../daemon/stateless.c.md#afp_sl_detach), [cmdline_secure_clear](cmdline_afp.c.md#cmdline_secure_clear), [pick_volume](cmdline_afp.c.md#pick_volume), [set_current_directory](cmdline_afp.c.md#set_current_directory)

Uses file-scope variables: `connected`, `url`, `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_lpwd

```c
int com_lpwd(char *unused)
```

Defined at lines 4571 to 4585.

Dispatched via: [commands](cmdline_main.c.md#commands)

### com_pwd

```c
int com_pwd(char *unused)
```

Defined at lines 4588 to 4599.

Calls: [current_directory](cmdline_afp.c.md#current_directory)

Uses file-scope variables: `vol_id`

Dispatched via: [commands](cmdline_main.c.md#commands)

### cmdline_set_log_level

```c
void cmdline_set_log_level(int loglevel)
```

Defined at lines 4601 to 4604.

Calls: [cmdline_log_rank](cmdline_afp.c.md#cmdline_log_rank)

Called by: [main](cmdline_main.c.md#main)

Uses file-scope variables: `cmdline_log_min_rank`

### cmdline_set_verbose

```c
void cmdline_set_verbose(int verbose)
```

Defined at lines 4606 to 4609.

Called by: [main](cmdline_main.c.md#main)

Uses file-scope variables: `verbose_mode`

### cmdline_set_metadata_mode

```c
int cmdline_set_metadata_mode(const char *mode)
```

Defined at lines 4611 to 4614.

Calls: [afp_metadata_mode_parse](../daemon/metadata.c.md#afp_metadata_mode_parse)

Called by: [main](cmdline_main.c.md#main)

Uses file-scope variables: `transfer_metadata_mode`

### cmdline_set_locking

```c
int cmdline_set_locking(const char *mode)
```

Defined at lines 4622 to 4633.

Choose whether a file open for writing refuses a second open.

Parameters:
* `mode`: yes or no

Returns: 0, or -1 for any other mode

Called by: [main](cmdline_main.c.md#main)

Uses file-scope variables: `attach_options`

### cmdline_log_metadata_mode

```c
void cmdline_log_metadata_mode(void)
```

Defined at lines 4635 to 4654.

Calls: [afp_metadata_mode_name](../daemon/metadata.c.md#afp_metadata_mode_name), [cmdline_stateless_log](cmdline_afp.c.md#cmdline_stateless_log)

Called by: [main](cmdline_main.c.md#main)

Uses file-scope variables: `transfer_metadata_mode`

### cmdline_stateless_log

```c
static void cmdline_stateless_log(void *user_data, int loglevel, const char *message)
```

Defined at lines 4656 to 4673.

Calls: [cmdline_log_rank](cmdline_afp.c.md#cmdline_log_rank)

Called by: [cmdline_afp_setup_logging](cmdline_afp.c.md#cmdline_afp_setup_logging), [cmdline_log_metadata_mode](cmdline_afp.c.md#cmdline_log_metadata_mode)

Uses file-scope variables: `cmdline_log_min_rank`, `last_log_message`, `verbose_mode`

### cmdline_server_startup

```c
static int cmdline_server_startup(int batch_mode)
```

Defined at lines 4682 to 4763.

Connect to the URL's server, and attach its volume when it names one.

Parameters:
* `batch_mode`: 1 for a transfer, whose path may be a file and which asks for no volume

Returns: 0, or -1 after printing why

Calls: [afp_sl_connect](../daemon/stateless.c.md#afp_sl_connect), [afp_sl_serverinfo](../daemon/stateless.c.md#afp_sl_serverinfo), [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [attach_volume_with_password_prompt](cmdline_afp.c.md#attach_volume_with_password_prompt), [get_uam_mask_for_url](cmdline_afp.c.md#get_uam_mask_for_url), [pick_volume](cmdline_afp.c.md#pick_volume), [set_current_directory](cmdline_afp.c.md#set_current_directory)

Called by: [cmdline_afp_setup](cmdline_afp.c.md#cmdline_afp_setup)

Uses file-scope variables: `attach_options`, `connect_servername`, `connected`, `server_id`, `stale_daemon_hint`, `url`, `vol_id`

### cmdline_batch_transfer

```c
int cmdline_batch_transfer(char *local_path, int direction, int recursive)
```

Defined at lines 4765 to 4947.

Calls: [afp_sl_stat](../daemon/stateless.c.md#afp_sl_stat), [copy_remote_metadata_to_local](cmdline_afp.c.md#copy_remote_metadata_to_local), [download_directory](cmdline_afp.c.md#download_directory), [duplicate_remote_path](cmdline_afp.c.md#duplicate_remote_path), [join_local_path](cmdline_afp.c.md#join_local_path), [join_remote_path](cmdline_afp.c.md#join_remote_path), [retrieve_file](cmdline_afp.c.md#retrieve_file), [upload_directory](cmdline_afp.c.md#upload_directory), [upload_file](cmdline_afp.c.md#upload_file)

Called by: [main](cmdline_main.c.md#main)

Uses file-scope variables: `connected`, `metadata_warning_emitted`, `url`, `vol_id`

### cmdline_afp_exit

```c
void cmdline_afp_exit(void)
```

Defined at lines 4949 to 4959.

Calls: [afp_sl_url_clear](../daemon/stateless.c.md#afp_sl_url_clear), [afpc_path_clear](../lib/path.c.md#afpc_path_clear)

Called by: [com_quit](cmdline_main.c.md#com_quit), [ending](cmdline_main.c.md#ending), [main](cmdline_main.c.md#main), [pick_volume](cmdline_afp.c.md#pick_volume)

Uses file-scope variables: `connected`, `curdir`, `server_id`, `url`, `vol_id`

### cmdline_afp_quit_requested

```c
int cmdline_afp_quit_requested(void)
```

Defined at lines 4961 to 4964.

Called by: [cmdline_ui](cmdline_main.c.md#cmdline_ui)

Uses file-scope variables: `quit_requested`

### cmdline_afp_setup_logging

```c
void cmdline_afp_setup_logging(void)
```

Defined at lines 4966 to 4971.

Calls: [afp_sl_set_log_callback](../daemon/stateless.c.md#afp_sl_set_log_callback), [cmdline_stateless_log](cmdline_afp.c.md#cmdline_stateless_log)

Called by: [main](cmdline_main.c.md#main)

Uses file-scope variables: `last_log_message`

### cmdline_afp_setup

```c
int cmdline_afp_setup(int batch_mode, char *url_string, const char *username_override, int requested_version)
```

Defined at lines 4974 to 5030.

Calls: [afp_sl_url_clear](../daemon/stateless.c.md#afp_sl_url_clear), [afp_sl_url_init](../daemon/stateless.c.md#afp_sl_url_init), [afp_sl_url_parse](../daemon/stateless.c.md#afp_sl_url_parse), [afp_validate_username](../lib/utils.c.md#afp_validate_username), [cmdline_getpass](cmdline_afp.c.md#cmdline_getpass), [cmdline_server_startup](cmdline_afp.c.md#cmdline_server_startup), [set_current_directory](cmdline_afp.c.md#set_current_directory)

Called by: [main](cmdline_main.c.md#main)

Uses file-scope variables: `connect_servername`, `url`

### escape_spaces

```c
static char * escape_spaces(const char *str)
```

Defined at lines 5032 to 5088.

Called by: [afp_remote_file_generator](cmdline_afp.c.md#afp_remote_file_generator)

### unescape_spaces

```c
static char * unescape_spaces(const char *str)
```

Defined at lines 5091 to 5137.

Called by: [afp_remote_file_generator](cmdline_afp.c.md#afp_remote_file_generator)

### afp_remote_file_generator

```c
char * afp_remote_file_generator(const char *text, int state)
```

Defined at lines 5139 to 5442.

Calls: [afp_sl_getvols](../daemon/stateless.c.md#afp_sl_getvols), [afp_sl_readdir](../daemon/stateless.c.md#afp_sl_readdir), [current_directory](cmdline_afp.c.md#current_directory), [duplicate_remote_path](cmdline_afp.c.md#duplicate_remote_path), [escape_spaces](cmdline_afp.c.md#escape_spaces), [get_server_path_alloc](cmdline_afp.c.md#get_server_path_alloc), [unescape_spaces](cmdline_afp.c.md#unescape_spaces)

Called by: [filename_completion](cmdline_main.c.md#filename_completion)

Uses file-scope variables: `connected`, `server_id`, `url`, `vol_id`

# Typedefs and enums

* `enum directory_prompt_result`: `DIRECTORY_PROMPT_CONTINUE`, `DIRECTORY_PROMPT_QUIT`, `DIRECTORY_PROMPT_ERROR`

# Macros

* Undocumented: `BUF_SIZE`, `CMDLINE_ERROR_LEN`, `DATE_LEN`, `DEFAULT_DIRECTORY`, `DIRECTORY_PAGE_SIZE`, `METADATA_OUTPUT_MODE`, `PUT_BUFSIZE`

# File-scope variables

`attach_options`, `cmdline_log_min_rank`, `connect_servername`, `connected`, `curdir`, `full_url`, `last_log_message`, `metadata_warning_emitted`, `quit_requested`, `server_id`, `stale_daemon_hint`, `transfer_metadata_mode`, `url`, `verbose_mode`, `vol_id`
