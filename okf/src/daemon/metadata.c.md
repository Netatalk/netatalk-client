---
type: C Source File
title: "daemon/metadata.c"
description: "libafpsl's metadata transfers and the local metadata stores"
resource: "https://github.com/Netatalk/netatalk-client/blob/main/daemon/metadata.c"
tags: ["daemon"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [daemon](../daemon.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [lib/xattr.h](../lib/xattr.h.md)
* [metadata.h](metadata.h.md)
* [netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md)
* System headers: `arpa/inet.h`, `bsd/string.h`, `errno.h`, `fcntl.h`, `limits.h`, `stdint.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/stat.h`, `sys/xattr.h`, `unistd.h`

# Functions

### metadata_absent

```c
static int metadata_absent(int error)
```

Defined at lines 95 to 98.

Called by: [local_finderinfo_remove](metadata.c.md#local_finderinfo_remove), [local_metadata_remove](metadata.c.md#local_metadata_remove), [local_resourcefork_remove](metadata.c.md#local_resourcefork_remove), [netatalk_list](metadata.c.md#netatalk_list), [netatalk_set](metadata.c.md#netatalk_set)

### metadata_unsupported

```c
static int metadata_unsupported(int error)
```

Defined at lines 100 to 103.

Called by: [sys_xattrs_supported](metadata.c.md#sys_xattrs_supported)

### local_path_check

```c
static int local_path_check(const char *path)
```

Defined at lines 105 to 114.

Called by: [local_finderinfo_get](metadata.c.md#local_finderinfo_get), [local_finderinfo_remove](metadata.c.md#local_finderinfo_remove), [local_finderinfo_set](metadata.c.md#local_finderinfo_set), [local_metadata_get](metadata.c.md#local_metadata_get), [local_metadata_list](metadata.c.md#local_metadata_list), [local_metadata_remove](metadata.c.md#local_metadata_remove), [local_metadata_set](metadata.c.md#local_metadata_set), [local_resourcefork_read](metadata.c.md#local_resourcefork_read), [local_resourcefork_remove](metadata.c.md#local_resourcefork_remove), [local_resourcefork_size](metadata.c.md#local_resourcefork_size), [local_resourcefork_write](metadata.c.md#local_resourcefork_write)

### afp_metadata_mode_parse

```c
int afp_metadata_mode_parse(const char *name, enum afp_metadata_mode *mode)
```

Defined at lines 116 to 137. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Called by: [cmdline_set_metadata_mode](../cmdline/cmdline_afp.c.md#cmdline_set_metadata_mode)

### metadata_mode_valid

```c
static int metadata_mode_valid(enum afp_metadata_mode mode)
```

Defined at lines 139 to 142.

Called by: [afp_metadata_clear_local](metadata.c.md#afp_metadata_clear_local), [afp_sl_metadata_copy_local_to_remote](metadata.c.md#afp_sl_metadata_copy_local_to_remote), [afp_sl_metadata_copy_remote_to_local](metadata.c.md#afp_sl_metadata_copy_remote_to_local)

### afp_metadata_mode_name

```c
const char * afp_metadata_mode_name(enum afp_metadata_mode mode)
```

Defined at lines 144 to 164. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Called by: [cmdline_log_metadata_mode](../cmdline/cmdline_afp.c.md#cmdline_log_metadata_mode)

### metadata_name_filtered

```c
int metadata_name_filtered(const char *name)
```

Defined at lines 166 to 179.

Calls: [afp_xattr_strip_user_prefix](../lib/xattr.h.md#afp_xattr_strip_user_prefix)

Called by: [afp_metadata_clear_local](metadata.c.md#afp_metadata_clear_local), [afp_sl_metadata_clear](metadata.c.md#afp_sl_metadata_clear), [local_metadata_get](metadata.c.md#local_metadata_get), [local_metadata_set](metadata.c.md#local_metadata_set), [netatalk_list](metadata.c.md#netatalk_list), [sys_list](metadata.c.md#sys_list), [transfer_local_xattrs_to_remote](metadata.c.md#transfer_local_xattrs_to_remote), [transfer_remote_xattrs_to_local](metadata.c.md#transfer_remote_xattrs_to_local), [transfer_remote_xattrs_to_remote](metadata.c.md#transfer_remote_xattrs_to_remote)

### metadata_name_valid

```c
static int metadata_name_valid(const char *name)
```

Defined at lines 181 to 192.

Called by: [local_metadata_get](metadata.c.md#local_metadata_get), [local_metadata_remove](metadata.c.md#local_metadata_remove), [local_metadata_set](metadata.c.md#local_metadata_set)

### sys_name

```c
static const char * sys_name(const char *name, char mapped[SYS_NAME_SIZE])
```

Defined at lines 194 to 209.

Called by: [sys_get](metadata.c.md#sys_get), [sys_remove](metadata.c.md#sys_remove), [sys_set](metadata.c.md#sys_set)

### sys_get

```c
static ssize_t sys_get(const char *path, const char *name, void *value, size_t size)
```

Defined at lines 211 to 231.

Calls: [afp_xattr_strip_user_prefix](../lib/xattr.h.md#afp_xattr_strip_user_prefix), [sys_name](metadata.c.md#sys_name)

Called by: [local_finderinfo_get](metadata.c.md#local_finderinfo_get), [local_metadata_get](metadata.c.md#local_metadata_get), [local_resourcefork_read](metadata.c.md#local_resourcefork_read), [local_resourcefork_size](metadata.c.md#local_resourcefork_size), [local_resourcefork_write](metadata.c.md#local_resourcefork_write)

### sys_set

```c
static int sys_set(const char *path, const char *name, const void *value, size_t size)
```

Defined at lines 233 to 254.

Calls: [afp_xattr_strip_user_prefix](../lib/xattr.h.md#afp_xattr_strip_user_prefix), [sys_name](metadata.c.md#sys_name)

Called by: [local_finderinfo_set](metadata.c.md#local_finderinfo_set), [local_metadata_set](metadata.c.md#local_metadata_set), [local_resourcefork_write](metadata.c.md#local_resourcefork_write)

### sys_remove

```c
static int sys_remove(const char *path, const char *name)
```

Defined at lines 256 to 273.

Calls: [afp_xattr_strip_user_prefix](../lib/xattr.h.md#afp_xattr_strip_user_prefix), [sys_name](metadata.c.md#sys_name)

Called by: [local_finderinfo_remove](metadata.c.md#local_finderinfo_remove), [local_metadata_remove](metadata.c.md#local_metadata_remove), [local_resourcefork_remove](metadata.c.md#local_resourcefork_remove)

### sys_xattrs_supported

```c
static int sys_xattrs_supported(const char *path)
```

Defined at lines 275 to 294.

Calls: [metadata_unsupported](metadata.c.md#metadata_unsupported)

Called by: [resolve_generic_mode](metadata.c.md#resolve_generic_mode)

### resolve_generic_mode

```c
static int resolve_generic_mode(const char *path, enum afp_metadata_mode mode, enum afp_metadata_mode *resolved)
```

Defined at lines 296 to 314.

Calls: [sys_xattrs_supported](metadata.c.md#sys_xattrs_supported)

Called by: [local_metadata_get](metadata.c.md#local_metadata_get), [local_metadata_list](metadata.c.md#local_metadata_list), [local_metadata_remove](metadata.c.md#local_metadata_remove), [local_metadata_set](metadata.c.md#local_metadata_set)

### apple_metadata_uses_sys

```c
static int apple_metadata_uses_sys(enum afp_metadata_mode mode)
```

Defined at lines 316 to 324.

Called by: [local_finderinfo_get](metadata.c.md#local_finderinfo_get), [local_finderinfo_remove](metadata.c.md#local_finderinfo_remove), [local_finderinfo_set](metadata.c.md#local_finderinfo_set), [local_resourcefork_read](metadata.c.md#local_resourcefork_read), [local_resourcefork_remove](metadata.c.md#local_resourcefork_remove), [local_resourcefork_size](metadata.c.md#local_resourcefork_size), [local_resourcefork_write](metadata.c.md#local_resourcefork_write)

### append_name

```c
static int append_name(char **list, size_t *used, const char *name)
```

Defined at lines 326 to 363.

Called by: [netatalk_list](metadata.c.md#netatalk_list), [sys_list](metadata.c.md#sys_list)

### sys_list

```c
static int sys_list(const char *path, char **list, size_t *size)
```

Defined at lines 365 to 470.

Calls: [append_name](metadata.c.md#append_name), [metadata_name_filtered](metadata.c.md#metadata_name_filtered)

Called by: [local_metadata_list](metadata.c.md#local_metadata_list)

### sidecar_path

```c
static int sidecar_path(const char *path, int netatalk, char *out, size_t size)
```

Defined at lines 472 to 490.

Called by: [ea_paths](metadata.c.md#ea_paths), [open_ad](metadata.c.md#open_ad), [save_ea_items](metadata.c.md#save_ea_items)

### ensure_sidecar_dir

```c
static int ensure_sidecar_dir(const char *sidecar)
```

Defined at lines 492 to 535.

Called by: [netatalk_set](metadata.c.md#netatalk_set), [open_ad](metadata.c.md#open_ad), [save_ea_items](metadata.c.md#save_ea_items)

### sidecar_file_mode

```c
static int sidecar_file_mode(const char *path, mode_t *mode)
```

Defined at lines 537 to 547.

Called by: [netatalk_set](metadata.c.md#netatalk_set), [open_ad](metadata.c.md#open_ad), [save_ea_items](metadata.c.md#save_ea_items)

### read_ad_info

```c
static int read_ad_info(int fd, struct ad_info *info)
```

Defined at lines 549 to 619.

Called by: [open_ad](metadata.c.md#open_ad)

### put_u32

```c
static void put_u32(unsigned char *p, uint32_t value)
```

Defined at lines 621 to 625.

Called by: [ad_resource_write](metadata.c.md#ad_resource_write), [initialize_ad](metadata.c.md#initialize_ad), [save_ea_items](metadata.c.md#save_ea_items)

### put_u16

```c
static void put_u16(unsigned char *p, uint16_t value)
```

Defined at lines 627 to 631.

Called by: [initialize_ad](metadata.c.md#initialize_ad), [save_ea_items](metadata.c.md#save_ea_items)

### initialize_ad

```c
static int initialize_ad(int fd, int netatalk)
```

Defined at lines 633 to 689.

Calls: [put_u16](metadata.c.md#put_u16), [put_u32](metadata.c.md#put_u32)

Called by: [open_ad](metadata.c.md#open_ad)

### sidecar_open_error

```c
static int sidecar_open_error(const char *path, int error)
```

Defined at lines 691 to 704.

Called by: [load_ea_items](metadata.c.md#load_ea_items), [open_ad](metadata.c.md#open_ad)

### open_ad

```c
static int open_ad(const char *path, int netatalk, int write, int *fd, struct ad_info *info)
```

Defined at lines 706 to 745.

Calls: [ensure_sidecar_dir](metadata.c.md#ensure_sidecar_dir), [initialize_ad](metadata.c.md#initialize_ad), [read_ad_info](metadata.c.md#read_ad_info), [sidecar_file_mode](metadata.c.md#sidecar_file_mode), [sidecar_open_error](metadata.c.md#sidecar_open_error), [sidecar_path](metadata.c.md#sidecar_path)

Called by: [ad_finder_get](metadata.c.md#ad_finder_get), [ad_finder_set](metadata.c.md#ad_finder_set), [ad_resource_read](metadata.c.md#ad_resource_read), [ad_resource_size](metadata.c.md#ad_resource_size), [ad_resource_write](metadata.c.md#ad_resource_write)

### ad_finder_get

```c
static int ad_finder_get(const char *path, int netatalk, unsigned char value[32])
```

Defined at lines 747 to 768.

Calls: [open_ad](metadata.c.md#open_ad)

Called by: [local_finderinfo_get](metadata.c.md#local_finderinfo_get)

### ad_finder_set

```c
static int ad_finder_set(const char *path, int netatalk, const unsigned char value[32])
```

Defined at lines 770 to 787.

Calls: [open_ad](metadata.c.md#open_ad)

Called by: [local_finderinfo_remove](metadata.c.md#local_finderinfo_remove), [local_finderinfo_set](metadata.c.md#local_finderinfo_set)

### ad_resource_size

```c
static off_t ad_resource_size(const char *path, int netatalk)
```

Defined at lines 789 to 800.

Calls: [open_ad](metadata.c.md#open_ad)

Called by: [local_resourcefork_size](metadata.c.md#local_resourcefork_size)

### ad_resource_read

```c
static ssize_t ad_resource_read(const char *path, int netatalk, void *buf, size_t size, off_t offset)
```

Defined at lines 802 to 831.

Calls: [open_ad](metadata.c.md#open_ad)

Called by: [local_resourcefork_read](metadata.c.md#local_resourcefork_read)

### ad_resource_write

```c
static int ad_resource_write(const char *path, int netatalk, const void *buf, size_t size, off_t offset)
```

Defined at lines 833 to 877.

Calls: [open_ad](metadata.c.md#open_ad), [put_u32](metadata.c.md#put_u32)

Called by: [local_resourcefork_remove](metadata.c.md#local_resourcefork_remove), [local_resourcefork_write](metadata.c.md#local_resourcefork_write)

### ea_paths

```c
static int ea_paths(const char *path, char *header, size_t header_size, const char *name, char *value, size_t value_size)
```

Defined at lines 879 to 899.

Calls: [sidecar_path](metadata.c.md#sidecar_path)

Called by: [load_ea_items](metadata.c.md#load_ea_items), [netatalk_get](metadata.c.md#netatalk_get), [netatalk_remove](metadata.c.md#netatalk_remove), [netatalk_set](metadata.c.md#netatalk_set), [save_ea_items](metadata.c.md#save_ea_items)

### free_ea_items

```c
static void free_ea_items(struct ea_item *items, size_t count)
```

Defined at lines 901 to 908.

Called by: [load_ea_items](metadata.c.md#load_ea_items), [netatalk_get](metadata.c.md#netatalk_get), [netatalk_list](metadata.c.md#netatalk_list), [netatalk_remove](metadata.c.md#netatalk_remove), [netatalk_set](metadata.c.md#netatalk_set)

### load_ea_items

```c
static int load_ea_items(const char *path, struct ea_item **items, size_t *count)
```

Defined at lines 910 to 1019.

Calls: [ea_paths](metadata.c.md#ea_paths), [free_ea_items](metadata.c.md#free_ea_items), [sidecar_open_error](metadata.c.md#sidecar_open_error)

Called by: [netatalk_get](metadata.c.md#netatalk_get), [netatalk_list](metadata.c.md#netatalk_list), [netatalk_remove](metadata.c.md#netatalk_remove), [netatalk_set](metadata.c.md#netatalk_set)

### save_ea_items

```c
static int save_ea_items(const char *path, struct ea_item *items, size_t count)
```

Defined at lines 1021 to 1092.

Calls: [ea_paths](metadata.c.md#ea_paths), [ensure_sidecar_dir](metadata.c.md#ensure_sidecar_dir), [put_u16](metadata.c.md#put_u16), [put_u32](metadata.c.md#put_u32), [sidecar_file_mode](metadata.c.md#sidecar_file_mode), [sidecar_path](metadata.c.md#sidecar_path)

Called by: [netatalk_remove](metadata.c.md#netatalk_remove), [netatalk_set](metadata.c.md#netatalk_set)

### netatalk_list

```c
static int netatalk_list(const char *path, char **list, size_t *size)
```

Defined at lines 1094 to 1126.

Calls: [append_name](metadata.c.md#append_name), [free_ea_items](metadata.c.md#free_ea_items), [load_ea_items](metadata.c.md#load_ea_items), [metadata_absent](metadata.c.md#metadata_absent), [metadata_name_filtered](metadata.c.md#metadata_name_filtered)

Called by: [local_metadata_list](metadata.c.md#local_metadata_list)

### netatalk_get

```c
static int netatalk_get(const char *path, const char *name, void **value, size_t *size)
```

Defined at lines 1128 to 1176.

Calls: [ea_paths](metadata.c.md#ea_paths), [free_ea_items](metadata.c.md#free_ea_items), [load_ea_items](metadata.c.md#load_ea_items)

Called by: [local_metadata_get](metadata.c.md#local_metadata_get)

### netatalk_set

```c
static int netatalk_set(const char *path, const char *name, const void *value, size_t size)
```

Defined at lines 1178 to 1260.

Calls: [ea_paths](metadata.c.md#ea_paths), [ensure_sidecar_dir](metadata.c.md#ensure_sidecar_dir), [free_ea_items](metadata.c.md#free_ea_items), [load_ea_items](metadata.c.md#load_ea_items), [metadata_absent](metadata.c.md#metadata_absent), [save_ea_items](metadata.c.md#save_ea_items), [sidecar_file_mode](metadata.c.md#sidecar_file_mode)

Called by: [local_metadata_set](metadata.c.md#local_metadata_set)

### netatalk_remove

```c
static int netatalk_remove(const char *path, const char *name)
```

Defined at lines 1262 to 1301.

Calls: [ea_paths](metadata.c.md#ea_paths), [free_ea_items](metadata.c.md#free_ea_items), [load_ea_items](metadata.c.md#load_ea_items), [save_ea_items](metadata.c.md#save_ea_items)

Called by: [local_metadata_remove](metadata.c.md#local_metadata_remove)

### local_metadata_list

```c
int local_metadata_list(const char *path, enum afp_metadata_mode mode, char **list, size_t *size)
```

Defined at lines 1303 to 1336.

Calls: [local_path_check](metadata.c.md#local_path_check), [netatalk_list](metadata.c.md#netatalk_list), [resolve_generic_mode](metadata.c.md#resolve_generic_mode), [sys_list](metadata.c.md#sys_list)

Called by: [afp_metadata_clear_local](metadata.c.md#afp_metadata_clear_local), [transfer_local_xattrs_to_remote](metadata.c.md#transfer_local_xattrs_to_remote)

### local_metadata_get

```c
int local_metadata_get(const char *path, enum afp_metadata_mode mode, const char *name, void **value, size_t *size)
```

Defined at lines 1338 to 1397.

Calls: [local_path_check](metadata.c.md#local_path_check), [metadata_name_filtered](metadata.c.md#metadata_name_filtered), [metadata_name_valid](metadata.c.md#metadata_name_valid), [netatalk_get](metadata.c.md#netatalk_get), [resolve_generic_mode](metadata.c.md#resolve_generic_mode), [sys_get](metadata.c.md#sys_get)

Called by: [transfer_local_xattrs_to_remote](metadata.c.md#transfer_local_xattrs_to_remote)

### local_metadata_set

```c
int local_metadata_set(const char *path, enum afp_metadata_mode mode, const char *name, const void *value, size_t size)
```

Defined at lines 1399 to 1433.

Calls: [local_path_check](metadata.c.md#local_path_check), [metadata_name_filtered](metadata.c.md#metadata_name_filtered), [metadata_name_valid](metadata.c.md#metadata_name_valid), [netatalk_set](metadata.c.md#netatalk_set), [resolve_generic_mode](metadata.c.md#resolve_generic_mode), [sys_set](metadata.c.md#sys_set)

Called by: [transfer_remote_xattrs_to_local](metadata.c.md#transfer_remote_xattrs_to_local)

### local_metadata_remove

```c
int local_metadata_remove(const char *path, enum afp_metadata_mode mode, const char *name)
```

Defined at lines 1435 to 1473.

Calls: [local_path_check](metadata.c.md#local_path_check), [metadata_absent](metadata.c.md#metadata_absent), [metadata_name_valid](metadata.c.md#metadata_name_valid), [netatalk_remove](metadata.c.md#netatalk_remove), [resolve_generic_mode](metadata.c.md#resolve_generic_mode), [sys_remove](metadata.c.md#sys_remove)

Called by: [afp_metadata_clear_local](metadata.c.md#afp_metadata_clear_local)

### local_finderinfo_get

```c
int local_finderinfo_get(const char *path, enum afp_metadata_mode mode, unsigned char value[32])
```

Defined at lines 1475 to 1505.

Calls: [ad_finder_get](metadata.c.md#ad_finder_get), [apple_metadata_uses_sys](metadata.c.md#apple_metadata_uses_sys), [local_path_check](metadata.c.md#local_path_check), [sys_get](metadata.c.md#sys_get)

Called by: [afp_sl_metadata_copy_local_to_remote](metadata.c.md#afp_sl_metadata_copy_local_to_remote)

### local_finderinfo_set

```c
int local_finderinfo_set(const char *path, enum afp_metadata_mode mode, const unsigned char value[32])
```

Defined at lines 1507 to 1531.

Calls: [ad_finder_set](metadata.c.md#ad_finder_set), [apple_metadata_uses_sys](metadata.c.md#apple_metadata_uses_sys), [local_path_check](metadata.c.md#local_path_check), [sys_set](metadata.c.md#sys_set)

Called by: [afp_sl_metadata_copy_remote_to_local](metadata.c.md#afp_sl_metadata_copy_remote_to_local)

### local_finderinfo_remove

```c
int local_finderinfo_remove(const char *path, enum afp_metadata_mode mode)
```

Defined at lines 1533 to 1564.

Calls: [ad_finder_set](metadata.c.md#ad_finder_set), [apple_metadata_uses_sys](metadata.c.md#apple_metadata_uses_sys), [local_path_check](metadata.c.md#local_path_check), [metadata_absent](metadata.c.md#metadata_absent), [sys_remove](metadata.c.md#sys_remove)

Called by: [afp_metadata_clear_local](metadata.c.md#afp_metadata_clear_local)

### local_resourcefork_size

```c
off_t local_resourcefork_size(const char *path, enum afp_metadata_mode mode)
```

Defined at lines 1566 to 1595.

Calls: [ad_resource_size](metadata.c.md#ad_resource_size), [apple_metadata_uses_sys](metadata.c.md#apple_metadata_uses_sys), [local_path_check](metadata.c.md#local_path_check), [sys_get](metadata.c.md#sys_get)

Called by: [afp_sl_metadata_copy_local_to_remote](metadata.c.md#afp_sl_metadata_copy_local_to_remote), [local_resourcefork_read](metadata.c.md#local_resourcefork_read), [local_resourcefork_write](metadata.c.md#local_resourcefork_write)

### local_resourcefork_read

```c
ssize_t local_resourcefork_read(const char *path, enum afp_metadata_mode mode, void *buf, size_t size, off_t offset)
```

Defined at lines 1597 to 1675.

Calls: [ad_resource_read](metadata.c.md#ad_resource_read), [apple_metadata_uses_sys](metadata.c.md#apple_metadata_uses_sys), [local_path_check](metadata.c.md#local_path_check), [local_resourcefork_size](metadata.c.md#local_resourcefork_size), [sys_get](metadata.c.md#sys_get)

Called by: [afp_sl_metadata_copy_local_to_remote](metadata.c.md#afp_sl_metadata_copy_local_to_remote)

### local_resourcefork_write

```c
int local_resourcefork_write(const char *path, enum afp_metadata_mode mode, const void *buf, size_t size, off_t offset)
```

Defined at lines 1677 to 1758.

Calls: [ad_resource_write](metadata.c.md#ad_resource_write), [apple_metadata_uses_sys](metadata.c.md#apple_metadata_uses_sys), [local_path_check](metadata.c.md#local_path_check), [local_resourcefork_size](metadata.c.md#local_resourcefork_size), [sys_get](metadata.c.md#sys_get), [sys_set](metadata.c.md#sys_set)

Called by: [afp_sl_metadata_copy_remote_to_local](metadata.c.md#afp_sl_metadata_copy_remote_to_local)

### local_resourcefork_remove

```c
int local_resourcefork_remove(const char *path, enum afp_metadata_mode mode)
```

Defined at lines 1760 to 1790.

Calls: [ad_resource_write](metadata.c.md#ad_resource_write), [apple_metadata_uses_sys](metadata.c.md#apple_metadata_uses_sys), [local_path_check](metadata.c.md#local_path_check), [metadata_absent](metadata.c.md#metadata_absent), [sys_remove](metadata.c.md#sys_remove)

Called by: [afp_metadata_clear_local](metadata.c.md#afp_metadata_clear_local)

### transfer_error_absent

```c
static int transfer_error_absent(int ret)
```

Defined at lines 1792 to 1795.

Called by: [afp_sl_metadata_copy_local_to_remote](metadata.c.md#afp_sl_metadata_copy_local_to_remote), [afp_sl_metadata_copy_remote_to_local](metadata.c.md#afp_sl_metadata_copy_remote_to_local), [afp_sl_metadata_copy_remote_to_remote](metadata.c.md#afp_sl_metadata_copy_remote_to_remote), [transfer_metadata_result](metadata.c.md#transfer_metadata_result)

### transfer_error_unsupported

```c
static int transfer_error_unsupported(int ret)
```

Defined at lines 1797 to 1800.

Called by: [afp_sl_metadata_copy_local_to_remote](metadata.c.md#afp_sl_metadata_copy_local_to_remote), [afp_sl_metadata_copy_remote_to_local](metadata.c.md#afp_sl_metadata_copy_remote_to_local), [afp_sl_metadata_copy_remote_to_remote](metadata.c.md#afp_sl_metadata_copy_remote_to_remote), [transfer_metadata_result](metadata.c.md#transfer_metadata_result)

### transfer_warning

```c
static void transfer_warning(unsigned int *warnings, unsigned int warning)
```

Defined at lines 1802 to 1807.

Called by: [afp_sl_metadata_clear](metadata.c.md#afp_sl_metadata_clear), [afp_sl_metadata_copy_local_to_remote](metadata.c.md#afp_sl_metadata_copy_local_to_remote), [afp_sl_metadata_copy_remote_to_local](metadata.c.md#afp_sl_metadata_copy_remote_to_local), [afp_sl_metadata_copy_remote_to_remote](metadata.c.md#afp_sl_metadata_copy_remote_to_remote), [transfer_local_xattrs_to_remote](metadata.c.md#transfer_local_xattrs_to_remote), [transfer_metadata_result](metadata.c.md#transfer_metadata_result), [transfer_remote_xattrs_to_local](metadata.c.md#transfer_remote_xattrs_to_local), [transfer_remote_xattrs_to_remote](metadata.c.md#transfer_remote_xattrs_to_remote)

### transfer_name_special

```c
static int transfer_name_special(const char *name)
```

Defined at lines 1809 to 1814.

Calls: [afp_xattr_strip_user_prefix](../lib/xattr.h.md#afp_xattr_strip_user_prefix)

Called by: [afp_metadata_clear_local](metadata.c.md#afp_metadata_clear_local), [afp_sl_metadata_clear](metadata.c.md#afp_sl_metadata_clear), [transfer_local_xattrs_to_remote](metadata.c.md#transfer_local_xattrs_to_remote), [transfer_remote_xattrs_to_local](metadata.c.md#transfer_remote_xattrs_to_local), [transfer_remote_xattrs_to_remote](metadata.c.md#transfer_remote_xattrs_to_remote)

### transfer_list_next

```c
static int transfer_list_next(const char *list, size_t size, size_t *position, const char **name)
```

Defined at lines 1816 to 1834.

Called by: [afp_metadata_clear_local](metadata.c.md#afp_metadata_clear_local), [afp_sl_metadata_clear](metadata.c.md#afp_sl_metadata_clear), [transfer_local_xattrs_to_remote](metadata.c.md#transfer_local_xattrs_to_remote), [transfer_remote_xattrs_to_local](metadata.c.md#transfer_remote_xattrs_to_local), [transfer_remote_xattrs_to_remote](metadata.c.md#transfer_remote_xattrs_to_remote)

### transfer_remote_list

```c
static int transfer_remote_list(afpc_volume_t *volume, const char *path, char **list, size_t *size)
```

Defined at lines 1836 to 1867.

Calls: [afp_sl_listxattr](stateless.c.md#afp_sl_listxattr)

Called by: [afp_sl_metadata_clear](metadata.c.md#afp_sl_metadata_clear), [transfer_remote_xattrs_to_local](metadata.c.md#transfer_remote_xattrs_to_local), [transfer_remote_xattrs_to_remote](metadata.c.md#transfer_remote_xattrs_to_remote)

### transfer_remote_get

```c
static int transfer_remote_get(afpc_volume_t *volume, const char *path, const char *name, void **value, size_t *size)
```

Defined at lines 1869 to 1904.

Calls: [afp_sl_getxattr](stateless.c.md#afp_sl_getxattr)

Called by: [transfer_remote_xattrs_to_local](metadata.c.md#transfer_remote_xattrs_to_local), [transfer_remote_xattrs_to_remote](metadata.c.md#transfer_remote_xattrs_to_remote)

### transfer_metadata_result

```c
static int transfer_metadata_result(int ret, unsigned int *warnings)
```

Defined at lines 1906 to 1918.

Calls: [transfer_error_absent](metadata.c.md#transfer_error_absent), [transfer_error_unsupported](metadata.c.md#transfer_error_unsupported), [transfer_warning](metadata.c.md#transfer_warning)

Called by: [afp_metadata_clear_local](metadata.c.md#afp_metadata_clear_local), [afp_sl_metadata_clear](metadata.c.md#afp_sl_metadata_clear), [afp_sl_metadata_copy_local_to_remote](metadata.c.md#afp_sl_metadata_copy_local_to_remote), [afp_sl_metadata_copy_remote_to_local](metadata.c.md#afp_sl_metadata_copy_remote_to_local), [afp_sl_metadata_copy_remote_to_remote](metadata.c.md#afp_sl_metadata_copy_remote_to_remote), [transfer_local_xattrs_to_remote](metadata.c.md#transfer_local_xattrs_to_remote), [transfer_remote_xattrs_to_local](metadata.c.md#transfer_remote_xattrs_to_local), [transfer_remote_xattrs_to_remote](metadata.c.md#transfer_remote_xattrs_to_remote)

### afp_metadata_clear_local

```c
int afp_metadata_clear_local(const char *path, enum afp_metadata_mode mode, unsigned int *warnings)
```

Defined at lines 1920 to 1976. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [local_finderinfo_remove](metadata.c.md#local_finderinfo_remove), [local_metadata_list](metadata.c.md#local_metadata_list), [local_metadata_remove](metadata.c.md#local_metadata_remove), [local_resourcefork_remove](metadata.c.md#local_resourcefork_remove), [metadata_mode_valid](metadata.c.md#metadata_mode_valid), [metadata_name_filtered](metadata.c.md#metadata_name_filtered), [transfer_list_next](metadata.c.md#transfer_list_next), [transfer_metadata_result](metadata.c.md#transfer_metadata_result), [transfer_name_special](metadata.c.md#transfer_name_special)

Called by: [afp_sl_metadata_copy_remote_to_local](metadata.c.md#afp_sl_metadata_copy_remote_to_local)

### afp_sl_metadata_clear

```c
int afp_sl_metadata_clear(afpc_volume_t *volume, const char *path, unsigned int *warnings)
```

Defined at lines 1978 to 2036. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_removefinderinfo](stateless.c.md#afp_sl_removefinderinfo), [afp_sl_removeresourcefork](stateless.c.md#afp_sl_removeresourcefork), [afp_sl_removexattr](stateless.c.md#afp_sl_removexattr), [metadata_name_filtered](metadata.c.md#metadata_name_filtered), [transfer_list_next](metadata.c.md#transfer_list_next), [transfer_metadata_result](metadata.c.md#transfer_metadata_result), [transfer_name_special](metadata.c.md#transfer_name_special), [transfer_remote_list](metadata.c.md#transfer_remote_list), [transfer_warning](metadata.c.md#transfer_warning)

Called by: [afp_sl_metadata_copy_local_to_remote](metadata.c.md#afp_sl_metadata_copy_local_to_remote), [afp_sl_metadata_copy_remote_to_remote](metadata.c.md#afp_sl_metadata_copy_remote_to_remote)

### transfer_local_xattrs_to_remote

```c
static int transfer_local_xattrs_to_remote(const char *local_path, enum afp_metadata_mode mode, afpc_volume_t *volume, const char *remote_path, unsigned int *warnings)
```

Defined at lines 2038 to 2086.

Calls: [afp_sl_setxattr](stateless.c.md#afp_sl_setxattr), [local_metadata_get](metadata.c.md#local_metadata_get), [local_metadata_list](metadata.c.md#local_metadata_list), [metadata_name_filtered](metadata.c.md#metadata_name_filtered), [transfer_list_next](metadata.c.md#transfer_list_next), [transfer_metadata_result](metadata.c.md#transfer_metadata_result), [transfer_name_special](metadata.c.md#transfer_name_special), [transfer_warning](metadata.c.md#transfer_warning)

Called by: [afp_sl_metadata_copy_local_to_remote](metadata.c.md#afp_sl_metadata_copy_local_to_remote)

### afp_sl_metadata_copy_local_to_remote

```c
int afp_sl_metadata_copy_local_to_remote(const char *local_path, enum afp_metadata_mode local_mode, afpc_volume_t *destination_volume, const char *destination_path, unsigned int *warnings)
```

Defined at lines 2088 to 2186. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_metadata_clear](metadata.c.md#afp_sl_metadata_clear), [afp_sl_setfinderinfo](stateless.c.md#afp_sl_setfinderinfo), [afp_sl_setresourcefork](stateless.c.md#afp_sl_setresourcefork), [local_finderinfo_get](metadata.c.md#local_finderinfo_get), [local_resourcefork_read](metadata.c.md#local_resourcefork_read), [local_resourcefork_size](metadata.c.md#local_resourcefork_size), [metadata_mode_valid](metadata.c.md#metadata_mode_valid), [transfer_error_absent](metadata.c.md#transfer_error_absent), [transfer_error_unsupported](metadata.c.md#transfer_error_unsupported), [transfer_local_xattrs_to_remote](metadata.c.md#transfer_local_xattrs_to_remote), [transfer_metadata_result](metadata.c.md#transfer_metadata_result), [transfer_warning](metadata.c.md#transfer_warning)

Called by: [copy_local_metadata_to_remote](../cmdline/cmdline_afp.c.md#copy_local_metadata_to_remote)

### transfer_remote_xattrs_to_local

```c
static int transfer_remote_xattrs_to_local(afpc_volume_t *volume, const char *remote_path, const char *local_path, enum afp_metadata_mode mode, unsigned int *warnings)
```

Defined at lines 2188 to 2240.

Calls: [local_metadata_set](metadata.c.md#local_metadata_set), [metadata_name_filtered](metadata.c.md#metadata_name_filtered), [transfer_list_next](metadata.c.md#transfer_list_next), [transfer_metadata_result](metadata.c.md#transfer_metadata_result), [transfer_name_special](metadata.c.md#transfer_name_special), [transfer_remote_get](metadata.c.md#transfer_remote_get), [transfer_remote_list](metadata.c.md#transfer_remote_list), [transfer_warning](metadata.c.md#transfer_warning)

Called by: [afp_sl_metadata_copy_remote_to_local](metadata.c.md#afp_sl_metadata_copy_remote_to_local)

### afp_sl_metadata_copy_remote_to_local

```c
int afp_sl_metadata_copy_remote_to_local(afpc_volume_t *source_volume, const char *source_path, const char *local_path, enum afp_metadata_mode local_mode, unsigned int *warnings)
```

Defined at lines 2242 to 2339. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_metadata_clear_local](metadata.c.md#afp_metadata_clear_local), [afp_sl_getfinderinfo](stateless.c.md#afp_sl_getfinderinfo), [afp_sl_getresourcefork](stateless.c.md#afp_sl_getresourcefork), [local_finderinfo_set](metadata.c.md#local_finderinfo_set), [local_resourcefork_write](metadata.c.md#local_resourcefork_write), [metadata_mode_valid](metadata.c.md#metadata_mode_valid), [transfer_error_absent](metadata.c.md#transfer_error_absent), [transfer_error_unsupported](metadata.c.md#transfer_error_unsupported), [transfer_metadata_result](metadata.c.md#transfer_metadata_result), [transfer_remote_xattrs_to_local](metadata.c.md#transfer_remote_xattrs_to_local), [transfer_warning](metadata.c.md#transfer_warning)

Called by: [copy_remote_metadata_to_local](../cmdline/cmdline_afp.c.md#copy_remote_metadata_to_local)

### transfer_remote_xattrs_to_remote

```c
static int transfer_remote_xattrs_to_remote(afpc_volume_t *source_volume, const char *source_path, afpc_volume_t *destination_volume, const char *destination_path, unsigned int *warnings)
```

Defined at lines 2341 to 2395.

Calls: [afp_sl_setxattr](stateless.c.md#afp_sl_setxattr), [metadata_name_filtered](metadata.c.md#metadata_name_filtered), [transfer_list_next](metadata.c.md#transfer_list_next), [transfer_metadata_result](metadata.c.md#transfer_metadata_result), [transfer_name_special](metadata.c.md#transfer_name_special), [transfer_remote_get](metadata.c.md#transfer_remote_get), [transfer_remote_list](metadata.c.md#transfer_remote_list), [transfer_warning](metadata.c.md#transfer_warning)

Called by: [afp_sl_metadata_copy_remote_to_remote](metadata.c.md#afp_sl_metadata_copy_remote_to_remote)

### afp_sl_metadata_copy_remote_to_remote

```c
int afp_sl_metadata_copy_remote_to_remote(afpc_volume_t *source_volume, const char *source_path, afpc_volume_t *destination_volume, const char *destination_path, unsigned int *warnings)
```

Defined at lines 2397 to 2498. Declared in [include/netatalk-client/afpsl.h](../include/netatalk-client/afpsl.h.md).

Calls: [afp_sl_getfinderinfo](stateless.c.md#afp_sl_getfinderinfo), [afp_sl_getresourcefork](stateless.c.md#afp_sl_getresourcefork), [afp_sl_metadata_clear](metadata.c.md#afp_sl_metadata_clear), [afp_sl_setfinderinfo](stateless.c.md#afp_sl_setfinderinfo), [afp_sl_setresourcefork](stateless.c.md#afp_sl_setresourcefork), [transfer_error_absent](metadata.c.md#transfer_error_absent), [transfer_error_unsupported](metadata.c.md#transfer_error_unsupported), [transfer_metadata_result](metadata.c.md#transfer_metadata_result), [transfer_remote_xattrs_to_remote](metadata.c.md#transfer_remote_xattrs_to_remote), [transfer_warning](metadata.c.md#transfer_warning)

Called by: [copy_remote_metadata](../cmdline/cmdline_afp.c.md#copy_remote_metadata)

# Types

### struct ad_entry

Defined at line 78.
* `uint32_t id`
* `uint32_t offset`
* `uint32_t length`
* `size_t header_offset`

### struct ad_info

Defined at line 85.
* `struct ad_entry finder`
* `struct ad_entry resource`

### struct ea_item

Defined at line 90.
* `char * name`
* `uint32_t size`

# Macros

* Undocumented: `AD_ENTRY_SIZE`, `AD_FINDER_ID`, `AD_HEADER_SIZE`, `AD_MACOS_DATA_OFFSET`, `AD_MAGIC`, `AD_NETATALK_DATA_OFFSET`, `AD_RESOURCE_ID`, `AD_VERSION`, `COPY_CHECKPOINT`, `COPY_SOURCE`, `EA_HEADER_SIZE`, `EA_MAGIC`, `EA_VERSION`, `RESUMABLE_COPY`, `SYS_NAME_MAX`, `SYS_NAME_SIZE`
