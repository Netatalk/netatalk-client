---
type: C Source File
title: "fuse/fuse_fs.c"
description: "The FUSE operations of a mounted AFP volume."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/fuse/fuse_fs.c"
tags: ["fuse"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [fuse](../fuse.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [fuse_error.h](fuse_error.h.md)
* [fuse_fs.h](fuse_fs.h.md)
* [lib/afp_internal.h](../lib/afp_internal.h.md)
* [lib/afp_protocol.h](../lib/afp_protocol.h.md)
* [lib/codepage.h](../lib/codepage.h.md)
* [lib/compat.h](../lib/compat.h.md)
* [lib/dsi.h](../lib/dsi.h.md)
* [lib/midlevel.h](../lib/midlevel.h.md)
* [lib/resource.h](../lib/resource.h.md)
* [lib/xattr.h](../lib/xattr.h.md)
* System headers: `errno.h`, `fcntl.h`, `fuse.h`, `inttypes.h`, `pwd.h`, `signal.h`, `stdarg.h`, `stdint.h`, `stdio.h`, `stdlib.h`, `string.h`, `sys/stat.h`, `sys/time.h`, `sys/types.h`, `sys/xattr.h`, `syslog.h`, `time.h`, `unistd.h`

# Function tables

### afp_oper

Initialized at line 2011. Dispatches to: [afp_destroy](fuse_fs.c.md#afp_destroy), [afp_init](fuse_fs.c.md#afp_init), [fuse_chmod](fuse_fs.c.md#fuse_chmod), [fuse_chown](fuse_fs.c.md#fuse_chown), [fuse_copy_file_range](fuse_fs.c.md#fuse_copy_file_range), [fuse_create](fuse_fs.c.md#fuse_create), [fuse_fsync](fuse_fs.c.md#fuse_fsync), [fuse_getattr](fuse_fs.c.md#fuse_getattr), [fuse_getxattr](fuse_fs.c.md#fuse_getxattr), [fuse_listxattr](fuse_fs.c.md#fuse_listxattr), [fuse_mkdir](fuse_fs.c.md#fuse_mkdir), [fuse_mknod](fuse_fs.c.md#fuse_mknod), [fuse_open](fuse_fs.c.md#fuse_open), [fuse_opendir](fuse_fs.c.md#fuse_opendir), [fuse_read](fuse_fs.c.md#fuse_read), [fuse_readdir](fuse_fs.c.md#fuse_readdir), [fuse_readlink](fuse_fs.c.md#fuse_readlink), [fuse_release](fuse_fs.c.md#fuse_release), [fuse_releasedir](fuse_fs.c.md#fuse_releasedir), [fuse_removexattr](fuse_fs.c.md#fuse_removexattr), [fuse_rename](fuse_fs.c.md#fuse_rename), [fuse_rmdir](fuse_fs.c.md#fuse_rmdir), [fuse_setxattr](fuse_fs.c.md#fuse_setxattr), [fuse_statfs](fuse_fs.c.md#fuse_statfs), [fuse_symlink](fuse_fs.c.md#fuse_symlink), [fuse_truncate](fuse_fs.c.md#fuse_truncate), [fuse_unlink](fuse_fs.c.md#fuse_unlink), [fuse_utimens](fuse_fs.c.md#fuse_utimens), [fuse_write](fuse_fs.c.md#fuse_write)

# Functions

### strip_null_path_component

```c
static int strip_null_path_component(const char **path, char **storage)
```

Defined at lines 143 to 159.

Cut a path before the "(null)" component macFUSE sometimes passes.

Parameters:
* `path`: the path, pointed at the cut copy when one is made
* `storage`: receives the copy for the caller to free, or NULL

Returns: 0, or -ENOMEM

Called by: [fuse_getattr](fuse_fs.c.md#fuse_getattr)

### fuse_readlink

```c
static int fuse_readlink(const char *path, char *buf, size_t size)
```

Defined at lines 200 to 213.

Read a symbolic link's target for readlink(2).

Parameters:
* `path`: UTF-8 path of the link
* `buf`: receives the target with its terminator
* `size`: capacity of buf

Returns: 0, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_readlink](../lib/midlevel.c.md#ml_readlink)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_rmdir

```c
static int fuse_rmdir(const char *path)
```

Defined at lines 221 to 228.

Delete an empty directory for rmdir(2).

Parameters:
* `path`: UTF-8 path of the directory

Returns: 0, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_rmdir](../lib/midlevel.c.md#ml_rmdir)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_unlink

```c
static int fuse_unlink(const char *path)
```

Defined at lines 236 to 243.

Delete a file for unlink(2).

Parameters:
* `path`: UTF-8 path of the file

Returns: 0, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_unlink](../lib/midlevel.c.md#ml_unlink)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### in_kernel_namespace

```c
static int in_kernel_namespace(const char *name)
```

Defined at lines 255 to 265.

Whether a name lies in a namespace the kernel keeps for itself.

Off macOS the mount lists every AFP attribute under user., so a security., system. or trusted. name has no AFP attribute behind it.

Parameters:
* `name`: the attribute's name

Returns: 1 for such a name, 0 for any other

Called by: [fuse_getxattr](fuse_fs.c.md#fuse_getxattr), [fuse_removexattr](fuse_fs.c.md#fuse_removexattr), [fuse_setxattr](fuse_fs.c.md#fuse_setxattr)

### fuse_getxattr

```c
static int fuse_getxattr(const char *path, const char *name, char *value, size_t size)
```

Defined at lines 296 to 338.

Read an extended attribute for getxattr(2).

The Linux kernel can ask for security.capability before every write and copy.

Parameters:
* `path`: UTF-8 path of the file
* `name`: the attribute's name
* `value`: receives the value
* `size`: capacity of value, or 0 to ask the value's length

Returns: the value's length, the bytes read of the resource fork, or a negative errno: -ENOATTR, without a request, for a name in the kernel's namespaces

Calls: [in_kernel_namespace](fuse_fs.c.md#in_kernel_namespace), [log_for_client](../lib/log.c.md#log_for_client), [ml_getfinderinfo](../lib/midlevel.c.md#ml_getfinderinfo), [ml_getresourcefork](../lib/midlevel.c.md#ml_getresourcefork), [ml_getxattr](../lib/midlevel.c.md#ml_getxattr)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_setxattr

```c
static int fuse_setxattr(const char *path, const char *name, const char *value, size_t size, int flags)
```

Defined at lines 368 to 425.

Set an extended attribute for setxattr(2).

Parameters:
* `path`: UTF-8 path of the file
* `name`: the attribute's name
* `value`: the value
* `size`: length of value
* `flags`: XATTR_CREATE or XATTR_REPLACE, or 0

Returns: 0, or a negative errno: -EOPNOTSUPP, without a request, for a name in the kernel's namespaces

Calls: [in_kernel_namespace](fuse_fs.c.md#in_kernel_namespace), [log_for_client](../lib/log.c.md#log_for_client), [ml_setfinderinfo_flags](../lib/midlevel.c.md#ml_setfinderinfo_flags), [ml_setresourcefork_flags](../lib/midlevel.c.md#ml_setresourcefork_flags), [ml_setxattr](../lib/midlevel.c.md#ml_setxattr)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_listxattr

```c
static int fuse_listxattr(const char *path, char *list, size_t size)
```

Defined at lines 435 to 443.

List a file's extended attributes for listxattr(2).

Parameters:
* `path`: UTF-8 path of the file
* `list`: receives the names, each NUL-terminated
* `size`: capacity of list, or 0 to ask the list's length

Returns: the list's length, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_listxattr](../lib/midlevel.c.md#ml_listxattr)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_removexattr

```c
static int fuse_removexattr(const char *path, const char *name)
```

Defined at lines 453 to 479.

Remove an extended attribute for removexattr(2).

Parameters:
* `path`: UTF-8 path of the file
* `name`: the attribute's name

Returns: 0, or a negative errno: -ENOATTR off macOS, without a request, for a name in the kernel's namespaces

Calls: [in_kernel_namespace](fuse_fs.c.md#in_kernel_namespace), [log_for_client](../lib/log.c.md#log_for_client), [ml_removefinderinfo](../lib/midlevel.c.md#ml_removefinderinfo), [ml_removeresourcefork](../lib/midlevel.c.md#ml_removeresourcefork), [ml_removexattr](../lib/midlevel.c.md#ml_removexattr)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### lookup_differs

```c
static int lookup_differs(const struct afp_volume *volume, const char *dir, const char *name)
```

Defined at lines 500 to 505.

Whether a lookup of a listed name may find another object.

The AppleDouble view answers for its own names, getattr cuts a path at "(null)", and libfuse passes a NULL path once a folder above is removed.

Parameters:
* `volume`: volume of the directory
* `dir`: path of the directory, or NULL
* `name`: a name listed in it

Returns: 1 when it may, 0 otherwise

Calls: [appledouble_shadows](../lib/resource.c.md#appledouble_shadows)

Called by: [fuse_readdir](fuse_fs.c.md#fuse_readdir)

### listed_name_cmp

```c
static int listed_name_cmp(const void *a, const void *b)
```

Defined at lines 520 to 524.

Order two listed names.

Parameters:
* `a`: one name
* `b`: the other

Returns: strcmp(3)'s order of the names

Called by: [repeated_names](fuse_fs.c.md#repeated_names)

### repeated_names

```c
static uint8_t * repeated_names(const struct afp_listing *l)
```

Defined at lines 536 to 563.

Flag the entries whose name the listing holds more than once.

A lookup of such a name reaches one of its objects, whose attributes no entry of the name can promise.

Parameters:
* `l`: the listing

Returns: a flag per entry, set for a repeated name, which the caller frees, or NULL without memory

Calls: [afp_dirent_name](../lib/afp_internal.h.md#afp_dirent_name), [listed_name_cmp](fuse_fs.c.md#listed_name_cmp)

Called by: [fuse_readdir](fuse_fs.c.md#fuse_readdir)

### fuse_readdir

```c
static int fuse_readdir(const char *path, void *buf, fuse_fill_dir_t filler, off_t offset, struct fuse_file_info *fi, enum fuse_readdir_flags flags)
```

Defined at lines 580 to 637.

Fill a directory stream's page from its listing.

The stream's listing, taken at its first read and at a rewind, serves the pages by offset; the page that took it carries attributes when asked.

Parameters:
* `path`: UTF-8 path of the directory
* `buf`: the kernel's page, for filler
* `filler`: libfuse's fill
* `offset`: the kernel's position: the offset of the last entry it took, or a seekdir(3) value
* `fi`: the stream, its listing in fh
* `flags`: FUSE_READDIR_PLUS when the kernel asks for attributes

Returns: 0, or a negative errno

Calls: [afp_dirent_mode](../lib/listing.c.md#afp_dirent_mode), [afp_dirent_name](../lib/afp_internal.h.md#afp_dirent_name), [afp_dirent_to_stat](../lib/listing.c.md#afp_dirent_to_stat), [log_for_client](../lib/log.c.md#log_for_client), [lookup_differs](fuse_fs.c.md#lookup_differs), [ml_readdir](../lib/midlevel.c.md#ml_readdir), [repeated_names](fuse_fs.c.md#repeated_names)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_mknod

```c
static int fuse_mknod(const char *path, mode_t mode, dev_t dev)
```

Defined at lines 712 to 716.

Refuse mknod(2) of a FIFO, a socket or a device node.

AFP has none of them; libfuse sends a regular file's mknod(2) to [fuse_create()](fuse_fs.c.md#fuse_create).

Parameters:
* `path`: UTF-8 path of the node, for the log
* `mode`: unused
* `dev`: unused

Returns: -EPERM

Calls: [log_for_client](../lib/log.c.md#log_for_client)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_create

```c
static int fuse_create(const char *path, mode_t mode, struct fuse_file_info *fi)
```

Defined at lines 731 to 783.

Create and open a file for open(2) with O_CREAT.

A refused open removes the file this create made, but for an unanswered one and one that a deny conflict refuses, as the server or another client may hold the file open: it then stays with its mode. The record notes the create for [ml_copy_range()](../lib/midlevel.c.md#ml_copy_range).

Parameters:
* `path`: UTF-8 path of the file
* `mode`: its mode
* `fi`: the kernel's file info, which receives the handle

Returns: 0, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_creat](../lib/midlevel.c.md#ml_creat), [ml_open](../lib/midlevel.c.md#ml_open), [ml_set_created_mode](../lib/midlevel.c.md#ml_set_created_mode), [ml_unlink](../lib/midlevel.c.md#ml_unlink)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

Mentioned in the documentation of: [fuse_mknod](fuse_fs.c.md#fuse_mknod)

### fuse_fsync

```c
static int fuse_fsync(const char *path, int datasync, struct fuse_file_info *fi)
```

Defined at lines 794 to 809.

Flush the handle's fork to the server's disk for fsync(2).

Parameters:
* `path`: UTF-8 path of the file, for the log
* `datasync`: unused: fdatasync(2) flushes the same way
* `fi`: the kernel's file info with the handle

Returns: 0, -EACCES when the server denies access, -EIO for any other failure, or -EBADF without a handle

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_fsync](../lib/midlevel.c.md#ml_fsync)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_release

```c
static int fuse_release(const char *path, struct fuse_file_info *fi)
```

Defined at lines 818 to 831.

Close a file the kernel releases, and free its handle.

Parameters:
* `path`: UTF-8 path of the file, for the log
* `fi`: the kernel's file info with the handle

Returns: 0, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_close](../lib/midlevel.c.md#ml_close)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_open

```c
static int fuse_open(const char *path, struct fuse_file_info *fi)
```

Defined at lines 841 to 868.

Open a file for open(2).

Parameters:
* `path`: UTF-8 path of the file
* `fi`: the kernel's file info with the open's flags, which receives the handle

Returns: 0, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_open](../lib/midlevel.c.md#ml_open)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_write

```c
static int fuse_write(const char *path, const char *data, size_t size, off_t offset, struct fuse_file_info *fi)
```

Defined at lines 882 to 902.

Write to the handle's fork for write(2).

Parameters:
* `path`: UTF-8 path of the file, for the log
* `data`: bytes to write
* `size`: length of data
* `offset`: byte offset to write at
* `fi`: the kernel's file info with the handle, the file's flags and whether a page is being written back

Returns: bytes written, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_write](../lib/midlevel.c.md#ml_write)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_copy_file_range

```c
static ssize_t fuse_copy_file_range(const char *path_in, struct fuse_file_info *fi_in, off_t offset_in, const char *path_out, struct fuse_file_info *fi_out, off_t offset_out, size_t size, int flags)
```

Defined at lines 929 to 963.

Copy between two handles of the mount for copy_file_range(2).

-EBADF means a missing handle, or a destination that is not open for writing or is on a read-only volume.

Parameters:
* `path_in`: UTF-8 path of the source, for the log
* `fi_in`: the source's file info with its handle
* `offset_in`: offset in the source
* `path_out`: UTF-8 path of the destination, for the log
* `fi_out`: the destination's file info with its handle
* `offset_out`: offset in the destination
* `size`: the cap on bytes to copy
* `flags`: copy_file_range(2) flags, which must be 0

Returns: the bytes copied, or a negative errno: -EINVAL for flags, -EBADF, or -EOPNOTSUPP for a pseudo-file other than a resource fork

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_copy_range](../lib/midlevel.c.md#ml_copy_range)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_mkdir

```c
static int fuse_mkdir(const char *path, mode_t mode)
```

Defined at lines 974 to 981.

Create a directory for mkdir(2).

Parameters:
* `path`: UTF-8 path of the new directory
* `mode`: the mode asked for

Returns: 0, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_mkdir](../lib/midlevel.c.md#ml_mkdir)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_opendir

```c
static int fuse_opendir(const char *path, struct fuse_file_info *fi)
```

Defined at lines 1050 to 1060.

Open a directory stream, whose pages one listing serves.

Linux sends a stream's release after the reads that hold it.

Parameters:
* `path`: UTF-8 path of the directory, unused
* `fi`: receives the stream in fh

Returns: 0, or -ENOMEM

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_releasedir

```c
static int fuse_releasedir(const char *path, struct fuse_file_info *fi)
```

Defined at lines 1069 to 1075.

Free a directory stream and its listing.

Parameters:
* `path`: UTF-8 path of the directory, unused
* `fi`: the stream, in fh

Returns: 0

Calls: [afp_listing_free](../lib/listing.c.md#afp_listing_free)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_read

```c
static int fuse_read(const char *path, char *buf, size_t size, off_t offset, struct fuse_file_info *fi)
```

Defined at lines 1092 to 1138.

Read from the handle's fork for read(2).

Reads until size bytes, the end of the fork, or a read that makes no progress. It keeps reading because the kernel treats a short count as the end of the file.

Parameters:
* `path`: UTF-8 path of the file, for the log
* `buf`: receives the bytes
* `size`: capacity of buf
* `offset`: byte offset to read from
* `fi`: the kernel's file info with the handle

Returns: bytes read, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_read](../lib/midlevel.c.md#ml_read)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_chown

```c
static int fuse_chown(const char *path, uid_t uid, gid_t gid, struct fuse_file_info *fi)
```

Defined at lines 1186 to 1203.

Change an object's owner and group for chown(2).

Parameters:
* `path`: UTF-8 path of the object
* `uid`: the owner, or -1 to keep it
* `gid`: the group, or -1 to keep it
* `fi`: unused, passed only where FUSE_NEW_API is set

Returns: 0, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_chown](../lib/midlevel.c.md#ml_chown)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_truncate

```c
static int fuse_truncate(const char *path, off_t offset, struct fuse_file_info *fi)
```

Defined at lines 1218 to 1248.

Truncate a file for truncate(2) and ftruncate(2).

With a handle, the truncation goes through its open fork. A file info without one belongs to a create still in progress, whose open applies O_TRUNC. Without a file info, the truncation goes by path.

Parameters:
* `path`: UTF-8 path of the file
* `offset`: the new length
* `fi`: the kernel's file info, or NULL for truncate(2)

Returns: 0, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_ftruncate](../lib/midlevel.c.md#ml_ftruncate), [ml_truncate](../lib/midlevel.c.md#ml_truncate)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_chmod

```c
static int fuse_chmod(const char *path, mode_t mode, struct fuse_file_info *fi)
```

Defined at lines 1299 to 1332.

Change an object's mode for chmod(2).

Parameters:
* `path`: UTF-8 path of the object
* `mode`: the mode
* `fi`: unused, passed only where FUSE_NEW_API is set

Returns: 0, also for bits the server cannot hold, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_chmod](../lib/midlevel.c.md#ml_chmod)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_utimens

```c
static int fuse_utimens(const char *path, const struct timespec tv[2], struct fuse_file_info *fi)
```

Defined at lines 1348 to 1401.

Set an object's modification time for utimensat(2).

AFP keeps no access time.

Parameters:
* `path`: UTF-8 path of the object
* `tv`: the access and modification times, or NULL for the current time
* `fi`: unused, passed only where FUSE_NEW_API is set

Returns: 0, also for a refusal, no support or a missing object, or another negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_utime](../lib/midlevel.c.md#ml_utime)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### afp_destroy

```c
static void afp_destroy(void *ignore)
```

Defined at lines 1428 to 1464.

Unmount the volume at FUSE's destroy, unless an unmount is under way.

Parameters:
* `ignore`: unused

Calls: [afp_unmount_volume](../lib/afp.c.md#afp_unmount_volume), [log_for_client](../lib/log.c.md#log_for_client)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_symlink

```c
static int fuse_symlink(const char *path1, const char *path2)
```

Defined at lines 1473 to 1485.

Make a symbolic link at path2 that points at path1.

Parameters:
* `path1`: the link's target
* `path2`: UTF-8 path of the link

Returns: 0, or a negative errno

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_symlink](../lib/midlevel.c.md#ml_symlink)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_rename

```c
static int fuse_rename(const char *path_from, const char *path_to, unsigned int flags)
```

Defined at lines 1496 to 1528.

Rename or move an object for rename(2), with renameat2(2)'s flags.

Parameters:
* `path_from`: UTF-8 path of the object
* `path_to`: UTF-8 path it takes
* `flags`: RENAME_* flags

Returns: 0, or a negative errno, -EINVAL off macOS for flags it does not take

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_exchange](../lib/midlevel.c.md#ml_exchange), [ml_rename](../lib/midlevel.c.md#ml_rename), [ml_rename_excl](../lib/midlevel.c.md#ml_rename_excl)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_statfs

```c
static int fuse_statfs(const char *path, struct statvfs *stat)
```

Defined at lines 1647 to 1653.

Read a volume's size and free space for statfs(2).

Parameters:
* `path`: UTF-8 path on the volume
* `stat`: receives the figures

Returns: 0, or a negative errno

Calls: [ml_statfs](../lib/midlevel.c.md#ml_statfs)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### fuse_getattr

```c
static int fuse_getattr(const char *path, struct stat *stbuf, struct fuse_file_info *fi)
```

Defined at lines 1844 to 1868.

Read an object's attributes for stat(2).

Parameters:
* `path`: UTF-8 path of the object
* `stbuf`: receives the attributes
* `fi`: unused, passed only where FUSE_NEW_API is set

Returns: 0, or a negative errno, -EIO without a path

Calls: [log_for_client](../lib/log.c.md#log_for_client), [ml_getattr](../lib/midlevel.c.md#ml_getattr), [strip_null_path_component](fuse_fs.c.md#strip_null_path_component)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

### mount_started

```c
static void mount_started(struct afp_volume *vol)
```

Defined at lines 1878 to 1884.

Tell the mount command waiting on a volume that its mount runs.

Parameters:
* `vol`: the volume

Called by: [afp_init](fuse_fs.c.md#afp_init)

### afp_init

```c
static void * afp_init(struct fuse_conn_info *conn, struct fuse_config *cfg)
```

Defined at lines 1897 to 1954.

Set up the mount at FUSE init.

Keeps FUSE writes within the server's quantum, asks for macFUSE's capabilities on macOS, and tells the mount's daemon the mount started.

Parameters:
* `conn`: the connection's capabilities and limits
* `cfg`: the mount's configuration, for the log

Returns: the volume, which FUSE keeps as the mount's private data

Calls: [log_for_client](../lib/log.c.md#log_for_client), [mount_started](fuse_fs.c.md#mount_started)

Dispatched via: [afp_oper](fuse_fs.c.md#afp_oper)

Mentioned in the documentation of: [start_fuse_thread](commands.c.md#start_fuse_thread)

### afp_fuse_main

```c
int afp_fuse_main(int argc, char *argv[], struct afp_volume *volume)
```

Defined at lines 2080 to 2099.

Run FUSE's loop for a volume's mount.

Parameters:
* `argc`: count of argv
* `argv`: FUSE's arguments, the mount point among them
* `volume`: the volume, the mount's private data

Returns: fuse_main()'s result

Calls: [fuse_capture_stderr_start](fuse_error.c.md#fuse_capture_stderr_start)

Called by: [start_fuse_thread](commands.c.md#start_fuse_thread)

Uses file-scope variables: `afp_oper`

# Types

### struct dir_stream

A directory stream: its listing, and whether one was taken.

Defined at line 484.
* `struct afp_listing listing`
* `int listed`

### struct listed_name

A listed name and its entry's index, sorted to find repeats.

Defined at line 508.
* `const char * name`
* `uint32_t index`

# Macros

* Undocumented: `AFP_READDIRPLUS`, `HAVE_ARCH_STRUCT_FLOCK`, `RENAME_NOREPLACE`, `XATTR_CREATE`, `XATTR_REPLACE`
