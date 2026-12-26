---
type: C Source File
title: "lib/midlevel.c"
description: "POSIX file operations on a volume, carried out with AFP requests."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/midlevel.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [codepage.h](codepage.h.md)
* [compat.h](compat.h.md)
* [did.h](did.h.md)
* [dsi.h](dsi.h.md)
* [forklist.h](forklist.h.md)
* [lowlevel.h](lowlevel.h.md)
* [mapping.h](mapping.h.md)
* [midlevel.h](midlevel.h.md)
* [resource.h](resource.h.md)
* [users.h](users.h.md)
* [utils.h](utils.h.md)
* [xattr.h](xattr.h.md)
* System headers: `errno.h`, `fcntl.h`, `limits.h`, `pthread.h`, `stdint.h`, `stdlib.h`, `string.h`, `sys/stat.h`, `time.h`

# Functions

### convert_path_to_afp_alloc

```c
static int convert_path_to_afp_alloc(char encoding, const char *path, char **converted_path)
```

Defined at lines 59 to 101.

Convert a path to the volume's AFP encoding.

Parameters:
* `encoding`: the volume's path encoding
* `path`: UTF-8 path
* `converted_path`: the converted path, in a buffer sized for its decomposition, which the caller frees

Returns: 0, -EINVAL for a path that does not convert, -ENAMETOOLONG, or -ENOMEM

Calls: [afpc_path_validate](path.c.md#afpc_path_validate), [convert_path_to_afp](codepage.c.md#convert_path_to_afp)

Called by: [ml_symlink](midlevel.c.md#ml_symlink)

### normalize_xattr_name

```c
static int normalize_xattr_name(const char *name, const char **afp_name, unsigned short *afp_namelen)
```

Defined at lines 111 to 129.

The name a request sends for an attribute, past any user.

prefix

Parameters:
* `name`: the attribute's name
* `afp_name`: receives the name past the prefix
* `afp_namelen`: receives its length

Returns: 0, or -ENAMETOOLONG for a name past AFP_XATTR_NAME_MAX

Calls: [afp_xattr_strip_user_prefix](xattr.h.md#afp_xattr_strip_user_prefix)

Called by: [ml_getxattr](midlevel.c.md#ml_getxattr), [ml_removexattr](midlevel.c.md#ml_removexattr), [ml_setxattr](midlevel.c.md#ml_setxattr)

### normalized_xattr_name_for_compare

```c
static const char * normalized_xattr_name_for_compare(const char *name)
```

Defined at lines 137 to 140.

An attribute's name past any user.

prefix

Parameters:
* `name`: the attribute's name

Returns: the name past the prefix

Calls: [afp_xattr_strip_user_prefix](xattr.h.md#afp_xattr_strip_user_prefix)

Called by: [is_finderinfo_xattr](midlevel.c.md#is_finderinfo_xattr), [is_netatalk_meta_xattr](midlevel.c.md#is_netatalk_meta_xattr), [is_resourcefork_xattr](midlevel.c.md#is_resourcefork_xattr)

### is_resourcefork_xattr

```c
static int is_resourcefork_xattr(const char *name)
```

Defined at lines 148 to 152.

Whether an attribute's name is the resource fork's.

Parameters:
* `name`: the attribute's name, with or without user.

Returns: 1 when it is

Calls: [normalized_xattr_name_for_compare](midlevel.c.md#normalized_xattr_name_for_compare)

Called by: [ml_getxattr](midlevel.c.md#ml_getxattr), [ml_removexattr](midlevel.c.md#ml_removexattr), [ml_setxattr](midlevel.c.md#ml_setxattr)

### is_finderinfo_xattr

```c
static int is_finderinfo_xattr(const char *name)
```

Defined at lines 160 to 164.

Whether an attribute's name is the FinderInfo's.

Parameters:
* `name`: the attribute's name, with or without user.

Returns: 1 when it is

Calls: [normalized_xattr_name_for_compare](midlevel.c.md#normalized_xattr_name_for_compare)

Called by: [ml_getxattr](midlevel.c.md#ml_getxattr), [ml_removexattr](midlevel.c.md#ml_removexattr), [ml_setxattr](midlevel.c.md#ml_setxattr)

### is_netatalk_meta_xattr

```c
static int is_netatalk_meta_xattr(const char *name)
```

Defined at lines 175 to 178.

Whether a name begins with Netatalk's metadata attribute's name.

A user. prefix is dropped first, as for the name the request would send; Netatalk's server guards the same prefix.

Parameters:
* `name`: the attribute's name

Returns: nonzero for such a name

Calls: [normalized_xattr_name_for_compare](midlevel.c.md#normalized_xattr_name_for_compare)

Called by: [ml_getxattr](midlevel.c.md#ml_getxattr), [ml_removexattr](midlevel.c.md#ml_removexattr), [ml_setxattr](midlevel.c.md#ml_setxattr)

### get_parameters

```c
static int get_parameters(struct afp_volume *vol, unsigned int dirid, char *basename, unsigned short bitmap, struct afp_dirent *e)
```

Defined at lines 191 to 197.

Read parameters of a file or a directory with FPGetFileDirParms.

Parameters:
* `vol`: volume of the object
* `dirid`: its directory
* `basename`: its AFP name in dirid
* `bitmap`: the parameters, bits the file and directory bitmaps share
* `e`: receives them

Returns: 0, or a negative errno, as [ll_answer_errno()](lowlevel.c.md#ll_answer_errno) gives it

Calls: [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [ll_answer_errno](lowlevel.c.md#ll_answer_errno)

Called by: [ml_setattr](midlevel.c.md#ml_setattr), [set_created_mode](midlevel.c.md#set_created_mode), [set_owner](midlevel.c.md#set_owner)

### set_parameters

```c
static int set_parameters(struct afp_volume *vol, unsigned int dirid, const char *basename, unsigned short bitmap, const struct afp_dirent *e)
```

Defined at lines 215 to 243.

Set parameters of a file or a directory.

Owner and group are directory parameters, which the AFP Reference leaves to FPSetDirParms.

Parameters:
* `vol`: volume of the object
* `dirid`: its directory
* `basename`: its AFP name in dirid
* `bitmap`: the parameters
* `e`: their values

Returns: 0, or a negative errno: -EPERM for a refused change of the privileges or the ids, -EACCES for another, -ENOSYS for a parameter the server does not set, -ENOENT, -EROFS, or -EIO for another answer or a request without one

Calls: [afp_setdirparms](proto_files.c.md#afp_setdirparms), [afp_setfiledirparms](proto_files.c.md#afp_setfiledirparms)

Called by: [ml_setattr](midlevel.c.md#ml_setattr), [ml_symlink](midlevel.c.md#ml_symlink), [set_created_mode](midlevel.c.md#set_created_mode), [set_owner](midlevel.c.md#set_owner)

### set_owner

```c
static int set_owner(struct afp_volume *vol, unsigned int dirid, char *basename, struct afp_dirent *fp, unsigned int mode, unsigned int uid, unsigned int gid)
```

Defined at lines 264 to 332.

Give a file or a directory an owner and a group, read back.

The ids are read back, as Netatalk answers a change it keeps with success; a set-ID file keeps its ids, as afpd restores the bits chown(2) clears.

Parameters:
* `vol`: volume of the object
* `dirid`: its directory
* `basename`: its AFP name in dirid
* `fp`: its UNIX privileges and modification time, as read or set, which a file's request carries with the new ids
* `mode`: its mode as read, whose set-ID bits a mode the request carries cannot clear
* `uid`: the server's id of the owner
* `gid`: the server's id of the group

Returns: 0, -EPERM for an owner or a group the server kept or would not set alone, or another negative errno

Calls: [afp_server_gives_directory_ids_to_files](identify.c.md#afp_server_gives_directory_ids_to_files), [afp_server_keeps_unset_ids](identify.c.md#afp_server_keeps_unset_ids), [get_parameters](midlevel.c.md#get_parameters), [set_parameters](midlevel.c.md#set_parameters)

Called by: [ml_setattr](midlevel.c.md#ml_setattr)

### ml_resolve

```c
int ml_resolve(struct afp_volume *volume, const char *path, struct ml_target *t)
```

Defined at lines 344 to 349.

Resolve a path to its parent's directory ID and its last component.

The last component comes in the cache's spelling and in the wire form.

Parameters:
* `volume`: volume of the path
* `path`: UTF-8 path
* `t`: receives the parent's ID and the component

Returns: 0, or [dir_cache_resolve()](did.c.md#dir_cache_resolve)'s or [ll_wire_name()](lowlevel.c.md#ll_wire_name)'s negative errno

Calls: [dir_cache_resolve](did.c.md#dir_cache_resolve), [ll_wire_name](lowlevel.c.md#ll_wire_name)

Called by: [ml_creat](midlevel.c.md#ml_creat), [ml_entry](midlevel.c.md#ml_entry), [ml_exchange](midlevel.c.md#ml_exchange), [ml_getxattr](midlevel.c.md#ml_getxattr), [ml_list_directory](midlevel.c.md#ml_list_directory), [ml_listxattr](midlevel.c.md#ml_listxattr), [ml_mkdir](midlevel.c.md#ml_mkdir), [ml_readlink](midlevel.c.md#ml_readlink), [ml_removexattr](midlevel.c.md#ml_removexattr), [ml_resolve_fork](midlevel.c.md#ml_resolve_fork), [ml_set_created_mode](midlevel.c.md#ml_set_created_mode), [ml_setattr](midlevel.c.md#ml_setattr), [ml_setxattr](midlevel.c.md#ml_setxattr), [ml_symlink](midlevel.c.md#ml_symlink), [process_desktop_path](../daemon/commands.c.md#process_desktop_path), [process_desktop_set_comment](../daemon/commands.c.md#process_desktop_set_comment), [rename_object](midlevel.c.md#rename_object)

Mentioned in the documentation of: [ml_resolve_fork](midlevel.c.md#ml_resolve_fork)

### ml_resolve_fork

```c
int ml_resolve_fork(struct afp_volume *volume, const char *path, struct afp_file_info *fp)
```

Defined at lines 359 to 371.

Resolve a path into an open fork's directory and names.

Parameters:
* `volume`: volume of the path
* `path`: UTF-8 path of the file
* `fp`: receives the directory, the name and the wire name

Returns: [ml_resolve()](midlevel.c.md#ml_resolve)'s result

Calls: [fork_now_named](forklist.c.md#fork_now_named), [ml_resolve](midlevel.c.md#ml_resolve)

Called by: [appledouble_open](resource.c.md#appledouble_open), [appledouble_open_meta](resource.c.md#appledouble_open_meta), [ml_open](midlevel.c.md#ml_open)

### read_entry

```c
static int read_entry(struct afp_volume *volume, const struct ml_target *t, int how, struct afp_dirent *e)
```

Defined at lines 383 to 407.

Read a resolved object's record.

Parameters:
* `volume`: volume of the object
* `t`: the resolved path
* `how`: ML_ENTRY_CACHED, ML_ENTRY_FRESH or ML_ENTRY_FORK
* `e`: receives the record

Returns: 0, -ENOENT for a name known to hold nothing, or [dir_cache_fetch()](did.c.md#dir_cache_fetch)'s error

Calls: [dir_cache_fetch](did.c.md#dir_cache_fetch), [dir_cache_lookup](did.c.md#dir_cache_lookup)

Called by: [ml_entry](midlevel.c.md#ml_entry), [ml_unlink](midlevel.c.md#ml_unlink), [rename_object](midlevel.c.md#rename_object)

### ml_entry

```c
int ml_entry(struct afp_volume *volume, const char *path, int how, struct ml_target *t, struct afp_dirent *e)
```

Defined at lines 422 to 434.

Read an object's record.

Parameters:
* `volume`: volume of the object
* `path`: UTF-8 path of the object
* `how`: ML_ENTRY_CACHED for the cache's record while its parameters hold, ML_ENTRY_FRESH for the server's, ML_ENTRY_FORK for the cache's unless it holds a resource fork
* `t`: receives the resolved path
* `e`: receives the record

Returns: 0, or a negative errno

Calls: [ml_resolve](midlevel.c.md#ml_resolve), [read_entry](midlevel.c.md#read_entry)

Called by: [appledouble_getattr](resource.c.md#appledouble_getattr), [finderinfo_entry](midlevel.c.md#finderinfo_entry), [ml_rmdir](midlevel.c.md#ml_rmdir), [ml_setattr](midlevel.c.md#ml_setattr), [ml_unlink](midlevel.c.md#ml_unlink), [read_attributes](midlevel.c.md#read_attributes), [resource_fork_entry](midlevel.c.md#resource_fork_entry)

### ml_list_directory

```c
int ml_list_directory(struct afp_volume *volume, const char *path, struct afp_listing *l)
```

Defined at lines 448 to 505.

List the directory at a UNIX path.

A listing refused under cached IDs is retried once if a fresh walk finds another parent ID; the folder's entry takes the ID its entries carry.

Parameters:
* `volume`: volume of the directory
* `path`: UTF-8 path of the directory
* `l`: the listing the entries join, zeroed by the caller; empty when the listing fails

Returns: 0, or a negative errno

Calls: [dir_cache_changes](did.c.md#dir_cache_changes), [dir_cache_fetch](did.c.md#dir_cache_fetch), [dir_cache_insert_dir](did.c.md#dir_cache_insert_dir), [dir_cache_listed](did.c.md#dir_cache_listed), [dir_cache_listed_empty](did.c.md#dir_cache_listed_empty), [dir_cache_remove](did.c.md#dir_cache_remove), [dir_cache_resolve_fresh](did.c.md#dir_cache_resolve_fresh), [ll_readdir](lowlevel.c.md#ll_readdir), [ml_resolve](midlevel.c.md#ml_resolve)

Called by: [appledouble_readdir](resource.c.md#appledouble_readdir), [ml_readdir](midlevel.c.md#ml_readdir)

### open_reading_truncated

```c
static int open_reading_truncated(struct afp_volume *volume, const char *path, int flags, struct afp_file_info *fp)
```

Defined at lines 530 to 568.

Open a file's data fork for reading and truncate the file.

A fork opened for reading cannot take a new length, so the open goes first, as the kernel's does before it truncates, and the truncation then goes through a fork opened for writing beside it, which the first fork, denying nothing, admits. A file the open made is empty and needs none. The truncation goes only to the file the open found, as the node IDs in the two opens' answers confirm; a server's open answers with one only where [afp_server_copies_files()](identify.c.md#afp_server_copies_files) holds, as [ll_open()](lowlevel.c.md#ll_open) asks for it there. A local exchange of the file between the opens clears the listed reader's ID, and after the second open both forks hold one file whatever follows. Another session's exchange in between leaves the IDs with the names and is not seen.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `flags`: open(2) flags, O_TRUNC among them
* `fp`: the resolved record, which the open fills

Returns: 0, or a negative errno: the opens' or the truncation's, -EACCES for a truncation no node ID can confirm, as the fork for reading refuses it, or -ESTALE when another file took the path in between

Calls: [afp_server_copies_files](identify.c.md#afp_server_copies_files), [ll_open](lowlevel.c.md#ll_open), [ml_close](midlevel.c.md#ml_close), [ml_ftruncate](midlevel.c.md#ml_ftruncate), [ml_open](midlevel.c.md#ml_open)

Called by: [ml_open](midlevel.c.md#ml_open)

Mentioned in the documentation of: [ml_open](midlevel.c.md#ml_open)

### ml_open

```c
int ml_open(struct afp_volume *volume, const char *path, int flags, struct afp_file_info **newfp)
```

Defined at lines 585 to 620.

Open a file's data fork, or an AppleDouble pseudo-file, at path.

An open of a fork for reading with O_TRUNC truncates the file through a second fork, as [open_reading_truncated()](midlevel.c.md#open_reading_truncated) says.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `flags`: open(2) flags
* `newfp`: receives the open record of an open that succeeds, which the caller frees after [ml_close()](midlevel.c.md#ml_close)

Returns: 0, or a negative errno: -EROFS for a write open of a read-only volume, the lookup's errno, or the open's, which for an open for reading with O_TRUNC is [open_reading_truncated()](midlevel.c.md#open_reading_truncated)'s

Calls: [appledouble_open](resource.c.md#appledouble_open), [ll_open](lowlevel.c.md#ll_open), [ml_resolve_fork](midlevel.c.md#ml_resolve_fork), [open_reading_truncated](midlevel.c.md#open_reading_truncated)

Called by: [fuse_create](../fuse/fuse_fs.c.md#fuse_create), [fuse_open](../fuse/fuse_fs.c.md#fuse_open), [ml_truncate](midlevel.c.md#ml_truncate), [open_reading_truncated](midlevel.c.md#open_reading_truncated), [process_open](../daemon/commands.c.md#process_open)

### ml_creat

```c
int ml_creat(struct afp_volume *volume, const char *path, mode_t mode, unsigned char *created)
```

Defined at lines 637 to 674.

Create a file at path with FPCreateFile, unless one exists.

A soft create leaves a file it finds; a pseudo-file needs no request.

Parameters:
* `volume`: volume of the path
* `path`: UTF-8 path of the new file
* `mode`: unused; the caller gives it with [ml_set_created_mode()](midlevel.c.md#ml_set_created_mode) after the open, so a read-only mode still writes
* `created`: set to 1 when this call made the file, or NULL

Returns: 0, -EEXIST for a file or a directory at the path, or another negative errno

Calls: [appledouble_creat](resource.c.md#appledouble_creat), [dir_cache_invalidate](did.c.md#dir_cache_invalidate), [dir_cache_remove](did.c.md#dir_cache_remove), [ll_createfile](lowlevel.c.md#ll_createfile), [ml_resolve](midlevel.c.md#ml_resolve)

Called by: [fuse_create](../fuse/fuse_fs.c.md#fuse_create), [process_creat](../daemon/commands.c.md#process_creat)

### takes_created_mode

```c
static int takes_created_mode(const struct afp_volume *volume)
```

Defined at lines 682 to 685.

Whether an object created on the volume takes the mode asked for.

Parameters:
* `volume`: volume of the object

Returns: 1 on a volume with UNIX privileges, 0 elsewhere

Called by: [ml_set_created_mode](midlevel.c.md#ml_set_created_mode), [set_created_mode](midlevel.c.md#set_created_mode)

### set_created_mode

```c
static void set_created_mode(struct afp_volume *volume, struct ml_target *t, mode_t mode)
```

Defined at lines 697 to 725.

Give a file or a directory this client created the mode asked for.

Netatalk keeps ids of -1, so the mode goes without reading them first; a mode the server cannot set stays the server's.

Parameters:
* `volume`: volume of the object
* `t`: its resolved path
* `mode`: the mode asked for

Calls: [afp_server_keeps_unset_ids](identify.c.md#afp_server_keeps_unset_ids), [dir_cache_invalidate](did.c.md#dir_cache_invalidate), [get_parameters](midlevel.c.md#get_parameters), [log_for_client](log.c.md#log_for_client), [set_parameters](midlevel.c.md#set_parameters), [takes_created_mode](midlevel.c.md#takes_created_mode)

Called by: [ml_mkdir](midlevel.c.md#ml_mkdir), [ml_set_created_mode](midlevel.c.md#ml_set_created_mode)

Mentioned in the documentation of: [ml_mkdir](midlevel.c.md#ml_mkdir), [ml_set_created_mode](midlevel.c.md#ml_set_created_mode)

### ml_set_created_mode

```c
void ml_set_created_mode(struct afp_volume *volume, const char *path, mode_t mode)
```

Defined at lines 734 to 744.

Give a file this client created the mode asked for.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `mode`: the mode asked for, as [set_created_mode()](midlevel.c.md#set_created_mode) gives it

Calls: [dir_cache_forget_dir](did.c.md#dir_cache_forget_dir), [ml_resolve](midlevel.c.md#ml_resolve), [set_created_mode](midlevel.c.md#set_created_mode), [takes_created_mode](midlevel.c.md#takes_created_mode)

Called by: [fuse_create](../fuse/fuse_fs.c.md#fuse_create), [process_creat](../daemon/commands.c.md#process_creat)

Mentioned in the documentation of: [ml_creat](midlevel.c.md#ml_creat), [process_creat](../daemon/commands.c.md#process_creat)

### ml_readdir

```c
int ml_readdir(struct afp_volume *volume, const char *path, struct afp_listing *l)
```

Defined at lines 757 to 768.

List the directory at path.

Parameters:
* `volume`: volume of the directory
* `path`: UTF-8 path of the directory
* `l`: the listing the entries join, empty before, and after a listing that fails; the caller frees it

Returns: 0, or a negative errno

Calls: [appledouble_readdir](resource.c.md#appledouble_readdir), [ml_list_directory](midlevel.c.md#ml_list_directory)

Called by: [fuse_readdir](../fuse/fuse_fs.c.md#fuse_readdir), [process_readdir](../daemon/commands.c.md#process_readdir)

### ml_read

```c
int ml_read(struct afp_volume *volume, char *buf, size_t size, off_t offset, struct afp_file_info *fp, int *eof)
```

Defined at lines 781 to 803.

Read from an open fork.

Parameters:
* `volume`: volume of the fork
* `buf`: receives the bytes
* `size`: capacity of buf
* `offset`: byte offset to read from
* `fp`: the open fork, or an AppleDouble pseudo-file
* `eof`: set to 1 when the read reaches the end of the fork

Returns: bytes read, or a negative errno

Calls: [appledouble_read](resource.c.md#appledouble_read), [ll_read](lowlevel.c.md#ll_read)

Called by: [copy_range_through_client](midlevel.c.md#copy_range_through_client), [fuse_read](../fuse/fuse_fs.c.md#fuse_read)

### ml_carries_time

```c
int ml_carries_time(const struct afp_dirent *e)
```

Defined at lines 815 to 820.

Whether a change can carry the modification time its read returned.

afpd stamps its clock on a change without a time, but would set a symlink's time on its target and store one before 1970 as one after 2068.

Parameters:
* `e`: the object's parameters as read

Returns: 1 when a change can carry e's modification time, or 0

Called by: [appledouble_write](resource.c.md#appledouble_write), [ml_setattr](midlevel.c.md#ml_setattr)

### ml_setattr

```c
int ml_setattr(struct afp_volume *vol, const char *path, unsigned int which, mode_t mode, uid_t uid, gid_t gid, time_t mtime)
```

Defined at lines 839 to 1017.

Set the mode, owner, group and modification time of an object.

A mode, owner or group equal to the object's sends no change, and one the server keeps while answering success fails with EPERM.

Parameters:
* `vol`: volume of the object
* `path`: UTF-8 path of the object
* `which`: ML_SET_MODE, ML_SET_UID, ML_SET_GID and ML_SET_MTIME
* `mode`: the mode, for ML_SET_MODE
* `uid`: the owner, for ML_SET_UID
* `gid`: the group, for ML_SET_GID
* `mtime`: the modification time, for ML_SET_MTIME

Returns: 0, or a negative errno; a time asked is set even when the privileges cannot be read, are not the session's to change, or are not the server's to set

Calls: [afp_ns_from_sec](afp_internal.h.md#afp_ns_from_sec), [afp_server_keeps_directory_modes](identify.c.md#afp_server_keeps_directory_modes), [afp_server_keeps_unset_ids](identify.c.md#afp_server_keeps_unset_ids), [appledouble_setattr](resource.c.md#appledouble_setattr), [dir_cache_forget_dir](did.c.md#dir_cache_forget_dir), [dir_cache_invalidate](did.c.md#dir_cache_invalidate), [dir_cache_remove](did.c.md#dir_cache_remove), [get_parameters](midlevel.c.md#get_parameters), [ml_carries_time](midlevel.c.md#ml_carries_time), [ml_entry](midlevel.c.md#ml_entry), [ml_resolve](midlevel.c.md#ml_resolve), [set_owner](midlevel.c.md#set_owner), [set_parameters](midlevel.c.md#set_parameters), [translate_uidgid_to_client](users.c.md#translate_uidgid_to_client)

Called by: [ml_chmod](midlevel.c.md#ml_chmod), [ml_chown](midlevel.c.md#ml_chown), [ml_utime](midlevel.c.md#ml_utime)

Mentioned in the documentation of: [ml_chmod](midlevel.c.md#ml_chmod), [ml_chown](midlevel.c.md#ml_chown), [ml_utime](midlevel.c.md#ml_utime)

### ml_chmod

```c
int ml_chmod(struct afp_volume *vol, const char *path, mode_t mode)
```

Defined at lines 1027 to 1030.

Set the mode of a file or a directory.

Parameters:
* `vol`: volume of the object
* `path`: UTF-8 path of the object
* `mode`: the mode

Returns: 0, or a negative errno, as [ml_setattr()](midlevel.c.md#ml_setattr)

Calls: [ml_setattr](midlevel.c.md#ml_setattr)

Called by: [fuse_chmod](../fuse/fuse_fs.c.md#fuse_chmod), [process_chmod](../daemon/commands.c.md#process_chmod)

### delete_errno

```c
static int delete_errno(int rc)
```

Defined at lines 1042 to 1057.

Map the answer of an FPDelete to an errno.

Parameters:
* `rc`: the answer, or the request's failure

Returns: 0 for kFPNoErr, or a positive errno: EPERM for a locked object, EBUSY for one open elsewhere, EROFS for a read-only filesystem, ENOTEMPTY for a directory with entries, EIO for an unexpected answer or a request without one, or the server's EACCES or ENOENT

Calls: [ll_answer_errno](lowlevel.c.md#ll_answer_errno)

Called by: [delete_target](midlevel.c.md#delete_target)

Mentioned in the documentation of: [delete_target](midlevel.c.md#delete_target)

### delete_target

```c
static int delete_target(struct afp_volume *vol, struct ml_target *t)
```

Defined at lines 1069 to 1074.

Delete a resolved object with FPDelete.

The cache forgets the name whatever the answer, as a refusal may come from an object other than the one its record describes.

Parameters:
* `vol`: volume of the object
* `t`: the resolved path

Returns: 0, or a negative errno, as [delete_errno()](midlevel.c.md#delete_errno) gives it

Calls: [afp_delete](proto_files.c.md#afp_delete), [delete_errno](midlevel.c.md#delete_errno), [dir_cache_remove](did.c.md#dir_cache_remove)

Called by: [ml_rmdir](midlevel.c.md#ml_rmdir), [ml_unlink](midlevel.c.md#ml_unlink)

### ml_unlink

```c
int ml_unlink(struct afp_volume *vol, const char *path)
```

Defined at lines 1091 to 1124.

Delete the file at path with FPDelete.

The type comes from the cache's record, so an empty folder another session put at the name since goes, and a full one refuses.

Parameters:
* `vol`: volume of the file
* `path`: UTF-8 path of the file

Returns: 0, or a negative errno: -EISDIR for a directory, -ENOTEMPTY for a full one a record took for a file, -ENOTDIR for a path through a file, the lookups' errno when they fail, -EROFS for a read-only filesystem, -EPERM for a locked file, -EBUSY for one open elsewhere, -EIO for an unexpected answer or a request without one

Calls: [appledouble_unlink](resource.c.md#appledouble_unlink), [delete_target](midlevel.c.md#delete_target), [ml_entry](midlevel.c.md#ml_entry), [read_entry](midlevel.c.md#read_entry)

Called by: [fuse_create](../fuse/fuse_fs.c.md#fuse_create), [fuse_unlink](../fuse/fuse_fs.c.md#fuse_unlink), [process_unlink](../daemon/commands.c.md#process_unlink)

### ml_mkdir

```c
int ml_mkdir(struct afp_volume *vol, const char *path, mode_t mode)
```

Defined at lines 1141 to 1200.

Create a directory at path with FPCreateDir.

The new directory gets the mode asked for, as [set_created_mode()](midlevel.c.md#set_created_mode) gives it.

Parameters:
* `vol`: volume of the directory
* `path`: UTF-8 path of the new directory
* `mode`: the mode asked for

Returns: 0, or a negative errno: the lookup's when it fails, -EROFS for a read-only filesystem, -EPERM for a volume without directories, -EIO for an unexpected answer or a request without one

Calls: [afp_createdir](proto_directory.c.md#afp_createdir), [appledouble_mkdir](resource.c.md#appledouble_mkdir), [dir_cache_changes](did.c.md#dir_cache_changes), [dir_cache_invalidate](did.c.md#dir_cache_invalidate), [dir_cache_made_dir](did.c.md#dir_cache_made_dir), [dir_cache_remove](did.c.md#dir_cache_remove), [ll_answer_errno](lowlevel.c.md#ll_answer_errno), [ml_resolve](midlevel.c.md#ml_resolve), [set_created_mode](midlevel.c.md#set_created_mode)

Called by: [fuse_mkdir](../fuse/fuse_fs.c.md#fuse_mkdir), [process_mkdir](../daemon/commands.c.md#process_mkdir)

### ml_close

```c
int ml_close(struct afp_volume *volume, struct afp_file_info *fp)
```

Defined at lines 1213 to 1250.

Close an open fork and take it off the volume's open-fork list.

A flush_on_close mount flushes a written fork first. A handle without a fork closes without a request. The record is the caller's to free afterwards, whatever the result.

Parameters:
* `volume`: volume of the fork
* `fp`: the open fork, or NULL

Returns: the flush's result, 0 without one, or a negative errno

Calls: [appledouble_close](resource.c.md#appledouble_close), [close_fork](forklist.c.md#close_fork), [ml_close_flush](midlevel.c.md#ml_close_flush), [remove_opened_fork](forklist.c.md#remove_opened_fork)

Called by: [fuse_release](../fuse/fuse_fs.c.md#fuse_release), [ml_truncate](midlevel.c.md#ml_truncate), [open_reading_truncated](midlevel.c.md#open_reading_truncated), [process_close](../daemon/commands.c.md#process_close), [process_open](../daemon/commands.c.md#process_open)

Mentioned in the documentation of: [ml_open](midlevel.c.md#ml_open)

### ml_fsync

```c
int ml_fsync(struct afp_volume *volume, struct afp_file_info *fp)
```

Defined at lines 1268 to 1310.

Flush an open data or resource fork to the server's disk.

From AFP 3.1 it sends FPSyncFork, and FPFlushFork below that or to a server that refuses FPSyncFork. A pseudo-file other than a resource fork has nothing to flush.

Parameters:
* `volume`: volume of the fork
* `fp`: the open fork, dirty again if the flush fails or a write lands during it

Returns: 0, -EACCES when the server denies access, or -EIO for any other failure, also for a handle without a fork

Calls: [afp_flushfork](proto_fork.c.md#afp_flushfork), [afp_syncfork](proto_fork.c.md#afp_syncfork), [afpc_dsi_transfer_wait](dsi.c.md#afpc_dsi_transfer_wait), [fork_number](forklist.c.md#fork_number), [ll_fork_changed](lowlevel.c.md#ll_fork_changed)

Called by: [fuse_fsync](../fuse/fuse_fs.c.md#fuse_fsync), [ml_close_flush](midlevel.c.md#ml_close_flush), [ml_copy_range_within](midlevel.c.md#ml_copy_range_within)

Mentioned in the documentation of: [ml_close_flush](midlevel.c.md#ml_close_flush)

### ml_close_flush

```c
int ml_close_flush(struct afp_volume *volume, struct afp_file_info *fp)
```

Defined at lines 1319 to 1327.

Flush a written fork as its file closes, on a flush_on_close mount.

Parameters:
* `volume`: volume of the fork
* `fp`: the open fork

Returns: 0 with nothing to flush, otherwise the result of [ml_fsync()](midlevel.c.md#ml_fsync)

Calls: [ml_fsync](midlevel.c.md#ml_fsync)

Called by: [appledouble_close](resource.c.md#appledouble_close), [ml_close](midlevel.c.md#ml_close), [remove_fork_list](forklist.c.md#remove_fork_list)

### ml_dirent_to_stat

```c
int ml_dirent_to_stat(struct afp_volume *volume, const struct ml_target *t, struct afp_dirent *e, struct stat *stbuf)
```

Defined at lines 1340 to 1350.

Present a resolved object's record as its attributes.

The volume's root shows the mount's time.

Parameters:
* `volume`: volume of the object
* `t`: the object's directory and name
* `e`: its record
* `stbuf`: receives the attributes

Returns: 0, or a negative errno, as [afp_dirent_to_stat()](listing.c.md#afp_dirent_to_stat) gives it

Calls: [afp_dirent_to_stat](listing.c.md#afp_dirent_to_stat), [afp_ns_from_sec](afp_internal.h.md#afp_ns_from_sec)

Called by: [appledouble_getattr](resource.c.md#appledouble_getattr), [read_attributes](midlevel.c.md#read_attributes)

### read_attributes

```c
static int read_attributes(struct afp_volume *volume, const char *path, int fresh, struct stat *stbuf, char *finderinfo)
```

Defined at lines 1368 to 1398.

Read the attributes of the object at path.

A pseudo-file's come from its file's record as [appledouble_getattr()](resource.c.md#appledouble_getattr) reads it, whatever fresh says, and show no Finder info.

Parameters:
* `volume`: volume of the object
* `path`: UTF-8 path, of a file, a directory or a pseudo-file
* `fresh`: 1 to ask the server, 0 to take the cache's record while its parameters hold
* `stbuf`: receives the attributes
* `finderinfo`: receives the 32 bytes of Finder info of the record the attributes come from, or NULL

Returns: 0, or a negative errno

Calls: [appledouble_getattr](resource.c.md#appledouble_getattr), [ml_dirent_to_stat](midlevel.c.md#ml_dirent_to_stat), [ml_entry](midlevel.c.md#ml_entry)

Called by: [ml_getattr](midlevel.c.md#ml_getattr), [ml_getattr_finderinfo](midlevel.c.md#ml_getattr_finderinfo), [ml_getattr_fresh](midlevel.c.md#ml_getattr_fresh)

### ml_getattr

```c
int ml_getattr(struct afp_volume *volume, const char *path, struct stat *stbuf)
```

Defined at lines 1409 to 1412.

Read the attributes of the object at path, from the cache while it holds them.

Parameters:
* `volume`: volume of the object
* `path`: UTF-8 path, of a file, a directory or a pseudo-file
* `stbuf`: receives the attributes

Returns: 0, or a negative errno

Calls: [read_attributes](midlevel.c.md#read_attributes)

Called by: [fuse_getattr](../fuse/fuse_fs.c.md#fuse_getattr)

Mentioned in the documentation of: [ml_getattr_fresh](midlevel.c.md#ml_getattr_fresh)

### ml_getattr_finderinfo

```c
int ml_getattr_finderinfo(struct afp_volume *volume, const char *path, struct stat *stbuf, char *finderinfo)
```

Defined at lines 1429 to 1433.

Read the attributes of the object at path and the Finder info of the record they come from, from the cache while it holds them.

A stat shows the invisible flag of the record it presents; the bytes a write sets back come from [ml_getfinderinfo()](midlevel.c.md#ml_getfinderinfo).

Parameters:
* `volume`: volume of the object
* `path`: UTF-8 path, of a file, a directory or a pseudo-file
* `stbuf`: receives the attributes
* `finderinfo`: receives the 32 bytes, all zero for a pseudo-file

Returns: 0, or a negative errno

Calls: [read_attributes](midlevel.c.md#read_attributes)

### ml_getattr_fresh

```c
int ml_getattr_fresh(struct afp_volume *volume, const char *path, struct stat *stbuf)
```

Defined at lines 1445 to 1449.

Read the attributes of a file or a directory from the server.

A pseudo-file's come from its file's record as [ml_getattr()](midlevel.c.md#ml_getattr) takes it.

Parameters:
* `volume`: volume of the object
* `path`: UTF-8 path, of a file, a directory or a pseudo-file
* `stbuf`: receives the attributes

Returns: 0, or a negative errno

Calls: [read_attributes](midlevel.c.md#read_attributes)

Called by: [process_desktop_path](../daemon/commands.c.md#process_desktop_path), [process_desktop_set_comment](../daemon/commands.c.md#process_desktop_set_comment), [process_stat](../daemon/commands.c.md#process_stat)

### ml_write

```c
int ml_write(struct afp_volume *volume, const char *data, size_t size, off_t offset, int append, struct afp_file_info *fp)
```

Defined at lines 1464 to 1494.

Write to an open fork.

Parameters:
* `volume`: volume of the fork
* `data`: bytes to write
* `size`: length of data
* `offset`: byte offset to write at
* `append`: 1 for an append, which goes to the fork's end on the server; the Finder info's and the comment's pseudo-files write at offset
* `fp`: the open fork, or an AppleDouble pseudo-file

Returns: bytes written, or a negative errno

Calls: [appledouble_write](resource.c.md#appledouble_write), [ll_write](lowlevel.c.md#ll_write)

Called by: [copy_range_through_client](midlevel.c.md#copy_range_through_client), [fuse_write](../fuse/fuse_fs.c.md#fuse_write), [process_write](../daemon/commands.c.md#process_write)

### fork_still_named

```c
static int fork_still_named(struct afp_volume *volume, const struct afp_file_info *fp, unsigned int bitmap, struct afp_dirent *params, struct ml_target *t)
```

Defined at lines 1528 to 1538.

Read the file at a fork's name and test whether it is the fork's.

FPCopyFile and FPDelete go by name, so the file there must have the node ID the fork's open reported; the copy's requests use the names read here.

Parameters:
* `volume`: volume of the fork
* `fp`: the open fork
* `bitmap`: file parameters to read, with the node ID added
* `params`: the parameters of the file at the name
* `t`: the fork's directory and names

Returns: 1 when the name holds the file fp opened, 0 otherwise

Calls: [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [fork_names](forklist.c.md#fork_names)

Called by: [copy_range_on_server](midlevel.c.md#copy_range_on_server)

### copy_lost_fork

```c
static ssize_t copy_lost_fork(struct afp_volume *volume, struct afp_file_info *fp)
```

Defined at lines 1550 to 1557.

Leave a handle without a fork.

The handle leaves the volume's open-fork list and keeps fork number 0, for which the client sends no request. Its name may hold another file now.

Parameters:
* `volume`: volume of the fork
* `fp`: the handle

Returns: -EIO

Calls: [dir_cache_remove](did.c.md#dir_cache_remove), [remove_opened_fork](forklist.c.md#remove_opened_fork)

Called by: [copy_into_destination](midlevel.c.md#copy_into_destination)

### copy_into_destination

```c
static ssize_t copy_into_destination(struct afp_volume *volume, struct afp_file_info *fp_out, struct ml_target *in, struct ml_target *out, const struct afp_dirent *src, struct afp_dirent *dst)
```

Defined at lines 1575 to 1692.

Replace the empty destination with FPCopyFile's copy and reopen it.

When the server makes no copy, the handle ends up open on an empty file at the name, its own or a new one, for the copy through the client.

Parameters:
* `volume`: volume of both forks
* `fp_out`: the destination's open data fork, reopened here
* `in`: the source's directory and names
* `out`: the destination's
* `src`: the source's parameters
* `dst`: the destination's parameters, whose mode and time the new file takes

Returns: the bytes copied, 0 when the server made no copy, or -EIO with the handle left without a fork

Calls: [add_opened_fork](forklist.c.md#add_opened_fork), [afp_copyfile](proto_files.c.md#afp_copyfile), [afp_createfile](proto_files.c.md#afp_createfile), [afp_delete](proto_files.c.md#afp_delete), [afp_ns_from_sec](afp_internal.h.md#afp_ns_from_sec), [afp_openfork](proto_fork.c.md#afp_openfork), [afp_setfiledirparms](proto_files.c.md#afp_setfiledirparms), [afpc_dsi_transfer_wait](dsi.c.md#afpc_dsi_transfer_wait), [close_fork](forklist.c.md#close_fork), [copy_lost_fork](midlevel.c.md#copy_lost_fork), [dir_cache_remove](did.c.md#dir_cache_remove), [log_for_client](log.c.md#log_for_client), [remove_opened_fork](forklist.c.md#remove_opened_fork)

Called by: [copy_range_on_server](midlevel.c.md#copy_range_on_server)

### copy_range_on_server

```c
static ssize_t copy_range_on_server(struct afp_volume *volume, struct afp_file_info *fp_in, off_t off_in, struct afp_file_info *fp_out, off_t off_out, size_t len)
```

Defined at lines 1709 to 1768.

Copy a whole data fork on the server with FPCopyFile.

Holds the volume's open_lock for writing from the check of the names until the destination's fork is reopened or lost.

Parameters:
* `volume`: volume of both forks
* `fp_in`: the source's open fork
* `off_in`: offset in the source, 0 to qualify
* `fp_out`: the destination's open fork
* `off_out`: offset in the destination, 0 to qualify
* `len`: bytes to copy, the source's whole data fork

Returns: the bytes copied, 0 with the fork open when the server made no copy, or -EIO with the handle left without a fork

Calls: [afp_server_copies_files](identify.c.md#afp_server_copies_files), [afp_server_drops_long_commands](identify.c.md#afp_server_drops_long_commands), [afp_server_is_apple](identify.c.md#afp_server_is_apple), [copy_into_destination](midlevel.c.md#copy_into_destination), [fork_still_named](midlevel.c.md#fork_still_named), [other_fork_open](forklist.c.md#other_fork_open)

Called by: [ml_copy_range_within](midlevel.c.md#ml_copy_range_within)

### copy_range_through_client

```c
static ssize_t copy_range_through_client(struct afp_volume *volume, struct afp_file_info *fp_in, off_t off_in, struct afp_file_info *fp_out, off_t off_out, size_t len)
```

Defined at lines 1784 to 1824.

Copy through the client, a read and a write per quantum.

One call copies up to sixteen quanta. The caller continues from there.

Parameters:
* `volume`: volume of both forks
* `fp_in`: the source's open fork
* `off_in`: offset in the source
* `fp_out`: the destination's open fork
* `off_out`: offset in the destination
* `len`: the cap on bytes to copy

Returns: the bytes copied if any, else the read's or the write's error, or 0 at the source's end

Calls: [ml_read](midlevel.c.md#ml_read), [ml_write](midlevel.c.md#ml_write)

Called by: [ml_copy_range_within](midlevel.c.md#ml_copy_range_within)

### ml_copy_range

```c
ssize_t ml_copy_range(struct afp_volume *volume, struct afp_file_info *fp_in, off_t off_in, struct afp_file_info *fp_out, off_t off_out, size_t len)
```

Defined at lines 1839 to 1846.

Copy up to len bytes from one open fork to another.

As [ml_copy_range_within()](midlevel.c.md#ml_copy_range_within) does, with no limit of the caller's.

Parameters:
* `volume`: volume of both forks
* `fp_in`: the source's open fork
* `off_in`: offset in the source
* `fp_out`: the destination's open fork, opened for writing
* `off_out`: offset in the destination
* `len`: the cap on bytes to copy

Returns: [ml_copy_range_within()](midlevel.c.md#ml_copy_range_within)'s result

Calls: [ml_copy_range_within](midlevel.c.md#ml_copy_range_within)

Called by: [fuse_copy_file_range](../fuse/fuse_fs.c.md#fuse_copy_file_range)

Mentioned in the documentation of: [fuse_create](../fuse/fuse_fs.c.md#fuse_create)

### ml_copy_range_within

```c
ssize_t ml_copy_range_within(struct afp_volume *volume, struct afp_file_info *fp_in, off_t off_in, struct afp_file_info *fp_out, off_t off_out, size_t len, size_t client_max)
```

Defined at lines 1865 to 1906.

Copy up to len bytes from one open fork to another, moving at most client_max of them through the client.

A qualifying whole data fork copies on the server with FPCopyFile, the rest through the client; an O_SYNC or O_DSYNC destination ends with a flush.

Parameters:
* `volume`: volume of both forks
* `fp_in`: the source's open fork
* `off_in`: offset in the source
* `fp_out`: the destination's open fork, opened for writing
* `off_out`: offset in the destination
* `len`: the cap on bytes to copy
* `client_max`: the most bytes a copy through the client moves

Returns: the bytes copied, 0 at the source's end, -EOPNOTSUPP for a pseudo-file other than a resource fork, or another negative errno

Calls: [copy_range_on_server](midlevel.c.md#copy_range_on_server), [copy_range_through_client](midlevel.c.md#copy_range_through_client), [ml_fsync](midlevel.c.md#ml_fsync)

Called by: [ml_copy_range](midlevel.c.md#ml_copy_range), [process_copy](../daemon/commands.c.md#process_copy)

Mentioned in the documentation of: [ml_copy_range](midlevel.c.md#ml_copy_range)

### restore_link_separators

```c
static void restore_link_separators(char *dest, const char *src)
```

Defined at lines 1921 to 1955.

Give a converted link target back the server's separators.

[convert_path_to_unix()](codepage.c.md#convert_path_to_unix) converts one name and turns a '/' in it into ':'. No composition takes a ':' or a '/', so the conversion keeps a valid target's ':' and '/' in their order, and the k-th ':' of dest, which stands for the k-th ':' or '/' of src, takes back the '/' it stood for. A malformed sequence can take a separator into its replacement; dest then has fewer ':' than src has separators and keeps them all.

Parameters:
* `dest`: the converted target
* `src`: the target as the server holds it

Called by: [ml_readlink](midlevel.c.md#ml_readlink)

### ml_readlink

```c
int ml_readlink(struct afp_volume *vol, const char *path, char *buf, size_t size)
```

Defined at lines 1970 to 2085.

Read the target of the symbolic link at path.

afpd reads a link's target whole, so one longer than buf fails; one whose precomposed UTF-8 form fills buf gives its last byte to the terminator.

Parameters:
* `vol`: volume of the link
* `path`: UTF-8 path of the link
* `buf`: receives the target with its terminator
* `size`: capacity of buf, at least 1

Returns: 0, or a negative errno, -ENAMETOOLONG for a size of 0 or above INT_MAX

Calls: [add_opened_fork](forklist.c.md#add_opened_fork), [afp_openfork](proto_fork.c.md#afp_openfork), [afp_read](proto_files.c.md#afp_read), [afp_readext](proto_files.c.md#afp_readext), [close_fork](forklist.c.md#close_fork), [convert_path_to_unix](codepage.c.md#convert_path_to_unix), [dir_cache_remove](did.c.md#dir_cache_remove), [fork_number](forklist.c.md#fork_number), [ll_openfork_errno](lowlevel.c.md#ll_openfork_errno), [ml_resolve](midlevel.c.md#ml_resolve), [remove_opened_fork](forklist.c.md#remove_opened_fork), [restore_link_separators](midlevel.c.md#restore_link_separators)

Called by: [fuse_readlink](../fuse/fuse_fs.c.md#fuse_readlink)

### ml_rmdir

```c
int ml_rmdir(struct afp_volume *vol, const char *path)
```

Defined at lines 2098 to 2126.

Delete the empty directory at path with FPDelete.

Parameters:
* `vol`: volume of the directory
* `path`: UTF-8 path of the directory

Returns: 0, or a negative errno: -ENOTDIR for a name that is no directory, the lookups' errno when they fail, -ENOTEMPTY for a directory with entries, -EROFS for a read-only filesystem, -EPERM for a locked directory, -EBUSY for one in use elsewhere, -EIO for an unexpected answer or a request without one

Calls: [appledouble_rmdir](resource.c.md#appledouble_rmdir), [delete_target](midlevel.c.md#delete_target), [ml_entry](midlevel.c.md#ml_entry)

Called by: [fuse_rmdir](../fuse/fuse_fs.c.md#fuse_rmdir), [process_rmdir](../daemon/commands.c.md#process_rmdir)

### ml_chown

```c
int ml_chown(struct afp_volume *vol, const char *path, uid_t uid, gid_t gid)
```

Defined at lines 2137 to 2144.

Set the owner and group of a file or a directory.

Parameters:
* `vol`: volume of the object
* `path`: UTF-8 path of the object
* `uid`: the owner, or -1 to keep it
* `gid`: the group, or -1 to keep it

Returns: 0, or a negative errno, as [ml_setattr()](midlevel.c.md#ml_setattr)

Calls: [ml_setattr](midlevel.c.md#ml_setattr)

Called by: [fuse_chown](../fuse/fuse_fs.c.md#fuse_chown)

### ml_truncate

```c
int ml_truncate(struct afp_volume *vol, const char *path, off_t offset)
```

Defined at lines 2158 to 2191.

Set the length of the file at path.

The data fork opens for writing, takes the length and closes, flushed as a write would be. The path of a resource fork sets that fork's length.

Parameters:
* `vol`: volume of the file
* `path`: UTF-8 path of the file
* `offset`: the new length

Returns: 0, or a negative errno, the open's when it fails, -EINVAL for a negative length

Calls: [appledouble_truncate](resource.c.md#appledouble_truncate), [ml_close](midlevel.c.md#ml_close), [ml_ftruncate](midlevel.c.md#ml_ftruncate), [ml_open](midlevel.c.md#ml_open)

Called by: [fuse_truncate](../fuse/fuse_fs.c.md#fuse_truncate), [process_truncate](../daemon/commands.c.md#process_truncate)

### ml_ftruncate

```c
int ml_ftruncate(struct afp_volume *vol, struct afp_file_info *fp, off_t offset)
```

Defined at lines 2205 to 2232.

Set the length of an open handle's fork or AppleDouble pseudo-file.

A fork is then dirty, as after a write; [appledouble_ftruncate()](resource.c.md#appledouble_ftruncate) sets a pseudo-file's.

Parameters:
* `vol`: volume of the fork
* `fp`: the open fork
* `offset`: the new length

Returns: 0, or a negative errno, -EIO for a handle without a fork, -EPERM for the server icon, -EINVAL for a negative length

Calls: [appledouble_ftruncate](resource.c.md#appledouble_ftruncate), [ll_setfork_size](lowlevel.c.md#ll_setfork_size)

Called by: [fuse_truncate](../fuse/fuse_fs.c.md#fuse_truncate), [ml_truncate](midlevel.c.md#ml_truncate), [ml_truncateresourcefork](midlevel.c.md#ml_truncateresourcefork), [open_reading_truncated](midlevel.c.md#open_reading_truncated), [write_resource_fork](midlevel.c.md#write_resource_fork)

### ml_utime

```c
int ml_utime(struct afp_volume *vol, const char *path, struct utimbuf *timebuf)
```

Defined at lines 2243 to 2247.

Set the modification time of a file or a directory.

Parameters:
* `vol`: volume of the object
* `path`: UTF-8 path of the object
* `timebuf`: the times, of which the modification time is set

Returns: 0, or a negative errno, as [ml_setattr()](midlevel.c.md#ml_setattr)

Calls: [ml_setattr](midlevel.c.md#ml_setattr)

Called by: [fuse_utimens](../fuse/fuse_fs.c.md#fuse_utimens), [process_utime](../daemon/commands.c.md#process_utime)

### ml_symlink

```c
int ml_symlink(struct afp_volume *vol, const char *path1, const char *path2)
```

Defined at lines 2261 to 2390.

Create a symbolic link at path2 that points to path1.

The link is a file whose data fork holds the target and whose Finder information carries type slnk and creator rhap. AFP 2 has no links.

Parameters:
* `vol`: volume of the link
* `path1`: the link's target
* `path2`: UTF-8 path of the new link

Returns: 0, or a negative errno, -ENOSYS below AFP 3

Calls: [add_opened_fork](forklist.c.md#add_opened_fork), [afp_delete](proto_files.c.md#afp_delete), [afp_openfork](proto_fork.c.md#afp_openfork), [afp_writeext](proto_files.c.md#afp_writeext), [appledouble_symlink](resource.c.md#appledouble_symlink), [close_fork](forklist.c.md#close_fork), [convert_path_to_afp_alloc](midlevel.c.md#convert_path_to_afp_alloc), [dir_cache_remove](did.c.md#dir_cache_remove), [fork_number](forklist.c.md#fork_number), [ll_createfile](lowlevel.c.md#ll_createfile), [ll_openfork_errno](lowlevel.c.md#ll_openfork_errno), [ll_write_access](lowlevel.c.md#ll_write_access), [ml_resolve](midlevel.c.md#ml_resolve), [remove_opened_fork](forklist.c.md#remove_opened_fork), [set_parameters](midlevel.c.md#set_parameters)

Called by: [fuse_symlink](../fuse/fuse_fs.c.md#fuse_symlink)

### move_errno

```c
static int move_errno(int rc)
```

Defined at lines 2400 to 2412.

Map the answer of an FPMoveAndRename to an errno.

Parameters:
* `rc`: the answer, or the request's failure

Returns: 0 for kFPNoErr, or a positive errno: EACCES for a locked object, EROFS for a name the server cannot change, or [ll_answer_errno()](lowlevel.c.md#ll_answer_errno)'s

Calls: [ll_answer_errno](lowlevel.c.md#ll_answer_errno)

Called by: [rename_object](midlevel.c.md#rename_object)

### rename_done

```c
static void rename_done(struct afp_volume *vol, const struct ml_target *from, const struct ml_target *to, unsigned int cnid, uint64_t sent)
```

Defined at lines 2425 to 2432.

Carry a rename into the open forks and the cache.

The forks go first, so a write answered meanwhile forgets the new name.

Parameters:
* `vol`: volume of the object
* `from`: the directory and name the object had
* `to`: the directory and name it has
* `cnid`: its node ID the cache held before the move, or 0
* `sent`: [dir_cache_changes()](did.c.md#dir_cache_changes) before the move was sent

Calls: [dir_cache_rename](did.c.md#dir_cache_rename), [rename_opened_forks](forklist.c.md#rename_opened_forks)

Called by: [rename_object](midlevel.c.md#rename_object)

### exchange_outcome

```c
static void exchange_outcome(struct afp_volume *vol, int rc, const struct ml_target *a, const struct ml_target *b)
```

Defined at lines 2445 to 2455.

Carry an exchange's answer into the open forks and the cache.

The names keep their node IDs over swapped contents, so every answer forgets both. The forks lose their node IDs, and swap names when done.

Parameters:
* `vol`: volume of the files
* `rc`: the exchange's answer, or its request's failure
* `a`: one file's directory and name
* `b`: the other's

Calls: [afpc_dsi_unanswered](dsi.c.md#afpc_dsi_unanswered), [dir_cache_remove](did.c.md#dir_cache_remove), [exchange_opened_forks](forklist.c.md#exchange_opened_forks)

Called by: [ml_exchange](midlevel.c.md#ml_exchange), [rename_object](midlevel.c.md#rename_object)

### rename_object

```c
static int rename_object(struct afp_volume *vol, const char *path_from, const char *path_to, int excl)
```

Defined at lines 2469 to 2634.

Rename or move a file or folder with FPMoveAndRename.

A folder destination takes the object inside it, and a file one is replaced; a rename done moves the entry and forks, any other answer forgets the names.

Parameters:
* `vol`: volume of both paths
* `path_from`: UTF-8 path of the object
* `path_to`: UTF-8 path it takes
* `excl`: 1 for an exclusive rename, which sends the move alone

Returns: 0, or a negative errno

Calls: [afp_delete](proto_files.c.md#afp_delete), [afp_exchangefiles](proto_directory.c.md#afp_exchangefiles), [afp_moveandrename](proto_directory.c.md#afp_moveandrename), [afpc_dsi_unanswered](dsi.c.md#afpc_dsi_unanswered), [dir_cache_changes](did.c.md#dir_cache_changes), [dir_cache_fetch](did.c.md#dir_cache_fetch), [dir_cache_lookup](did.c.md#dir_cache_lookup), [dir_cache_remove](did.c.md#dir_cache_remove), [exchange_outcome](midlevel.c.md#exchange_outcome), [log_for_client](log.c.md#log_for_client), [ml_resolve](midlevel.c.md#ml_resolve), [move_errno](midlevel.c.md#move_errno), [read_entry](midlevel.c.md#read_entry), [rename_done](midlevel.c.md#rename_done), [rename_opened_forks](forklist.c.md#rename_opened_forks)

Called by: [ml_rename](midlevel.c.md#ml_rename), [ml_rename_excl](midlevel.c.md#ml_rename_excl)

### ml_rename

```c
int ml_rename(struct afp_volume *vol, const char *path_from, const char *path_to)
```

Defined at lines 2644 to 2648.

Rename or move a file or folder with FPMoveAndRename.

Parameters:
* `vol`: volume of both paths
* `path_from`: UTF-8 path of the object
* `path_to`: UTF-8 path it takes

Returns: 0, or a negative errno

Calls: [rename_object](midlevel.c.md#rename_object)

Called by: [fuse_rename](../fuse/fuse_fs.c.md#fuse_rename), [process_rename](../daemon/commands.c.md#process_rename)

### ml_rename_excl

```c
int ml_rename_excl(struct afp_volume *vol, const char *path_from, const char *path_to)
```

Defined at lines 2658 to 2662.

Rename a file or folder to a name nothing holds.

Parameters:
* `vol`: volume of both paths
* `path_from`: UTF-8 path of the object
* `path_to`: UTF-8 path it takes

Returns: 0, or a negative errno: -EEXIST for a name taken

Calls: [rename_object](midlevel.c.md#rename_object)

Called by: [fuse_rename](../fuse/fuse_fs.c.md#fuse_rename)

### ml_exchange

```c
int ml_exchange(struct afp_volume *vol, const char *path_from, const char *path_to)
```

Defined at lines 2676 to 2739.

Swap two files' contents and parameters with FPExchangeFiles.

Parameters:
* `vol`: volume of both files
* `path_from`: UTF-8 path of one file
* `path_to`: UTF-8 path of the other

Returns: 0, or a negative errno: -ENOSYS where the volume or the server has no exchange, -EACCES for a read-only volume or a refusal, -EISDIR for a folder, -ENOENT for a name that holds nothing or a stale node ID, -EIO for an unexpected answer or a request without one, or a resolve's error

Calls: [afp_exchangefiles](proto_directory.c.md#afp_exchangefiles), [exchange_outcome](midlevel.c.md#exchange_outcome), [ml_resolve](midlevel.c.md#ml_resolve)

Called by: [fuse_rename](../fuse/fuse_fs.c.md#fuse_rename)

### ml_statfs

```c
int ml_statfs(struct afp_volume *vol, const char *path, struct statvfs *stat)
```

Defined at lines 2751 to 2792.

Read a volume's size and free space for statfs(2).

The file counts read 0, and a block size the server leaves 0 reads 4096.

Parameters:
* `vol`: the volume, whose stat takes the server's figures
* `path`: unused
* `stat`: receives the figures

Returns: 0, or -EIO for an error answer

Calls: [afp_getvolparms](proto_volume.c.md#afp_getvolparms)

Called by: [fuse_statfs](../fuse/fuse_fs.c.md#fuse_statfs), [process_statfs](../daemon/commands.c.md#process_statfs)

### validate_special_xattr_flags

```c
static int validate_special_xattr_flags(int flags, int exists_ret)
```

Defined at lines 2807 to 2830.

Check a set's create or replace flag against the attribute's state.

Parameters:
* `flags`: the set's flags
* `exists_ret`: the attribute's read: its length, -EFBIG for one past INT_MAX bytes, -ENOATTR for none, or another error

Returns: 0, -EINVAL for both flags, -EEXIST or -ENOATTR where the flags refuse the set, or the read's other error

Called by: [ml_setfinderinfo_flags](midlevel.c.md#ml_setfinderinfo_flags), [ml_setresourcefork_flags](midlevel.c.md#ml_setresourcefork_flags)

### validate_xattr_flags

```c
static int validate_xattr_flags(int flags)
```

Defined at lines 2838 to 2848.

Check that a set's flags are kXAttrCreate, kXAttrReplace or neither.

Parameters:
* `flags`: the flags

Returns: 0, or -EINVAL

Called by: [ml_setfinderinfo_flags](midlevel.c.md#ml_setfinderinfo_flags), [ml_setresourcefork_flags](midlevel.c.md#ml_setresourcefork_flags), [ml_setxattr](midlevel.c.md#ml_setxattr)

### append_listed_xattr_name

```c
static int append_listed_xattr_name(char *list, size_t size, size_t *used, const char *name)
```

Defined at lines 2862 to 2896.

Add a name to a listxattr(2) list, under user.

off macOS

Without a list or a size, the name is only counted.

Parameters:
* `list`: the list
* `size`: capacity of list
* `used`: the list's length, grown by the name's
* `name`: the AFP name

Returns: 0, -ENAMETOOLONG for a name past AFP_XATTR_NAME_MAX, -EOVERFLOW for a length past SIZE_MAX, or -ERANGE for a list too small

Called by: [ml_listxattr](midlevel.c.md#ml_listxattr)

### resource_fork_entry

```c
static int resource_fork_entry(struct afp_volume *volume, const char *path, int fresh, struct ml_target *t, struct afp_dirent *e)
```

Defined at lines 2911 to 2918.

Read the record of a file's resource fork.

The cache answers a length question for a file it shows without a fork; a held fork, a read, and a check before a change ask the server.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `fresh`: 1 to ask the server
* `t`: receives the resolved path
* `e`: receives the record

Returns: 0, -ENOATTR for an empty fork, or a negative errno

Calls: [ml_entry](midlevel.c.md#ml_entry)

Called by: [ml_getresourcefork](midlevel.c.md#ml_getresourcefork), [ml_removeresourcefork](midlevel.c.md#ml_removeresourcefork), [ml_setresourcefork_flags](midlevel.c.md#ml_setresourcefork_flags)

### ml_getresourcefork

```c
int ml_getresourcefork(struct afp_volume *volume, const char *path, void *value, size_t size, off_t position)
```

Defined at lines 2932 to 3002.

Read the resource fork of path, or its length.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `value`: receives the bytes, or NULL
* `size`: capacity of value; 0 asks for the length alone
* `position`: offset in the fork of the first byte read

Returns: the length or the count of bytes read, -ENOATTR for an empty fork, -EFBIG for a count past INT_MAX, -EINVAL for a NULL value with a size, or another negative errno

Calls: [appledouble_close](resource.c.md#appledouble_close), [appledouble_read](resource.c.md#appledouble_read), [fork_now_named](forklist.c.md#fork_now_named), [ll_open](lowlevel.c.md#ll_open), [resource_fork_entry](midlevel.c.md#resource_fork_entry)

Called by: [fuse_getxattr](../fuse/fuse_fs.c.md#fuse_getxattr), [ml_getxattr](midlevel.c.md#ml_getxattr), [process_metadata](../daemon/commands.c.md#process_metadata)

### write_resource_fork

```c
static int write_resource_fork(struct afp_volume *volume, const char *path, const void *value, size_t size, off_t position, int whole)
```

Defined at lines 3018 to 3075.

Write the resource fork of path.

At position 0, a write of nothing or of the whole fork leaves no tail of the old fork; a flush_on_close mount flushes the fork before the return.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `value`: bytes to write, or NULL when size is 0
* `size`: length of value
* `position`: offset in the fork to write at
* `whole`: 1 when a value at position 0 is the whole fork

Returns: 0, or a negative errno

Calls: [appledouble_close](resource.c.md#appledouble_close), [appledouble_open_meta](resource.c.md#appledouble_open_meta), [appledouble_write](resource.c.md#appledouble_write), [ml_ftruncate](midlevel.c.md#ml_ftruncate)

Called by: [ml_setresourcefork](midlevel.c.md#ml_setresourcefork), [ml_setresourcefork_flags](midlevel.c.md#ml_setresourcefork_flags)

### ml_setresourcefork

```c
int ml_setresourcefork(struct afp_volume *volume, const char *path, const void *value, size_t size, off_t position)
```

Defined at lines 3089 to 3093.

Write the resource fork of path at a position.

A write of nothing at position 0 empties the fork.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `value`: bytes to write, or NULL when size is 0
* `size`: length of value
* `position`: offset in the fork to write at

Returns: 0, or a negative errno

Calls: [write_resource_fork](midlevel.c.md#write_resource_fork)

Called by: [ml_removeresourcefork](midlevel.c.md#ml_removeresourcefork), [process_metadata](../daemon/commands.c.md#process_metadata)

### ml_setresourcefork_flags

```c
int ml_setresourcefork_flags(struct afp_volume *volume, const char *path, const void *value, size_t size, off_t position, int flags)
```

Defined at lines 3108 to 3131.

Set the resource fork of path as its extended attribute.

A value written at position 0 is the whole fork.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `value`: bytes to write, or NULL when size is 0
* `size`: length of value
* `position`: offset in the fork to write at
* `flags`: kXAttrCreate, kXAttrReplace or 0

Returns: 0, or a negative errno

Calls: [resource_fork_entry](midlevel.c.md#resource_fork_entry), [validate_special_xattr_flags](midlevel.c.md#validate_special_xattr_flags), [validate_xattr_flags](midlevel.c.md#validate_xattr_flags), [write_resource_fork](midlevel.c.md#write_resource_fork)

Called by: [fuse_setxattr](../fuse/fuse_fs.c.md#fuse_setxattr), [ml_setxattr](midlevel.c.md#ml_setxattr)

### ml_truncateresourcefork

```c
int ml_truncateresourcefork(struct afp_volume *volume, const char *path, uint64_t size)
```

Defined at lines 3144 to 3177.

Set the length of the resource fork of path.

The fork is dirty afterwards, so a flush_on_close mount flushes it before the call returns.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `size`: the new length

Returns: 0, or a negative errno

Calls: [appledouble_close](resource.c.md#appledouble_close), [appledouble_open_meta](resource.c.md#appledouble_open_meta), [ml_ftruncate](midlevel.c.md#ml_ftruncate)

Called by: [appledouble_truncate](resource.c.md#appledouble_truncate), [process_metadata](../daemon/commands.c.md#process_metadata)

### ml_removeresourcefork

```c
int ml_removeresourcefork(struct afp_volume *volume, const char *path)
```

Defined at lines 3186 to 3192.

Remove the resource fork of path, which leaves it empty.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file

Returns: 0, -ENOATTR for a fork already empty, or a negative errno

Calls: [ml_setresourcefork](midlevel.c.md#ml_setresourcefork), [resource_fork_entry](midlevel.c.md#resource_fork_entry)

Called by: [fuse_removexattr](../fuse/fuse_fs.c.md#fuse_removexattr), [ml_removexattr](midlevel.c.md#ml_removexattr), [process_metadata](../daemon/commands.c.md#process_metadata)

### finderinfo_entry

```c
static int finderinfo_entry(struct afp_volume *volume, const char *path, int fresh, struct afp_dirent *e)
```

Defined at lines 3205 to 3214.

Read the record of an object's Finder info.

Parameters:
* `volume`: volume of the object
* `path`: UTF-8 path of the object
* `fresh`: 1 to ask the server, 0 to take the cache's record while its parameters hold
* `e`: receives the record

Returns: 0, -ENOATTR when the Finder info is all zero, or a negative errno

Calls: [ml_entry](midlevel.c.md#ml_entry)

Called by: [ml_getfinderinfo](midlevel.c.md#ml_getfinderinfo), [ml_setfinderinfo_flags](midlevel.c.md#ml_setfinderinfo_flags)

### ml_getfinderinfo

```c
int ml_getfinderinfo(struct afp_volume *volume, const char *path, void *value, size_t size)
```

Defined at lines 3229 to 3255.

Read the Finder info of the object at path.

The cache answers the length; a read asks the server, as a set reads the bytes and writes them back.

Parameters:
* `volume`: volume of the object
* `path`: UTF-8 path of the object
* `value`: receives the Finder info, or NULL
* `size`: capacity of value; 0 asks for the length alone

Returns: 32, -ENOATTR when the Finder info is all zero, -ERANGE when value is too small, or another negative errno

Calls: [finderinfo_entry](midlevel.c.md#finderinfo_entry)

Called by: [fuse_getxattr](../fuse/fuse_fs.c.md#fuse_getxattr), [ml_getxattr](midlevel.c.md#ml_getxattr), [process_metadata](../daemon/commands.c.md#process_metadata)

Mentioned in the documentation of: [ml_getattr_finderinfo](midlevel.c.md#ml_getattr_finderinfo)

### ml_setfinderinfo

```c
int ml_setfinderinfo(struct afp_volume *volume, const char *path, const void *value, size_t size)
```

Defined at lines 3267 to 3301.

Set a file's Finder information as its extended attribute.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `value`: the 32 bytes
* `size`: length of value, 32

Returns: 0, or a negative errno: -EINVAL for another length, -EROFS on a read-only volume

Calls: [appledouble_close](resource.c.md#appledouble_close), [appledouble_open_meta](resource.c.md#appledouble_open_meta), [appledouble_write](resource.c.md#appledouble_write)

Called by: [ml_removefinderinfo](midlevel.c.md#ml_removefinderinfo), [ml_setfinderinfo_flags](midlevel.c.md#ml_setfinderinfo_flags), [process_metadata](../daemon/commands.c.md#process_metadata)

Mentioned in the documentation of: [ml_removefinderinfo](midlevel.c.md#ml_removefinderinfo)

### ml_setfinderinfo_flags

```c
int ml_setfinderinfo_flags(struct afp_volume *volume, const char *path, const void *value, size_t size, int flags)
```

Defined at lines 3314 to 3335.

Set the Finder info of path as setxattr(2) asks.

Parameters:
* `volume`: volume of the object
* `path`: UTF-8 path of the object
* `value`: the 32 bytes
* `size`: length of value
* `flags`: kXAttrCreate, kXAttrReplace or 0

Returns: 0, -EEXIST or -ENOATTR where the flags refuse the set, -EINVAL for flags it does not take, or another negative errno

Calls: [finderinfo_entry](midlevel.c.md#finderinfo_entry), [ml_setfinderinfo](midlevel.c.md#ml_setfinderinfo), [validate_special_xattr_flags](midlevel.c.md#validate_special_xattr_flags), [validate_xattr_flags](midlevel.c.md#validate_xattr_flags)

Called by: [fuse_setxattr](../fuse/fuse_fs.c.md#fuse_setxattr), [ml_setxattr](midlevel.c.md#ml_setxattr)

### ml_removefinderinfo

```c
int ml_removefinderinfo(struct afp_volume *volume, const char *path)
```

Defined at lines 3344 to 3349.

Clear a file's FinderInfo to 32 zero bytes.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file

Returns: [ml_setfinderinfo()](midlevel.c.md#ml_setfinderinfo)'s result

Calls: [ml_setfinderinfo](midlevel.c.md#ml_setfinderinfo)

Called by: [fuse_removexattr](../fuse/fuse_fs.c.md#fuse_removexattr), [ml_removexattr](midlevel.c.md#ml_removexattr), [process_metadata](../daemon/commands.c.md#process_metadata)

### ml_getxattr

```c
int ml_getxattr(struct afp_volume *volume, const char *path, const char *name, void *value, size_t size)
```

Defined at lines 3364 to 3480.

Read an extended attribute of a file.

Netatalk's metadata attribute reads as absent.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `name`: the attribute's name, with or without user.
* `value`: receives the value
* `size`: capacity of value, or 0 to ask the value's length

Returns: the value's length, the bytes read of the resource fork, or a negative errno

Calls: [afp_getextattr](proto_attr.c.md#afp_getextattr), [dir_cache_changes](did.c.md#dir_cache_changes), [dir_cache_get_xattr](did.c.md#dir_cache_get_xattr), [dir_cache_remove](did.c.md#dir_cache_remove), [dir_cache_set_xattr](did.c.md#dir_cache_set_xattr), [is_finderinfo_xattr](midlevel.c.md#is_finderinfo_xattr), [is_netatalk_meta_xattr](midlevel.c.md#is_netatalk_meta_xattr), [is_resourcefork_xattr](midlevel.c.md#is_resourcefork_xattr), [ml_getfinderinfo](midlevel.c.md#ml_getfinderinfo), [ml_getresourcefork](midlevel.c.md#ml_getresourcefork), [ml_resolve](midlevel.c.md#ml_resolve), [normalize_xattr_name](midlevel.c.md#normalize_xattr_name)

Called by: [fuse_getxattr](../fuse/fuse_fs.c.md#fuse_getxattr), [process_metadata](../daemon/commands.c.md#process_metadata)

### ml_setxattr

```c
int ml_setxattr(struct afp_volume *volume, const char *path, const char *name, const void *value, size_t size, int flags)
```

Defined at lines 3496 to 3597.

Set an extended attribute of a file.

Apart from the resource fork and the Finder info, a set at the root, on a volume without extended attributes or of Netatalk's metadata stores nothing.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `name`: the attribute's name, with or without user.
* `value`: the value
* `size`: length of value
* `flags`: kXAttrCreate or kXAttrReplace, or 0

Returns: 0, or a negative errno

Calls: [afp_setextattr](proto_attr.c.md#afp_setextattr), [dir_cache_forget_xattr](did.c.md#dir_cache_forget_xattr), [dir_cache_remove](did.c.md#dir_cache_remove), [is_finderinfo_xattr](midlevel.c.md#is_finderinfo_xattr), [is_netatalk_meta_xattr](midlevel.c.md#is_netatalk_meta_xattr), [is_resourcefork_xattr](midlevel.c.md#is_resourcefork_xattr), [ml_resolve](midlevel.c.md#ml_resolve), [ml_setfinderinfo_flags](midlevel.c.md#ml_setfinderinfo_flags), [ml_setresourcefork_flags](midlevel.c.md#ml_setresourcefork_flags), [normalize_xattr_name](midlevel.c.md#normalize_xattr_name), [validate_xattr_flags](midlevel.c.md#validate_xattr_flags)

Called by: [fuse_setxattr](../fuse/fuse_fs.c.md#fuse_setxattr), [process_metadata](../daemon/commands.c.md#process_metadata)

### ml_listxattr

```c
int ml_listxattr(struct afp_volume *volume, const char *path, char *list, size_t size)
```

Defined at lines 3611 to 3707.

List the extended attributes of a file.

Off macOS every name is listed under user.; Netatalk's internal attributes are left out.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `list`: receives the names, each NUL-terminated
* `size`: capacity of list, or 0 to ask the list's length

Returns: the list's length, or a negative errno

Calls: [afp_listextattr](proto_attr.c.md#afp_listextattr), [append_listed_xattr_name](midlevel.c.md#append_listed_xattr_name), [dir_cache_remove](did.c.md#dir_cache_remove), [ml_resolve](midlevel.c.md#ml_resolve)

Called by: [fuse_listxattr](../fuse/fuse_fs.c.md#fuse_listxattr), [process_metadata](../daemon/commands.c.md#process_metadata)

### ml_removexattr

```c
int ml_removexattr(struct afp_volume *volume, const char *path, const char *name)
```

Defined at lines 3722 to 3802.

Remove an extended attribute of a file.

The resource fork and the Finder info are cleared on a volume without extended attributes too.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `name`: the attribute's name, with or without user.

Returns: 0, or a negative errno: -EROFS on a read-only volume, -ENOATTR on one without extended attributes, -EACCES at the volume root and for Netatalk's metadata attribute

Calls: [afp_removeextattr](proto_attr.c.md#afp_removeextattr), [dir_cache_forget_xattr](did.c.md#dir_cache_forget_xattr), [dir_cache_remove](did.c.md#dir_cache_remove), [is_finderinfo_xattr](midlevel.c.md#is_finderinfo_xattr), [is_netatalk_meta_xattr](midlevel.c.md#is_netatalk_meta_xattr), [is_resourcefork_xattr](midlevel.c.md#is_resourcefork_xattr), [ml_removefinderinfo](midlevel.c.md#ml_removefinderinfo), [ml_removeresourcefork](midlevel.c.md#ml_removeresourcefork), [ml_resolve](midlevel.c.md#ml_resolve), [normalize_xattr_name](midlevel.c.md#normalize_xattr_name)

Called by: [fuse_removexattr](../fuse/fuse_fs.c.md#fuse_removexattr), [process_metadata](../daemon/commands.c.md#process_metadata)

# Macros

* Undocumented: `AFP_COPY_INHIBIT_ATTRIBUTES`, `AFP_COPY_OFFLOAD_MAX_BYTES`, `AFP_COPY_OFFLOAD_MIN_BYTES`, `AFP_COPY_QUANTA_PER_CALL`, `AFP_DISK_BYTES_PER_SECOND`, `min`
