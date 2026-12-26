---
type: C Source File
title: "lib/lowlevel.c"
description: "Requests on a name in a directory or on an open data or resource fork."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/lowlevel.c"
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
* [forklist.h](forklist.h.md)
* [lowlevel.h](lowlevel.h.md)
* [resource.h](resource.h.md)
* [utils.h](utils.h.md)
* System headers: `errno.h`, `fcntl.h`, `limits.h`, `stdio.h`, `stdlib.h`, `string.h`, `time.h`

# Functions

### fork_length_bit

```c
static unsigned int fork_length_bit(const struct afp_volume *volume, int resource)
```

Defined at lines 52 to 60.

The bitmap bit of a fork's length.

AFP 3 carries a length in 64 bits; AirPort Extreme 7.1.1 crashes on an AFP 3 request with the 32-bit bit.

Parameters:
* `volume`: volume of the fork
* `resource`: 1 for the resource fork, 0 for the data fork

Returns: kFPExtRsrcForkLenBit or kFPExtDataForkLenBit from AFP 3.0, the 32-bit bits before it

Called by: [afp2_fork_reaches](lowlevel.c.md#afp2_fork_reaches), [ll_entry_bitmaps](lowlevel.c.md#ll_entry_bitmaps), [ll_open](lowlevel.c.md#ll_open), [ll_setfork_size](lowlevel.c.md#ll_setfork_size)

### byte_range

```c
static int byte_range(struct afp_volume *volume, unsigned char flag, unsigned short forkid, uint64_t offset, uint64_t size)
```

Defined at lines 82 to 96.

Lock or unlock a byte range of an open fork.

Parameters:
* `volume`: volume of the fork
* `flag`: ByteRangeLock_Lock or ByteRangeLock_Unlock
* `forkid`: the open fork
* `offset`: start of the range
* `size`: bytes of the range

Returns: the server's AFP result, or [afpc_dsi_send()](dsi.c.md#afpc_dsi_send)'s error when the request fails

Calls: [afp_byterangelock](proto_fork.c.md#afp_byterangelock), [afp_byterangelockext](proto_fork.c.md#afp_byterangelockext)

Called by: [ll_handle_locking](lowlevel.c.md#ll_handle_locking), [ll_handle_unlocking](lowlevel.c.md#ll_handle_unlocking)

### ll_handle_unlocking

```c
int ll_handle_unlocking(struct afp_volume *volume, const struct afp_file_info *fp, uint64_t offset, uint64_t sizetorequest)
```

Defined at lines 107 to 117.

Unlock a byte range of an open fork.

Parameters:
* `volume`: volume of the fork
* `fp`: the open fork's record
* `offset`: start of the range
* `sizetorequest`: bytes of the range

Returns: 0, or -EIO when the server does not release the range

Calls: [byte_range](lowlevel.c.md#byte_range), [fork_number](forklist.c.md#fork_number)

Called by: [ll_write](lowlevel.c.md#ll_write)

### ll_handle_locking

```c
int ll_handle_locking(struct afp_volume *volume, const struct afp_file_info *fp, uint64_t offset, uint64_t sizetorequest)
```

Defined at lines 130 to 166.

Lock a fork's byte range, retrying while another user holds any of it.

Parameters:
* `volume`: volume of the fork
* `fp`: the open fork's record
* `offset`: start of the range
* `sizetorequest`: bytes of the range

Returns: 0, -EBUSY when the range stays held through every try, -ENOLCK when the server has no lock left, or -EIO for another answer or a request that fails

Calls: [byte_range](lowlevel.c.md#byte_range), [fork_number](forklist.c.md#fork_number)

Called by: [ll_write](lowlevel.c.md#ll_write)

### ll_fork_changed

```c
void ll_fork_changed(struct afp_volume *volume, const struct afp_file_info *fp)
```

Defined at lines 180 to 186.

Forget the cached attributes of an open fork's file.

The file's node ID finds it under names another session's rename gave it; without one, only the name its record holds is forgotten.

Parameters:
* `volume`: volume of the fork
* `fp`: the open fork

Calls: [dir_cache_invalidate](did.c.md#dir_cache_invalidate), [fork_names](forklist.c.md#fork_names)

Called by: [appledouble_close](resource.c.md#appledouble_close), [appledouble_write](resource.c.md#appledouble_write), [ll_setfork_size](lowlevel.c.md#ll_setfork_size), [ll_write](lowlevel.c.md#ll_write), [ml_fsync](midlevel.c.md#ml_fsync)

### ll_setfork_size

```c
int ll_setfork_size(struct afp_volume *volume, struct afp_file_info *fp, uint64_t size)
```

Defined at lines 199 to 242.

Set an open fork's length with FPSetForkParms.

Parameters:
* `volume`: volume of the fork
* `fp`: the open fork
* `size`: the new length

Returns: 0, or a positive errno: EFBIG for an AFP 2 length past AFP_MAX_AFP2_FILESIZE, EROFS for a read-only filesystem, EIO for an unexpected answer or a request without one, or the server's EACCES, EBUSY or ENOSPC

Calls: [afp_setforkparms](proto_fork.c.md#afp_setforkparms), [fork_length_bit](lowlevel.c.md#fork_length_bit), [fork_number](forklist.c.md#fork_number), [ll_fork_changed](lowlevel.c.md#ll_fork_changed)

Called by: [ll_open](lowlevel.c.md#ll_open), [ml_ftruncate](midlevel.c.md#ml_ftruncate)

### ll_createfile

```c
int ll_createfile(struct afp_volume *volume, unsigned int did, char *basename)
```

Defined at lines 257 to 277.

Create a file with a soft FPCreateFile.

A soft create leaves a file at the name as it is, where a hard create would empty it.

Parameters:
* `volume`: volume of the file
* `did`: directory of the file
* `basename`: AFP name of the file in did

Returns: 0 for a file this call made, -EEXIST for a name a file or a directory holds, or another negative errno

Calls: [afp_createfile](proto_files.c.md#afp_createfile), [ll_answer_errno](lowlevel.c.md#ll_answer_errno)

Called by: [ll_open](lowlevel.c.md#ll_open), [ml_creat](midlevel.c.md#ml_creat), [ml_symlink](midlevel.c.md#ml_symlink)

### ll_openfork_errno

```c
int ll_openfork_errno(int rc)
```

Defined at lines 288 to 324.

Map the answer of an FPOpenFork to an errno.

Parameters:
* `rc`: the answer, or the request's failure

Returns: 0 for kFPNoErr, or a positive errno: EACCES for a refused open, ENOENT, EPERM for a locked file, EROFS, EISDIR for a directory, EMFILE, EBUSY for a deny conflict, ETIMEDOUT for a request whose wait expired, or EIO for another answer or a failed request

Called by: [ll_open](lowlevel.c.md#ll_open), [ml_readlink](midlevel.c.md#ml_readlink), [ml_symlink](midlevel.c.md#ml_symlink)

### ll_answer_errno

```c
int ll_answer_errno(int rc)
```

Defined at lines 333 to 351.

Map an answer about a file or a directory to an errno.

Parameters:
* `rc`: the answer, or the request's failure

Returns: 0 for kFPNoErr, or a positive errno: EACCES, ENOENT, EROFS, or EIO for another answer or a request without one

Called by: [afp2_fork_reaches](lowlevel.c.md#afp2_fork_reaches), [appledouble_read](resource.c.md#appledouble_read), [appledouble_write](resource.c.md#appledouble_write), [delete_errno](midlevel.c.md#delete_errno), [get_parameters](midlevel.c.md#get_parameters), [ll_createfile](lowlevel.c.md#ll_createfile), [ll_fetch_entry](lowlevel.c.md#ll_fetch_entry), [ll_open](lowlevel.c.md#ll_open), [ml_mkdir](midlevel.c.md#ml_mkdir), [move_errno](midlevel.c.md#move_errno), [set_comment_length](resource.c.md#set_comment_length)

Mentioned in the documentation of: [get_parameters](midlevel.c.md#get_parameters), [ll_fetch_entry](lowlevel.c.md#ll_fetch_entry), [move_errno](midlevel.c.md#move_errno)

### ll_set_thread_deny_write

```c
void ll_set_thread_deny_write(int deny)
```

Defined at lines 361 to 364.

Make the calling thread's opens for writing deny other writers.

afpsld's command threads take their client's mode, as the volumes of a session are every client's.

Parameters:
* `deny`: 1 to deny other writers, 0 not

Called by: [process_command_thread](../daemon/commands.c.md#process_command_thread)

Uses file-scope variables: `thread_denies_writers`

### ll_write_access

```c
unsigned char ll_write_access(const struct afp_volume *volume)
```

Defined at lines 375 to 380.

Give the access mode of a fork that is open for writing.

The fork opens for reading and writing, and refuses other opens for writing when the volume or the calling thread asks for it.

Parameters:
* `volume`: volume of the fork

Returns: the access mode for [afp_openfork()](proto_fork.c.md#afp_openfork)

Called by: [ll_open](lowlevel.c.md#ll_open), [ml_symlink](midlevel.c.md#ml_symlink)

Uses file-scope variables: `thread_denies_writers`

Mentioned in the documentation of: [ll_open](lowlevel.c.md#ll_open)

### ll_open

```c
int ll_open(struct afp_volume *volume, const char *path, int flags, struct afp_file_info *fp)
```

Defined at lines 401 to 575.

Open the data or resource fork that fp names.

O_CREAT's soft create fails O_EXCL for a name taken; an open the server refuses removes the file it made, but for a deny conflict, which leaves it to the client that holds it open, and one finding no file forgets the name. An open for writing takes the access mode [ll_write_access()](lowlevel.c.md#ll_write_access) gives. On a volume that denies a second writer and holds another fork of the file's kind open for writing, whose release may still be on its way, an open for writing that a deny conflict refuses is tried again, as a lock is; otherwise the conflict is another client's, and the refusal is final.

Parameters:
* `volume`: volume of the file
* `path`: unused
* `flags`: open(2) flags
* `fp`: the fork to open with its directory, name, and fork type set, and the open fills in the rest

Returns: 0, or a negative errno

Calls: [add_opened_fork](forklist.c.md#add_opened_fork), [afp_delete](proto_files.c.md#afp_delete), [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [afp_openfork](proto_fork.c.md#afp_openfork), [afp_server_copies_files](identify.c.md#afp_server_copies_files), [afp_server_reports_fork_length](identify.c.md#afp_server_reports_fork_length), [close_fork](forklist.c.md#close_fork), [dir_cache_check_open](did.c.md#dir_cache_check_open), [dir_cache_invalidate](did.c.md#dir_cache_invalidate), [dir_cache_remove](did.c.md#dir_cache_remove), [fork_length_bit](lowlevel.c.md#fork_length_bit), [ll_answer_errno](lowlevel.c.md#ll_answer_errno), [ll_createfile](lowlevel.c.md#ll_createfile), [ll_openfork_errno](lowlevel.c.md#ll_openfork_errno), [ll_setfork_size](lowlevel.c.md#ll_setfork_size), [ll_write_access](lowlevel.c.md#ll_write_access), [other_writer_open](forklist.c.md#other_writer_open), [remove_opened_fork](forklist.c.md#remove_opened_fork)

Called by: [appledouble_open](resource.c.md#appledouble_open), [appledouble_open_meta](resource.c.md#appledouble_open_meta), [ml_getresourcefork](midlevel.c.md#ml_getresourcefork), [ml_open](midlevel.c.md#ml_open), [open_reading_truncated](midlevel.c.md#open_reading_truncated)

Mentioned in the documentation of: [open_reading_truncated](midlevel.c.md#open_reading_truncated)

### afp2_fork_reaches

```c
static int afp2_fork_reaches(struct afp_volume *volume, struct afp_file_info *fp, uint64_t offset)
```

Defined at lines 590 to 613.

Whether an AFP 2 fork reaches past an offset.

A held length that ends by the offset is asked again, as another client can grow the fork; afpd's 0xFFFFFFFF stands for that length or more.

Parameters:
* `volume`: volume of the fork
* `fp`: the open fork, whose directory and name the query names
* `offset`: the offset

Returns: 1 when the fork reaches past offset, 0 when it ends at or before it, or a negative errno when the query fails

Calls: [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [fork_length_bit](lowlevel.c.md#fork_length_bit), [fork_names](forklist.c.md#fork_names), [ll_answer_errno](lowlevel.c.md#ll_answer_errno)

Called by: [ll_read](lowlevel.c.md#ll_read)

### ll_read

```c
int ll_read(struct afp_volume *volume, char *buf, size_t size, off_t offset, struct afp_file_info *fp, int *eof)
```

Defined at lines 632 to 753.

Read from an open fork, a quantum per request.

Flushes the file's other dirty forks of its kind first on an Apple server. Only kFPEOFErr marks the end, or on AFP 2 the fork's length past the bound.

Parameters:
* `volume`: volume of the fork
* `buf`: receives the bytes
* `size`: capacity of buf, of which the read uses up to INT_MAX
* `offset`: byte offset to read from
* `fp`: the open fork
* `eof`: set to 1 when the read reaches the end of the fork

Returns: bytes read, or a negative errno, -EIO for a handle without a fork or a request that fails otherwise, -EOVERFLOW for an AFP 2 read that starts past AFP_MAX_AFP2_FILESIZE in a longer fork

Calls: [afp2_fork_reaches](lowlevel.c.md#afp2_fork_reaches), [afp_read](proto_files.c.md#afp_read), [afp_readext](proto_files.c.md#afp_readext), [afp_server_is_apple](identify.c.md#afp_server_is_apple), [flush_dirty_forks_for_file](forklist.c.md#flush_dirty_forks_for_file), [fork_number](forklist.c.md#fork_number), [log_for_client](log.c.md#log_for_client)

Called by: [appledouble_read](resource.c.md#appledouble_read), [ml_read](midlevel.c.md#ml_read)

### ll_entry_bitmaps

```c
static void ll_entry_bitmaps(const struct afp_volume *volume, unsigned int *filebitmap, unsigned int *dirbitmap)
```

Defined at lines 768 to 783.

The parameters a lookup and a listing read for each object.

The same bits for both, so a listing's entry fills the cache as a lookup's reply does.

Parameters:
* `volume`: volume of the objects
* `filebitmap`: receives the file bitmap
* `dirbitmap`: receives the directory bitmap

Calls: [fork_length_bit](lowlevel.c.md#fork_length_bit)

Called by: [ll_fetch_entry](lowlevel.c.md#ll_fetch_entry), [ll_readdir](lowlevel.c.md#ll_readdir)

### ll_wire_name

```c
int ll_wire_name(const struct afp_volume *volume, const char *name, char *afp_name)
```

Defined at lines 796 to 819.

Convert a name to the volume's wire form, within its limits.

Parameters:
* `volume`: volume of the name
* `name`: the name, in the UNIX form
* `afp_name`: receives the wire form, AFPC_MAX_NAME_BYTES long

Returns: 0, -EINVAL for a name the volume's encoding does not hold, a Mac Roman one past 255 bytes included, -ENAMETOOLONG for one the volume refuses or whose wire form outgrows afp_name, or -ENOMEM

Calls: [convert_path_to_afp](codepage.c.md#convert_path_to_afp), [invalid_filename](utils.c.md#invalid_filename)

Called by: [ll_fetch_entry](lowlevel.c.md#ll_fetch_entry), [ml_resolve](midlevel.c.md#ml_resolve), [next_component](did.c.md#next_component)

Mentioned in the documentation of: [ll_fetch_entry](lowlevel.c.md#ll_fetch_entry), [ml_resolve](midlevel.c.md#ml_resolve)

### ll_fetch_entry

```c
int ll_fetch_entry(struct afp_volume *volume, unsigned int parent_did, const char *name, struct afp_dirent *e)
```

Defined at lines 835 to 857.

Read one object's record with FPGetFileDirParms.

AFP 2 addresses the volume's root as a file of the volume's name in directory 1.

Parameters:
* `volume`: volume of the object
* `parent_did`: its directory
* `name`: its name, in the UNIX form
* `e`: receives the record

Returns: 0, [ll_wire_name()](lowlevel.c.md#ll_wire_name)'s error, -ENOENT for a name that holds nothing or a directory that is gone, or a negative errno, as [ll_answer_errno()](lowlevel.c.md#ll_answer_errno) gives it

Calls: [afp_getfiledirparms](proto_files.c.md#afp_getfiledirparms), [ll_answer_errno](lowlevel.c.md#ll_answer_errno), [ll_entry_bitmaps](lowlevel.c.md#ll_entry_bitmaps), [ll_wire_name](lowlevel.c.md#ll_wire_name)

Called by: [dir_cache_fetch](did.c.md#dir_cache_fetch)

Mentioned in the documentation of: [dir_cache_fetch](did.c.md#dir_cache_fetch)

### ll_readdir

```c
int ll_readdir(struct afp_volume *volume, unsigned int dirid, const char *afp_name, struct afp_listing *l)
```

Defined at lines 876 to 974.

List a directory, a page per request.

From AFP 3.1 the reply budget sizes a page, as FPEnumerateExt2 asks more than a reply holds. Pages join the cache; the last forgets what none showed.

Parameters:
* `volume`: volume of the directory
* `dirid`: the directory's parent
* `afp_name`: the directory's AFP name in dirid
* `l`: the listing the entries join, with a lookup's parameters and UNIX names, zeroed by the caller; empty when the listing fails

Returns: 0, or a negative errno: -ENOENT when dirid and afp_name name no directory the server finds, -EOVERFLOW for an AFP 2 or 3.0 folder of 65 535 entries or more, whose next page's index does not fit 16 bits, -ENOTDIR for a name that holds a file

Calls: [afp_enumerate](proto_directory.c.md#afp_enumerate), [afp_enumerateext](proto_directory.c.md#afp_enumerateext), [afp_enumerateext2](proto_directory.c.md#afp_enumerateext2), [afp_listing_drop_unnamed](listing.c.md#afp_listing_drop_unnamed), [afp_listing_free](listing.c.md#afp_listing_free), [dir_cache_changes](did.c.md#dir_cache_changes), [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_listed](did.c.md#dir_cache_listed), [dir_cache_listing](did.c.md#dir_cache_listing), [ll_entry_bitmaps](lowlevel.c.md#ll_entry_bitmaps)

Called by: [ml_list_directory](midlevel.c.md#ml_list_directory)

### ll_write

```c
int ll_write(struct afp_volume *volume, const char *data, size_t size, off_t offset, int append, struct afp_file_info *fp, size_t *totalwritten)
```

Defined at lines 1000 to 1157.

Write to an open fork, a quantum per request.

The fork is dirty after each chunk sent, as a refused or unanswered one may have landed; an append's chunks go to the server's end of the fork. A write of no bytes sends nothing. Once every chunk has landed the write succeeds, also when the server refuses the unlock: a range it still holds goes with the fork's close.

Parameters:
* `volume`: volume of the fork
* `data`: bytes to write
* `size`: length of data
* `offset`: byte offset to write at, but for an append
* `append`: 1 for an append
* `fp`: the open fork, whose recorded length grows to the write's end, an append's to the server's end
* `totalwritten`: bytes written, also when a chunk fails

Returns: 0, or a negative errno, -EFBIG for an AFP 2 write that would end past AFP_MAX_AFP2_FILESIZE, -EBUSY for a range another user keeps locked, -ENOLCK when the server has no lock left, and -EIO for a handle without a fork or for a later chunk of an append the server cut short

Calls: [afp_write](proto_files.c.md#afp_write), [afp_writeext](proto_files.c.md#afp_writeext), [fork_number](forklist.c.md#fork_number), [ll_fork_changed](lowlevel.c.md#ll_fork_changed), [ll_handle_locking](lowlevel.c.md#ll_handle_locking), [ll_handle_unlocking](lowlevel.c.md#ll_handle_unlocking), [log_for_client](log.c.md#log_for_client)

Called by: [appledouble_write](resource.c.md#appledouble_write), [ml_write](midlevel.c.md#ml_write)

# Macros

* Undocumented: `AFP_LOCK_RETRY_NSEC`, `AFP_LOCK_TRIES`

# File-scope variables

`thread_denies_writers`
