---
type: C Source File
title: "lib/resource.c"
description: "The .AppleDouble pseudo-files that expose a file's metadata."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/resource.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_protocol.h](afp_protocol.h.md)
* [codepage.h](codepage.h.md)
* [compat.h](compat.h.md)
* [did.h](did.h.md)
* [dsi.h](dsi.h.md)
* [forklist.h](forklist.h.md)
* [lowlevel.h](lowlevel.h.md)
* [midlevel.h](midlevel.h.md)
* [resource.h](resource.h.md)
* System headers: `errno.h`, `fcntl.h`, `limits.h`, `stdlib.h`, `string.h`

# Functions

### extra_translate

```c
static int extra_translate(struct afp_volume *volume, const char *path, char **newpath_p)
```

Defined at lines 62 to 161.

Find the pseudo-file of the .AppleDouble view a path names.

Only a volume that shows AppleDouble files has them. A path through a .AppleDouble directory names the file or the directory beside it, whose path the caller receives and frees.

Parameters:
* `volume`: volume of the path
* `path`: UTF-8 path
* `newpath_p`: receives the path the pseudo-file stands for, or NULL

Returns: an AFP_META_* type, 0 for a path that names no pseudo-file, or -ENOMEM

Called by: [appledouble_creat](resource.c.md#appledouble_creat), [appledouble_getattr](resource.c.md#appledouble_getattr), [appledouble_mkdir](resource.c.md#appledouble_mkdir), [appledouble_open](resource.c.md#appledouble_open), [appledouble_readdir](resource.c.md#appledouble_readdir), [appledouble_readlink](resource.c.md#appledouble_readlink), [appledouble_rename](resource.c.md#appledouble_rename), [appledouble_rmdir](resource.c.md#appledouble_rmdir), [appledouble_setattr](resource.c.md#appledouble_setattr), [appledouble_symlink](resource.c.md#appledouble_symlink), [appledouble_truncate](resource.c.md#appledouble_truncate), [appledouble_unlink](resource.c.md#appledouble_unlink)

### appledouble_shadows

```c
int appledouble_shadows(const struct afp_volume *volume, const char *dir, const char *name)
```

Defined at lines 174 to 184.

Whether the AppleDouble view answers for a name in a directory.

The view's folder in every directory and the server icon in the root stand in for an object of that name the server lists.

Parameters:
* `volume`: volume of the directory
* `dir`: path of the directory
* `name`: a name listed in it

Returns: 1 when the view answers for the name, 0 otherwise

Called by: [lookup_differs](../fuse/fuse_fs.c.md#lookup_differs)

### ensure_dt_opened

```c
static int ensure_dt_opened(struct afp_volume *volume)
```

Defined at lines 194 to 214.

Open the volume's Desktop database once.

Apple's servers from OS X 10.6 have none; one refusal stands for the volume.

Parameters:
* `volume`: the volume, which keeps the reference

Returns: 0, -ENOENT for a server without the database, or -EIO

Calls: [afp_opendt](proto_desktop.c.md#afp_opendt)

Called by: [appledouble_open](resource.c.md#appledouble_open), [read_comment](resource.c.md#read_comment), [set_comment_length](resource.c.md#set_comment_length)

### read_comment

```c
static int read_comment(struct afp_volume *volume, const char *basename, unsigned int did, char *buf, size_t size)
```

Defined at lines 228 to 266.

Read a file's Finder comment.

Parameters:
* `volume`: volume of the file
* `basename`: its AFP name in did
* `did`: its directory
* `buf`: receives the comment, or NULL
* `size`: capacity of buf

Returns: the comment's length, 0 for a file without one, at most size when buf is given, or a negative errno: -ENOENT for a file that is gone or a server without a Desktop database

Calls: [afp_getcomment](proto_desktop.c.md#afp_getcomment), [ensure_dt_opened](resource.c.md#ensure_dt_opened)

Called by: [appledouble_getattr](resource.c.md#appledouble_getattr), [appledouble_read](resource.c.md#appledouble_read), [appledouble_readdir](resource.c.md#appledouble_readdir), [appledouble_write](resource.c.md#appledouble_write), [set_comment_length](resource.c.md#set_comment_length)

### set_comment_length

```c
static int set_comment_length(struct afp_volume *volume, const char *basename, unsigned int did, off_t length)
```

Defined at lines 280 to 315.

Give a file's Finder comment a length.

The comment keeps its bytes up to the length and gains NULs past its end, of which Netatalk reads back the first 128 alone.

Parameters:
* `volume`: volume of the file
* `basename`: its AFP name in did
* `did`: its directory
* `length`: the length, AFP_COMMENT_MAX at most

Returns: 0, or a negative errno: -EFBIG for a length past AFP_COMMENT_MAX

Calls: [afp_addcomment_sized](proto_desktop.c.md#afp_addcomment_sized), [ensure_dt_opened](resource.c.md#ensure_dt_opened), [ll_answer_errno](lowlevel.c.md#ll_answer_errno), [read_comment](resource.c.md#read_comment)

Called by: [appledouble_ftruncate](resource.c.md#appledouble_ftruncate), [appledouble_open](resource.c.md#appledouble_open)

### appledouble_creat

```c
int appledouble_creat(struct afp_volume *volume, const char *path, mode_t mode)
```

Defined at lines 330 to 358.

Create the AppleDouble pseudo-file at path.

A resource fork, Finder information or comment comes with its file, so the call makes no request.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path
* `mode`: unused

Returns: 1 for a resource fork, Finder information or a comment, 0 for another path, or a negative errno: -EBADF for the .AppleDouble directory, -EPERM for the server icon

Calls: [extra_translate](resource.c.md#extra_translate)

Called by: [ml_creat](midlevel.c.md#ml_creat)

### appledouble_setattr

```c
int appledouble_setattr(struct afp_volume *volume, const char *path)
```

Defined at lines 368 to 380.

Refuse a change of mode, owner or time of an AppleDouble pseudo-file.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path

Returns: 0 for a path that names no pseudo-file, -EPERM for one, or -ENOMEM

Calls: [extra_translate](resource.c.md#extra_translate)

Called by: [ml_setattr](midlevel.c.md#ml_setattr)

### appledouble_unlink

```c
int appledouble_unlink(struct afp_volume *volume, const char *path)
```

Defined at lines 390 to 402.

Refuse the deletion of an AppleDouble pseudo-file.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path

Returns: 0 for a path that names no pseudo-file, -EPERM for one, or -ENOMEM

Calls: [extra_translate](resource.c.md#extra_translate)

Called by: [ml_unlink](midlevel.c.md#ml_unlink)

### appledouble_close

```c
int appledouble_close(struct afp_volume *volume, struct afp_file_info *fp)
```

Defined at lines 416 to 460.

Close an AppleDouble pseudo-file.

Flushes a written resource fork first, on a flush_on_close mount or with FPFlushFork on an Apple server. The record then leaves the volume's open-fork list, its fork closed if it has one.

Parameters:
* `volume`: volume of the file
* `fp`: the open pseudo-file

Returns: 0 or the flush's result, -EIO when the close fails, or -EBADF for the .AppleDouble directory

Calls: [afp_flushfork](proto_fork.c.md#afp_flushfork), [afp_server_is_apple](identify.c.md#afp_server_is_apple), [close_fork](forklist.c.md#close_fork), [fork_number](forklist.c.md#fork_number), [ll_fork_changed](lowlevel.c.md#ll_fork_changed), [ml_close_flush](midlevel.c.md#ml_close_flush), [remove_opened_fork](forklist.c.md#remove_opened_fork)

Called by: [ml_close](midlevel.c.md#ml_close), [ml_getresourcefork](midlevel.c.md#ml_getresourcefork), [ml_setfinderinfo](midlevel.c.md#ml_setfinderinfo), [ml_truncateresourcefork](midlevel.c.md#ml_truncateresourcefork), [write_resource_fork](midlevel.c.md#write_resource_fork)

### appledouble_write

```c
int appledouble_write(struct afp_volume *volume, struct afp_file_info *fp, const char *data, size_t size, off_t offset, size_t *totalwritten)
```

Defined at lines 477 to 596.

Write to an AppleDouble pseudo-file.

A write changes the bytes it covers of Finder information's 32 and a comment's AFP_COMMENT_MAX, past whose first 128 Netatalk reads back none.

Parameters:
* `volume`: volume of the file
* `fp`: the pseudo-file's open record
* `data`: bytes to write
* `size`: length of data
* `offset`: byte offset to write at
* `totalwritten`: bytes written

Returns: 1 when fp is a pseudo-file's, 0 for a data fork, or a negative errno

Calls: [afp_addcomment_sized](proto_desktop.c.md#afp_addcomment_sized), [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [afp_setfiledirparms](proto_files.c.md#afp_setfiledirparms), [dir_cache_forget_dir](did.c.md#dir_cache_forget_dir), [ll_answer_errno](lowlevel.c.md#ll_answer_errno), [ll_fork_changed](lowlevel.c.md#ll_fork_changed), [ll_write](lowlevel.c.md#ll_write), [ml_carries_time](midlevel.c.md#ml_carries_time), [read_comment](resource.c.md#read_comment)

Called by: [ml_setfinderinfo](midlevel.c.md#ml_setfinderinfo), [ml_write](midlevel.c.md#ml_write), [write_resource_fork](midlevel.c.md#write_resource_fork)

### appledouble_read

```c
int appledouble_read(struct afp_volume *volume, struct afp_file_info *fp, char *buf, size_t size, off_t offset, size_t *amount_read, int *eof)
```

Defined at lines 611 to 695.

Read an AppleDouble pseudo-file.

Parameters:
* `volume`: volume of the file
* `fp`: the open pseudo-file
* `buf`: receives the bytes
* `size`: capacity of buf
* `offset`: byte offset to read from
* `amount_read`: bytes read
* `eof`: set to 1 when the read reaches the end

Returns: 1 when the read is a pseudo-file's, 0 for another file, or a negative errno

Calls: [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [ll_answer_errno](lowlevel.c.md#ll_answer_errno), [ll_read](lowlevel.c.md#ll_read), [read_comment](resource.c.md#read_comment)

Called by: [ml_getresourcefork](midlevel.c.md#ml_getresourcefork), [ml_read](midlevel.c.md#ml_read)

### appledouble_truncate

```c
int appledouble_truncate(struct afp_volume *volume, const char *path, off_t offset)
```

Defined at lines 709 to 741.

Truncate the AppleDouble pseudo-file at path.

Sets a resource fork's length. Finder information accepts the call without a request, and a comment's length goes through its open handle.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the pseudo-file
* `offset`: the new length

Returns: 1 for a resource fork or Finder information, 0 for another file or a comment, or a negative errno

Calls: [extra_translate](resource.c.md#extra_translate), [ml_truncateresourcefork](midlevel.c.md#ml_truncateresourcefork)

Called by: [ml_truncate](midlevel.c.md#ml_truncate)

### appledouble_ftruncate

```c
int appledouble_ftruncate(struct afp_volume *volume, struct afp_file_info *fp, off_t offset)
```

Defined at lines 755 to 774.

Set the length of an open AppleDouble pseudo-file.

Finder information keeps its 32 bytes without a request, and a resource fork's length is the caller's to set.

Parameters:
* `volume`: volume of the file
* `fp`: the open pseudo-file
* `offset`: the new length

Returns: 1 for a pseudo-file other than a resource fork, 0 for a fork, or a negative errno: -EPERM for the server icon

Calls: [set_comment_length](resource.c.md#set_comment_length)

Called by: [ml_ftruncate](midlevel.c.md#ml_ftruncate)

Mentioned in the documentation of: [ml_ftruncate](midlevel.c.md#ml_ftruncate)

### appledouble_open

```c
int appledouble_open(struct afp_volume *volume, const char *path, int flags, struct afp_file_info *fp)
```

Defined at lines 790 to 867.

Open the AppleDouble pseudo-file at path.

A resource fork opens as its file's fork and O_TRUNC empties a comment; Finder information and the server icon open without a request of their own.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path
* `flags`: open(2) flags
* `fp`: the record, which receives the pseudo-file's type

Returns: 1 when path is a pseudo-file's and it opened, 0 for another path, or a negative errno: -EISDIR for the .AppleDouble directory, -EPERM for a write or O_TRUNC open of the server icon

Calls: [ensure_dt_opened](resource.c.md#ensure_dt_opened), [extra_translate](resource.c.md#extra_translate), [ll_open](lowlevel.c.md#ll_open), [ml_resolve_fork](midlevel.c.md#ml_resolve_fork), [set_comment_length](resource.c.md#set_comment_length)

Called by: [ml_open](midlevel.c.md#ml_open)

### appledouble_open_meta

```c
int appledouble_open_meta(struct afp_volume *volume, const char *path, unsigned int resource, int flags, struct afp_file_info *fp)
```

Defined at lines 881 to 905.

Open a file's resource fork or Finder information by its own path.

Finder information opens without a request of its own.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path of the file
* `resource`: AFP_META_RESOURCE or AFP_META_FINDERINFO
* `flags`: open(2) flags, for a resource fork
* `fp`: receives the open record

Returns: 0, or a negative errno: the lookup's, the open's, or -EINVAL

Calls: [ll_open](lowlevel.c.md#ll_open), [ml_resolve_fork](midlevel.c.md#ml_resolve_fork)

Called by: [ml_setfinderinfo](midlevel.c.md#ml_setfinderinfo), [ml_truncateresourcefork](midlevel.c.md#ml_truncateresourcefork), [write_resource_fork](midlevel.c.md#write_resource_fork)

### appledouble_getattr

```c
int appledouble_getattr(struct afp_volume *volume, const char *path, struct stat *stbuf)
```

Defined at lines 919 to 988.

Read the attributes of the pseudo-file at path.

A pseudo-file takes its file's record, the cache's while it holds, with its own kind and size; a held resource fork is measured on the server.

Parameters:
* `volume`: volume of the path
* `path`: UTF-8 path
* `stbuf`: receives the attributes

Returns: 1 when path is a pseudo-file's, 0 for another path, or a negative errno

Calls: [afp_dirent_mode](listing.c.md#afp_dirent_mode), [afp_pseudo_file_stat](listing.c.md#afp_pseudo_file_stat), [extra_translate](resource.c.md#extra_translate), [ml_dirent_to_stat](midlevel.c.md#ml_dirent_to_stat), [ml_entry](midlevel.c.md#ml_entry), [read_comment](resource.c.md#read_comment)

Called by: [read_attributes](midlevel.c.md#read_attributes)

Mentioned in the documentation of: [read_attributes](midlevel.c.md#read_attributes)

### names_pseudo_file

```c
static int names_pseudo_file(const char *name)
```

Defined at lines 997 to 1004.

Whether a name in the view reads as a pseudo-file.

Parameters:
* `name`: a name in the .AppleDouble directory

Returns: 1 when it ends in the Finder information's or the comment's suffix, 0 otherwise

Called by: [appledouble_readdir](resource.c.md#appledouble_readdir)

### appledouble_readdir

```c
int appledouble_readdir(struct afp_volume *volume, const char *path, struct afp_listing *l)
```

Defined at lines 1018 to 1096.

List the .AppleDouble directory at path.

Every entry beside it lists its Finder information and any comment, each file a non-empty resource fork unless its name reads as a pseudo-file.

Parameters:
* `volume`: volume of the directory
* `path`: UTF-8 path
* `l`: an empty listing, which receives the entries

Returns: 1 for the .AppleDouble directory, 0 for another path, or a negative errno: -ENOTDIR for a pseudo-file

Calls: [afp_dirent_mode](listing.c.md#afp_dirent_mode), [afp_dirent_name](afp_internal.h.md#afp_dirent_name), [afp_listing_append](listing.c.md#afp_listing_append), [afp_listing_free](listing.c.md#afp_listing_free), [convert_path_to_afp](codepage.c.md#convert_path_to_afp), [extra_translate](resource.c.md#extra_translate), [ml_list_directory](midlevel.c.md#ml_list_directory), [names_pseudo_file](resource.c.md#names_pseudo_file), [read_comment](resource.c.md#read_comment)

Called by: [ml_readdir](midlevel.c.md#ml_readdir)

### appledouble_mkdir

```c
int appledouble_mkdir(struct afp_volume *volume, const char *path, mode_t mode)
```

Defined at lines 1107 to 1120.

Refuse a directory at a path of the .AppleDouble view.

Parameters:
* `volume`: volume of the directory
* `path`: UTF-8 path
* `mode`: unused

Returns: 0 for a path that names no pseudo-file, -EPERM for one, or -ENOMEM

Calls: [extra_translate](resource.c.md#extra_translate)

Called by: [ml_mkdir](midlevel.c.md#ml_mkdir)

### appledouble_readlink

```c
int appledouble_readlink(struct afp_volume *volume, const char *path, char *buf, size_t size)
```

Defined at lines 1132 to 1145.

Refuse to read an AppleDouble pseudo-file as a link.

Parameters:
* `volume`: volume of the file
* `path`: UTF-8 path
* `buf`: unused
* `size`: unused

Returns: 0 for a path that names no pseudo-file, -EPERM for one, or -ENOMEM

Calls: [extra_translate](resource.c.md#extra_translate)

### appledouble_rmdir

```c
int appledouble_rmdir(struct afp_volume *volume, const char *path)
```

Defined at lines 1155 to 1167.

Refuse the removal of a path of the .AppleDouble view.

Parameters:
* `volume`: volume of the directory
* `path`: UTF-8 path

Returns: 0 for a path that names no pseudo-file, -EPERM for one, or -ENOMEM

Calls: [extra_translate](resource.c.md#extra_translate)

Called by: [ml_rmdir](midlevel.c.md#ml_rmdir)

### appledouble_symlink

```c
int appledouble_symlink(struct afp_volume *vol, const char *path1, const char *path2)
```

Defined at lines 1178 to 1191.

Refuse a link at a path of the .AppleDouble view.

Parameters:
* `vol`: volume of the link
* `path1`: unused: a link's target is any text
* `path2`: UTF-8 path of the new link

Returns: 0 for a path that names no pseudo-file, -EPERM for one, or -ENOMEM

Calls: [extra_translate](resource.c.md#extra_translate)

Called by: [ml_symlink](midlevel.c.md#ml_symlink)

### appledouble_rename

```c
int appledouble_rename(struct afp_volume *volume, const char *path_from, const char *path_to)
```

Defined at lines 1202 to 1216.

Refuse a rename onto a path of the .AppleDouble view.

Parameters:
* `volume`: volume of the file
* `path_from`: unused
* `path_to`: UTF-8 path the file is to take

Returns: 0 for a path that names no pseudo-file, -EPERM for one, or -ENOMEM

Calls: [extra_translate](resource.c.md#extra_translate)

# Macros

* Undocumented: `AFP_COMMENT_MAX`, `appledouble`, `comment_string`, `finderinfo_string`, `min`, `servericon_string`
