---
type: C Source File
title: "lib/listing.c"
description: "Directory listings: the records, their name pool and the stat form."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/listing.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_protocol.h](afp_protocol.h.md)
* [resource.h](resource.h.md)
* [users.h](users.h.md)
* [utils.h](utils.h.md)
* System headers: `errno.h`, `stdlib.h`, `string.h`, `sys/stat.h`

# Functions

### grown_array

```c
static void * grown_array(void *arr, uint32_t *cap, uint64_t need, size_t elem, uint32_t least)
```

Defined at lines 52 to 70.

Grow an array to hold need elements, at least doubling it.

Parameters:
* `arr`: the array, or NULL
* `cap`: its capacity in elements, updated on success
* `need`: the elements it must hold
* `elem`: bytes per element
* `least`: the smallest capacity to grow to

Returns: the grown array, or NULL without memory or for an array of more than UINT32_MAX bytes

Called by: [afp_listing_reserve](listing.c.md#afp_listing_reserve)

### afp_listing_reserve

```c
int afp_listing_reserve(struct afp_listing *l, uint32_t entries, size_t bytes)
```

Defined at lines 80 to 110. Declared in [lib/afp_internal.h](afp_internal.h.md).

Make room for more entries and name bytes.

Parameters:
* `l`: the listing
* `entries`: entries about to be added
* `bytes`: pool bytes about to be added

Returns: 0, or -ENOMEM with the listing as it was

Calls: [grown_array](listing.c.md#grown_array)

Called by: [afp_listing_append](listing.c.md#afp_listing_append), [enumerate_reply](proto_directory.c.md#enumerate_reply)

### afp_listing_append

```c
int afp_listing_append(struct afp_listing *l, const struct afp_dirent *e, const char *suffix, unsigned int kind, uint64_t size)
```

Defined at lines 125 to 147. Declared in [lib/afp_internal.h](afp_internal.h.md).

Append a copy of an entry under its name with a suffix.

The AppleDouble view lists each pseudo-file as such a copy.

Parameters:
* `l`: the listing
* `e`: the entry to copy, one of l's, whose name is in l's pool
* `suffix`: appended to the entry's name
* `kind`: the AFP_META_* kind of the copy
* `size`: the copy's size

Returns: 0, or -ENOMEM with the listing as it was

Calls: [afp_dirent_name](afp_internal.h.md#afp_dirent_name), [afp_listing_commit](listing.c.md#afp_listing_commit), [afp_listing_reserve](listing.c.md#afp_listing_reserve)

Called by: [appledouble_readdir](resource.c.md#appledouble_readdir)

### afp_listing_commit

```c
void afp_listing_commit(struct afp_listing *l)
```

Defined at lines 157 to 162. Declared in [lib/afp_internal.h](afp_internal.h.md).

Commit the record at the listing's end, named at its pool's end.

The producer wrote the record at entries[count] and the name, terminated, at pool + pool_used, within what it reserved.

Parameters:
* `l`: the listing

Called by: [afp_listing_append](listing.c.md#afp_listing_append), [enumerate_reply](proto_directory.c.md#enumerate_reply)

### afp_listing_drop_unnamed

```c
void afp_listing_drop_unnamed(struct afp_listing *l)
```

Defined at lines 172 to 183. Declared in [lib/afp_internal.h](afp_internal.h.md).

Drop the entries whose name decodes to nothing.

The kernel fails a page that holds an empty name, with the entries after it.

Parameters:
* `l`: the listing

Calls: [afp_dirent_name](afp_internal.h.md#afp_dirent_name)

Called by: [ll_readdir](lowlevel.c.md#ll_readdir)

### afp_listing_free

```c
void afp_listing_free(struct afp_listing *l)
```

Defined at lines 190 to 195. Declared in [lib/afp_internal.h](afp_internal.h.md).

Free a listing's arrays and leave it empty.

Parameters:
* `l`: the listing

Called by: [appledouble_readdir](resource.c.md#appledouble_readdir), [fuse_releasedir](../fuse/fuse_fs.c.md#fuse_releasedir), [ll_readdir](lowlevel.c.md#ll_readdir), [process_readdir](../daemon/commands.c.md#process_readdir)

### afp_dirent_time

```c
struct timespec afp_dirent_time(const struct afp_volume *volume, const struct afp_dirent *e, uint32_t bit, int64_t ns)
```

Defined at lines 207 to 229. Declared in [lib/afp_internal.h](afp_internal.h.md).

Read a record's date as a timespec.

Parameters:
* `volume`: volume of the entry
* `e`: the record
* `bit`: the date's bitmap bit
* `ns`: the date

Returns: the date, or the connection's time for one the server reports unset

Calls: [afp_sec_from_ns](afp_internal.h.md#afp_sec_from_ns)

Called by: [afp_dirent_to_stat](listing.c.md#afp_dirent_to_stat), [process_desktop_code](../daemon/commands.c.md#process_desktop_code)

### blocks_of

```c
static blkcnt_t blocks_of(off_t size)
```

Defined at lines 237 to 240.

The 512-byte blocks a length takes.

Parameters:
* `size`: the length

Returns: the blocks, a partly used last one counted

Called by: [afp_dirent_to_stat](listing.c.md#afp_dirent_to_stat), [afp_pseudo_file_stat](listing.c.md#afp_pseudo_file_stat)

### afp_pseudo_file_stat

```c
void afp_pseudo_file_stat(struct stat *stbuf, off_t size)
```

Defined at lines 251 to 257. Declared in [lib/afp_internal.h](afp_internal.h.md).

Make an object's attributes those of a pseudo-file over it.

The AppleDouble view shows one for each entry's Finder information and comment, and one for the server icon.

Parameters:
* `stbuf`: the object's attributes, made the pseudo-file's
* `size`: the pseudo-file's length

Calls: [blocks_of](listing.c.md#blocks_of)

Called by: [appledouble_getattr](resource.c.md#appledouble_getattr)

### afp_dirent_mode

```c
mode_t afp_dirent_mode(const struct afp_dirent *e)
```

Defined at lines 267 to 281. Declared in [lib/afp_internal.h](afp_internal.h.md).

The mode a record shows.

Parameters:
* `e`: the record

Returns: its UNIX mode when the server sent a nonzero one, else 0700 for a directory and 0600 for a file; a pseudo-file's is a regular file's with its object's permissions

Called by: [afp_dirent_to_stat](listing.c.md#afp_dirent_to_stat), [appledouble_getattr](resource.c.md#appledouble_getattr), [appledouble_readdir](resource.c.md#appledouble_readdir), [fuse_readdir](../fuse/fuse_fs.c.md#fuse_readdir)

### afp_dirent_to_stat

```c
int afp_dirent_to_stat(struct afp_volume *volume, const struct afp_dirent *e, struct stat *stbuf)
```

Defined at lines 293 to 347. Declared in [lib/afp_internal.h](afp_internal.h.md).

Present a record as a struct stat.

A directory's size is the one Mac OS X 10.2 showed.

Parameters:
* `volume`: volume of the entry
* `e`: the record
* `stbuf`: receives the attributes, cleared first

Returns: 0, or -EIO when the id mapping cannot express the owner

Calls: [afp_dirent_mode](listing.c.md#afp_dirent_mode), [afp_dirent_time](listing.c.md#afp_dirent_time), [blocks_of](listing.c.md#blocks_of), [translate_uidgid_to_client](users.c.md#translate_uidgid_to_client)

Called by: [fuse_readdir](../fuse/fuse_fs.c.md#fuse_readdir), [ml_dirent_to_stat](midlevel.c.md#ml_dirent_to_stat), [process_readdir](../daemon/commands.c.md#process_readdir)

Mentioned in the documentation of: [ml_dirent_to_stat](midlevel.c.md#ml_dirent_to_stat)

# Macros

* Undocumented: `AFP_LISTING_MIN_ENTRIES`
