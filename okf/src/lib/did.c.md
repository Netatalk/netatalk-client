---
type: C Source File
title: "lib/did.c"
description: "The directory cache: objects and absences by directory and name."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/did.c"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [afp_internal.h](afp_internal.h.md)
* [afp_protocol.h](afp_protocol.h.md)
* [codepage.h](codepage.h.md)
* [did.h](did.h.md)
* [lowlevel.h](lowlevel.h.md)
* [resource.h](resource.h.md)
* System headers: `errno.h`, `stdlib.h`, `string.h`, `time.h`

# Functions

### clear_xattr

```c
static void clear_xattr(struct dir_cache_entry *entry)
```

Defined at lines 75 to 83.

Free an entry's attribute value.

Parameters:
* `entry`: the entry

Called by: [dir_cache_forget_xattr](did.c.md#dir_cache_forget_xattr), [dir_cache_get_xattr](did.c.md#dir_cache_get_xattr), [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_insert_negative](did.c.md#dir_cache_insert_negative), [dir_cache_set_xattr](did.c.md#dir_cache_set_xattr), [drop](did.c.md#drop), [invalidate_cnid](did.c.md#invalidate_cnid), [stamp_name](did.c.md#stamp_name), [store](did.c.md#store)

### clock_now

```c
static time_t clock_now(void)
```

Defined at lines 92 to 104.

The lives' clock, which no step of the wall clock moves.

Linux's CLOCK_BOOTTIME counts a suspend; FreeBSD's stops in one.

Returns: CLOCK_BOOTTIME's seconds where defined, else CLOCK_MONOTONIC's

Called by: [dir_cache_init](did.c.md#dir_cache_init)

### wall_now

```c
static time_t wall_now(void)
```

Defined at lines 111 to 114.

The wall clock an object's age is measured on.

Returns: time(2)

Called by: [dir_cache_init](did.c.md#dir_cache_init)

### count_change

```c
static uint64_t count_change(struct dir_cache *c)
```

Defined at lines 125 to 128.

Count a change, under the write lock, or number a request.

A request takes its number without the lock, so one count orders the changes and the requests.

Parameters:
* `c`: the cache

Returns: the number

Called by: [dir_cache_changes](did.c.md#dir_cache_changes), [dir_cache_forget_path](did.c.md#dir_cache_forget_path), [dir_cache_forget_xattr](did.c.md#dir_cache_forget_xattr), [dir_cache_listed](did.c.md#dir_cache_listed), [dir_cache_listed_empty](did.c.md#dir_cache_listed_empty), [dir_cache_purge](did.c.md#dir_cache_purge), [drop_child_folders](did.c.md#drop_child_folders), [invalidate_cnid](did.c.md#invalidate_cnid), [remove_name](did.c.md#remove_name), [stamp_name](did.c.md#stamp_name)

### hash_name

```c
static uint32_t hash_name(unsigned int parent_did, const char *name, size_t len)
```

Defined at lines 138 to 155.

FNV-1a over the parent's ID and the name.

Parameters:
* `parent_did`: the directory's ID
* `name`: the name
* `len`: its length

Returns: the hash

Called by: [find](did.c.md#find), [find_or_make](did.c.md#find_or_make), [lookup_at](did.c.md#lookup_at)

Mentioned in the documentation of: [find_name](did.c.md#find_name), [make](did.c.md#make)

### dir_cache_init

```c
void dir_cache_init(struct afp_volume *volume)
```

Defined at lines 162 to 170.

Set up a volume's cache, empty.

Parameters:
* `volume`: the volume

Calls: [clock_now](did.c.md#clock_now), [wall_now](did.c.md#wall_now)

Called by: [afp_getsrvrparms_reply](proto_server.c.md#afp_getsrvrparms_reply)

### make_tables

```c
static int make_tables(struct dir_cache *c)
```

Defined at lines 178 to 206.

Make the three tables at the first insert.

Parameters:
* `c`: the cache

Returns: 0, or -ENOMEM

Called by: [make](did.c.md#make)

### find_name

```c
static struct dir_cache_entry * find_name(const struct dir_cache *c, unsigned int parent_did, const char *name, size_t len, uint32_t hash)
```

Defined at lines 218 to 236.

Find a name's entry.

Parameters:
* `c`: the cache
* `parent_did`: the directory's ID
* `name`: the name
* `len`: its length
* `hash`: [hash_name()](did.c.md#hash_name) of the two

Returns: the entry, or NULL

Called by: [find](did.c.md#find), [find_or_make](did.c.md#find_or_make), [lookup_at](did.c.md#lookup_at)

### find

```c
static struct dir_cache_entry * find(const struct dir_cache *c, unsigned int parent_did, const char *name)
```

Defined at lines 246 to 252.

Find a name's entry by the name alone.

Parameters:
* `c`: the cache
* `parent_did`: the directory's ID
* `name`: the name

Returns: the entry, or NULL

Calls: [find_name](did.c.md#find_name), [hash_name](did.c.md#hash_name)

Called by: [dir_cache_check_open](did.c.md#dir_cache_check_open), [dir_cache_forget_path](did.c.md#dir_cache_forget_path), [dir_cache_get_xattr](did.c.md#dir_cache_get_xattr), [dir_cache_insert_dir](did.c.md#dir_cache_insert_dir), [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_insert_negative](did.c.md#dir_cache_insert_negative), [dir_cache_listed_empty](did.c.md#dir_cache_listed_empty), [dir_cache_rename](did.c.md#dir_cache_rename), [dir_cache_set_xattr](did.c.md#dir_cache_set_xattr), [dir_cache_upsert](did.c.md#dir_cache_upsert), [remove_name](did.c.md#remove_name)

### link_cnid

```c
static void link_cnid(struct dir_cache *c, struct dir_cache_entry *entry)
```

Defined at lines 260 to 266.

Put an entry on its node ID's chain.

Parameters:
* `c`: the cache
* `entry`: the entry

Called by: [store](did.c.md#store)

### unlink_cnid

```c
static void unlink_cnid(struct dir_cache *c, struct dir_cache_entry *entry)
```

Defined at lines 274 to 289.

Take an entry off its node ID's chain; an absence is on none.

Parameters:
* `c`: the cache
* `entry`: the entry

Called by: [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_insert_negative](did.c.md#dir_cache_insert_negative), [drop](did.c.md#drop), [store](did.c.md#store)

### drop

```c
static void drop(struct dir_cache *c, struct dir_cache_entry *entry)
```

Defined at lines 299 to 325.

Take an entry out of the three tables and free it.

The entries made after it start from the change it carried.

Parameters:
* `c`: the cache
* `entry`: the entry

Calls: [clear_xattr](did.c.md#clear_xattr), [unlink_cnid](did.c.md#unlink_cnid)

Called by: [dir_cache_forget_path](did.c.md#dir_cache_forget_path), [dir_cache_insert_dir](did.c.md#dir_cache_insert_dir), [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_insert_negative](did.c.md#dir_cache_insert_negative), [dir_cache_listed_empty](did.c.md#dir_cache_listed_empty), [dir_cache_purge](did.c.md#dir_cache_purge), [dir_cache_upsert](did.c.md#dir_cache_upsert), [drop_child_folders](did.c.md#drop_child_folders), [drop_children](did.c.md#drop_children), [drop_object](did.c.md#drop_object), [evict_one](did.c.md#evict_one), [remove_name](did.c.md#remove_name)

### evict_one

```c
static void evict_one(struct dir_cache *c)
```

Defined at lines 334 to 355.

Evict one entry.

The clock hand clears the marks it passes and takes the first unmarked.

Parameters:
* `c`: the cache

Calls: [drop](did.c.md#drop)

Called by: [make](did.c.md#make)

### make

```c
static struct dir_cache_entry * make(struct dir_cache *c, unsigned int parent_did, const char *name, size_t len, uint32_t hash)
```

Defined at lines 369 to 412.

Make the entry for a name, evicting one when the cache is full.

It starts as an absence carrying the latest change a dropped entry had.

Parameters:
* `c`: the cache
* `parent_did`: the directory's ID
* `name`: the name
* `len`: its length
* `hash`: [hash_name()](did.c.md#hash_name) of the two

Returns: the entry, or NULL without memory

Calls: [evict_one](did.c.md#evict_one), [make_tables](did.c.md#make_tables)

Called by: [find_or_make](did.c.md#find_or_make)

### find_or_make

```c
static struct dir_cache_entry * find_or_make(struct dir_cache *c, unsigned int parent_did, const char *name)
```

Defined at lines 422 to 431.

Find a name's entry, or make it.

Parameters:
* `c`: the cache
* `parent_did`: the directory's ID
* `name`: the name

Returns: the entry, or NULL without memory

Calls: [find_name](did.c.md#find_name), [hash_name](did.c.md#hash_name), [make](did.c.md#make)

Called by: [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_insert_negative](did.c.md#dir_cache_insert_negative), [dir_cache_rename](did.c.md#dir_cache_rename), [dir_cache_upsert](did.c.md#dir_cache_upsert), [stamp_name](did.c.md#stamp_name), [store_dir](did.c.md#store_dir)

### stamp_name

```c
static struct dir_cache_entry * stamp_name(struct dir_cache *c, unsigned int parent_did, const char *name)
```

Defined at lines 444 to 464.

Stamp a change on a name's entry, under the write lock.

A name the cache lacks, or holds as absent, gets an entry that answers for nothing to carry the stamp; without memory it goes to dropped_change.

Parameters:
* `c`: the cache
* `parent_did`: the directory's ID
* `name`: the name

Returns: the entry, or NULL without memory

Calls: [clear_xattr](did.c.md#clear_xattr), [count_change](did.c.md#count_change), [find_or_make](did.c.md#find_or_make)

Called by: [dir_cache_forget_xattr](did.c.md#dir_cache_forget_xattr), [dir_cache_invalidate](did.c.md#dir_cache_invalidate)

### stat_ttl

```c
static time_t stat_ttl(const struct afp_dirent *e, time_t wall)
```

Defined at lines 473 to 487.

The life of an object's parameters.

Parameters:
* `e`: the record
* `wall`: the wall clock's time

Returns: the life, in seconds

Called by: [store](did.c.md#store)

### drop_child_folders

```c
static void drop_child_folders(struct dir_cache *c, unsigned int did)
```

Defined at lines 498 to 521.

Drop a directory's child folders, under the write lock.

The drop counts as a removal from the directory, so a reply sent before it stores none of them again.

Parameters:
* `c`: the cache
* `did`: the directory's ID

Calls: [count_change](did.c.md#count_change), [drop](did.c.md#drop)

Called by: [store](did.c.md#store)

### store

```c
static void store(struct dir_cache *c, struct dir_cache_entry *entry, const struct afp_dirent *e, uint64_t sent, time_t now, time_t wall, int with_stat)
```

Defined at lines 537 to 566.

Store a record in its entry: an identity, with or without parameters.

The reply to a request numbered before the one whose reply the entry holds stores nothing.

Parameters:
* `c`: the cache
* `entry`: the entry
* `e`: the record
* `sent`: [dir_cache_changes()](did.c.md#dir_cache_changes) before the request was sent
* `now`: the cache's clock
* `wall`: the wall clock's time
* `with_stat`: whether the parameters hold

Calls: [clear_xattr](did.c.md#clear_xattr), [drop_child_folders](did.c.md#drop_child_folders), [link_cnid](did.c.md#link_cnid), [stat_ttl](did.c.md#stat_ttl), [unlink_cnid](did.c.md#unlink_cnid)

Called by: [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_rename](did.c.md#dir_cache_rename), [dir_cache_upsert](did.c.md#dir_cache_upsert), [store_dir](did.c.md#store_dir)

### invalidate_cnid

```c
static void invalidate_cnid(struct dir_cache *c, unsigned int did)
```

Defined at lines 577 to 593.

Forget the parameters of every entry with a node ID, under the write lock.

The slot stamps replies for the object's names the cache lacks yet.

Parameters:
* `c`: the cache
* `did`: the node ID

Calls: [clear_xattr](did.c.md#clear_xattr), [count_change](did.c.md#count_change)

Called by: [dir_cache_forget_dir](did.c.md#dir_cache_forget_dir), [dir_cache_invalidate](did.c.md#dir_cache_invalidate), [remove_name](did.c.md#remove_name)

### params_hold

```c
static int params_hold(const struct dir_cache *c, const struct dir_cache_entry *entry, const struct afp_dirent *e, uint64_t sent)
```

Defined at lines 604 to 610.

Whether no change hit the reply's name or node ID after its request.

Parameters:
* `c`: the cache
* `entry`: the entry at the reply's name
* `e`: the reply's record
* `sent`: [dir_cache_changes()](did.c.md#dir_cache_changes) before the request was sent

Returns: 1 when they may, 0 otherwise

Called by: [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_set_xattr](did.c.md#dir_cache_set_xattr), [dir_cache_upsert](did.c.md#dir_cache_upsert)

### removed_since

```c
static int removed_since(const struct dir_cache *c, unsigned int parent_did, unsigned int cnid, uint64_t sent)
```

Defined at lines 621 to 628.

Whether a removal came after a request about a folder's object.

Parameters:
* `c`: the cache
* `parent_did`: the reply's folder
* `cnid`: the reply's object, or 0
* `sent`: [dir_cache_changes()](did.c.md#dir_cache_changes) before the request was sent

Returns: 1 when one did, or a purge

Called by: [dir_cache_insert_dir](did.c.md#dir_cache_insert_dir), [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_insert_negative](did.c.md#dir_cache_insert_negative), [dir_cache_made_dir](did.c.md#dir_cache_made_dir), [dir_cache_rename](did.c.md#dir_cache_rename), [dir_cache_set_xattr](did.c.md#dir_cache_set_xattr), [dir_cache_upsert](did.c.md#dir_cache_upsert)

### drop_children

```c
static void drop_children(struct dir_cache *c, unsigned int did, uint64_t serial)
```

Defined at lines 638 to 657.

Drop the objects a directory's entries hold, under the write lock.

Parameters:
* `c`: the cache
* `did`: the directory's ID
* `serial`: a listing's serial, whose entries stay with those of the listings begun after it, or 0

Calls: [drop](did.c.md#drop)

Called by: [dir_cache_listed](did.c.md#dir_cache_listed), [dir_cache_listed_empty](did.c.md#dir_cache_listed_empty)

### lookup_at

```c
static unsigned int lookup_at(struct afp_volume *volume, unsigned int parent_did, const char *name, struct afp_dirent *e, time_t now)
```

Defined at lines 669 to 710.

Look a name up in its directory at a time of the cache's clock.

Parameters:
* `volume`: volume of the directory
* `parent_did`: the directory's ID
* `name`: the name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `e`: receives the record when its identity holds
* `now`: the cache's clock

Returns: [dir_cache_lookup()](did.c.md#dir_cache_lookup)'s answer

Calls: [find_name](did.c.md#find_name), [hash_name](did.c.md#hash_name)

Called by: [dir_cache_lookup](did.c.md#dir_cache_lookup), [resolve_path](did.c.md#resolve_path)

### dir_cache_lookup

```c
unsigned int dir_cache_lookup(struct afp_volume *volume, unsigned int parent_did, const char *name, struct afp_dirent *e)
```

Defined at lines 724 to 729.

Look a name up in its directory.

Parameters:
* `volume`: volume of the directory
* `parent_did`: the directory's ID
* `name`: the name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `e`: receives the record when its identity holds

Returns: DIR_CACHE_DID when the object's identity holds, with DIR_CACHE_STAT when its parameters do too; DIR_CACHE_NEGATIVE for a name known to hold nothing; 0 for one the cache cannot answer for

Calls: [lookup_at](did.c.md#lookup_at)

Called by: [read_entry](midlevel.c.md#read_entry), [rename_object](midlevel.c.md#rename_object)

Calls through [`dir_cache::clock`](afp_internal.h.md#struct-dir_cache): no table assigns this field

Mentioned in the documentation of: [lookup_at](did.c.md#lookup_at)

### dir_cache_changes

```c
uint64_t dir_cache_changes(struct afp_volume *volume)
```

Defined at lines 741 to 744.

Number a request ahead of its send.

The number is above every change counted and every request numbered before it. The reply's store drops what a removal or a change counted since may have outdated, and stores nothing over a later request's reply.

Parameters:
* `volume`: the volume

Returns: the number

Calls: [count_change](did.c.md#count_change)

Called by: [dir_cache_fetch](did.c.md#dir_cache_fetch), [ll_readdir](lowlevel.c.md#ll_readdir), [ml_getxattr](midlevel.c.md#ml_getxattr), [ml_list_directory](midlevel.c.md#ml_list_directory), [ml_mkdir](midlevel.c.md#ml_mkdir), [rename_object](midlevel.c.md#rename_object)

Mentioned in the documentation of: [dir_cache_insert_dir](did.c.md#dir_cache_insert_dir), [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_insert_negative](did.c.md#dir_cache_insert_negative), [dir_cache_made_dir](did.c.md#dir_cache_made_dir), [dir_cache_rename](did.c.md#dir_cache_rename), [dir_cache_set_xattr](did.c.md#dir_cache_set_xattr), [dir_cache_upsert](did.c.md#dir_cache_upsert), [params_hold](did.c.md#params_hold), [removed_since](did.c.md#removed_since), [rename_done](midlevel.c.md#rename_done), [store](did.c.md#store), [store_dir](did.c.md#store_dir)

### contradicts

```c
static int contradicts(const struct dir_cache_entry *entry, const struct afp_dirent *e)
```

Defined at lines 754 to 760.

Whether a record contradicts the entry at its name.

Parameters:
* `entry`: the entry
* `e`: the record

Returns: 1 when the entry holds an absence, another object or another type, 0 otherwise

Called by: [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing), [dir_cache_upsert](did.c.md#dir_cache_upsert)

### dir_cache_upsert

```c
void dir_cache_upsert(struct afp_volume *volume, unsigned int parent_did, const char *name, const struct afp_dirent *e, uint64_t sent)
```

Defined at lines 774 to 795.

Store a reply's record at its name.

A reply a removal overtook stores nothing and drops an entry it contradicts; one a change overtook stores the identity alone.

Parameters:
* `volume`: volume of the directory
* `parent_did`: the directory's ID
* `name`: the name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `e`: the record
* `sent`: [dir_cache_changes()](did.c.md#dir_cache_changes) before the request was sent

Calls: [contradicts](did.c.md#contradicts), [drop](did.c.md#drop), [find](did.c.md#find), [find_or_make](did.c.md#find_or_make), [params_hold](did.c.md#params_hold), [removed_since](did.c.md#removed_since), [store](did.c.md#store)

Called by: [dir_cache_fetch](did.c.md#dir_cache_fetch)

Calls through [`dir_cache::clock`](afp_internal.h.md#struct-dir_cache): no table assigns this field

Calls through [`dir_cache::wall`](afp_internal.h.md#struct-dir_cache): no table assigns this field

### dir_cache_insert_negative

```c
void dir_cache_insert_negative(struct afp_volume *volume, unsigned int parent_did, const char *name, uint64_t sent)
```

Defined at lines 809 to 837.

Remember that a name holds nothing.

A removal or a change at the name since the request, or a later request's reply, keeps it out, the removal dropping the name's object; the clock hand takes it first.

Parameters:
* `volume`: volume of the directory
* `parent_did`: the directory's ID
* `name`: the name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `sent`: [dir_cache_changes()](did.c.md#dir_cache_changes) before the request was sent

Calls: [clear_xattr](did.c.md#clear_xattr), [drop](did.c.md#drop), [find](did.c.md#find), [find_or_make](did.c.md#find_or_make), [removed_since](did.c.md#removed_since), [unlink_cnid](did.c.md#unlink_cnid)

Called by: [dir_cache_fetch](did.c.md#dir_cache_fetch)

Calls through [`dir_cache::clock`](afp_internal.h.md#struct-dir_cache): no table assigns this field

### store_dir

```c
static void store_dir(struct dir_cache *c, unsigned int parent_did, const char *name, unsigned int did, uint64_t sent, time_t now)
```

Defined at lines 851 to 866.

Store a directory's identity at its name, under the write lock.

An entry whose identity holds that ID keeps its parameters.

Parameters:
* `c`: the cache
* `parent_did`: its parent's ID
* `name`: its name
* `did`: its ID
* `sent`: [dir_cache_changes()](did.c.md#dir_cache_changes) before the request was sent
* `now`: the cache's clock

Calls: [find_or_make](did.c.md#find_or_make), [store](did.c.md#store)

Called by: [dir_cache_insert_dir](did.c.md#dir_cache_insert_dir), [dir_cache_made_dir](did.c.md#dir_cache_made_dir)

### dir_cache_insert_dir

```c
void dir_cache_insert_dir(struct afp_volume *volume, unsigned int parent_did, const char *name, unsigned int did, uint64_t sent)
```

Defined at lines 880 to 896.

Remember the ID a listing gives a directory.

A removal since the listing began keeps the ID out and drops an entry holding another ID or an absence, as one of the two is stale.

Parameters:
* `volume`: volume of the directory
* `parent_did`: its parent's ID
* `name`: its name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `did`: its ID
* `sent`: [dir_cache_changes()](did.c.md#dir_cache_changes) before the listing began

Calls: [drop](did.c.md#drop), [find](did.c.md#find), [removed_since](did.c.md#removed_since), [store_dir](did.c.md#store_dir)

Called by: [ml_list_directory](midlevel.c.md#ml_list_directory)

Calls through [`dir_cache::clock`](afp_internal.h.md#struct-dir_cache): no table assigns this field

### dir_cache_listing

```c
uint64_t dir_cache_listing(struct afp_volume *volume)
```

Defined at lines 905 to 913.

Begin a listing.

Parameters:
* `volume`: volume of the directory

Returns: the serial the listing's pages stamp their entries with, above every serial before it

Called by: [ll_readdir](lowlevel.c.md#ll_readdir)

Mentioned in the documentation of: [dir_cache_insert_listing](did.c.md#dir_cache_insert_listing)

### dir_cache_insert_listing

```c
void dir_cache_insert_listing(struct afp_volume *volume, const struct afp_listing *l, uint32_t first, uint64_t sent, uint64_t serial)
```

Defined at lines 927 to 983.

Store a page of a listing, in one hold of the write lock.

A record changed since the page was sent keeps its identity alone; a page a removal overtook only marks what it shows and drops what it contradicts.

Parameters:
* `volume`: volume of the directory
* `l`: the listing
* `first`: the page's first entry in l
* `sent`: [dir_cache_changes()](did.c.md#dir_cache_changes) before the page's request
* `serial`: [dir_cache_listing()](did.c.md#dir_cache_listing)'s serial for the listing

Calls: [afp_dirent_name](afp_internal.h.md#afp_dirent_name), [clear_xattr](did.c.md#clear_xattr), [contradicts](did.c.md#contradicts), [drop](did.c.md#drop), [find](did.c.md#find), [find_or_make](did.c.md#find_or_make), [params_hold](did.c.md#params_hold), [removed_since](did.c.md#removed_since), [store](did.c.md#store), [unlink_cnid](did.c.md#unlink_cnid)

Called by: [ll_readdir](lowlevel.c.md#ll_readdir)

Calls through [`dir_cache::clock`](afp_internal.h.md#struct-dir_cache): no table assigns this field

Calls through [`dir_cache::wall`](afp_internal.h.md#struct-dir_cache): no table assigns this field

### dir_cache_listed

```c
void dir_cache_listed(struct afp_volume *volume, unsigned int did, uint64_t serial)
```

Defined at lines 995 to 1003.

Forget the objects a complete listing did not show.

The sweep counts as a removal from the directory: a reply about its objects sent before may show one the listing did not.

Parameters:
* `volume`: volume of the directory
* `did`: the listed directory's ID
* `serial`: the listing's serial

Calls: [count_change](did.c.md#count_change), [drop_children](did.c.md#drop_children)

Called by: [ll_readdir](lowlevel.c.md#ll_readdir), [ml_list_directory](midlevel.c.md#ml_list_directory)

### dir_cache_listed_empty

```c
int dir_cache_listed_empty(struct afp_volume *volume, unsigned int parent_did, const char *name)
```

Defined at lines 1018 to 1043.

Forget a directory a listing found empty, and its objects.

An empty listing carries no ID to check the cached one. The forget counts as a removal from the folder and from its parent, as a reply about the objects of either sent before may be stale.

Parameters:
* `volume`: volume of the directory
* `parent_did`: its parent's ID
* `name`: its name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it

Returns: 1 when the cache held the folder's identity, 0 when the folder's ID must come from the server for its objects to go

Calls: [count_change](did.c.md#count_change), [drop](did.c.md#drop), [drop_children](did.c.md#drop_children), [find](did.c.md#find)

Called by: [ml_list_directory](midlevel.c.md#ml_list_directory)

Calls through [`dir_cache::clock`](afp_internal.h.md#struct-dir_cache): no table assigns this field

### drop_object

```c
static void drop_object(struct dir_cache *c, unsigned int cnid)
```

Defined at lines 1053 to 1069.

Drop every entry of an object, under the write lock.

Each spelling of a name on a case-folding server is an entry of its own.

Parameters:
* `c`: the cache
* `cnid`: the object's node ID

Calls: [drop](did.c.md#drop)

Called by: [dir_cache_rename](did.c.md#dir_cache_rename), [remove_name](did.c.md#remove_name)

### remove_name

```c
static void remove_name(struct dir_cache *c, unsigned int parent_did, const char *name)
```

Defined at lines 1081 to 1105.

Forget a name and its object's entries, under the write lock.

The directory's parameters go, and the removal stamps the directory's slot and the object's.

Parameters:
* `c`: the cache
* `parent_did`: the directory's ID
* `name`: the name

Calls: [count_change](did.c.md#count_change), [drop](did.c.md#drop), [drop_object](did.c.md#drop_object), [find](did.c.md#find), [invalidate_cnid](did.c.md#invalidate_cnid)

Called by: [dir_cache_made_dir](did.c.md#dir_cache_made_dir), [dir_cache_remove](did.c.md#dir_cache_remove), [dir_cache_rename](did.c.md#dir_cache_rename)

### dir_cache_remove

```c
void dir_cache_remove(struct afp_volume *volume, unsigned int parent_did, const char *name)
```

Defined at lines 1116 to 1123.

Forget a name: its object is gone, or one is at it now.

Its directory's parameters go too, as its date and entry count changed.

Parameters:
* `volume`: volume of the directory
* `parent_did`: the directory's ID
* `name`: the name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it

Calls: [remove_name](did.c.md#remove_name)

Called by: [copy_into_destination](midlevel.c.md#copy_into_destination), [copy_lost_fork](midlevel.c.md#copy_lost_fork), [delete_target](midlevel.c.md#delete_target), [dir_cache_check_open](did.c.md#dir_cache_check_open), [exchange_outcome](midlevel.c.md#exchange_outcome), [ll_open](lowlevel.c.md#ll_open), [ml_creat](midlevel.c.md#ml_creat), [ml_getxattr](midlevel.c.md#ml_getxattr), [ml_list_directory](midlevel.c.md#ml_list_directory), [ml_listxattr](midlevel.c.md#ml_listxattr), [ml_mkdir](midlevel.c.md#ml_mkdir), [ml_readlink](midlevel.c.md#ml_readlink), [ml_removexattr](midlevel.c.md#ml_removexattr), [ml_setattr](midlevel.c.md#ml_setattr), [ml_setxattr](midlevel.c.md#ml_setxattr), [ml_symlink](midlevel.c.md#ml_symlink), [rename_object](midlevel.c.md#rename_object)

Mentioned in the documentation of: [dir_cache_made_dir](did.c.md#dir_cache_made_dir)

### dir_cache_made_dir

```c
void dir_cache_made_dir(struct afp_volume *volume, unsigned int parent_did, const char *name, unsigned int did, uint64_t sent)
```

Defined at lines 1137 to 1152.

Remember the directory a create made at a name.

Forgets as [dir_cache_remove()](did.c.md#dir_cache_remove) does, then keeps the ID unless a removal counted since the create was sent may have moved the directory away.

Parameters:
* `volume`: volume of the directory
* `parent_did`: its parent's ID
* `name`: its name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `did`: its ID, as the create's reply gives it
* `sent`: [dir_cache_changes()](did.c.md#dir_cache_changes) before the create was sent

Calls: [remove_name](did.c.md#remove_name), [removed_since](did.c.md#removed_since), [store_dir](did.c.md#store_dir)

Called by: [ml_mkdir](midlevel.c.md#ml_mkdir)

Calls through [`dir_cache::clock`](afp_internal.h.md#struct-dir_cache): no table assigns this field

### dir_cache_forget_dir

```c
void dir_cache_forget_dir(struct afp_volume *volume, unsigned int did)
```

Defined at lines 1160 to 1167.

Forget a directory's parameters: a request dated it.

Parameters:
* `volume`: volume of the directory
* `did`: the directory's ID

Calls: [invalidate_cnid](did.c.md#invalidate_cnid)

Called by: [appledouble_write](resource.c.md#appledouble_write), [ml_set_created_mode](midlevel.c.md#ml_set_created_mode), [ml_setattr](midlevel.c.md#ml_setattr)

### dir_cache_rename

```c
void dir_cache_rename(struct afp_volume *volume, unsigned int from_did, const char *from, unsigned int to_did, const char *to, unsigned int cnid, uint64_t sent)
```

Defined at lines 1184 to 1220.

Move an object's entry to its new directory and name.

The entries beneath a folder stay under its ID; its other names, the new name's old entry and the parameters, both directories' too, go.

Parameters:
* `volume`: volume of the directories
* `from_did`: the old directory's ID
* `from`: the old name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `to_did`: the new directory's ID
* `to`: the new name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `cnid`: the object's node ID the cache held at the old name before the request, or 0
* `sent`: [dir_cache_changes()](did.c.md#dir_cache_changes) before the move was sent

Calls: [drop_object](did.c.md#drop_object), [find](did.c.md#find), [find_or_make](did.c.md#find_or_make), [remove_name](did.c.md#remove_name), [removed_since](did.c.md#removed_since), [store](did.c.md#store)

Called by: [rename_done](midlevel.c.md#rename_done)

Calls through [`dir_cache::clock`](afp_internal.h.md#struct-dir_cache): no table assigns this field

### dir_cache_invalidate

```c
void dir_cache_invalidate(struct afp_volume *volume, unsigned int parent_did, const char *name, unsigned int cnid)
```

Defined at lines 1232 to 1254.

Forget an object's parameters: a request changed them.

The node ID finds the object under a name another session gave it.

Parameters:
* `volume`: volume of the directory
* `parent_did`: the directory's ID
* `name`: the name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `cnid`: the object's node ID, or 0 for the cache's

Calls: [invalidate_cnid](did.c.md#invalidate_cnid), [stamp_name](did.c.md#stamp_name)

Called by: [dir_cache_check_open](did.c.md#dir_cache_check_open), [ll_fork_changed](lowlevel.c.md#ll_fork_changed), [ll_open](lowlevel.c.md#ll_open), [ml_creat](midlevel.c.md#ml_creat), [ml_mkdir](midlevel.c.md#ml_mkdir), [ml_setattr](midlevel.c.md#ml_setattr), [set_created_mode](midlevel.c.md#set_created_mode)

### dir_cache_check_open

```c
int dir_cache_check_open(struct afp_volume *volume, unsigned int parent_did, const char *name, unsigned int cnid, uint64_t size)
```

Defined at lines 1270 to 1291.

Check a file's record against what its open reported.

A record of another object goes, and one of another length forgets its parameters, so a re-opened file another session replaced or grew reads whole, as NFS's close-to-open consistency gives.

Parameters:
* `volume`: volume of the file
* `parent_did`: its directory's ID
* `name`: its name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `cnid`: the node ID the open reported, or 0
* `size`: the data fork's length the open reported

Returns: 1 when the record held another object or length, 0 otherwise

Calls: [dir_cache_invalidate](did.c.md#dir_cache_invalidate), [dir_cache_remove](did.c.md#dir_cache_remove), [find](did.c.md#find)

Called by: [ll_open](lowlevel.c.md#ll_open)

### dir_cache_forget_xattr

```c
void dir_cache_forget_xattr(struct afp_volume *volume, unsigned int parent_did, const char *name)
```

Defined at lines 1303 to 1325.

Forget an object's attribute value after a set or a removal.

The parameters stay, as no attribute is one of them; the stamp keeps out a value read before, under every name of the object.

Parameters:
* `volume`: volume of the object
* `parent_did`: its directory's ID
* `name`: its name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it

Calls: [clear_xattr](did.c.md#clear_xattr), [count_change](did.c.md#count_change), [stamp_name](did.c.md#stamp_name)

Called by: [ml_removexattr](midlevel.c.md#ml_removexattr), [ml_setxattr](midlevel.c.md#ml_setxattr)

### dir_cache_get_xattr

```c
int dir_cache_get_xattr(struct afp_volume *volume, unsigned int parent_did, const char *name, const char *xattr, void *value, size_t size)
```

Defined at lines 1341 to 1367.

Read an attribute's value from its object's entry.

The value goes once read, as it serves the kernel's second question.

Parameters:
* `volume`: volume of the object
* `parent_did`: its directory's ID
* `name`: its name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `xattr`: the attribute's AFP name
* `value`: receives the value, or NULL
* `size`: capacity of value; 0 asks for the length alone

Returns: the value's length, -ERANGE when value is too small, or -1 when the entry holds no fresh value of that attribute

Calls: [clear_xattr](did.c.md#clear_xattr), [find](did.c.md#find)

Called by: [ml_getxattr](midlevel.c.md#ml_getxattr)

Calls through [`dir_cache::clock`](afp_internal.h.md#struct-dir_cache): no table assigns this field

### dir_cache_set_xattr

```c
void dir_cache_set_xattr(struct afp_volume *volume, unsigned int parent_did, const char *name, const char *xattr, const void *value, size_t len, uint64_t sent)
```

Defined at lines 1383 to 1414.

Keep an attribute's value on its object's entry.

Nothing is kept for an object the cache lacks, or for a reply a removal or a change of the object overtook.

Parameters:
* `volume`: volume of the object
* `parent_did`: its directory's ID
* `name`: its name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `xattr`: the attribute's AFP name
* `value`: the value
* `len`: bytes of value
* `sent`: [dir_cache_changes()](did.c.md#dir_cache_changes) before the request was sent

Calls: [clear_xattr](did.c.md#clear_xattr), [find](did.c.md#find), [params_hold](did.c.md#params_hold), [removed_since](did.c.md#removed_since)

Called by: [ml_getxattr](midlevel.c.md#ml_getxattr)

Calls through [`dir_cache::clock`](afp_internal.h.md#struct-dir_cache): no table assigns this field

### dir_cache_counts

```c
uint32_t dir_cache_counts(struct afp_volume *volume, struct dir_cache_counts *counts)
```

Defined at lines 1423 to 1442.

Read the cache's counters.

Parameters:
* `volume`: the volume
* `counts`: receives the counters

Returns: the entries held

Called by: [print_volume_status](status.c.md#print_volume_status)

### dir_cache_purge

```c
void dir_cache_purge(struct afp_volume *volume)
```

Defined at lines 1449 to 1462.

Forget every entry.

Parameters:
* `volume`: the volume

Calls: [count_change](did.c.md#count_change), [drop](did.c.md#drop)

Called by: [afp_detach_volume](afp.c.md#afp_detach_volume), [dir_cache_destroy](did.c.md#dir_cache_destroy), [open_volume](afp.c.md#open_volume)

### dir_cache_destroy

```c
void dir_cache_destroy(struct afp_volume *volume)
```

Defined at lines 1469 to 1480.

Free a volume's cache.

Parameters:
* `volume`: the volume

Calls: [dir_cache_purge](did.c.md#dir_cache_purge)

Called by: [afp_free_volumes](afp.c.md#afp_free_volumes)

### dir_cache_fetch

```c
int dir_cache_fetch(struct afp_volume *volume, unsigned int parent_did, const char *name, struct afp_dirent *e)
```

Defined at lines 1493 to 1507.

Read an object's record from the server and store it.

A reply without a node ID holds no identity and is not stored.

Parameters:
* `volume`: volume of the directory
* `parent_did`: the directory's ID
* `name`: the name, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it
* `e`: receives the record

Returns: [ll_fetch_entry()](lowlevel.c.md#ll_fetch_entry)'s result

Calls: [dir_cache_changes](did.c.md#dir_cache_changes), [dir_cache_insert_negative](did.c.md#dir_cache_insert_negative), [dir_cache_upsert](did.c.md#dir_cache_upsert), [ll_fetch_entry](lowlevel.c.md#ll_fetch_entry)

Called by: [ml_list_directory](midlevel.c.md#ml_list_directory), [read_entry](midlevel.c.md#read_entry), [rename_object](midlevel.c.md#rename_object), [resolve_path](did.c.md#resolve_path)

Mentioned in the documentation of: [read_entry](midlevel.c.md#read_entry)

### next_component

```c
static int next_component(const struct afp_volume *volume, const char **p, char *component)
```

Defined at lines 1524 to 1555.

Read a path's next component in the spelling the cache keeps.

A name outside ASCII goes to the wire form and back, so the spellings the wire takes as one become a listing's; beyond U+FFFF they stay apart.

Parameters:
* `volume`: volume of the path
* `p`: the rest of the path, moved past the component
* `component`: receives the component, AFPC_MAX_NAME_BYTES long

Returns: 1 for a component a slash follows, 0 for the last one, or a negative errno: -ENAMETOOLONG for one the record does not hold or a name not in ASCII the volume refuses, -EINVAL for one the volume's encoding does not hold, or -ENOMEM

Calls: [convert_name_to_unix](codepage.c.md#convert_name_to_unix), [ll_wire_name](lowlevel.c.md#ll_wire_name), [utf8_is_ascii](codepage.c.md#utf8_is_ascii)

Called by: [dir_cache_forget_path](did.c.md#dir_cache_forget_path), [resolve_path](did.c.md#resolve_path)

### resolve_path

```c
static int resolve_path(struct afp_volume *volume, const char *path, unsigned int *parent_did, char *name, int fresh)
```

Defined at lines 1568 to 1643.

Walk a path to its parent's directory ID and its last component.

Parameters:
* `volume`: volume of the path
* `path`: UTF-8 path, from the root
* `parent_did`: receives the parent's directory ID
* `name`: receives the last component
* `fresh`: 1 to read every component from the server, 0 to take the ones the cache answers for

Returns: 0, or a negative errno, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives them

Calls: [dir_cache_fetch](did.c.md#dir_cache_fetch), [dir_cache_forget_path](did.c.md#dir_cache_forget_path), [lookup_at](did.c.md#lookup_at), [next_component](did.c.md#next_component)

Called by: [dir_cache_resolve](did.c.md#dir_cache_resolve), [dir_cache_resolve_fresh](did.c.md#dir_cache_resolve_fresh)

Calls through [`dir_cache::clock`](afp_internal.h.md#struct-dir_cache): no table assigns this field

### dir_cache_resolve

```c
int dir_cache_resolve(struct afp_volume *volume, const char *path, unsigned int *parent_did, char *name)
```

Defined at lines 1665 to 1669.

Resolve a path to its parent's directory ID and its last component.

One lookup per component, and a fetch for each the cache cannot answer. A component missing under a cached ID restarts the walk once, all fresh.

Parameters:
* `volume`: volume of the path
* `path`: UTF-8 path, from the root
* `parent_did`: receives the parent's directory ID
* `name`: receives the last component in the spelling the cache keeps, AFPC_MAX_NAME_BYTES long; empty for the root; a path that ends in a slash gives its last directory's

Returns: 0, or a negative errno: -ENOENT or -ENOTDIR on the parent's path, or for an empty path, -ENAMETOOLONG for a component the record does not hold or one not in ASCII the volume refuses, -EINVAL for a path that does not start at the root or a component the volume's encoding does not hold, -ENOMEM, or a fetch's error

Calls: [resolve_path](did.c.md#resolve_path)

Called by: [ml_resolve](midlevel.c.md#ml_resolve)

Mentioned in the documentation of: [dir_cache_check_open](did.c.md#dir_cache_check_open), [dir_cache_fetch](did.c.md#dir_cache_fetch), [dir_cache_forget_xattr](did.c.md#dir_cache_forget_xattr), [dir_cache_get_xattr](did.c.md#dir_cache_get_xattr), [dir_cache_insert_dir](did.c.md#dir_cache_insert_dir), [dir_cache_insert_negative](did.c.md#dir_cache_insert_negative), [dir_cache_invalidate](did.c.md#dir_cache_invalidate), [dir_cache_listed_empty](did.c.md#dir_cache_listed_empty), [dir_cache_lookup](did.c.md#dir_cache_lookup), [dir_cache_made_dir](did.c.md#dir_cache_made_dir), [dir_cache_remove](did.c.md#dir_cache_remove), [dir_cache_rename](did.c.md#dir_cache_rename), [dir_cache_resolve_fresh](did.c.md#dir_cache_resolve_fresh), [dir_cache_set_xattr](did.c.md#dir_cache_set_xattr), [dir_cache_upsert](did.c.md#dir_cache_upsert), [lookup_at](did.c.md#lookup_at), [ml_resolve](midlevel.c.md#ml_resolve), [resolve_path](did.c.md#resolve_path)

### dir_cache_resolve_fresh

```c
int dir_cache_resolve_fresh(struct afp_volume *volume, const char *path, unsigned int *parent_did, char *name)
```

Defined at lines 1685 to 1689.

Resolve a path as [dir_cache_resolve()](did.c.md#dir_cache_resolve) does, reading every component from the server.

For a listing refused under cached IDs, where a forget may leave a stale ID below the first component the cache lacks.

Parameters:
* `volume`: volume of the path
* `path`: UTF-8 path, from the root
* `parent_did`: receives the parent's directory ID
* `name`: receives the last component, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives it

Returns: 0, or a negative errno, as [dir_cache_resolve()](did.c.md#dir_cache_resolve) gives them

Calls: [resolve_path](did.c.md#resolve_path)

Called by: [ml_list_directory](midlevel.c.md#ml_list_directory)

### dir_cache_forget_path

```c
void dir_cache_forget_path(struct afp_volume *volume, const char *path)
```

Defined at lines 1701 to 1731.

Forget a path and the directories on it.

For a request refused under a cached ID: the walk passes lapsed identities, stops at the first name the cache lacks, and counts a removal from each folder it reads.

Parameters:
* `volume`: volume of the path
* `path`: UTF-8 path, from the root

Calls: [count_change](did.c.md#count_change), [drop](did.c.md#drop), [find](did.c.md#find), [next_component](did.c.md#next_component)

Called by: [resolve_path](did.c.md#resolve_path)

# Types

### struct dir_cache_entry

Defined at line 35.
* `struct dir_cache_entry * next_name`
* `struct dir_cache_entry * next_cnid`
* `struct dir_cache_entry * next_sibling`: The next entry on its parent's chain.
* `struct dir_cache_entry ** pprev_sibling`: What points at this entry on that chain, for an unlink in place.
* `struct afp_dirent e`: The parameters; cnid and isdir are the object's identity.
* `time_t did_expires`: The identity holds until then, or the absence does.
* `time_t stat_expires`: The parameters hold until then, 0 when not held.
* `uint64_t invalidated`: The change a reply must postdate to store parameters: this object's, or for a new entry the latest a dropped entry carried.
* `uint64_t stored`: The number of the request whose reply the entry holds.
* `uint64_t listed`: The serial of the latest listing that showed the object, 0 for none.
* `unsigned int parent_did`
* `uint32_t hash`
* `uint16_t name_len`
* `uint8_t negative`: An absence: no identity, no parameters.
* `uint8_t referenced`: Used since the clock hand passed.
* `char * xattr_name`: One attribute's value, for the kernel's second question.
* `char * xattr_value`
* `size_t xattr_len`
* `time_t xattr_expires`
* `char name`
