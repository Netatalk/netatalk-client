---
type: C Source File
title: "lib/forklist.c"
description: "A volume's list of open forks, and the flushes and checks it serves."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/forklist.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [dsi.h](dsi.h.md)
* [forklist.h](forklist.h.md)
* [midlevel.h](midlevel.h.md)
* [utils.h](utils.h.md)
* System headers: `pthread.h`, `stdio.h`, `stdlib.h`, `string.h`

# Functions

### names_file

```c
static int names_file(const struct afp_file_info *p, unsigned int did, const char *basename)
```

Defined at lines 47 to 51.

Test whether an open fork's record names a file.

Parameters:
* `p`: the open fork's record
* `did`: directory of the file
* `basename`: AFP name of the file in did

Returns: 1 when the record names that file, 0 otherwise

Called by: [exchange_opened_forks](forklist.c.md#exchange_opened_forks), [flush_dirty_forks_for_file](forklist.c.md#flush_dirty_forks_for_file), [fork_of_file_open](forklist.c.md#fork_of_file_open), [rename_opened_forks](forklist.c.md#rename_opened_forks)

### add_opened_fork

```c
int add_opened_fork(struct afp_volume *volume, struct afp_file_info *fp)
```

Defined at lines 63 to 82.

Put an open fork on the volume's list, counting it if writable.

A reconnect into a new session between the open and this call missed the record in [forget_open_forks()](forklist.c.md#forget_open_forks), so it is left here without its fork.

Parameters:
* `volume`: volume of the fork
* `fp`: the fork's record

Returns: 0, or -1 for a fork of a session that has ended

Calls: [afp_server_session_generation](afp_internal.h.md#afp_server_session_generation)

Called by: [copy_into_destination](midlevel.c.md#copy_into_destination), [ll_open](lowlevel.c.md#ll_open), [ml_readlink](midlevel.c.md#ml_readlink), [ml_symlink](midlevel.c.md#ml_symlink)

### remove_opened_fork

```c
void remove_opened_fork(struct afp_volume *volume, struct afp_file_info *fp)
```

Defined at lines 90 to 116.

Take an open fork off the volume's list and its writable count.

Parameters:
* `volume`: volume of the fork
* `fp`: the fork's record, if the list holds it

Called by: [appledouble_close](resource.c.md#appledouble_close), [copy_into_destination](midlevel.c.md#copy_into_destination), [copy_lost_fork](midlevel.c.md#copy_lost_fork), [ll_open](lowlevel.c.md#ll_open), [ml_close](midlevel.c.md#ml_close), [ml_readlink](midlevel.c.md#ml_readlink), [ml_symlink](midlevel.c.md#ml_symlink)

### flush_dirty_forks_for_file

```c
void flush_dirty_forks_for_file(struct afp_volume *volume, struct afp_file_info *fp)
```

Defined at lines 127 to 212.

Flush the file's other written forks of fp's kind with FPFlushFork.

Runs before a read for Apple servers, Time Capsule included, while a writable fork is open; a fork whose flush fails is dirty again.

Parameters:
* `volume`: volume of the file
* `fp`: the fork about to be read

Calls: [afp_flushfork](proto_fork.c.md#afp_flushfork), [afpc_dsi_fork](dsi.c.md#afpc_dsi_fork), [log_for_client](log.c.md#log_for_client), [names_file](forklist.c.md#names_file)

Called by: [ll_read](lowlevel.c.md#ll_read)

### fork_of_file_open

```c
static int fork_of_file_open(struct afp_volume *volume, struct afp_file_info *fp, int writer)
```

Defined at lines 223 to 240.

Test whether another open fork of the client names fp's file.

Parameters:
* `volume`: volume of the file
* `fp`: the open fork
* `writer`: 1 to count only a fork of fp's kind open for writing

Returns: 1 when another record on the volume's open-fork list names the file, 0 otherwise

Calls: [names_file](forklist.c.md#names_file)

Called by: [other_fork_open](forklist.c.md#other_fork_open), [other_writer_open](forklist.c.md#other_writer_open)

### other_fork_open

```c
int other_fork_open(struct afp_volume *volume, struct afp_file_info *fp)
```

Defined at lines 250 to 253.

Test whether another open fork of the client names fp's file.

Parameters:
* `volume`: volume of the file
* `fp`: the open fork

Returns: 1 when another record on the volume's open-fork list names the file, 0 otherwise

Calls: [fork_of_file_open](forklist.c.md#fork_of_file_open)

Called by: [copy_range_on_server](midlevel.c.md#copy_range_on_server)

### other_writer_open

```c
int other_writer_open(struct afp_volume *volume, struct afp_file_info *fp)
```

Defined at lines 265 to 268.

Test whether another fork of fp's file and kind is open for writing.

Such a fork is the one that can hold a deny-write mode.

Parameters:
* `volume`: volume of the file
* `fp`: the fork

Returns: 1 when another record on the volume's open-fork list is such a fork, 0 otherwise

Calls: [fork_of_file_open](forklist.c.md#fork_of_file_open)

Called by: [ll_open](lowlevel.c.md#ll_open)

### fork_is_listed

```c
int fork_is_listed(struct afp_volume *volume, const struct afp_file_info *fp)
```

Defined at lines 277 to 293.

Whether a record is on a volume's open-fork list.

Parameters:
* `volume`: the volume
* `fp`: the record

Returns: 1 when listed, 0 when not

Called by: [get_file_handle](../daemon/commands.c.md#get_file_handle), [handle_owns_record](../daemon/commands.c.md#handle_owns_record)

### forget_open_forks

```c
void forget_open_forks(struct afp_volume *volume)
```

Defined at lines 303 to 319.

Forget the volume's forks as a reconnect starts a new session.

The new session may give their numbers to other files. A record left without its fork fails reads and writes with EIO; its owner still frees it.

Parameters:
* `volume`: the volume

Called by: [reconnect_held](afp.c.md#reconnect_held)

Mentioned in the documentation of: [add_opened_fork](forklist.c.md#add_opened_fork)

### forget_unclosed_forks

```c
void forget_unclosed_forks(struct afp_server *server)
```

Defined at lines 326 to 333.

Forget the closes kept for a session a reconnect has replaced.

Parameters:
* `server`: the server

Called by: [reconnect_held](afp.c.md#reconnect_held)

### fork_number

```c
unsigned short fork_number(const struct afp_volume *volume, const struct afp_file_info *fp)
```

Defined at lines 342 to 347.

An open fork's number, tying the thread's next request to its session.

Parameters:
* `volume`: volume of the fork
* `fp`: the fork's record

Returns: the fork's number

Calls: [afpc_dsi_fork](dsi.c.md#afpc_dsi_fork)

Called by: [appledouble_close](resource.c.md#appledouble_close), [ll_handle_locking](lowlevel.c.md#ll_handle_locking), [ll_handle_unlocking](lowlevel.c.md#ll_handle_unlocking), [ll_read](lowlevel.c.md#ll_read), [ll_setfork_size](lowlevel.c.md#ll_setfork_size), [ll_write](lowlevel.c.md#ll_write), [ml_fsync](midlevel.c.md#ml_fsync), [ml_readlink](midlevel.c.md#ml_readlink), [ml_symlink](midlevel.c.md#ml_symlink)

### keep_unclosed_fork

```c
static void keep_unclosed_fork(struct afp_server *server, unsigned short forkid, unsigned int session)
```

Defined at lines 356 to 375.

Keep a fork whose close never left, unless its session has ended.

Parameters:
* `server`: server of the fork's session
* `forkid`: the fork's number
* `session`: the session generation that gave it

Calls: [afp_server_session_generation](afp_internal.h.md#afp_server_session_generation)

Called by: [close_fork](forklist.c.md#close_fork), [close_unclosed_forks](forklist.c.md#close_unclosed_forks)

### close_unclosed_forks

```c
void close_unclosed_forks(struct afp_server *server)
```

Defined at lines 385 to 411.

Close the forks whose close never left, each in its session.

A close that again does not leave keeps its fork and the ones after it, as the session is still away.

Parameters:
* `server`: the server

Calls: [afp_closefork](proto_fork.c.md#afp_closefork), [afpc_dsi_fork](dsi.c.md#afpc_dsi_fork), [afpc_dsi_fork_unsent](dsi.c.md#afpc_dsi_fork_unsent), [keep_unclosed_fork](forklist.c.md#keep_unclosed_fork)

Called by: [afp_server_reconnect](afp.c.md#afp_server_reconnect), [afp_server_restart](afp.c.md#afp_server_restart), [close_fork](forklist.c.md#close_fork), [remove_fork_list](forklist.c.md#remove_fork_list)

### close_fork

```c
int close_fork(struct afp_volume *volume, const struct afp_file_info *fp)
```

Defined at lines 423 to 441.

Close an open fork, keeping it for later if the close never leaves.

An unsent close leaves the fork open in a session a reconnect may continue; an unanswered one may have closed it and freed its number, so is not kept.

Parameters:
* `volume`: volume of the fork
* `fp`: the fork's record

Returns: [afp_closefork()](proto_fork.c.md#afp_closefork)'s result

Calls: [afp_closefork](proto_fork.c.md#afp_closefork), [afp_server_reconnect_is_in_progress](afp_internal.h.md#afp_server_reconnect_is_in_progress), [afpc_dsi_fork](dsi.c.md#afpc_dsi_fork), [afpc_dsi_fork_unsent](dsi.c.md#afpc_dsi_fork_unsent), [close_unclosed_forks](forklist.c.md#close_unclosed_forks), [keep_unclosed_fork](forklist.c.md#keep_unclosed_fork)

Called by: [appledouble_close](resource.c.md#appledouble_close), [copy_into_destination](midlevel.c.md#copy_into_destination), [ll_open](lowlevel.c.md#ll_open), [ml_close](midlevel.c.md#ml_close), [ml_readlink](midlevel.c.md#ml_readlink), [ml_symlink](midlevel.c.md#ml_symlink), [remove_fork_list](forklist.c.md#remove_fork_list)

### fork_now_named

```c
void fork_now_named(struct afp_file_info *fp, const struct ml_target *t)
```

Defined at lines 449 to 454.

Give an open fork's record the directory and names of a resolved path.

Parameters:
* `fp`: the record
* `t`: the resolved path

Called by: [exchange_opened_forks](forklist.c.md#exchange_opened_forks), [ml_getresourcefork](midlevel.c.md#ml_getresourcefork), [ml_resolve_fork](midlevel.c.md#ml_resolve_fork), [rename_opened_forks](forklist.c.md#rename_opened_forks)

### fork_names

```c
unsigned int fork_names(struct afp_volume *volume, const struct afp_file_info *fp, struct ml_target *t)
```

Defined at lines 467 to 478.

Copy an open fork's directory, names and node ID.

A rename or an exchange rewrites them under the list's lock, so every reader of a listed fork copies them here.

Parameters:
* `volume`: volume of the fork
* `fp`: the open fork
* `t`: its directory and names

Returns: the node ID its record holds, or 0

Called by: [afp2_fork_reaches](lowlevel.c.md#afp2_fork_reaches), [fork_still_named](midlevel.c.md#fork_still_named), [ll_fork_changed](lowlevel.c.md#ll_fork_changed)

### afp_open_lock_init

```c
void afp_open_lock_init(pthread_rwlock_t *lock)
```

Defined at lines 488 to 498.

Initialize a volume's open lock, writers ahead of new readers.

glibc's default lets readers pass a waiting writer, which opens would starve; the preference is safe as no reader holds the lock twice.

Parameters:
* `lock`: the lock

Called by: [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply)

### rename_opened_forks

```c
void rename_opened_forks(struct afp_volume *volume, const struct ml_target *from, const struct ml_target *to)
```

Defined at lines 510 to 524.

Carry a renamed file's open forks to its new directory and name.

The caller holds the volume's open lock for writing from before its request, so every fork opened before the rename is listed.

Parameters:
* `volume`: volume of the file
* `from`: the directory and name the forks' records hold
* `to`: the directory and name the file has

Calls: [fork_now_named](forklist.c.md#fork_now_named), [names_file](forklist.c.md#names_file)

Called by: [rename_done](midlevel.c.md#rename_done), [rename_object](midlevel.c.md#rename_object)

### exchange_opened_forks

```c
void exchange_opened_forks(struct afp_volume *volume, const struct ml_target *a, const struct ml_target *b, int done)
```

Defined at lines 537 to 561.

Carry an exchange of two files into their open forks.

The names keep their node IDs over swapped contents, so a fork keeps none, and a done exchange swaps the forks' names. The caller write-locks open_lock.

Parameters:
* `volume`: volume of the files
* `a`: one file's directory and name
* `b`: the other's
* `done`: 1 when the server answered that it swapped them

Calls: [fork_now_named](forklist.c.md#fork_now_named), [names_file](forklist.c.md#names_file)

Called by: [exchange_outcome](midlevel.c.md#exchange_outcome)

### remove_fork_list

```c
void remove_fork_list(struct afp_volume *volume)
```

Defined at lines 571 to 588.

Close and free every fork still open on the volume, at unmount.

Taking the list whole first frees every record even if a close reconnects; an unsent close keeps its fork, as the session may outlive the volume.

Parameters:
* `volume`: volume to unmount

Calls: [close_fork](forklist.c.md#close_fork), [close_unclosed_forks](forklist.c.md#close_unclosed_forks), [ml_close_flush](midlevel.c.md#ml_close_flush)

Called by: [afp_detach_volume](afp.c.md#afp_detach_volume)

# Types

### struct dirty_fork_record

Defined at line 33.
* `unsigned short forkid`
* `unsigned int session`
* `unsigned int resource`
